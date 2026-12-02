"""Builds port/build/f2i/f2i-test.elf (tools/miyoo/f2i-test.sh runs it): f2i_cases.c compiled like game code (the
game's flags, through port/tools/f2i_rewrite.py), f2i_test.c with the reference runtime's flags and its recomp.h,
and the helpers port/platform/ido_cvt.c. Runs in the conker-miyoo-gcc image with the reference mounted at /ref."""
import os
import subprocess
import sys

sys.path.insert(0, '/src/port/tools')
import build_port as bp  # noqa: E402  (the port's compiler and flags)

HERE = '/src/port/tests/f2i'
RT = '/ref/port/rt'
OUT = '/src/port/build/f2i'


def run(cmd):
    r = subprocess.run(cmd)
    if r.returncode != 0:
        sys.exit('failed: ' + ' '.join(cmd))


os.makedirs(OUT, exist_ok=True)
cases = os.path.join(OUT, 'f2i_cases.o')
run(bp.F2I_CC + [bp.CC] + bp.CFLAGS + ['-c', os.path.join(HERE, 'f2i_cases.c'), '-o', cases])
print('rewritten in f2i_cases.c: ' + ', '.join(l.replace('\t', ' ') for l in open(cases + '.f2i').read().splitlines()))
test = os.path.join(OUT, 'f2i_test.o')
run([bp.CC] + bp.ARCH + ['-O2', '-fwrapv', '-ffp-contract=off', '-frounding-math', '-fno-strict-aliasing', '-w',
                         '-I', RT, '-c', os.path.join(HERE, 'f2i_test.c'), '-o', test])
helpers = os.path.join(OUT, 'ido_cvt.o')
run([bp.CC] + bp.ARCH + ['-c', os.path.join(bp.PORT, 'platform', 'ido_cvt.c'), '-o', helpers])
run([bp.CC] + bp.ARCH + ['-static', '-o', os.path.join(OUT, 'f2i-test.elf'), test, cases, helpers, '-lm'])
