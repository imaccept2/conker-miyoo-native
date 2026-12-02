#!/usr/bin/env python3
"""mem_diverge.py <native dump> <reference dump> [-n N] [-q] -- where the port's memory departs from the reference.

Native dump: PORT_RAMDUMP's ram_NNNNN.bin (port/platform/memdump.c): memory from 0x80000000 as it is, the game's
4 MB, then the program's data from 0x80400000. Reference dump: RT_RAMDUMP's ram_NNNNN.bin (N64 byte order).
Both are taken at the same moment of the frame (the frame's graphics task handed to the RSP). The native dump must
come from the current build (port/build/conker-port.elf; checked by its .rodata).

Compared, in 4-byte units:
  low, init code, page slots,  the fixed regions, address by address
  audio heap, top
  globals                      the N64 link's data symbols and its statics (from each object's .mdebug), each
                               against the native symbol of the same name (and file, for statics): at the N64
                               address (build_port.py links the game's variables and the ROM tables there, and
                               linker assignments put asm variables there), or from 0x80400000 for the few left
                               with the program's data (port/build/layout-report.txt); a name both sides have
                               once pairs them when the file or the linkage differs
                               (tools/miyoo/mem-diverge-check.sh checks a known-equal pair)
  heap                         0x800E9D10..gHeapEnd address by address, named by the reference's heap block; the
                               two heaps' block lists are compared too
A unit is equal when its bytes are equal as they are, after a 32-bit swap, or with each 16-bit half as it is or
swapped (the port's byte orders), or as two 32-bit halves of a 64-bit field exchanged, or as the reference
runtime's OSMesgQueue (count and capacity exchanged); or when the native value points into the program at the
symbol (or the same bytes) the reference value points to, or names the same symbol (data or function, native names from
the port ELF, N64 names and statics from the N64 ELF) at the same offset, or to the host stack where the reference's points into a
thread stack. port/tools/mem_diverge.allow lists what legitimately differs, each with its reason (its 'object' entries
allow single bytes of a unit: the unit's other bytes are still compared). N64 symbols the
port does not have (libultra's replaced parts, jump tables, MP3 tables) count as "unmapped" and are not compared.
Values print as numbers: native read little-endian, reference big-endian.

  -n N   differences to list (runs of neighbouring units in one object), default 12
  -q     one line: "DIFF <count> first <native address> <N64 address> <where>: native <value> ref <value>"
  -w <watch log>   the PORT_WATCH writes of a run, named with tools/miyoo/port-where.sh
  -s <native dir> <reference dir> [frames]   survey: every real difference at each frame both folders have a dump
         of (or the listed frames, comma-separated), grouped in classes, one line each with its units per frame
"""
import bisect, os, struct, sys
from array import array

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, '..', '..')
NATIVE_ELF = os.path.join(ROOT, 'port', 'build', 'conker-port.elf')
N64_ELF = os.path.join(ROOT, 'conker', 'build', 'conker.us.elf')
ALLOW = os.path.join(HERE, 'mem_diverge.allow')
RAM = 0x80000000
REGIONS = ('low', 'init code', 'page slots', 'audio heap', 'globals', 'heap', 'top')


