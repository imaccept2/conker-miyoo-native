#!/usr/bin/env python3
"""Build the differential test of one hand-written family: the port's C rewrite (port/hasm/*.c, compiled exactly as
port/tools/build_port.py compiles it) against the reference runtime's recompiled original, in one 32-bit ARM program.

Runs inside the conker-miyoo-gcc image with the repository at /src and the reference runtime (~/.cache/conker-ref,
read only) at /ref:   tools/miyoo/hasm-fuzz.sh <family>

The recompiled originals are cut out of the reference's generated sources at build time (the closure of the
functions the tests call), renamed with an R_ prefix so they cannot clash with the rewrite's names, and written to
port/build/hasm_fuzz/<family>/ (git-ignored): nothing generated from the ROM enters the repository.
"""
import json
import os
import re
import subprocess
import sys

sys.path.insert(0, '/src/port/tools')
import build_port as bp  # noqa: E402  (the port's compiler, flags and N64 symbol reader)

HERE = '/src/port/tests/hasm_fuzz'
REF = os.environ.get('HASM_FUZZ_REF', '/ref')
RECOMP = os.path.join(REF, 'port', 'recomp_in', 'RecompiledFuncs')
RT = os.path.join(REF, 'port', 'rt')
OUTROOT = '/src/port/build/hasm_fuzz'
CC = bp.CC

# family -> what goes into its program. 'rewrite': port/hasm files; 'tests': this folder's test files; 'game': game
# sources (conker/src, without .c) the rewrite calls, compiled as the port compiles them; 'host': port/platform
# files compiled as the port's host files; 'cut': recompiled functions not followed (a call to one aborts the case);
# 'expose': rewrite file -> a header of this folder compiled at the end of that file (in its translation unit, with its
# flags), whose wrappers give the tests the file's static functions (labels and private routines with no public entry);
# 'labels': N64 address ranges [lo, hi) whose every recompiled function is included: the labels an original enters
# with `jr` (a return address or a slot set by hand), which the reference reaches by indirect calls.
FAMILIES = {
    'math': dict(rewrite=['math.c'], tests=['fuzz_math.c'],
                 game=['libultra/gu/cosf', 'libultra/gu/sinf'], host=['host_libm.c'], cut=[]),
    'collision': dict(rewrite=['collision_rays.c', 'collision_query.c', 'collision_walls.c', 'collision.c', 'math.c'],
                      tests=['fuzz_collision.c'], expose={'collision_query.c': 'expose_collision_query.h'},
                      labels=[(0x150A3A70, 0x150A4B04),   # groundquery.s, propground.s, proptris.s
                              (0x150AB1F0, 0x150AC9C0)],  # wallcollide.s
                      game=['libultra/gu/cosf', 'libultra/gu/sinf', 'game/Actor/ObjectSize/objectsize',
                            'game/Math/Atan2/atan2', 'game/Math/AcosLookup/acoslookup',
                            'game/Math/AcosTable/acostable'], host=['host_libm.c'], cut=[]),
    'bones': dict(rewrite=['bones.c', 'math.c'], tests=['fuzz_bones.c'],
                  game=['libultra/gu/cosf', 'libultra/gu/sinf'], host=['host_libm.c'], cut=[]),
    'cull': dict(rewrite=['cull.c', 'math.c'], tests=['fuzz_cull.c'],
                 game=['libultra/gu/cosf', 'libultra/gu/sinf'], host=['host_libm.c'], cut=[]),
    'effects': dict(rewrite=['script_fx.c', 'math.c'], tests=['fuzz_effects.c'],
                    game=['libultra/gu/cosf', 'libultra/gu/sinf'], host=['host_libm.c'], cut=[]),
    'script': dict(rewrite=['script_fx.c', 'math.c'], tests=['fuzz_script.c'],
                   expose={'script_fx.c': 'expose_script_fx.h'},
                   game=['libultra/gu/cosf', 'libultra/gu/sinf'], host=['host_libm.c'], cut=[]),
}

HDR = re.compile(r'^RECOMP_FUNC void (\w+)\(uint8_t\* rdram, recomp_context\* restrict ctx\) \{$', re.M)
CALL = re.compile(r'\b(\w+)\(rdram, ctx\)')


