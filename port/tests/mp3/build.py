#!/usr/bin/env python3
"""Builds the MP3 decoder test (port/tests/mp3/mp3_test.c) inside the conker-miyoo-gcc image; called by
tools/miyoo/mp3-test.sh with the repository at /src and the reference runtime's sources at /ref (read only).

  - ref_mp3.c: the recompiled original routines (func_151F8870..func_151F9BF0), cut out of the reference
    runtime's generated sources at build time (they come from the ROM: never committed);
  - the game's mp3decoder.c, compiled with the port's flags, twice: dec_n.o as is, dec_r.o with its mp3_* /
    gMp3* / D_800E0E2x symbols renamed R_* (the test's shims stand behind them);
  - port/hasm/mp3.c with the port's flags; the test driver with the port's host flags.
Everything goes to port/build/mp3test/ (git-ignored).
"""
import os
import re
import subprocess
import sys

sys.path.insert(0, '/src/port/tools')
import build_port as bp  # noqa: E402

OUT = '/src/port/build/mp3test'
REF = '/ref'
FIRST, LAST = 'func_151F8870', 'func_151F9BF0'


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
    out = os.path.join(OUT, 'ref_mp3.c')
    open(out, 'w').write('\n'.join(head + lines[a:end]) + '\n')
    return out, names


def main():
    os.makedirs(OUT, exist_ok=True)
    sysinc = bp.gcc_include()
    bp.per_file_defines()
    ref_c, names = extract_ref()
    objs = []
    # the recompiled originals: the reference runtime's flags (its Makefile.funcs, ARM)
    o = os.path.join(OUT, 'ref_mp3.o')
    run([bp.CC] + bp.ARCH + ['-O2', '-DNDEBUG', '-U_FORTIFY_SOURCE', '-D_FORTIFY_SOURCE=0', '-fno-strict-aliasing',
                             '-fwrapv', '-ffp-contract=off', '-frounding-math', '-fno-pie', '-w', '-I', REF + '/rt',
                             '-c', ref_c, '-o', o])
    objs.append(o)
    # the game's decoder and the rewrite: the port's flags
    dec = os.path.join(bp.GAME, 'src', 'game', 'Audio', 'Mp3Decoder', 'mp3decoder.c')
    dn = os.path.join(OUT, 'dec_n.o')
    run(bp.compile_cmd('game/Audio/Mp3Decoder/mp3decoder', sysinc, dec, dn), cwd=bp.GAME)
    syms = [l.split()[-1] for l in run([bp.CROSS + 'nm', dn]).splitlines() if len(l.split()) >= 2]
    ren = [s for s in syms if re.match(r'(mp3_|gMp3|D_800E0E2)', s)]
    dr = os.path.join(OUT, 'dec_r.o')
    run([bp.CROSS + 'objcopy'] + ['--redefine-sym=%s=R_%s' % (s, s) for s in ren] + [dn, dr])
    mo = os.path.join(OUT, 'mp3.o')
    cmd = [bp.CC] + [f for f in bp.CFLAGS if f != '-w'] + ['-Wall', '-Wno-unused', '-Wno-missing-braces'] + \
        bp.FORCE + ['-isystem', sysinc] + bp.INCLUDES + ['-c', os.path.join(bp.PORT, 'hasm', 'mp3.c'), '-o', mo]
    run(cmd, cwd=bp.GAME)
    to = os.path.join(OUT, 'mp3_test.o')
    run([bp.CC] + bp.PLAT_HOST_FLAGS + ['-I', REF + '/rt', '-c', os.path.join(bp.PORT, 'tests', 'mp3', 'mp3_test.c'),
                                        '-o', to])
    elf = os.path.join(OUT, 'mp3-test.elf')
    run([bp.CC] + bp.ARCH + ['-static', '-o', elf, to, dn, dr, mo, o, '-lm'])
    print('built', os.path.relpath(elf, '/src'), '(%d recompiled routines)' % len(names))


main()
