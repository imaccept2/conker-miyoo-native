# GCC's uninitialized-use warnings for every game C file and port/hasm rewrite (tools/miyoo/uninit-scan.sh; list in port/build/uninit.txt).
import os, sys, subprocess, glob
from multiprocessing import Pool
sys.path.insert(0, '/src/port/tools')
import build_port as bp
bp.per_file_defines()
sysinc = bp.gcc_include()
def one(item):
    rel, src = item
    cmd = bp.compile_cmd(rel, sysinc, src, '/dev/null')
    cmd = [c for c in cmd[len(bp.F2I_CC):] if c != '-w'] + ['-Wuninitialized', '-Wmaybe-uninitialized']
    r = subprocess.run(cmd, cwd=bp.GAME, capture_output=True, text=True)
    return [l for l in r.stderr.splitlines() if 'uninitialized' in l]
items = [(n, os.path.join(bp.GAME, 'src', n + '.c')) for n in bp.c_sources()]
items += [(os.path.basename(p)[:-2], p) for p in sorted(glob.glob('/src/port/hasm/*.c'))]
with Pool(8) as p:
    res = p.map(one, items)
lines = sorted(set(l for r in res for l in r))
open('/src/port/build/uninit.txt', 'w').write('\n'.join(lines) + '\n')
print(len(items), 'files,', len(lines), 'warnings')