def run(cmd, cwd=None):
    r = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True)
    if r.returncode != 0:
        sys.stderr.write(' '.join(cmd) + '\n' + r.stdout + r.stderr)
        sys.exit('build failed')
    return r


def recomp_index():
    """name -> [file, start, end, vram] of every recompiled function (cached by the sources' times)."""
    files = sorted(f for f in os.listdir(RECOMP) if re.match(r'funcs_\d+\.c$', f))
    stamp = [len(files), max(os.path.getmtime(os.path.join(RECOMP, f)) for f in files)]
    cache = os.path.join(OUTROOT, 'ref_index.json')
    if os.path.exists(cache):
        c = json.load(open(cache))
        if c.get('stamp') == stamp:
            return c['index']
    index = {}
    for f in files:
        text = open(os.path.join(RECOMP, f)).read()
        heads = list(HDR.finditer(text))
        for i, m in enumerate(heads):
            end = heads[i + 1].start() if i + 1 < len(heads) else len(text)
            v = re.search(r'// 0x([0-9A-F]{8}):', text[m.end():end])
            index[m.group(1)] = [f, m.start(), end, int(v.group(1), 16) if v else 0]
    os.makedirs(OUTROOT, exist_ok=True)
    json.dump({'stamp': stamp, 'index': index}, open(cache, 'w'))
    return index


def body(index, name, files={}):
    f, s, e, _ = index[name]
    if f not in files:
        files[f] = open(os.path.join(RECOMP, f)).read()
    return files[f][s:e]


def ref_seeds(tests, index):
    """The original routines the tests call: every 0x1xxxxxxx literal in the test sources that is the address of a
    recompiled function."""
    starts = {v for _, _, _, v in index.values()}
    seeds = set()
    for t in tests:
        for m in re.finditer(r'\b0x(1[0-9A-Fa-f]{7})\b', open(os.path.join(HERE, t)).read()):
            if int(m.group(1), 16) in starts:
                seeds.add(int(m.group(1), 16))
    return seeds


def mips_compares(b):
    """HASM_FUZZ_MIPS_COMPARE=1, an experiment: the recompiler turns c.ult and c.ule into < and <=, which are false
    when an operand is NaN; on the N64 they are true (unordered or less). This gives the reference the MIPS
    meaning, to tell its NaN differences from the rewrite's."""
    return re.sub(r'// 0x[0-9A-F]{8}: c\.(ult|ule)\.[sd][^\n]*\n(?:\s*CHECK_FR[^\n]*\n)*?(\s*)c1cs = (\S+) <=? (\S+);',
                  fix_m, b)


def fix_m(m):
    text = m.group(0)
    op = m.group(1)
    head, _, last = text.rpartition('\n')
    lhs, rhs = re.match(r'\s*c1cs = (\S+) <=? (\S+);', last).groups()
    indent = re.match(r'(\s*)', last).group(1)
    return '%s\n%sc1cs = !(%s %s %s);' % (head, indent, lhs, '>=' if op == 'ult' else '>', rhs)


def write_ref(index, seeds, cut, path):
    by_vram = {}
    for n, (_, _, _, v) in index.items():
        by_vram.setdefault(v, n)
    todo = []
    for v in sorted(seeds):
        if v not in by_vram:
            sys.exit('no recompiled function at %08X' % v)
        todo.append(by_vram[v])
    seen, order = set(), []
    while todo:
        n = todo.pop()
        if n in seen:
            continue
        seen.add(n)
        order.append(n)
        for c in sorted(set(CALL.findall(body(index, n)))):
            if c in index and c not in cut and c not in seen:
                todo.append(c)
    referenced = set()
    out = []
    for n in sorted(order, key=lambda n: index[n][3]):
        b = body(index, n)
        if os.environ.get('HASM_FUZZ_MIPS_COMPARE'):
            b = mips_compares(b)
        referenced.update(CALL.findall(b))
        b = HDR.sub(lambda m: 'RECOMP_FUNC void R_%s(uint8_t* rdram, recomp_context* restrict ctx) {' % m.group(1), b)
        b = CALL.sub(lambda m: 'R_%s(rdram, ctx)' % m.group(1), b)
        out.append(b)
    with open(path, 'w') as f:
        f.write('/* Generated by port/tests/hasm_fuzz/build.py from the reference runtime\'s recompiled sources (never\n'
                ' * committed): %d functions, the closure of the routines the tests call. */\n' % len(order))
        f.write('#include "recomp.h"\n')
        for n in sorted(referenced | set(order)):
            f.write('void R_%s(uint8_t* rdram, recomp_context* ctx);\n' % n)
        f.write('\n'.join(out))
        f.write('\nconst struct { unsigned vram; recomp_func_t *fn; const char *name; } ref_fns[] = {\n')
        for n in sorted(order, key=lambda n: index[n][3]):
            f.write('    { 0x%08X, R_%s, "%s" },\n' % (index[n][3], n, n))
        f.write('};\nconst int ref_nfns = %d;\n' % len(order))
    return order


