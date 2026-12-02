#!/usr/bin/env python3
"""The Miyoo port target: the game's C compiled for the Miyoo (32-bit ARM, GCC 8.3), linked with the native
platform layer (port/platform) that replaces the N64 system library, boot, decompression and paging.

Runs inside the conker-miyoo-gcc image (tools/miyoo/toolchain/Containerfile.miyoo), with the repository
mounted at /src:   tools/miyoo/port-build.sh [--clean]

Needs the N64 build's outputs (tools/miyoo/n64-build.sh): conker/build/conker.us.elf for the addresses of
the ROM blobs and absolute symbols, and conker/build/conker.us.bin for the few data tables that are still
extracted from the ROM. Everything derived from them is generated under port/build/ (git-ignored).

Memory layout (port/platform/README.md): the game's memory keeps its N64 addresses. The heap runs from
0x800E9D10 to 0x80400000 exactly as on the N64 (the platform maps it at start-up), so heap addresses match
the reference runtime byte for byte. The game's variables and the ROM tables are linked at their N64 addresses
(n64_layout), so the game's data and bss are laid out as on the N64; the rest of the program's data (.rodata,
.data, .bss: the platform's, string literals, the few game variables whose size differs) is linked at 0x80400000,
the N64's expansion-pak area, which this game never uses. Code is at 0x7F000000.

Writes, under port/build/:
  obj/...                   one object per C file
  gen/                      linker script, ROM-derived data, stand-ins
  compile-report.txt        files that failed, with their first errors
  stub-report.txt           what is still a stand-in
  layout-report.txt         the variables placed at their N64 addresses, and the ones not placed with the reason
  conker-port.elf           the program (gen/conker-port.map: its link map)
  conker-audio              the sound helper (port/miyoo/conker-audio.c), linked dynamically
"""
import concurrent.futures as cf
import os
import re
import struct
import subprocess
import sys

ROOT = '/src'
GAME = os.path.join(ROOT, 'conker')
PORT = os.path.join(ROOT, 'port')
OUT = os.path.join(PORT, 'build')
GEN = os.path.join(OUT, 'gen')
CROSS = 'arm-linux-gnueabihf-'
CC = CROSS + 'gcc'
N64_ELF = os.path.join(GAME, 'build', 'conker.us.elf')
N64_BIN = os.path.join(GAME, 'build', 'conker.us.bin')
# Game C and port/hasm go through this wrapper: GCC's float-to-integer conversions become IDO's, as the reference
# runtime executes them (port/tools/f2i_rewrite.py, helpers in port/platform/ido_cvt.c).
F2I = os.path.join(PORT, 'tools', 'f2i_rewrite.py')
F2I_CC = [sys.executable, F2I, 'cc']
# PORT_COVERAGE=1: port/hasm is compiled with -finstrument-functions into separate objects (*.cov.o) and linked
# with port/platform/host_coverage.c, which counts the calls per function (port/tools/hasm_coverage.py reads
# them). Without it, the build is the normal one and host_coverage.c is left out.
COVERAGE = os.environ.get('PORT_COVERAGE', '') not in ('', '0')
COVERAGE_FILE = 'host_coverage.c'

ARCH = ['-marm', '-mcpu=cortex-a7', '-mfpu=neon-vfpv4', '-mfloat-abi=hard']
COMMON = ['-O2', '-g', '-funwind-tables', '-fno-pie', '-fsigned-char', '-fno-strict-aliasing', '-fwrapv', '-fcommon',
          '-ffp-contract=off', '-fno-delete-null-pointer-checks']
CFLAGS = ARCH + COMMON + [
    # -fno-builtin: the game's maths must stay the game's (GCC would otherwise turn its sinf/cosf pairs into the
    # C library's sincosf, whose results differ in the last bit, and fold or inline other calls).
    '-std=gnu89', '-w', '-nostdinc', '-fno-builtin',
    '-D_LANGUAGE_C', '-D_FINALROM', '-DF3DEX_GBI_2', '-D_MIPS_SZLONG=32', '-DTARGET_MIYOO=1',
    '-DGLOBAL_ASM(...)=',  # the two remaining blocks are inter-object nop padding, not code
    # The game's variables are linked at their N64 addresses (n64_layout): each in its own section, no common
    # symbols, and every static kept (the game reads some neighbours through one another's addresses). Nor may
    # the compiler assume that a pointer into one variable never reaches the next (points-to analysis folds
    # cutscene_closeSubtitles' loop end, the address of the variable after gSubtitles, to "never").
    '-fdata-sections', '-fno-common', '-fno-toplevel-reorder', '-fno-tree-pta', '-fno-aggressive-loop-optimizations',
]
FORCE = ['-include', os.path.join(PORT, 'include', 'port_game.h')]
INCLUDES = ['-I', os.path.join(PORT, 'include'), '-I', '.', '-I', 'include',
            '-I', 'include/2.0L', '-I', 'include/2.0L/PR', '-I', 'include/libc',
            '-I', 'src/libultra/os', '-I', 'src/libultra/audio', '-I', 'src/libultra/io', '-I', 'src']
ULTRA_INCLUDES = ['-I', os.path.join(PORT, 'include'), '-I', 'lib/ultralib/include',
                  '-I', 'lib/ultralib/include/compiler/gcc', '-I', 'lib/ultralib/include/PR',
                  '-I', 'lib/ultralib/src/gu', '-I', 'lib/ultralib/src/libc', '-I', 'lib/ultralib/src/os']
ULTRA_DEFINES = ['-DNDEBUG', '-DBUILD_VERSION=VERSION_G', '-DBUILD_VERSION_STRING="2.0G"']
# Platform files that use the game's types (ultra64.h): game include paths, no host headers.
PLAT_N64_FLAGS = ARCH + COMMON + ['-std=gnu99', '-Wall', '-Wno-unused', '-Wno-missing-braces', '-nostdinc',
                                  '-D_LANGUAGE_C', '-D_FINALROM', '-DF3DEX_GBI_2', '-D_MIPS_SZLONG=32',
                                  '-DTARGET_MIYOO=1']
# Platform files that talk to the host (glibc headers, no game headers).
PLAT_HOST_FLAGS = ARCH + COMMON + ['-std=gnu11', '-Wall', '-Wno-unused', '-D_GNU_SOURCE']

# The N64 system library (libultra os/ and io/) is replaced by port/platform; only its data tables stay.
KEEP_ULTRA_IO = {'libultra/io/vimodentsclan1', 'libultra/io/vimodepallan1', 'libultra/io/vimodempallan1'}
ULTRA = set()
FLAGS_TIME = 0


def ultralib_sources():
    """libultra files the N64 build compiles from ultralib's own source tree and headers."""
    text = open(os.path.join(GAME, 'ultralib.mk')).read()
    return {'libultra/' + w for w in re.findall(r'^\s+([\w/]+)\s*\\?$', text, re.M)}