def elf(path):
    """(symbols [(name, value, size, bind, type, shndx, file)], sections {name: (addr, size, bytes or None)})"""
    data = open(path, 'rb').read()
    e = '>' if data[5] == 2 else '<'
    shoff, = struct.unpack_from(e + 'I', data, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from(e + 'HHH', data, 0x2E)
    secs = [struct.unpack_from(e + 'IIIIIIIIII', data, shoff + i * shentsize) for i in range(shnum)]
    cstr = lambda off: data[off:data.index(b'\0', off)].decode('latin-1')
    sections = {}
    for s in secs:
        if s[3] and s[5]:
            sections[cstr(secs[shstrndx][4] + s[0])] = (s[3], s[5], data[s[4]:s[4] + s[5]] if s[1] == 1 else None)
    syms = []
    for s in secs:
        if s[1] != 2:
            continue
        st, fname = secs[s[6]], ''
        for off in range(s[4], s[4] + s[5], 16):
            no, val, size, info, other, shn = struct.unpack_from(e + 'IIIBBH', data, off)
            name = cstr(st[4] + no)
            if info & 15 == 4:
                fname = os.path.basename(name).rsplit('.', 1)[0]
            elif name and shn and not name.startswith('$') and not name.startswith('.L'):
                syms.append((name, val, size, info >> 4, info & 15, shn, fname))
    return syms, sections


def n64_statics(build):
    """[(file stem, name, address)] of the N64 build's static variables: IDO keeps them out of .symtab, so they come
    from each object's .mdebug (section-relative values) and the link map (each object's section addresses).
    Cached in port/build/mem_diverge_n64.json."""
    import json
    mapfile = os.path.join(build, 'conker.us.map')
    cache = os.path.join(ROOT, 'port', 'build', 'mem_diverge_n64.json')
    stamp = os.path.getmtime(mapfile)
    try:
        c = json.load(open(cache))
        if c['stamp'] == stamp:
            return [tuple(x) for x in c['statics']]
    except (OSError, ValueError, KeyError):
        pass
    bases, cur = {}, None
    for ln in open(mapfile):
        f = ln.split()
        if len(f) == 4 and f[0] in ('.data', '.bss', '.sdata', '.sbss', '.rodata') and f[3].endswith('.o'):
            bases[(f[3], f[0])] = int(f[1], 16)
    scsec = {2: '.data', 3: '.bss', 13: '.sdata', 14: '.sbss', 15: '.rodata'}
    out = []
    for obj in sorted({o for o, _ in bases}):
        path = os.path.join(os.path.dirname(build), obj)
        if not obj.endswith('.c.o') or not os.path.exists(path):
            continue
        data = open(path, 'rb').read()
        shoff, = struct.unpack_from('>I', data, 0x20)
        shentsize, shnum, shstrndx = struct.unpack_from('>HHH', data, 0x2E)
        secs = [struct.unpack_from('>IIIIIIIIII', data, shoff + i * shentsize) for i in range(shnum)]
        md = [x for x in secs if x[1] == 0x70000005]
        if not md:
            continue
        h = struct.unpack_from('>HH23I', data, md[0][4])
        symoff, issoff, ifd, fdoff = h[2 + 8], h[2 + 14], h[2 + 17], h[2 + 18]  # cbSymOffset cbSsOffset ifdMax cbFdOffset
        stem = os.path.basename(obj)[:-4].rsplit('.', 1)[0]
        for fi in range(min(ifd, 1)):  # the file itself (the others are its headers)
            fd = struct.unpack_from('>10I2H7I', data, fdoff + fi * 72)
            issbase, isymbase, csym = fd[2], fd[4], fd[5]
            for i in range(isymbase, isymbase + csym):
                iss, val, bits = struct.unpack_from('>iiI', data, symoff + i * 12)
                st, sc = bits >> 26, (bits >> 21) & 31
                if st != 2 or sc not in scsec or (obj, scsec[sc]) not in bases:
                    continue
                o = issoff + issbase + iss
                out.append((stem, data[o:data.index(b'\0', o)].decode('latin-1'), bases[(obj, scsec[sc])] + val))
    try:
        json.dump({'stamp': stamp, 'statics': out}, open(cache, 'w'))
    except OSError:
        pass
    return out


def by_name(syms):
    """name -> symbol for unique global names; (file, name) -> symbol for local ones"""
    out, count = {}, {}
    for s in syms:
        key = s[0] if s[3] != 0 else (s[6], s[0])
        count[key] = count.get(key, 0) + 1
        out[key] = s
    return {k: v for k, v in out.items() if count[k] == 1}


def extents(syms, lo, hi):
    """[(addr, extent, symbol)] sorted, for symbols in [lo, hi): size, or up to the next symbol"""
    ss = sorted((s for s in syms if lo <= s[1] < hi and s[4] != 3), key=lambda s: (s[1], -s[2]))
    out = []
    for i, s in enumerate(ss):
        nxt = hi
        for t in ss[i + 1:]:
            if t[1] > s[1]:
                nxt = t[1]
                break
        if i and ss[i - 1][1] == s[1]:
            continue  # an alias of the previous symbol
        out.append((s[1], min(s[2], nxt - s[1]) if s[2] else nxt - s[1], s))
    return out


class Allow:
    def __init__(self, path):
        self.ranges, self.symbols, self.tags, self.entries, self.stacks, self.held = [], {}, {}, [], [], {}
        self.objects = []  # ({types}, [(offset, bytes)], lo, hi, base offset or None, entry)
        self.bitfields = {}  # name: [(lo, hi, stride, [field widths], entry)]
        for ln in open(path) if os.path.exists(path) else []:
            ln = ln.strip()
            if not ln or ln.startswith('#'):
                continue
            kind, what, reason = (ln.split(None, 2) + ['', ''])[:3]
            i = len(self.entries)
            self.entries.append(f'{kind} {what}: {reason}')
            if kind == 'range':
                a, b = what.split('-')
                self.ranges.append((int(a, 16), int(b, 16), i))
            elif kind in ('symbol', 'stack'):
                if kind == 'stack':
                    self.stacks.append(what)
                name, _, part = what.partition('+')
                lo, hi = (int(x, 16) for x in part.split('-')) if part else (0, 1 << 32)
                self.symbols.setdefault(name, []).append((lo, hi, i))
            elif kind == 'bitfield':  # NAME+LO-HI/STRIDE W1,W2,.. (field widths in declaration order) reason
                spec, _, rest = reason.partition(' ')
                self.entries[i] = f'{kind} {what} {spec}: {rest}'
                name, _, part = what.partition('+')
                rng, _, stride = part.partition('/')
                lo, hi = (int(x, 16) for x in rng.split('-'))
                self.bitfields.setdefault(name, []).append(
                    (lo, hi, int(stride, 16) if stride else 4, [int(w) for w in spec.split(',')], i))
            elif kind == 'tag':
                self.tags[int(what, 16)] = i
            elif kind == 'held':  # NAME or NAME+LO-HI (byte offsets in the block)
                name, _, part = what.partition('+')
                lo, hi = (int(x, 16) for x in part.split('-')) if part else (0, 1 << 32)
                self.held.setdefault(name, []).append((lo, hi, i))
            elif kind == 'object':  # TYPE[/OFF=VAL..]+LO-HI[@BASE] (byte offsets in the payload)
                head, _, part = what.partition('+')
                part, _, base = part.partition('@')
                typ, *conds = head.split('/')
                conds = [(int(o.partition('&')[0], 16), bytes.fromhex(o.partition('&')[2]) or None,
                          int(v[1:], 16) if v.startswith('@') else bytes.fromhex(v))
                         for o, v in (c.split('=') for c in conds)]  # OFF[&MASK]=VAL, or OFF=@REL: the word at OFF
                # points REL bytes into the payload (a self-relative pointer, e.g. an EffectObj's userData)
                lo, hi = (int(x, 16) for x in part.split('-'))
                self.objects.append(({int(t, 16) for t in typ.split(',')}, conds, lo, hi, int(base, 16) if base else None, i))
            else:
                sys.exit(f'{path}: unknown kind {kind!r}')

    def range(self, a):
        for lo, hi, i in self.ranges:
            if lo <= a < hi:
                return i
        return None

    def bitfield(self, name, off, n, r):
        """the entry when the unit at off of the global name is a 32-bit bitfield word (IDO allocates the fields from
        the most significant bit, GCC on the little-endian port from the least) whose fields are all equal"""
        for lo, hi, stride, widths, i in self.bitfields.get(name, ()):
            if lo <= off < hi and (off - lo) % stride == 0:
                nb = rb = 0
                for w in widths:
                    m = (1 << w) - 1
                    if (n >> nb) & m != (r >> (32 - rb - w)) & m:
                        return None
                    nb, rb = nb + w, rb + w
                return i
        return None

    def symbol(self, name, off):
        for lo, hi, i in self.symbols.get(name, ()):
            if lo <= off < hi:
                return i
        return None


# n is a native unit read little-endian, r the reference's read big-endian. The bytes are equal as they are when
# n == bswap(r), after a 32-bit swap (a 32-bit field) when n == r; and each 16-bit half may be equal as it is or
# swapped (16-bit fields, bytes, or a 16-bit field next to two bytes).
def bswap(v):
    return (v >> 24) | ((v >> 8) & 0xFF00) | ((v & 0xFF00) << 8) | ((v & 0xFF) << 24)


def bswap16(v):
    return ((v >> 8) | (v << 8)) & 0xFFFF


def same_unit(n, r):
    if n == r:
        return True
    nlo, nhi, rhi, rlo = n & 0xFFFF, n >> 16, r >> 16, r & 0xFFFF
    return (nlo == rhi or nlo == bswap16(rhi)) and (nhi == rlo or nhi == bswap16(rlo))


class Compare:
    def __init__(self, native_path, ref_path, native_elf=NATIVE_ELF, n64_elf=N64_ELF, allow=ALLOW):
        self.nat = open(native_path, 'rb').read()
        self.ref = open(ref_path, 'rb').read()
        self.nsyms, self.nsecs = elf(native_elf)
        self.rsyms, self.rsecs = elf(n64_elf)
        self.allow = Allow(allow)
        self.allow_used = {}
        self.nat_end = RAM + len(self.nat)
        self.stats, self.diffs, self.unmapped = {}, [], []
        sec = self.rsecs
        self.init_lo, self.init_hi = RAM | (sec['.init'][0] & 0xFFFFFF), sec['.init_data'][0]
        g1 = (sec['.init_data'][0], sec['.init_data_bss'][0] + sec['.init_data_bss'][1])
        g2 = (sec['.game_data'][0], sec['.game_data_bss'][0] + sec['.game_data_bss'][1])
        self.granges, self.pages = (g1, g2), (g1[1], g2[0])
        self.build_objects()
        self.stacks = [(o[0], o[0] + o[2]) for o in self.objs if o[3] in self.allow.stacks]
        ro = self.nsecs.get('.rodata')
        if ro and ro[2] is not None and self.nat[ro[0] - RAM:ro[0] - RAM + min(ro[1], 0x10000)] != ro[2][:0x10000]:
            sys.exit(f'{native_path}: its .rodata differs from {native_elf}: the port was rebuilt after the dump')

    # ---- the globals: N64 data symbols (and statics) against the native symbols of the same name
    def grange_end(self, a):
        return next(hi for lo, hi in self.granges if lo <= a < hi)

    def build_objects(self):
        nglob, nloc = {}, {}
        for s in self.nsyms:
            if s[4] == 2 or s[4] == 3:  # functions, sections
                continue
            if s[3] == 0:
                nloc.setdefault((s[6], s[0].split('.')[0]), []).append(s)
            else:
                nglob.setdefault(s[0], []).append(s)
        # by name alone, when the file or the linkage differs (a static in a differently named native file, a const
        # table moved to the program's .rodata): a name both sides have once
        nany = {}
        for key, v in list(nloc.items()) + list(nglob.items()):
            nany.setdefault(key[1] if isinstance(key, tuple) else key, []).extend(v)
        inside = lambda a: any(lo <= a < hi for lo, hi in self.granges)
        statics = n64_statics(os.path.dirname(N64_ELF))
        n64 = [(s[1], s[0], None, s[2]) for s in self.rsyms if s[4] != 3 and inside(s[1])]
        n64 += [(a, name, stem, 0) for stem, name, a in statics if inside(a)]
        rcount = {}
        for x in n64:
            rcount[x[1]] = rcount.get(x[1], 0) + 1
        n64.sort(key=lambda x: (x[0], x[2] is None))
        romdata = [(RAM + int(s[0][13:], 16), s[1], s[2]) for s in self.nsyms if s[0].startswith('port_romdata_')
                   and s[0][13:].isalnum() and s[2]]
        objs, i = [], 0
        while i < len(n64):
            a = n64[i][0]
            j = i + 1
            while j < len(n64) and n64[j][0] == a:
                j += 1
            end = self.grange_end(a)
            nxt = min(n64[j][0], end) if j < len(n64) else end
            cands = n64[i:j]
            found = None
            for _, nm, st, rsize in cands:  # a static first (more precise), then a global name
                hits = nloc.get((st, nm)) if st else nglob.get(nm)
                if not hits and rcount[nm] == 1:
                    hits = nany.get(nm)
                if hits and len(hits) == 1:
                    found = (nm, hits[0], rsize)
                    break
            if found:
                nm, ns, rsize = found
                size = min(x for x in (ns[2], rsize, end - a) if x) if ns[2] or rsize else nxt - a
                # the N64 link sizes an initialised object up to its last nonzero byte (gBurstPieces: 0xa2 of
                # 0xa8): a unit cut there is a whole field the native object has, so it is compared whole
                up = (size + 3) & ~3
                if size & 3 and ns[2] >= up and nxt >= a + up and end >= a + up:
                    size = up
                objs.append((a, ns[1], size, nm))
                while j < len(n64) and n64[j][0] < a + size:  # labels inside the object (asm references)
                    j += 1
            else:
                for ra, na, sz in romdata:
                    if ra <= a < ra + sz:
                        objs.append((a, na + a - ra, min(nxt - a, ra + sz - a), cands[0][1]))
                        break
                else:
                    self.unmapped.append((a, nxt - a, cands[0][1]))
            i = j
        self.objs = [o for o in objs if o[2] > 0]
        # native pointers into the program: the objects above, the romdata blocks, the functions by name
        rfunc = {s[0]: s[1] for s in self.rsyms if s[4] == 2 and s[3] != 0}
        prog = [(o[1], o[2], o[0]) for o in self.objs if o[1] >= 0x80400000]
        prog += [(na, sz, ra) for ra, na, sz in romdata]
        prog += [(s[1], max(s[2], 4), rfunc[s[0]]) for s in self.nsyms if s[4] == 2 and s[0] in rfunc]
        prog.sort()
        self.prog, self.prog_addr = prog, [p[0] for p in prog]
        self.build_names(statics)

    def build_names(self, statics):
        """symbol tables for naming pointers: native symbols (data and functions, with their sizes) and N64 symbols
        and statics (their size, or up to the next symbol), each [(address, extent, [(name, file)])] by address"""
        nat, local_files = {}, {}
        for s in self.nsyms:
            if s[4] in (0, 1, 2) and s[2] and not s[0].startswith('port_romdata_'):
                nm = s[0].split('.')[0] if s[3] == 0 else s[0]
                nat.setdefault(s[1], []).append((s[2], nm, s[6] if s[3] == 0 else None))
                if s[3] == 0:
                    local_files.setdefault(nm, set()).add(s[6])
        self.nnames = [(a, max(x[0] for x in v), [x[1:] for x in v]) for a, v in sorted(nat.items())]
        self.nlocal_shared = {nm for nm, f in local_files.items() if len(f) > 1}
        ref = {}
        for s in self.rsyms:
            if s[4] != 3:
                ref.setdefault(s[1], []).append((s[2], s[0], None))
        for stem, name, a in statics:
            ref.setdefault(a, []).append((0, name, stem))
        addrs = sorted(ref)
        self.rnames = []
        for k, a in enumerate(addrs):
            size = max(x[0] for x in ref[a])
            nxt = addrs[k + 1] if k + 1 < len(addrs) else a + 0x10000
            self.rnames.append((a, size or min(nxt - a, 0x10000), [x[1:] for x in ref[a]]))
        self.nnames_addr, self.rnames_addr = [x[0] for x in self.nnames], [x[0] for x in self.rnames]

    @staticmethod
    def names_at(table, addrs, v):
        """[(name, file, offset)] of the symbols that address v falls in"""
        out, i = [], bisect.bisect_right(addrs, v) - 1
        while i >= 0 and v - table[i][0] < 0x10000 and len(out) < 16:
            a, ext, names = table[i]
            if v < a + ext:
                out += [(nm, f, v - a) for nm, f in names]
            i -= 1
        return out

    def same_symbol(self, p, q):
        """native pointer p and the reference's q name the same symbol (data or function) at the same offset"""
        nn = self.names_at(self.nnames, self.nnames_addr, p)
        if not nn:
            return False
        rn = self.names_at(self.rnames, self.rnames_addr, q)
        for nm, nf, off in nn:
            for rm, rf, roff in rn:
                if nm == rm and off == roff and (nm not in self.nlocal_shared or nf == rf):
                    return True
        return False

    # ---- reading
    def nword(self, a):
        o = a - RAM
        return struct.unpack_from('<I', self.nat, o)[0] if 0 <= o <= len(self.nat) - 4 else None

    def nheader(self, a):
        """a word of a native heap block header: the port keeps them in the N64's byte order (structs.h)"""
        o = a - RAM
        return struct.unpack_from('>I', self.nat, o)[0] if 0 <= o <= len(self.nat) - 4 else None

    def rword(self, a):
        o = a - RAM
        return struct.unpack_from('>I', self.ref, o)[0] if 0 <= o <= len(self.ref) - 4 else None

    def n64_bytes(self, a, n):
        if RAM <= a < RAM + len(self.ref):
            return self.ref[a - RAM:a - RAM + n]
        for addr, size, b in self.rsecs.values():
            if b is not None and addr <= a < addr + size:
                return b[a - addr:a - addr + n]
        return None

    # ---- pointers into the program
    def native_target(self, v):
        """the N64 address that a native pointer into the program stands for, or None"""
        i = bisect.bisect_right(self.prog_addr, v) - 1
        while i >= 0 and self.prog[i][0] + 0x10000 > v:
            na, sz, ra = self.prog[i]
            if na <= v < na + sz:
                return ra + v - na
            i -= 1
        return None

    def same_bytes(self, v, r):
        """a native pointer to unnamed program data (string literals, tables) and the reference's: same bytes"""
        if not (0x80400000 <= v < self.nat_end - 16):
            return False
        a, b = self.nat[v - RAM:v - RAM + 16], self.n64_bytes(r, 16)
        if not b:
            return False
        z = a.find(b'\0')
        return a[:z + 1] == b[:z + 1] if z >= 2 else a == b

    def unit_class(self, n, r):
        if same_unit(n, r):
            return 'equal'
        # a pointer into the program, also as a physical address (what the renderer is handed) or as the linker
        # writes rspbootTextStart (D_800290D0 - 0x70000000)
        for d in (0, RAM, 0x70000000):
            p = (n + d) & 0xFFFFFFFF
            if not (0x7F000000 <= p < RAM or 0x80400000 <= p < self.nat_end) or (d and p < 0x80400000):
                continue
            t = self.native_target(p)
            if t is not None and (t - d) & 0xFFFFFFFF == r:
                return 'pointer'
            if t is None and self.same_bytes(p, (r + d) & 0xFFFFFFFF):
                return 'pointer'
            if self.same_symbol(p, (r + d) & 0xFFFFFFFF):  # the same name and offset on both sides
                return 'pointer'
        if self.heap_pointer(n, r):
            return 'pointer'
        # a pointer to an object on a thread's stack: natively on the host stack, in the reference in the stack array
        if (n < 0x7F000000 or n >= self.nat_end) and n >= 0x10000 and not RAM <= n < 0x80400000:
            for lo, hi in self.stacks:
                if lo <= r < hi:
                    return 'pointer'
        return None

    # ---- comparing
    def stat(self, region, cls, k=1):
        d = self.stats.setdefault(region, {})
        d[cls] = d.get(cls, 0) + k

    def compare_range(self, region, nlo, rlo, size, where, allow_extra=None):
        """size bytes at native nlo and reference rlo; where(off) names a unit; allow_extra(off) -> allow entry"""
        if size & 3:  # the bytes after the last whole unit: as they are, or a 16-bit field swapped
            t, nt = size & ~3, size & 3
            a, b = self.nat[nlo - RAM + t:nlo - RAM + size], self.ref[rlo - RAM + t:rlo - RAM + size]
            if a == b or (nt == 2 and a == b[::-1]):
                self.stat(region, 'equal')
            elif self.allow.range(rlo + t) is None and (allow_extra is None or allow_extra(t) is None or
                                                        isinstance(allow_extra(t), tuple)):  # byte masks: whole units
                self.stat(region, 'differ')
                pad = lambda x: int.from_bytes(x + bytes(4 - nt), 'big')
                self.diffs.append((region, rlo + t, nlo + t, where(t), pad(a[::-1]) if nt == 2 else pad(a), pad(b)))
            else:
                self.stat(region, 'allowed')
            size = t
        no, ro = nlo - RAM, rlo - RAM
        if no < 0 or ro < 0 or no + size > len(self.nat) or ro + size > len(self.ref):
            self.stat(region, 'outside dump', size // 4)
            return
        nb, rb = self.nat[no:no + size], self.ref[ro:ro + size]
        rs = array('I', rb)
        rs.byteswap()
        rsb = rs.tobytes()
        if nb == rb or nb == rsb:
            self.stat(region, 'equal', size // 4)
            return
        na = array('I', nb)
        step = 64
        for c in range(0, size // 4, step):
            e = min(size // 4, c + step)
            if nb[c * 4:e * 4] == rb[c * 4:e * 4] or nb[c * 4:e * 4] == rsb[c * 4:e * 4]:
                self.stat(region, 'equal', e - c)
                continue
            for k in range(c, e):
                n, r = na[k], rs[k]
                cls = self.unit_class(n, r)
                if not cls:  # a 64-bit field (double, u64): native stores its low word first
                    k0 = k - ((rlo + k * 4) >> 2 & 1)
                    if 0 <= k0 and k0 + 1 < size // 4 and na[k0] == rs[k0 + 1] and na[k0 + 1] == rs[k0]:
                        cls = 'equal'
                if not cls:  # an OSMesgQueue: the reference runtime keeps the capacity at +8 and the count at
                    # +0x10 (its rt.h MQ_VALID, MQ_COUNT), libultra and the port the other way round
                    for o in (2, -2):
                        if 0 <= k + o < size // 4 and na[k] == rs[k + o] and na[k + o] == rs[k]:
                            cls = 'queue'
                            break
                if not cls and region == 'globals' and allow_extra is not None and \
                        getattr(allow_extra, 'bitfield', None) and allow_extra.bitfield(k * 4, n, r) is not None:
                    cls = 'bitfield'
                if cls:
                    self.stat(region, cls)
                    continue
                a = self.allow.range(rlo + k * 4)
                if a is None and allow_extra:
                    a = allow_extra(k * 4)
                if isinstance(a, tuple):  # (entry, bytes): only those bytes are allowed, the others still compared
                    a, mask = a
                    for b in range(4):  # memory byte b: native n's bits 8b.., the reference r's 24-8b..
                        if mask >> b & 1:
                            n, r = n & ~(0xFF << 8 * b), r & ~(0xFF << (24 - 8 * b))
                    if not self.unit_class(n, r):
                        a = None
                if a is not None:
                    self.stat(region, 'allowed')
                    self.allow_used[a] = self.allow_used.get(a, 0) + 1
                    continue
                self.stat(region, 'differ')
                self.diffs.append((region, rlo + k * 4, nlo + k * 4, where(k * 4), n, r))

    def heap_blocks(self, word, first):
        out, b = [], first
        while b and len(out) < 100000 and RAM <= b < 0x80800000:
            nxt, ts = word(b), word(b + 8)
            if nxt is None or ts is None:
                break
            out.append((b, ts & 0xFFFFFF, ts >> 24))
            b = nxt
        return out

    def run(self):
        rg = {s[0]: s[1] for s in self.rsyms}
        heap_lo, heap_end = rg['D_800E9D10'], self.rword(rg['gHeapEnd'])
        self.heap_range = (heap_lo, heap_end)
        nfirst = next((o[1] for o in self.objs if o[3] == 'gHeapFirstBlock'), None)
        self.pair_heap(rg['gHeapFirstBlock'], nfirst)  # first: pointers into the heap are compared through it
        plain = lambda base: (lambda off: f'{base + off:08x}')
        self.compare_range('low', RAM, RAM, self.init_lo - RAM, plain(RAM))
        self.compare_range('init code', self.init_lo, self.init_lo, self.init_hi - self.init_lo, plain(self.init_lo))
        ah = rg['D_80044B20']  # the audio heap (alHeapInit in init/Audio/SeqPlayer), after the page slots
        self.compare_range('page slots', self.pages[0], self.pages[0], ah - self.pages[0], plain(self.pages[0]))
        self.compare_range('audio heap', ah, ah, self.pages[1] - ah, plain(ah))
        for a, na, size, name in self.objs:
            where = lambda off, name=name, na=na: f'{name}+{off:x} (native {na + off:08x})'
            sym = lambda off, name=name: self.allow.symbol(name, off)
            if name in self.allow.bitfields:
                sym.bitfield = lambda off, n, r, name=name: self.allow.bitfield(name, off, n, r)
            self.compare_range('globals', na, a, size, where, sym)
        self.stat('globals', 'symbols', len(self.objs))
        if self.unmapped:
            self.stat('globals', 'unmapped', sum(u[1] for u in self.unmapped) // 4)
        self.heap()
        self.compare_range('top', heap_end, heap_end, 0x80400000 - heap_end, plain(heap_end))

    def refs_to(self, addr, side):
        """[(native address, N64 address, 'name+off')] of the globals holding the pointer addr on that side"""
        out = []
        for a, na, size, name in self.objs:
            for off in range(0, size & ~3, 4):
                if (self.rword(a + off) if side == 'ref' else self.nword(na + off)) == addr:
                    out.append((na + off, a + off, f'{name}+{off:x}'))
        return out

    # ---- the heap: blocks paired between the two sides, so that a different layout shifts nothing else
    def block_of(self, a, native):
        starts, blocks = (self.nstarts, self.nblocks) if native else (self.rstarts, self.rblocks)
        i = bisect.bisect_right(starts, a) - 1
        return i if i >= 0 and a < blocks[i][0] + 12 + blocks[i][1] else None

    def pair_heap(self, rfirst, nfirst):
        """pairs native heap blocks with the reference's: the same block list up to the first difference; after it,
        blocks of the same size and tag that the same global (or an already paired block) points to at the same
        offset, then the remaining ones of each size and tag in order"""
        R = self.rblocks = self.heap_blocks(self.rword, self.rword(rfirst))
        N = self.nblocks = self.heap_blocks(self.nheader, self.nword(nfirst)) if nfirst else []
        self.rstarts, self.nstarts = [b[0] for b in R], [b[0] for b in N]
        d = 0
        while d < min(len(R), len(N)) and R[d] == N[d]:
            d += 1
        self.heap_same, pair = d, {}
        lo, hi = self.heap_range
        if d == len(R) == len(N):
            self.pair, self.rpair = pair, {}
            return
        votes = {}

        def scan(nb, rb, nlo, rlo, size):
            na, rs = array('I', self.nat[nlo - RAM:nlo - RAM + size]), array('I', self.ref[rlo - RAM:rlo - RAM + size])
            rs.byteswap()
            for k in range(len(na)):
                n, r = na[k], rs[k]
                if n != r and lo <= n < hi and lo <= r < hi:
                    j, i = self.block_of(n, True), self.block_of(r, False)
                    if j is not None and i is not None and j >= d and i >= d and N[j][1:] == R[i][1:] and N[j][2] \
                            and n - N[j][0] == r - R[i][0]:
                        votes[(j, i)] = votes.get((j, i), 0) + 1
        for a, na, size, name in self.objs:
            scan(None, None, na, a, size & ~3)
        done = set()
        for _ in range(6):
            best = {}
            for (j, i), v in votes.items():
                if v > best.get(j, (0, 0))[0]:
                    best[j] = (v, i)
            taken = set(pair.values())
            fresh = [j for j, (v, i) in sorted(best.items(), key=lambda kv: -kv[1][0])
                     if j not in pair and i not in taken and not taken.add(i)]
            if not fresh:
                break
            for j in fresh:
                pair[j] = best[j][1]
            for j in fresh:
                if j not in done:
                    done.add(j)
                    i = pair[j]
                    scan(None, None, N[j][0] + 12, R[i][0] + 12, R[i][1] & ~3)
        # the rest: the k-th unpaired block of a size and tag with the k-th of the reference
        taken = set(pair.values())
        rest = {}
        for i in range(d, len(R)):
            if i not in taken and R[i][2]:
                rest.setdefault(R[i][1:], []).append(i)
        for j in range(d, len(N)):
            if j not in pair and N[j][2] and rest.get(N[j][1:]):
                pair[j] = rest[N[j][1:]].pop(0)
        self.pair, self.rpair = pair, {i: j for j, i in pair.items()}

    def heap_pointer(self, n, r):
        lo, hi = self.heap_range
        if not (lo <= n < hi and lo <= r < hi) or not self.pair:
            return False
        j, i = self.block_of(n, True), self.block_of(r, False)
        return j is not None and self.pair.get(j) == i and n - self.nblocks[j][0] == r - self.rblocks[i][0]

    def heap(self):
        lo, hi = self.heap_range
        R, N, d = self.rblocks, self.nblocks, self.heap_same
        self.stat('heap', 'blocks', len(R))
        nfree = {b[0] for b in N if b[2] == 0}
        held = {}  # reference blocks that an allow-list 'held' global points to
        for a, na, size, name in self.objs:
            if name in self.allow.held:
                for off in range(0, size & ~3, 4):
                    i = self.block_of(self.rword(a + off), False)
                    if i is not None:
                        held.setdefault(i, []).extend(self.allow.held[name])

        def where_at(rbase):
            def where(off):
                a = rbase + off
                i = self.block_of(a, False)
                if i is None:
                    return f'{a:08x} (heap, no block)'
                b = R[i]
                j = self.rpair.get(i, i if i < d else None)
                moved = f', native {N[j][0] + 12:08x}' if j is not None and N[j][0] != b[0] else ''
                return f'heap block {b[0] + 12:08x}+{a - b[0] - 12:x} (tag {b[2]:02x} size {b[1]:x}{moved})'
            return where

        def allow_at(rbase, nbase=None):
            nbase = rbase if nbase is None else nbase
            def allow(off):
                a = rbase + off
                i = self.block_of(a, False)
                if i is None:
                    return None
                b = R[i]
                if b[2] == 0 and b[0] in nfree and a >= b[0] + 20:
                    return 'free'  # the stale contents of a block free on both sides
                for lo, hi, entry in held.get(i, ()):
                    if lo <= a - b[0] - 12 < hi:
                        return entry
                if b[2] in self.allow.tags:
                    return self.allow.tags[b[2]]
                return object_bytes(b[0] + 12, a - b[0] - 12)
            return allow

        def object_bytes(p, off):
            """allow-list 'object' entries for the unit at payload offset off of the reference block whose payload is
            at p: entry or (entry, memory byte mask)"""
            mask, first = 0, None
            for typ, conds, lo, hi, base, entry in self.allow.objects:
                if self.ref[p - RAM] not in typ or any(
                        self.rword(p + o) != p + v if isinstance(v, int) else
                        (lambda b: b if m is None else bytes(x & y for x, y in zip(b, m)))(
                            self.ref[p - RAM + o:p - RAM + o + len(v)]) != v for o, m, v in conds):
                    continue
                d = 0 if base is None else self.rword(p + base)
                m = sum(1 << k for k in range(4) if lo + d <= off + k < hi + d)
                if m:
                    mask, first = mask | m, entry if first is None else first
            return None if first is None else first if mask == 15 else (first, mask)
        # the blocks both lists share, address by address
        same_end = R[d][0] if d < len(R) else hi
        self.compare_range('heap', lo, lo, same_end - lo, where_at(lo), allow_at(lo))
        if d == len(R) == len(N):
            self.heap_note = self.heap_first = None
            return
        # after the first difference: the blocks without a partner, then each paired block's payload against its
        # partner's
        missing = [i for i in range(d, len(R)) if R[i][2] and i not in self.rpair]
        extra = [j for j in range(d, len(N)) if N[j][2] and j not in self.pair]
        tell = lambda r: f" (held by {', '.join(x[2] for x in r[:2])})" if r else ''
        self.heap_note, self.heap_first = f'heap layout differs from block {d}', None
        for i in missing:
            b = R[i]
            h = self.refs_to(b[0] + 12, 'ref')
            label = f'heap: reference block {i} {b[0] + 12:08x} size {b[1]:x} tag {b[2]:02x}{tell(h)} has no native counterpart'
            self.diffs.append(('heap', b[0] + 12, None, label, 0, 0))
            self.stat('heap', 'blocks missing natively')
            if self.heap_first is None:  # to watch natively: the global that holds it in the reference
                self.heap_first = (h[0][0], h[0][1], label, self.nword(h[0][0]), b[0] + 12) if h else \
                    (b[0] + 8, b[0] + 8, label, self.nword(b[0] + 8) or 0, self.rword(b[0] + 8))
        for j in extra:
            b = N[j]
            h = self.refs_to(b[0] + 12, 'native')
            label = f'heap: native block {j} {b[0] + 12:08x} size {b[1]:x} tag {b[2]:02x}{tell(h)} has no reference counterpart'
            self.diffs.append(('heap', b[0] + 12, b[0] + 12, label, 0, 0))
            self.stat('heap', 'native blocks unpaired')
            if self.heap_first is None:
                self.heap_first = (b[0] + 8, b[0] + 8, label, self.nword(b[0] + 8), self.rword(b[0] + 8) or 0)
        if missing or extra:
            self.heap_note += f': {len(missing)} reference blocks without a native partner, {len(extra)} native ones'
        self.heap_note += f'; {len(self.pair)} blocks paired after it'
        for i in range(d, len(R)):
            j = self.rpair.get(i)
            if j is not None and R[i][2]:
                b = R[i]
                self.compare_range('heap', N[j][0] + 12, b[0] + 12, b[1], where_at(b[0] + 12),
                                   allow_at(b[0] + 12, N[j][0] + 12))

    # ---- output
    def runs(self):
        out = []
        for d in self.diffs:
            if out and out[-1][0][0] == d[0] and d[1] - out[-1][-1][1] <= 8 and self.obj(d) == self.obj(out[-1][-1]):
                out[-1].append(d)
            else:
                out.append([d])
        return out

    @staticmethod
    def obj(d):
        return d[3].split('+')[0] if d[0] in ('globals', 'heap') else d[0]


def writes(watch_log):
    """-w: the PORT_WATCH writes of a run (port/platform/memdump.c), named with tools/miyoo/port-where.sh"""
    import subprocess
    w = []
    for ln in open(watch_log):
        f = ln.split()
        if ln.startswith('[watch] frame ') and len(f) > 11 and f[3] == 'write':
            w.append([f[2], f[5], f[7], f[9], f[11], []])
        elif ln.startswith('[watch]   callers') and w:
            w[-1][5] = f[2:]
    if not w:
        return
    show = w if len(w) <= 4 else w[:1] + w[-3:]
    addrs = sorted({'0x' + a for x in show for a in [x[3], x[4]] + x[5][:4]})
    out = subprocess.run([os.path.join(ROOT, 'tools', 'miyoo', 'port-where.sh'), '-a'] + addrs,
                         capture_output=True, text=True).stdout
    names, cur = {}, None
    for ln in out.splitlines():
        ln = ln.strip()
        ln = ln[5:] if ln.startswith('/src/') else ln
        if ln.startswith('0x'):
            cur = int(ln, 16)
            names[cur] = []
        elif cur is not None:
            names[cur].append(ln)

    def name(a, full=True):
        g = names.get(int(a, 16), [])
        if len(g) < 2 or g[0] == '??':
            return a
        if not full:  # the function only, and the one it is inlined in
            return g[0] + (f'<{g[-2]}' if len(g) > 2 else '')
        return f'{g[0]} ({g[1]})' + (f' inlined in {g[-2]}' if len(g) > 2 else '')
    for x in show:
        chain = ' <- '.join(name(a, False) for a in x[5][:4])
        print(f'  frame {x[0]}: {x[1]} -> {x[2]}  {name(x[3])}, lr {name(x[4], False)}' +
              (f'\n      called from {chain}' if chain else ''))
    if len(w) > 4:
        print(f'  ({len(w) - 4} more between them: port/build/watch.log)')


def spans(offs):
    """sorted byte offsets -> '1e,5c-6c,158' (runs of 4-byte units)"""
    out, run = [], None
    for o in sorted(offs):
        if run and o <= run[1] + 4:
            run[1] = o
        else:
            run = [o, o]
            out.append(run)
    return ','.join(f'{a:x}' if a == b else f'{a:x}-{b + 3:x}' for a, b in out)


def survey(ndir, rdir, frames=None):
    """-s: every real difference at every frame both folders have a dump of, in classes (one line each): heap objects
    by the reference's type byte and block tag (the sizes listed); heap blocks without a partner by tag and size; globals by
    symbol; the other regions by 4 KB range. Units per frame, the first frame, the offsets and one example."""
    import glob, re
    have = lambda d: {int(os.path.basename(p)[4:9]) for p in glob.glob(os.path.join(d, 'ram_*.bin'))}
    fs = sorted(have(ndir) & have(rdir))
    if frames:
        fs = [f for f in fs if f in frames]
    classes, totals, sizes = {}, [], {}
    for f in fs:
        c = Compare(os.path.join(ndir, f'ram_{f:05d}.bin'), os.path.join(rdir, f'ram_{f:05d}.bin'))
        c.run()
        totals.append((f, len(c.diffs), c.heap_note))
        for region, ra, na, where, n, r in c.diffs:
            off = None
            if region == 'heap' and na is not None and (i := c.block_of(ra, False)) is not None:
                b = c.rblocks[i]
                p = b[0] + 12
                key = f'heap type {c.ref[p - RAM]:02x} tag {b[2]:02x}'
                off = (ra - p) & ~3
                sizes.setdefault(key, set()).add(b[1])
            elif region == 'heap' and where.startswith('heap: '):
                m = re.search(r'(reference|native) block \d+ [0-9a-f]+ size ([0-9a-f]+) tag ([0-9a-f]+)', where)
                key = f'heap {m.group(1)} block unpaired, tag {m.group(3)} size {m.group(2)}'
            elif region == 'globals':
                name, _, rest = where.partition('+')
                key, off = f'global {name}', int(rest.split()[0], 16) & ~3
            else:
                key = f'{region} {ra & ~0xFFF:08x}'
                off = ra & 0xFFC
            k = classes.setdefault(key, {'n': {}, 'offs': set(), 'ex': None})
            k['n'][f] = k['n'].get(f, 0) + 1
            if off is not None:
                k['offs'].add(off)
            if k['ex'] is None:
                k['ex'] = f'{f}: {ra:08x} {where.split(" (native")[0][:40]} native {n:08x} ref {r:08x}'
    print('frame  ' + ' '.join(f'{f:>5d}' for f, _, _ in totals))
    print('diffs  ' + ' '.join(f'{d:>5d}' for _, d, _ in totals))
    for f, _, note in totals:
        if note:
            print(f'  frame {f}: {note}')
    for key, k in sorted(classes.items(), key=lambda kv: (min(kv[1]['n']), -sum(kv[1]['n'].values()))):
        print('       ' + ' '.join(f'{k["n"].get(f, 0) or ".":>5}' for f, _, _ in totals) +
              f'  {key}' + (f' size {"/".join(f"{x:x}" for x in sorted(sizes[key]))}' if key in sizes else '') +
              (f' +{spans(k["offs"])}' if k['offs'] else '') + f'  first {min(k["n"])}; e.g. {k["ex"]}')


def main():
    if len(sys.argv) == 3 and sys.argv[1] == '-w':
        return writes(sys.argv[2])
    if len(sys.argv) >= 4 and sys.argv[1] == '-s':
        return survey(sys.argv[2], sys.argv[3], {int(x) for x in sys.argv[4].split(',')} if len(sys.argv) > 4 else None)
    argv, args, nshow = sys.argv[1:], [], 12
    while argv:
        a = argv.pop(0)
        if a == '-n':
            nshow = int(argv.pop(0))
        elif not a.startswith('-'):
            args.append(a)
    if len(args) != 2:
        sys.exit(__doc__)
    c = Compare(args[0], args[1])
    c.run()
    diffs = c.diffs
    if '-q' in sys.argv:
        note = ' (heap layout differs)' if c.heap_note else ''
        if c.heap_first:  # a different heap layout shifts everything after it: the layout comes first
            h = c.heap_first
            print(f'DIFF {len(diffs)} first {h[0]:08x} {h[1]:08x} {h[2]}: native {h[3]:08x} ref {h[4]:08x}')
        elif diffs:
            d = diffs[0]
            print(f'DIFF {len(diffs)} first {d[2]:08x} {d[1]:08x} {d[3]}: native {d[4]:08x} ref {d[5]:08x}{note}')
        else:
            print('DIFF 0' + note)
        return
    print(f'{os.path.basename(args[0])}: native {args[0]}, reference {args[1]}')
    cols = ['equal', 'pointer', 'allowed', 'differ']
    print(f'  {"region":10s}' + ''.join(f'{x:>9s}' for x in cols) + '   (4-byte units)')
    tot = {}
    for reg in REGIONS:
        s = c.stats.get(reg, {})
        extra = ', '.join(f'{k} {v}' for k, v in s.items() if k not in cols)
        print(f'  {reg:10s}' + ''.join(f'{s.get(x, 0):9d}' for x in cols) + (f'   {extra}' if extra else ''))
        for x in cols:
            tot[x] = tot.get(x, 0) + s.get(x, 0)
    print(f'  {"total":10s}' + ''.join(f'{tot[x]:9d}' for x in cols))
    if c.heap_note:
        print('  ' + c.heap_note)
    used = sorted(c.allow_used.items(), key=lambda kv: -kv[1])
    if used:
        built_in = {'free': 'free heap blocks'}
        print('  allowed: ' + '; '.join(f'{built_in.get(i) or c.allow.entries[i].split(":")[0]} {k}'
                                       for i, k in used[:8]))
    if not diffs:
        print('no real differences')
        return
    runs = c.runs()
    print(f'{len(diffs)} real differences in {len(runs)} runs; the first {min(nshow, len(runs))} (native read LE, reference BE):')
    for run in runs[:nshow]:
        d = run[0]
        more = f'  (+{len(run) - 1} units to {run[-1][1]:08x})' if len(run) > 1 else ''
        print(f'  {d[0]:8s} {d[1]:08x} {d[3]}: native {d[4]:08x} ref {d[5]:08x}{more}')


if __name__ == '__main__':
    main()
