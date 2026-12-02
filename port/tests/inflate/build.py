#!/usr/bin/env python3
"""Builds the inflater test (port/tests/inflate/inflate_test.c) inside the conker-miyoo-gcc image; called by
tools/miyoo/inflate-test.sh with the repository at /src and the reference runtime's sources at /ref (read only).

  - ref_inflate.c: the recompiled original routines (func_10006240 boot_decompress .. func_1000709C
    boot_initInflateFixedTables), cut out of the reference runtime's generated sources at build time (they come
    from the ROM: never committed);
  - port/hasm/inflate.c with the port's flags, its fixed tables (D_8003BE90..) placed at 0x80E3BE90;
  - puff (port/tests/inflate/puff.c) and the test driver with the port's host flags.
Everything goes to port/build/inflatetest/ (git-ignored).
"""
import os
import re
import subprocess
import sys

sys.path.insert(0, '/src/port/tools')
import build_port as bp  # noqa: E402

OUT = '/src/port/build/inflatetest'
REF = '/ref'
HERE = os.path.join(bp.PORT, 'tests', 'inflate')
FIRST, LAST = 'func_10006240', 'func_1000709C'


def run(cmd, cwd=None):
    r = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit('FAILED: ' + ' '.join(cmd) + '\n' + r.stderr[-3000:])
    return r.stdout


def extract_ref():
    src = None
    for name in sorted(os.listdir(os.path.join(REF, 'recomp_in', 'RecompiledFuncs'))):
        path = os.path.join(REF, 'recomp_in', 'RecompiledFuncs', name)
        if name.startswith('funcs_') and 'RECOMP_FUNC void %s(' % FIRST in open(path).read():
            src = path
    if src is None:
        sys.exit('the reference runtime has no %s (tools/miyoo/ref-build.sh)' % FIRST)
    lines = open(src).read().split('\n')
    starts = [i for i, l in enumerate(lines) if l.startswith('RECOMP_FUNC void ')]
    a = next(i for i in starts if ('void %s(' % FIRST) in lines[i])
    b = next(i for i in starts if ('void %s(' % LAST) in lines[i])
    end = next((i for i in starts if i > b), len(lines))
    names = sorted({re.match(r'RECOMP_FUNC void (\w+)\(', lines[i]).group(1) for i in starts if a <= i <= b})
    head = ['#include "recomp.h"'] + ['void %s(uint8_t* rdram, recomp_context* ctx);' % n for n in names]
    out = os.path.join(OUT, 'ref_inflate.c')
    open(out, 'w').write('\n'.join(head + lines[a:end]) + '\n')
    return out, names


def main():
    os.makedirs(OUT, exist_ok=True)
    sysinc = bp.gcc_include()
    bp.per_file_defines()
    ref_c, names = extract_ref()
    objs = []
    o = os.path.join(OUT, 'ref_inflate.o')  # the reference runtime's flags (its Makefile.funcs, ARM)
    run([bp.CC] + bp.ARCH + ['-O2', '-DNDEBUG', '-U_FORTIFY_SOURCE', '-D_FORTIFY_SOURCE=0', '-fno-strict-aliasing',
                             '-fwrapv', '-ffp-contract=off', '-frounding-math', '-fno-pie', '-w', '-I', REF + '/rt',
                             '-c', ref_c, '-o', o])
    objs.append(o)
    o = os.path.join(OUT, 'inflate.o')  # the rewrite: the port's flags
    run([bp.CC] + [f for f in bp.CFLAGS if f != '-w'] + ['-Wall', '-Wno-unused', '-Wno-missing-braces'] + bp.FORCE +
        ['-isystem', sysinc] + bp.INCLUDES + ['-c', os.path.join(bp.PORT, 'hasm', 'inflate.c'), '-o', o], cwd=bp.GAME)
    objs.append(o)
    for name in ('puff', 'inflate_test'):
        o = os.path.join(OUT, name + '.o')
        run([bp.CC] + bp.PLAT_HOST_FLAGS + ['-I', REF + '/rt', '-I', HERE, '-c', os.path.join(HERE, name + '.c'),
                                            '-o', o])
        objs.append(o)
    elf = os.path.join(OUT, 'inflate-test.elf')
    syms = {'D_8003BE90': 0x80E3BE90, 'gInflateFixedLitTable': 0x80E3BE94, 'gInflateFixedDistTable': 0x80E3C858}
    run([bp.CC] + bp.ARCH + ['-static', '-o', elf] + objs +
        ['-Wl,--defsym=%s=%#x' % (k, v) for k, v in syms.items()] + ['-lm'])
    print('built', os.path.relpath(elf, '/src'), '(%d recompiled routines)' % len(names))


main()