def c_sources():
    """Every C file of the US build: code files and the data-only files (listed by their sections)."""
    yaml = open(os.path.join(GAME, 'conker.us.yaml')).read()
    names = []
    for m in re.finditer(r'- \[0x[0-9A-Fa-f]+, \.?(?:c|data|rodata|bss), ([^\]\s,]+)\]|name: ([^\s,}]+)', yaml):
        n = m.group(1) or m.group(2)
        if n not in names and os.path.exists(os.path.join(GAME, 'src', n + '.c')):
            names.append(n)
    return names


def gcc_include():
    return subprocess.run([CC, '-print-file-name=include'], capture_output=True, text=True).stdout.strip()


def newest_header():
    t = 0
    for d in ('include', 'src', os.path.join(PORT, 'include'), 'lib/ultralib/include'):
        base = d if os.path.isabs(d) else os.path.join(GAME, d)
        for root, _, files in os.walk(base):
            for f in files:
                if f.endswith('.h'):
                    t = max(t, os.path.getmtime(os.path.join(root, f)))
    return t


PER_FILE = {}


def per_file_defines():
    """The N64 Makefile's per-file -D flags (e.g. the game's private copies of gu/ortho and gu/mtxutil, whose
    functions are renamed onto the game's names)."""
    text = open(os.path.join(GAME, 'Makefile')).read()
    for m in re.finditer(r'^\$\(BUILD_DIR\)/\$\(SRC_DIR\)/(\S+)\.c\.o: CFLAGS \+= (.*)$', text, re.M):
        PER_FILE[m.group(1)] = [f for f in m.group(2).split() if f.startswith('-D')]


def compile_cmd(rel, sysinc, src, obj):
    extra = PER_FILE.get(rel, [])
    if rel in ULTRA:
        return F2I_CC + [CC] + CFLAGS + extra + ULTRA_DEFINES + FORCE + ['-isystem', sysinc] + ULTRA_INCLUDES + \
            ['-c', src, '-o', obj]
    return F2I_CC + [CC] + CFLAGS + extra + FORCE + ['-isystem', sysinc] + INCLUDES + ['-c', src, '-o', obj]


def run_compile(cmd, src, obj, hdr_time, cwd):
    if os.path.exists(obj) and os.path.getmtime(obj) < FLAGS_TIME:
        os.remove(obj)
    if os.path.exists(obj):
        t = os.path.getmtime(obj)
        if t > os.path.getmtime(src) and t > hdr_time:
            return True, [], obj
    os.makedirs(os.path.dirname(obj), exist_ok=True)
    r = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True)
    errors = [l for l in r.stderr.splitlines() if ' error: ' in l or 'fatal error' in l or 'warning: implicit' in l]
    if r.returncode != 0 and not errors:
        errors = r.stderr.splitlines()[-6:]
    return r.returncode == 0, errors, obj


# ---------------------------------------------------------------- the N64 build's symbols
def elf_symbols(path):
    """name -> value of every symbol in a big-endian ELF32 (the N64 build's conker.us.elf)."""
    data = open(path, 'rb').read()
    shoff, = struct.unpack_from('>I', data, 0x20)
    shentsize, shnum = struct.unpack_from('>HH', data, 0x2E)
    secs = [struct.unpack_from('>IIIIIIIIII', data, shoff + i * shentsize) for i in range(shnum)]
    out = {}
    for s in secs:
        if s[1] != 2:  # SHT_SYMTAB
            continue
        strtab = secs[s[6]]
        for off in range(s[4], s[4] + s[5], 16):
            name_off, value, size, info, other, shndx = struct.unpack_from('>IIIBBH', data, off)
            end = data.index(b'\0', strtab[4] + name_off)
            name = data[strtab[4] + name_off:end].decode()
            if name and (info >> 4) in (1, 2):  # global or weak
                out[name] = value
                SIZES[name] = size
            elif name and name not in out:
                out[name] = value
                SIZES[name] = size
    return out


SIZES = {}


def stub_size(name, n64):
    """The size of a data stand-in: the N64 symbol's size, or the distance to the next N64 symbol."""
    if SIZES.get(name):
        return SIZES[name]
    if name in n64:
        v = n64[name]
        after = [x for x in n64.values() if x > v]
        if after:
            return max(16, min(min(after) - v, 0x10000))
    return 16


# ---------------------------------------------------------------- data still taken from the ROM
def asm_data_tables():
    """The data that is still asm in the N64 build: (rom start, rom end, [(symbol, offset)], name) per file.
    The program reserves room for them; their bytes come from the user's ROM at start-up, in N64 byte order, and
    the platform converts the ones the game reads as numbers (port/platform/romdata.c)."""
    yaml = open(os.path.join(GAME, 'conker.us.yaml')).read()
    starts = [int(m.group(1), 16) for m in re.finditer(r'^\s*- \[(0x[0-9A-Fa-f]+),', yaml, re.M)]
    starts += [int(m.group(1), 16) for m in re.finditer(r'start: (0x[0-9A-Fa-f]+)', yaml)]
    starts = sorted(set(starts))
    tables = []
    for m in re.finditer(r'^\s*- \[(0x[0-9A-Fa-f]+), (data|rodata)\]', yaml, re.M):
        start = int(m.group(1), 16)
        path = os.path.join(GAME, 'asm', 'data', '%X.%s.s' % (start, m.group(2)))
        if not os.path.exists(path):
            continue
        end = min(s for s in starts if s > start)
        syms = []
        base_vram = None
        for line in open(path):
            g = re.match(r'\s*(?:glabel|dlabel)\s+(\S+)', line)
            if g:
                syms.append([g.group(1), None])
                continue
            k = re.search(r'\.(word|short|half|byte|asciz|ascii|float)\b', line)
            if k and syms and len(syms[-1]) == 2:
                syms[-1].append(k.group(1))
            w = re.match(r'\s*/\* ([0-9A-F]+) ([0-9A-F]+) ', line)
            if w:
                rom, vram = int(w.group(1), 16), int(w.group(2), 16)
                if base_vram is None:
                    base_vram = vram - (rom - start)
                for s in syms:
                    if s[1] is None:
                        s[1] = rom - start
        kinds = {x[0]: (x[2] if len(x) > 2 else '') for x in syms}
        TABLE_KINDS[start] = kinds
        TABLE_VRAM[start] = base_vram
        tables.append((start, end, [(x[0], x[1]) for x in syms if x[1] is not None], os.path.basename(path)))
    return tables


TABLE_KINDS = {}
TABLE_VRAM = {}  # inner-image offset -> the table's N64 address
# Tables whose .word symbols the game reads as 16-bit values: converted at start-up (the resource manifest's
# dependency lists; its names are strings and stay bytes).
SWAP16_TABLES = {0x242F30}