def relocs(objs):
    """symbol -> set of relocation types that refer to it, over the objects."""
    kinds = {}
    r = run([bp.CROSS + 'readelf', '-rW'] + objs)
    for line in r.stdout.splitlines():
        p = line.split()
        if len(p) >= 5 and p[2].startswith('R_ARM_'):
            kinds.setdefault(p[4], set()).add(p[2])
    return kinds


def main():
    fam = sys.argv[1] if len(sys.argv) > 1 else 'math'
    if fam not in FAMILIES:
        sys.exit('families: ' + ' '.join(FAMILIES))
    cfg = FAMILIES[fam]
    out = os.path.join(OUTROOT, fam)
    os.makedirs(out, exist_ok=True)
    bp.ULTRA.update(bp.ultralib_sources())
    bp.per_file_defines()
    sysinc = bp.gcc_include()

    index = recomp_index()
    seeds = ref_seeds(cfg['tests'], index)
    seeds |= {v for _, _, _, v in index.values() for lo, hi in cfg.get('labels', []) if lo <= v < hi}
    order = write_ref(index, seeds, set(cfg['cut']), os.path.join(out, 'ref_funcs.c'))

    jobs = []  # (cmd, cwd)
    objs = []
    ref_flags = bp.ARCH + ['-O2', '-DNDEBUG', '-U_FORTIFY_SOURCE', '-D_FORTIFY_SOURCE=0', '-fno-strict-aliasing',
                           '-fwrapv', '-ffp-contract=off', '-frounding-math', '-fno-pie', '-w', '-I', RT]
    o = os.path.join(out, 'ref_funcs.o')
    jobs.append(([CC] + ref_flags + ['-c', os.path.join(out, 'ref_funcs.c'), '-o', o], None))
    objs.append(o)
    o = os.path.join(out, 'harness_rt.o')
    jobs.append(([CC] + bp.PLAT_HOST_FLAGS + ['-I', RT, '-I', HERE, '-c', os.path.join(HERE, 'harness_rt.c'), '-o', o],
                 None))
    objs.append(o)
    game_flags = bp.CFLAGS + bp.FORCE + ['-isystem', sysinc] + bp.INCLUDES
    for f in cfg['rewrite']:
        o = os.path.join(out, 'hasm_' + f[:-2] + '.o')
        src = os.path.join(bp.PORT, 'hasm', f)
        if f in cfg.get('expose', {}):
            gen = os.path.join(out, 'expose_' + f)
            with open(gen, 'w') as g:
                g.write('/* Generated by port/tests/hasm_fuzz/build.py: the rewrite and the wrappers the tests call. */\n'
                        '#include "%s"\n#include "%s"\n' % (src, os.path.join(HERE, cfg['expose'][f])))
            src = gen
        jobs.append((bp.F2I_CC + [CC] + game_flags + ['-c', src, '-o', o], bp.GAME))
        objs.append(o)
    o = os.path.join(out, 'ido_cvt.o')  # the helpers of the IDO-exact float-to-integer conversions (bp.F2I)
    jobs.append(([CC] + bp.ARCH + ['-c', os.path.join(bp.PORT, 'platform', 'ido_cvt.c'), '-o', o], None))
    objs.append(o)
    test_flags = [f for f in bp.CFLAGS if f != '-w'] + ['-Wall', '-Wno-unused', '-Wno-missing-braces'] + \
        bp.FORCE + ['-isystem', sysinc] + bp.INCLUDES + ['-I', HERE]
    for f in cfg['tests']:
        o = os.path.join(out, f[:-2] + '.o')
        jobs.append(([CC] + test_flags + ['-c', os.path.join(HERE, f), '-o', o], bp.GAME))
        objs.append(o)
    for rel in cfg['game']:
        o = os.path.join(out, 'game_' + rel.replace('/', '_') + '.o')
        jobs.append((bp.compile_cmd(rel, sysinc, os.path.join(bp.GAME, 'src', rel + '.c'), o), bp.GAME))
        objs.append(o)
    for f in cfg['host']:
        o = os.path.join(out, 'plat_' + f[:-2] + '.o')
        plat = os.path.join(bp.PORT, 'platform')
        jobs.append(([CC] + bp.PLAT_HOST_FLAGS + ['-I', plat, '-c', os.path.join(plat, f), '-o', o], None))
        objs.append(o)
    procs = [(subprocess.Popen(c, cwd=d, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True), c) for c, d in jobs]
    bad = False
    for p, c in procs:
        msg = p.communicate()[0]
        if p.returncode != 0 or (msg.strip() and '/tests/hasm_fuzz/' in c[-3]):
            sys.stderr.write(msg)
        bad |= p.returncode != 0
    if bad:
        sys.exit('compile failed')

    # Link; whatever is still undefined becomes an N64 address (data the N64 link places in RAM) or a stand-in that
    # aborts the case with the symbol's name.
    elf = os.path.join(out, 'hasm-fuzz.elf')
    n64 = bp.elf_symbols(bp.N64_ELF)
    stubs_c = os.path.join(out, 'stubs.c')
    defsyms, stubs, data = [], [], []
    for attempt in range(3):
        with open(stubs_c, 'w') as f:
            f.write('/* Generated by port/tests/hasm_fuzz/build.py: stand-ins for what the tested code refers to and\n'
                    ' * this program does not define. */\nvoid h_unexpected(const char *name);\n')
            for s in stubs:
                f.write('void %s(void) { h_unexpected("%s"); }\n' % (s, s))
            for s in data:
                f.write('char %s[0x1000] __attribute__((aligned(16)));\n' % s)
        so = os.path.join(out, 'stubs.o')
        run([CC] + bp.PLAT_HOST_FLAGS + ['-c', stubs_c, '-o', so])
        cmd = [CC] + bp.ARCH + ['-static', '-o', elf] + objs + [so, '-lm'] + ['-Wl,--defsym=%s=0x%08X' % d for d in defsyms]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode == 0:
            break
        undef = sorted(set(re.findall(r"undefined reference to `([^']+)'", r.stdout + r.stderr)))
        if not undef or attempt == 2:
            sys.stderr.write(r.stdout + r.stderr)
            sys.exit('link failed')
        kinds = relocs(objs)
        for s in undef:
            k = kinds.get(s, set())
            is_call = bool(k & {'R_ARM_CALL', 'R_ARM_JUMP24', 'R_ARM_THM_CALL', 'R_ARM_THM_JUMP24'})
            if s.startswith('R_') or is_call:
                stubs.append(s)
            elif s in n64 and (0x80000000 <= n64[s] < 0x80800000 or 0x15000000 <= n64[s] < 0x15200000):
                defsyms.append((s, n64[s]))
            else:
                data.append(s)
    with open(os.path.join(out, 'link-report.txt'), 'w') as f:
        f.write('reference functions: %d\n' % len(order))
        f.write('stand-ins (abort the case if called):\n' + ''.join('  %s\n' % s for s in stubs))
        f.write('data at N64 addresses:\n' + ''.join('  %s = 0x%08X\n' % d for d in defsyms))
        f.write('data with no N64 address (zeroed blocks):\n' + ''.join('  %s\n' % s for s in data))
    print('built %s: %d reference functions, %d stand-ins, %d N64 data symbols%s' % (
        os.path.relpath(elf, '/src'), len(order), len(stubs), len(defsyms),
        (', zeroed: ' + ' '.join(data)) if data else ''))


if __name__ == '__main__':
    main()