def rom_source(start):
    """Where the bytes at inner-image offset `start` are in the user's ROM: (kind, offset). The init data is stored
    as is at the same offset; the game data is inside the compressed game segment (kind 1: an offset into the
    decompressed game data); the debugger is stored as is after the game segment (kind 2: an offset into it)."""
    if start < 0x2D4B0:
        return 0, start
    if 0x2275E0 <= start < 0x255880:
        return 1, start - 0x2275E0
    return 2, start - 0x255880


def write_asm_data(tables, path):
    """Reserve the tables (zeroes, with their symbols) and describe where each comes from in the user's ROM: the
    program holds no ROM bytes; port/platform/romdata.c fills them in at start-up."""
    with open(path, 'w') as f:
        f.write('/* Generated by port/tools/build_port.py: room for the data that is still asm in the N64 build. The\n'
                ' * bytes come from the user\'s ROM at start-up (port/platform/romdata.c); this file holds only sizes. */\n')
        for start, end, syms, name in tables:
            vram = TABLE_VRAM.get(start) or 0
            align = next(a for a in (16, 8, 4, 2, 1) if vram % a == 0)  # no more than its N64 address has
            f.write(f'\n/* {name} */\n.section .data.romdata.{start:X}, "aw"\n.balign {align}\n'
                    f'.globl port_romdata_{start:X}\nport_romdata_{start:X}:\n')
            pos = 0
            for sym, off in syms:
                if off > pos:
                    f.write(f'.space {off - pos}\n')
                    pos = off
                f.write(f'.globl {sym}\n.type {sym}, %object\n{sym}:\n')
            f.write(f'.space {end - start - pos}\n')
        f.write('\n/* {destination, source kind, source offset, size} */\n.section .rodata.romdata, "a"\n.balign 4\n'
                '.globl port_romdata_table\nport_romdata_table:\n')
        for start, end, syms, name in tables:
            kind, off = rom_source(start)
            f.write(f'.word port_romdata_{start:X}, {kind}, 0x{off:X}, 0x{end - start:X}\n')
        f.write('.word 0, 0, 0, 0\n')
        f.write('\n/* {address, bytes}: 16-bit values to convert after loading */\n.globl port_romdata_swap16\n'
                'port_romdata_swap16:\n')
        for start, end, syms, name in tables:
            if start not in SWAP16_TABLES:
                continue
            for i, (sym, off) in enumerate(syms):
                nxt = syms[i + 1][1] if i + 1 < len(syms) else end - start
                if TABLE_KINDS[start].get(sym) == 'word':
                    f.write(f'.word {sym}, 0x{nxt - off:X}\n')
        f.write('.word 0, 0\n')


# ---------------------------------------------------------------- the game's variables at their N64 addresses
# The game's C sometimes depends on where IDO put its variables (a loop that runs up to the address of the next
# variable, neighbouring statics read as one structure). So every game variable (globals and statics: data, bss
# and named read-only data of the game's C objects and of the C rewrites of its assembly) is linked at its N64
# address, and so are the tables still taken from the ROM: 0x800290D0..0x80043B40 and 0x80082B20..0x800E9D00 are
# laid out as on the N64. A variable whose native size differs from its N64 size stays with the program's other
# data at 0x80400000 (layout-report.txt lists them and every other one not placed). The program's loader puts the
# initial values at those addresses; host_main.c keeps them when it maps the game's RAM over them.
def elf_read(path):
    """(sections [(name, type, flags, addr, size, align)], symbols [(name, value, size, bind, type, shndx)]) of an
    ELF32 file of either byte order."""
    data = open(path, 'rb').read()
    e = '>' if data[5] == 2 else '<'
    shoff, = struct.unpack_from(e + 'I', data, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from(e + 'HHH', data, 0x2E)
    raw = [struct.unpack_from(e + '10I', data, shoff + i * shentsize) for i in range(shnum)]
    cstr = lambda off: data[off:data.index(b'\0', off)].decode('latin-1')
    secs = [(cstr(raw[shstrndx][4] + s[0]), s[1], s[2], s[3], s[5], s[8]) for s in raw]
    syms = []
    for s in raw:
        if s[1] != 2:
            continue
        st = raw[s[6]]
        for off in range(s[4] + 16, s[4] + s[5], 16):
            no, val, size, info, other, shn = struct.unpack_from(e + 'IIIBBH', data, off)
            syms.append((cstr(st[4] + no), val, size, info >> 4, info & 15, shn))
    return secs, syms


# IDO .mdebug basic types (bt) and their sizes
MD_BT = {1: 4, 2: 1, 3: 1, 4: 2, 5: 2, 6: 4, 7: 4, 8: 4, 9: 4, 10: 4, 11: 8, 14: 4, 27: 8, 28: 8}


class Mdebug:
    """An IDO object's .mdebug (MIPS ECOFF symbolic information): its statics and the sizes of their types."""
    def __init__(self, data):
        self.d = data
        shoff, = struct.unpack_from('>I', data, 0x20)
        shentsize, shnum = struct.unpack_from('>HH', data, 0x2E)
        md = [x for x in (struct.unpack_from('>10I', data, shoff + i * shentsize) for i in range(shnum)) if x[1] == 0x70000005]
        self.ok = bool(md)
        if not md:
            return
        h = struct.unpack_from('>HH23I', data, md[0][4])
        self.symoff, self.auxoff, self.ssoff, self.ifd, self.fdoff = h[10], h[14], h[16], h[19], h[20]
        self.rfdoff, self.extmax, self.extoff, self.ssextoff = h[22], h[23], h[24], h[18]
        self.fds = [struct.unpack_from('>10I2H7I', data, self.fdoff + i * 72) for i in range(self.ifd)]

    def sym(self, fd, i):
        f = self.fds[fd]
        iss, val, bits = struct.unpack_from('>iiI', self.d, self.symoff + (f[4] + i) * 12)
        return iss, val, bits >> 26, (bits >> 21) & 31, bits & 0xFFFFF

    def name(self, fd, iss):
        o = self.ssoff + self.fds[fd][2] + iss
        return self.d[o:self.d.index(b'\0', o)].decode('latin-1')

    def aux(self, fd, i):
        return struct.unpack_from('>I', self.d, self.auxoff + (self.fds[fd][12] + i) * 4)[0]

    def rfd(self, fd, r):
        f = self.fds[fd]
        if f[15] == 0:
            return r
        return struct.unpack_from('>I', self.d, self.rfdoff + (f[14] + r) * 4)[0]

    def rndx(self, fd, i):
        """(fd, index, aux entries used)"""
        w = self.aux(fd, i)
        r, idx = w >> 20, w & 0xFFFFF
        if r == 4095:
            return self.rfd(fd, self.aux(fd, i + 1)), idx, 2
        return self.rfd(fd, r), idx, 1

    def type_size(self, fd, ai, depth=0):
        """size in bytes of the type at aux index ai of file fd, or None"""
        if depth > 20 or ai == 0xFFFFF:
            return None
        tir = self.aux(fd, ai)
        fbit, cont, bt = tir >> 31, (tir >> 30) & 1, (tir >> 24) & 63
        tqs = [(tir >> 12) & 15, (tir >> 8) & 15, (tir >> 4) & 15, tir & 15, (tir >> 20) & 15, (tir >> 16) & 15]
        if cont:
            return None
        i = ai + 1
        if fbit:
            i += 1
        base = None
        if bt in (12, 13, 14, 15):
            rf, idx, n = self.rndx(fd, i)
            i += n
            if bt == 14:
                base = 4
            elif idx != 0xFFFFF and rf < len(self.fds):
                iss, val, st, sc, index = self.sym(rf, idx)
                if bt == 15:
                    base = self.type_size(rf, index, depth + 1) if st == 10 else None
                else:
                    base = val if st in (7, 26, 27) else None
        else:
            base = MD_BT.get(bt)
        size = base
        for tq in tqs:  # from the base type outwards
            if tq == 1:
                size = 4
            elif tq == 2:
                size = None
            elif tq == 3:  # array: index type, low, high, width in bits of an element
                rf, idx, n = self.rndx(fd, i)
                i += n
                lo, hi, width = (struct.unpack('>i', struct.pack('>I', self.aux(fd, i + k)))[0] for k in range(3))
                i += 3
                size = (hi - lo + 1) * width // 8 if hi >= lo else 0
        return size

    def statics(self):
        """[(name, value, sc, size)] for every stStatic of every file record"""
        out = []
        for fd in range(self.ifd):
            for i in range(self.fds[fd][5]):
                iss, val, st, sc, index = self.sym(fd, i)
                if st == 2:
                    out.append((self.name(fd, iss), val, sc, self.type_size(fd, index)))
        return out


N64_DATA = ('.init_data', '.init_data_bss', '.game_data', '.game_data_bss')


def n64_variables():
    """The N64 link's variables: its data ranges [(section, start, end)], the object sections in them
    [(start, end, object, section)] (the link map), and [(address, name, size or 0, object or None)]: the globals
    of .symtab (object None) and each C object's statics, from its .mdebug (IDO keeps them out of .symtab):
    their sizes from their types, 0 where the type has none (an array of unstated length)."""
    secs, syms = elf_read(N64_ELF)
    ranges = [(s[0], s[3], s[3] + s[4]) for s in secs if s[0] in N64_DATA]
    inside = lambda a: any(lo <= a < hi for _, lo, hi in ranges)
    objsecs, bases = [], {}
    for ln in open(os.path.join(GAME, 'build', 'conker.us.map')):
        f = ln.split()
        if len(f) == 4 and f[0] in ('.data', '.bss', '.rodata') and f[3].endswith('.o') and f[1].startswith('0x'):
            a, n = int(f[1], 16), int(f[2], 16)
            if n and inside(a):
                objsecs.append((a, a + n, f[3], f[0]))
                bases[(f[3], f[0])] = a
    out = [(v, n, size, None) for n, v, size, bind, typ, shn in syms
           if typ == 1 and bind in (1, 2) and shn < 0xFF00 and inside(v)]
    scsec = {2: '.data', 3: '.bss', 15: '.rodata'}
    for obj in sorted({o for o, _ in bases if o.endswith('.c.o')}):
        path = os.path.join(GAME, obj)
        md = Mdebug(open(path, 'rb').read()) if os.path.exists(path) else None
        for name, val, sc, size in md.statics() if md and md.ok else []:
            if sc in scsec and (obj, scsec[sc]) in bases:
                out.append((bases[(obj, scsec[sc])] + val, name, size or 0, obj))
    return ranges, sorted(objsecs), sorted(out, key=lambda x: (x[0], x[1]))


def n64_layout(objs, romdata_obj, tables):
    """The placements {N64 section: [(address, object, input section, size, name)]}, the ranges, report lines."""
    import bisect
    ranges, objsecs, n64 = n64_variables()
    starts = [o[0] for o in objsecs]

    def owner(a):
        i = bisect.bisect_right(starts, a) - 1
        return objsecs[i] if i >= 0 and objsecs[i][0] <= a < objsecs[i][1] else None

    # the room up to the next variable of the same N64 object section: the most a variable without a recorded
    # size can take
    points = {}
    for a, _, _, _ in n64:
        o = owner(a)
        if o:
            points.setdefault(o, set()).add(a)
    points = {o: sorted(v) for o, v in points.items()}

    def room(a):
        o = owner(a)
        if not o:
            return None, True
        p = points[o]
        i = bisect.bisect_right(p, a)
        return (p[i] if i < len(p) else o[1]) - a, i >= len(p)

    # the native definitions: the game's objects and the rewrites of its assembly, one section per variable
    game = [o for o in objs if any(f'/build/{d}/' in o for d in ('obj', 'weak', 'hasm'))]
    by_rel = {}
    for o in game:
        for d in ('obj', 'weak'):
            pre = os.path.join(OUT, d) + '/'
            if o.startswith(pre):
                by_rel[o[len(pre):-2]] = o
    nglob, nloc = {}, {}
    for o in game:
        secs, syms = elf_read(o)
        count = {}
        for s in syms:
            if 0 < s[5] < len(secs) and s[4] in (0, 1) and s[0] and not s[0].startswith('$'):
                count[s[5]] = count.get(s[5], 0) + 1
        for name, val, size, bind, typ, shn in syms:
            if typ != 1 or not 0 < shn < len(secs):
                continue
            sec = secs[shn]
            alone = sec[0].startswith(('.data.', '.bss.', '.rodata.')) and val == 0 and sec[4] == size and \
                count.get(shn) == 1
            entry = (o, sec[0], size, sec[5], alone, shn)
            if bind == 0:
                nloc.setdefault((o, name.split('.')[0]), []).append(entry)
            else:
                nglob.setdefault(name, []).append(entry)
    platform = set()
    for o in objs:
        if o not in game:
            platform |= defined_globals(o)

    why, sizes, placed, used, realign = {}, [], [], set(), []

    def reject(name, a, reason):
        why.setdefault(reason, []).append(f'{a:08X} {name}')

    for a, name, size, obj in n64:
        rel = obj[len('build/src/'):-len('.c.o')] if obj else None
        hits = nglob.get(name) if obj is None else nloc.get((by_rel.get(rel), name))
        if not hits:
            if obj is None and name in platform:
                reject(name, a, 'defined by the platform layer (stays with its data)')
            elif obj is not None and rel not in by_rel:
                reject(name, a, 'its object is not in the port (the platform layer replaces it)')
            else:
                reject(name, a, 'no native definition (removed by the compiler, or not a variable natively)')
            continue
        if len(hits) > 1:
            reject(name, a, 'more than one native definition of the name')
            continue
        o, sec, nsize, align, alone, shn = hits[0]
        if not alone:
            reject(name, a, 'not alone in its native section')
            continue
        r, last = room(a)
        ok = nsize == size if size else r is not None and nsize <= r and r - nsize < (16 if last else 8)
        if not ok:
            reject(name, a, 'native size differs from the N64 size')
            sizes.append(f'  {a:08X} {name}: native 0x{nsize:X}, N64 ' + (f'0x{size:X}' if size else f'room 0x{r or 0:X}'))
            continue
        if align and a % align:
            # GCC raises small arrays to word alignment for speed (ARM's DATA_ALIGNMENT); a variable of at most
            # 4 bytes is only ever read or written by single loads and stores, which ARMv7 does at any
            # alignment, so it keeps its N64 address with its section's alignment lowered to that address's
            if nsize > 4:
                reject(name, a, 'its N64 address is less aligned than the native variable needs')
                continue
            realign.append((o, shn, a & -a))
            why.setdefault('placed with its alignment lowered to its N64 address\'s (4 bytes or less)', []).append(
                f'{a:08X} {name}')
        if (o, sec) in used:
            reject(name, a, 'an alias of a variable placed already')
            continue
        used.add((o, sec))
        placed.append((a, o, sec, nsize, name))
    for o, shn, align in realign:  # sh_addralign of that section in the object
        with open(o, 'r+b') as f:
            head = f.read(0x34)
            shoff, = struct.unpack_from('<I', head, 0x20)
            shentsize, = struct.unpack_from('<H', head, 0x2E)
            f.seek(shoff + shn * shentsize + 32)
            f.write(struct.pack('<I', align))
    for start, end, syms, fname in tables:
        if TABLE_VRAM.get(start):
            placed.append((TABLE_VRAM[start], romdata_obj, f'.data.romdata.{start:X}', end - start, fname))

    out = {r[0]: [] for r in ranges}
    for a, o, sec, n, name in sorted(placed):
        r = next((x for x in ranges if x[1] <= a and a + n <= x[2]), None)
        lst = out[r[0]] if r else None
        if r is None:
            reject(name, a, 'outside the N64 data ranges')
        elif lst and a < lst[-1][0] + lst[-1][3]:
            reject(name, a, f'overlaps an earlier placement')
        else:
            lst.append((a, o, sec, n, name))
    total = sum(len(v) for v in out.values())
    lines = [f'{total} variables and ROM tables placed at their N64 addresses (' +
             ', '.join(f'{k} {len(v)}' for k, v in out.items()) + f'; {len(tables)} ROM tables)',
             f'{sum(len(v) for k, v in why.items() if not k.startswith("placed"))} N64 variables not placed:']
    lines += [f'  {len(v):5d} {k}' for k, v in sorted(why.items(), key=lambda x: -len(x[1])) if not k.startswith('placed')]
    lines += [f'{len(v)} {k}' for k, v in why.items() if k.startswith('placed')]
    lines += ['', 'sizes that differ:'] + sizes
    for k, v in sorted(why.items()):
        lines += ['', k + ':'] + [f'  {x}' for x in v]
    return out, ranges, lines


def layout_script(out, ranges):
    """Linker-script output sections for the placements, in address order (before the program's data)."""
    lines = ['  /* The game\'s variables at their N64 addresses (build_port.py: n64_layout) */']
    for name, lo, hi in ranges:
        tag = name.strip('.')
        lines.append(f'  .port_n64.{tag} 0x{lo:08X} : {{')
        lines.append(f'    __port_n64_{tag}_start = .;')
        for a, o, sec, n, sym in out[name]:
            lines.append(f'    . = 0x{a - lo:X}; KEEP({o}({sec}))')
        lines.append(f'    __port_n64_{tag}_end = .;')
        lines.append('  }')
    return '\n'.join(lines) + '\n'


def check_layout(mapfile, out):
    """The placed sections that the link map shows anywhere but at their N64 address."""
    want = {(o, sec): a for v in out.values() for a, o, sec, n, sym in v}
    got, pending = {}, None
    for ln in open(mapfile):
        f = ln.split()
        if len(f) == 1 and f[0].startswith(('.data.', '.bss.', '.rodata.')):
            pending = f[0]
            continue
        if pending and len(f) == 3 and f[0].startswith('0x'):
            f = [pending] + f
        pending = None
        if len(f) == 4 and f[1].startswith('0x') and (f[3], f[0]) in want:
            got[(f[3], f[0])] = int(f[1], 16)
    return sorted(f'{sec} of {o}: at {got.get((o, sec), 0):08X}, not {a:08X}' for (o, sec), a in want.items()
                  if got.get((o, sec)) != a)


# ---------------------------------------------------------------- the linker script
def write_linker_script(path, assigns, placed=''):
    default = subprocess.run([CC] + ARCH + ['-static', '-Wl,--verbose'], capture_output=True, text=True).stdout
    body = default.split('==================================================')[1]
    # Read-only data moves up with the rest of the data: every address the game hands the renderer is then
    # in 0x80000000..0x80800000, the N64's KSEG0, so a physical address (addr & 0x1FFFFFFF) maps back. The
    # unwind tables stay next to the code (their offsets are 31-bit).
    rodata = '  .rodata         : { *(.rodata .rodata.* .gnu.linkonce.r.*) }\n'
    if rodata not in body:
        sys.exit('linker script: .rodata not found in the default script')
    body = body.replace(rodata, '', 1)
    anchor = '  . = DATA_SEGMENT_ALIGN'
    if anchor not in body:
        sys.exit('linker script: DATA_SEGMENT_ALIGN not found in the default script')
    body = body.replace(anchor, placed + '  . = 0x80400000;\n  PROVIDE(__port_data_start = .);\n' + rodata + anchor, 1)
    body = body.replace('  _end = .; PROVIDE (end = .);', '  _end = .; PROVIDE (end = .);\n  PROVIDE(__port_data_end = .);', 1)
    # The code goes just below the N64's RAM: qemu-arm (the test runner) cannot load a program whose segments
    # are gigabytes apart, and 16 MB is room enough for the code (host_main.c checks it ends below 0x80000000).
    text = 'SEGMENT_START("text-segment", 0x00010000)'
    if text not in body:
        sys.exit('linker script: text-segment start not found')
    body = body.replace(text, 'SEGMENT_START("text-segment", 0x7F000000)')
    with open(path, 'w') as f:
        f.write('/* Generated by port/tools/build_port.py: the default script with the data moved to 0x80400000 */\n')
        f.write(body)
        f.write('\n/* Symbols of the N64 link that the C uses as addresses or numbers */\n')
        for name, expr in assigns:
            f.write(f'{name} = {expr};\n')


def undefined_syms_assigns(n64, native_defined, wanted):
    """Linker assignments for the symbols the N64 link defines in undefined_syms.us.txt. An expression over
    symbols the native program defines is kept (aliases: they follow the native data); anything else takes
    the N64 link's value (ROM positions, numbers, low memory, the fixed regions below the heap)."""
    text = open(os.path.join(GAME, 'undefined_syms.us.txt')).read()
    text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
    out = {}
    for m in re.finditer(r'^\s*(\w+)\s*=\s*([^;]+);', text, re.M):
        name, expr = m.group(1), m.group(2).strip()
        if name not in wanted or name in native_defined:
            continue
        refs = re.findall(r'\b[A-Za-z_]\w*', expr)
        if refs and all(r in native_defined or r in out for r in refs):  # or an alias kept above (rspbootTextEnd)
            out[name] = expr
        elif name in n64:
            out[name] = '0x%08X' % n64[name]
    return out


def defined_globals(obj):
    out = subprocess.run([CROSS + 'nm', '--defined-only', '-g', obj], capture_output=True, text=True).stdout
    return {l.split()[2] for l in out.splitlines() if len(l.split()) == 3 and l.split()[1] in 'TDBRCW'}


def apply_overrides(objs, sysinc):
    """A function the platform layer defines replaces the game's function of the same name (a system-library
    copy, a hardware access): the game object is recompiled without inlining (so no caller in the same file
    keeps a copy) and its definition is made weak, so the platform's wins at link time. Returns the objects to
    link."""
    plat = [o for o in objs if '/platform/' in o or '/gfx/' in o or '/hasm/' in o]
    provided = set()
    for o in plat:
        provided |= defined_globals(o)
    report, out = [], []
    for o in objs:
        if o in plat or '/audio/' in o:  # port/audio: host code, never overrides the game's (a clash fails the link)
            out.append(o)
            continue
        clash = sorted(defined_globals(o) & provided)
        if not clash:
            out.append(o)
            continue
        rel = os.path.relpath(o, os.path.join(OUT, 'obj'))[:-2]
        weak = os.path.join(OUT, 'weak', rel + '.o')
        os.makedirs(os.path.dirname(weak), exist_ok=True)
        if not os.path.exists(weak) or os.path.getmtime(weak) < os.path.getmtime(o):
            cmd = compile_cmd(rel, sysinc, os.path.join('src', rel + '.c'), weak)
            cmd.insert(cmd.index(CC) + 1, '-fno-inline')
            subprocess.run(cmd, cwd=GAME, check=True)
            subprocess.run([CROSS + 'objcopy'] + [f'--weaken-symbol={c}' for c in clash] + [weak], check=True)
        out.append(weak)
        report.append(f'{rel}: ' + ' '.join(clash))
    with open(os.path.join(OUT, 'override-report.txt'), 'w') as f:
        f.write('Game functions replaced by the platform layer (made weak in these objects):\n')
        f.write(''.join(r + '\n' for r in report))
    return out


def symbols(objs):
    defined, undefined = set(), set()
    out = subprocess.run([CROSS + 'nm', '-A'] + objs, capture_output=True, text=True).stdout
    for line in out.splitlines():
        m = re.match(r'^.*?:(?:[0-9a-f]+)?\s+(\w)\s+(\S+)$', line)
        if not m:
            continue
        kind, name = m.groups()
        if kind == 'U':
            undefined.add(name)
        elif kind in 'TDBRCWVG':
            defined.add(name)
    return defined, undefined


def call_targets(objs):
    called, other = set(), set()
    out = subprocess.run([CROSS + 'readelf', '-rW'] + objs, capture_output=True, text=True).stdout
    for line in out.splitlines():
        m = re.match(r'\s*[0-9a-f]+\s+[0-9a-f]+\s+(R_ARM_\w+)\s+[0-9a-f]+\s+(\S+)', line)
        if m:
            (called if m.group(1) in ('R_ARM_CALL', 'R_ARM_JUMP24', 'R_ARM_PLT32') else other).add(m.group(2))
    return called, other


def libc_symbols():
    """Symbols the static C library, maths library and GCC's support libraries provide."""
    names = set()
    sysroot = subprocess.run([CC, '-print-sysroot'], capture_output=True, text=True).stdout.strip()
    libs = [os.path.join(sysroot, 'usr/lib', l) for l in ('libc.a', 'libm.a', 'libpthread.a')]
    # libgcov.a: only the renderer's instrumented build (PORT_PGO=gen, tools/miyoo/pgo.sh) links it
    for l in ('libgcc.a', 'libgcc_eh.a') + (('libgcov.a',) if os.environ.get('PORT_PGO') == 'gen' else ()):
        libs.append(subprocess.run([CC] + ARCH + ['-print-file-name=' + l], capture_output=True, text=True).stdout.strip())
    for p in libs:
        if os.path.exists(p):
            out = subprocess.run([CROSS + 'nm', '--defined-only', p], capture_output=True, text=True).stdout
            names.update(l.split()[-1] for l in out.splitlines() if len(l.split()) == 3)
    return names


def calltrace_wraps():
    """--wrap for every routine port/platform/calltrace.c traces (PORT_CALLTRACE): the names in CT_FUNCS of
    port/platform/calltrace_fns.h."""
    text = open(os.path.join(PORT, 'platform', 'calltrace_fns.h')).read()
    names = re.findall(r'^\s+X\((\w+), [0-9A-F]{8}, "', text, re.M)
    names += ['math_randomU8'] if 'math_random' in names else []  # math_random's other name (calltrace.c)
    return [f'-Wl,--wrap={n}' for n in names]


def f2i_report(objs):
    """port/build/f2i-report.txt: the float-to-integer conversions f2i_rewrite.py replaced, by kind and by file."""
    total, lines = {}, []
    for o in objs:
        if not os.path.exists(o + '.f2i'):
            continue
        counts = dict(l.split('\t') for l in open(o + '.f2i').read().splitlines())
        for k, v in counts.items():
            total[k] = total.get(k, 0) + int(v)
        if counts:
            lines.append(os.path.relpath(o, OUT) + ': ' + ', '.join(f'{k} {v}' for k, v in sorted(counts.items())))
    with open(os.path.join(OUT, 'f2i-report.txt'), 'w') as f:
        f.write(f'{sum(total.values())} float-to-integer conversions made IDO-exact (port/tools/f2i_rewrite.py)\n')
        f.write(''.join(f'  {k}: {v}\n' for k, v in sorted(total.items())) + '\n' + ''.join(l + '\n' for l in lines))
    print(f'f2i: {sum(total.values())} conversions made IDO-exact')


def compile_one_file(path):
    """tools/miyoo/port-cc.sh: compile one port C file with the game's flags and print the compiler's messages."""
    out = os.path.join(OUT, 'cc', os.path.basename(path)[:-2] + '.o')
    os.makedirs(os.path.dirname(out), exist_ok=True)
    cmd = [CC] + [f for f in CFLAGS if f != '-w'] + ['-Wall', '-Wno-unused', '-Wno-missing-braces'] + FORCE + \
          ['-isystem', gcc_include()] + INCLUDES + ['-c', path, '-o', out]
    r = subprocess.run(cmd, cwd=GAME)
    print('compiled' if r.returncode == 0 else 'FAILED')
    return r.returncode


def main():
    if '--compile-one' in sys.argv:
        return compile_one_file(sys.argv[sys.argv.index('--compile-one') + 1])
    if '--clean' in sys.argv:
        subprocess.run(['rm', '-rf', os.path.join(OUT, 'obj'), GEN])
    for p in (N64_ELF,):
        if not os.path.exists(p):
            sys.exit(f'missing {p}: run tools/miyoo/n64-build.sh first')
    os.makedirs(GEN, exist_ok=True)
    global FLAGS_TIME
    stamp = os.path.join(GEN, 'flags.txt')
    flags = repr((CFLAGS, PLAT_N64_FLAGS, PLAT_HOST_FLAGS, INCLUDES, FORCE, open(os.path.join(GAME, 'Makefile')).read(),
                  open(F2I).read()))
    if not os.path.exists(stamp) or open(stamp).read() != flags:
        open(stamp, 'w').write(flags)  # changed flags: every object is rebuilt
    FLAGS_TIME = os.path.getmtime(stamp)
    sysinc = gcc_include()
    hdr_time = newest_header()
    global ULTRA
    ULTRA = ultralib_sources()
    per_file_defines()

    rels = c_sources()
    dups = [r for r in rels if r.startswith('libultra/') and r.endswith('2') and r[:-1] in rels]
    replaced = [r for r in rels if r.startswith(('libultra/os/', 'libultra/io/')) and r not in KEEP_ULTRA_IO]
    rels = [r for r in rels if r not in dups and r not in replaced]
    print(f'{len(rels)} game C files ({len(dups)} duplicate libultra copies and {len(replaced)} system-library '
          f'files left out: port/platform replaces them)')

    jobs = []
    for rel in rels:
        src = os.path.join('src', rel + '.c')
        obj = os.path.join(OUT, 'obj', rel + '.o')
        jobs.append((compile_cmd(rel, sysinc, src, obj), os.path.join(GAME, src), obj, GAME, rel))
    plat_dir = os.path.join(PORT, 'platform')
    plat_hdrs = [os.path.join(plat_dir, f) for f in os.listdir(plat_dir) if f.endswith('.h')]
    plat_hdr = max(plat_hdrs, key=os.path.getmtime) if plat_hdrs else None
    for f in sorted(os.listdir(plat_dir)):
        if not f.endswith('.c') or (f == COVERAGE_FILE and not COVERAGE):
            continue
        src = os.path.join(plat_dir, f)
        # the platform's own headers (host.h, calltrace_fns.h, ...): a newer one rebuilds the platform files
        dep = plat_hdr if plat_hdr and os.path.getmtime(plat_hdr) > os.path.getmtime(src) else src
        obj = os.path.join(OUT, 'platform', f[:-2] + '.o')
        host = f.startswith('host_') or f.startswith('miniz') or f == 'memdump.c'
        if host:
            cmd = [CC] + PLAT_HOST_FLAGS + ['-I', plat_dir, '-c', src, '-o', obj]
        else:
            cmd = [CC] + PLAT_N64_FLAGS + ['-isystem', sysinc] + INCLUDES + ['-I', plat_dir, '-c', src, '-o', obj]
        jobs.append((cmd, dep, obj, GAME, 'platform/' + f))
    # The sound (port/audio): the glue and mupen64plus-rsp-hle (rsp_hle, GPL-2, its LICENSES), host side; the HLE
    # with PORT_NATURAL_ORDER (the port's memory layout, port/audio/port_audio.c).
    audio_dir = os.path.join(PORT, 'audio')
    for sub in ('', 'rsp_hle'):
        d = os.path.join(audio_dir, sub)
        for f in sorted(os.listdir(d)) if os.path.isdir(d) else []:
            if not f.endswith('.c'):
                continue
            src = os.path.join(d, f)
            hdrs = [os.path.join(d, h) for h in os.listdir(d) if h.endswith('.h')] + [os.path.join(audio_dir, 'port_audio.h')]
            dep = max([src] + hdrs, key=os.path.getmtime)
            obj = os.path.join(OUT, 'audio', sub, f[:-2] + '.o')
            cmd = [CC] + PLAT_HOST_FLAGS + ['-DPORT_NATURAL_ORDER', '-I', plat_dir, '-I', audio_dir] + \
                (['-w'] if sub else []) + ['-c', src, '-o', obj]
            jobs.append((cmd, dep, obj, GAME, 'audio/' + (sub + '/' if sub else '') + f))
    # The miyoo64 port kit's pieces (port/kit, MIT, its README: the in-game menu), host side like host_*.c.
    kit_dir = os.path.join(PORT, 'kit')
    for f in sorted(os.listdir(kit_dir)) if os.path.isdir(kit_dir) else []:
        if f.endswith('.c'):
            src = os.path.join(kit_dir, f)
            hdrs = [os.path.join(kit_dir, h) for h in os.listdir(kit_dir) if h.endswith('.h')] + plat_hdrs
            dep = max([src] + hdrs, key=os.path.getmtime)
            obj = os.path.join(OUT, 'kit', f[:-2] + '.o')
            cmd = [CC] + PLAT_HOST_FLAGS + ['-I', plat_dir, '-I', kit_dir, '-c', src, '-o', obj]
            jobs.append((cmd, dep, obj, GAME, 'kit/' + f))
    hasm_dir = os.path.join(PORT, 'hasm')  # C rewrites of the hand-written assembly: compiled like game code
    for f in sorted(os.listdir(hasm_dir)) if os.path.isdir(hasm_dir) else []:
        if f.endswith('.c'):
            src = os.path.join(hasm_dir, f)
            obj = os.path.join(OUT, 'hasm', f[:-2] + ('.cov.o' if COVERAGE else '.o'))
            instr = ['-finstrument-functions'] if COVERAGE else []
            cmd = F2I_CC + [CC] + CFLAGS + instr + FORCE + ['-isystem', sysinc] + INCLUDES + ['-c', src, '-o', obj]
            jobs.append((cmd, src, obj, GAME, 'hasm/' + f))
    gfx_dir = os.path.join(PORT, 'gfx')
    if os.path.isdir(gfx_dir):
        import gfx_build  # port/tools/gfx_build.py: the renderer's own flags
        jobs += gfx_build.jobs(CC, ARCH, COMMON, PORT, OUT)

    ok, failed = [], []
    with cf.ThreadPoolExecutor(max_workers=int(os.environ.get("PORT_BUILD_JOBS") or 0) or os.cpu_count() or 4) as ex:
        futs = {ex.submit(run_compile, cmd, src, obj, hdr_time, cwd): rel for cmd, src, obj, cwd, rel in jobs}
        for fut in cf.as_completed(futs):
            good, errors, obj = fut.result()
            (ok if good else failed).append((futs[fut], errors, obj))
    with open(os.path.join(OUT, 'compile-report.txt'), 'w') as f:
        f.write(f'{len(ok)} of {len(jobs)} files compiled; {len(failed)} failed\n\n')
        for rel, errors, _ in sorted(failed):
            f.write(f'== {rel}\n' + ''.join('   ' + e + '\n' for e in errors[:8]))
    print(f'compiled {len(ok)} of {len(jobs)}; failed {len(failed)}')
    if failed:
        print(open(os.path.join(OUT, 'compile-report.txt')).read()[:4000])
        return 1

    pgo_link = gfx_build.pgo_link(PORT, OUT) if os.path.isdir(gfx_dir) else []  # the renderer's profile (PGO)
    objs = sorted(o for _, _, o in ok)
    objs = apply_overrides(objs, sysinc)
    f2i_report(objs)
    tables = asm_data_tables()
    asm_data = os.path.join(GEN, 'romdata.s')
    write_asm_data(tables, asm_data)
    asm_obj = os.path.join(GEN, 'romdata.o')
    subprocess.run([CC] + ARCH + ['-c', asm_data, '-o', asm_obj], check=True)

    defined, undefined = symbols(objs + [asm_obj])
    libc = libc_symbols()
    n64 = elf_symbols(N64_ELF)
    missing = undefined - defined - libc - {'__port_data_start', '__port_data_end', 'etext', '__executable_start'}
    missing = {s for s in missing if not s.startswith('__port_n64_')}  # the linker script defines them
    missing = {s for s in missing if not s.startswith('__real_')}  # the linker's --wrap resolves them
    assigns = undefined_syms_assigns(n64, defined, missing)
    missing -= set(assigns)
    called, other = call_targets(objs)
    hasm = {l.split('\t')[0] for l in open(os.path.join(ROOT, 'tools', 'accounting.tsv')) if '\thasm\t' in l}
    funcs = sorted(s for s in missing if (s in called and s not in other) or s in hasm)
    data = sorted(s for s in missing if s not in funcs)
    # Data the N64 link places at a fixed address and nothing native defines: the N64 value (low memory etc.)
    fixed = {s: '0x%08X' % n64[s] for s in data if s in n64 and 0x80000000 <= n64[s] < 0x80400000}
    data = [s for s in data if s not in fixed]
    assigns.update(fixed)

    with open(os.path.join(GEN, 'stubs.c'), 'w') as f:
        f.write('/* Generated by port/tools/build_port.py: stand-ins for what is not ported yet (they stop the program, or\n'
                ' * with PORT_SOFT_STUBS=1 log once and return 0). */\n'
                'extern int port_unimplemented_soft(const char *name);\n')
        for s in funcs:
            f.write(f'int {s}(void) {{ return port_unimplemented_soft("{s}"); }}\n')
        for s in data:
            f.write(f'char {s}[{stub_size(s, n64)}] __attribute__((aligned(8)));\n')
    with open(os.path.join(OUT, 'stub-report.txt'), 'w') as f:
        f.write(f'{len(funcs)} functions and {len(data)} data symbols are still stand-ins\n\n')
        f.write('functions (trap with their name when called):\n' + ''.join(f'  {s}\n' for s in funcs))
        f.write('\ndata (16 zero bytes each):\n' + ''.join(f'  {s}\n' for s in data))
        f.write('\nlinker assignments:\n' + ''.join(f'  {k} = {v}\n' for k, v in sorted(assigns.items())))
    stubs_obj = os.path.join(GEN, 'stubs.o')
    subprocess.run([CC] + ARCH + ['-O2', '-w', '-fno-pie', '-ffp-contract=off', '-c', os.path.join(GEN, 'stubs.c'), '-o', stubs_obj], check=True)
    ld_script = os.path.join(GEN, 'conker.ld')
    layout, ranges, layout_lines = n64_layout(objs, asm_obj, tables)
    write_linker_script(ld_script, sorted(assigns.items()), layout_script(layout, ranges))

    elf = os.path.join(OUT, 'conker-port.elf')
    # Static: the GNU linker of this toolchain fails (an assertion in elf32-arm.c) on data relocations against
    # absolute symbols once the data is above 0x40000000 in a dynamically linked program; a static one is fine,
    # and needs nothing from the device's libraries.
    link_map = os.path.join(GEN, 'conker-port.map')
    cmd = [CC] + ARCH + ['-static', '-T', ld_script, '-Wl,-Map=' + link_map, '-o', elf] + calltrace_wraps() + \
        (['-Wl,--wrap=_exit'] if COVERAGE else []) + pgo_link + objs + [asm_obj, stubs_obj, '-lm', '-lpthread']
    open(os.path.join(GEN, 'link.sh'), 'w').write(' '.join(cmd) + '\n')
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0 and 'no-warn-rwx-segments' in r.stderr:
        cmd.remove('-Wl,--no-warn-rwx-segments')
        r = subprocess.run(cmd, capture_output=True, text=True)
    errs = [l for l in r.stderr.splitlines() if l.strip()]
    with open(os.path.join(OUT, 'link-report.txt'), 'w') as f:
        f.write('link ' + ('OK' if r.returncode == 0 else 'FAILED') + '\n' + '\n'.join(errs[:300]) + '\n')
    if r.returncode == 0:
        wrong = check_layout(link_map, layout)
        layout_lines[1:1] = [f'{len(wrong)} placed sections not at their N64 address'] + [f'  {w}' for w in wrong]
        if wrong:
            r.returncode = 1
            errs = ['variables not at their N64 address: port/build/layout-report.txt'] + wrong[:10]
    with open(os.path.join(OUT, 'layout-report.txt'), 'w') as f:
        f.write('\n'.join(layout_lines) + '\n')
    print(layout_lines[0])
    print('link', 'OK' if r.returncode == 0 else 'FAILED:\n' + '\n'.join(errs[:40]))
    print(f'stand-ins: {len(funcs)} functions, {len(data)} data')
    helper = build_audio_helper()
    return 0 if r.returncode == 0 and helper else 1


def build_audio_helper():
    """port/miyoo/conker-audio.c -> port/build/conker-audio: the sound helper the launcher starts with libpadsp.so
    preloaded (the game itself is static, so the preload cannot reach it). Linked dynamically against the device's
    glibc (2.28, as the toolchain's); not part of the game."""
    src = os.path.join(PORT, 'miyoo', 'conker-audio.c')
    out = os.path.join(OUT, 'conker-audio')
    r = subprocess.run([CC] + ARCH + ['-O2', '-Wall', '-Wextra', '-Werror', '-pthread', '-o', out, src, '-lm'],
                       capture_output=True, text=True)
    print('conker-audio', 'OK' if r.returncode == 0 else 'FAILED:\n' + r.stderr[-3000:])
    return r.returncode == 0


if __name__ == '__main__':
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    sys.exit(main())
