"""Compile jobs for the renderer (port/gfx): miyoo64's Majora's Mask front end and software rasteriser, patched for
Conker by patch_mm_gfx.py, with the Conker adapter (port/gfx/conker_gfx.inc.c) and its port services
(port/gfx/conker_port.c). Used by build_port.py.

The profile (PGO). port/gfx/pgo/<source>.gcda holds GCC's execution counts of one renderer
source, from a run of the instrumented build on the device, and <source>.sha1 the SHA-1 of that source as the
compiler saw it (preprocessed). tools/miyoo/pgo.sh makes both: one command. The normal build uses the profile
(-fprofile-use) for each source that is still the profiled one. A source that changed since is compiled exactly as
without a profile, and the build's "PGO:" line names it: GCC 8 would compile every changed or new function in it as
code that never runs (for size, not speed), without a word. PORT_PGO=0: no profile at all; PORT_PGO=gen: the
instrumented build (pgo.sh's).
GCC ties a static function's counts to its object's path, so the instrumented object and the object built with
the profile have one name (<source>.gen.o in port/build/gfx; pgo-mode.txt there says which of the two is on disk)."""
import glob
import hashlib
import os
import re
import shutil
import struct
import subprocess
import sys

# Two threads run the renderer (the drawing thread and the worker), so the counters are updated atomically.
PGO_GEN = ['-fprofile-generate', '-fprofile-update=atomic']
# -fprofile-correction: the counts are written while the other thread may still run, so a count can be one off
# its neighbours; -Wno-error=coverage-mismatch: a function that does not fit its counts is a warning, which cc_main
# answers by compiling the source without the profile. No flag here changes floating point: -ffp-contract=off
# stays, nothing reorders or fuses.
PGO_USE = ['-fprofile-use', '-fprofile-correction', '-Wno-error=coverage-mismatch']
STALE = re.compile(r'control flow of function \W*(\w+)\W* does not match')


def pgo_mode(port):
    mode = os.environ.get('PORT_PGO', '')
    if mode == 'gen':
        if os.environ.get('PORT_COVERAGE', '') not in ('', '0'):
            sys.exit('PORT_PGO=gen and PORT_COVERAGE=1 both wrap _exit: one at a time')
        return 'gen'
    d = os.path.join(port, 'gfx', 'pgo')
    if mode in ('0', 'off') or not os.path.isdir(d) or not any(f.endswith('.gcda') for f in os.listdir(d)):
        return 'off'
    return 'use'


def gcda_functions(path):
    """The number of functions with counts in a .gcda file (GCC's records: tag, length, data)."""
    data = open(path, 'rb').read()
    if data[:4] != b'adcg':
        return 0
    words = (data[7] - 65) * 10 + (data[6] - 48) < 12  # the version, 'A83*' backwards; lengths in bytes from GCC 12
    pos, n = 12, 0
    while pos + 8 <= len(data):
        tag, length = struct.unpack_from('<II', data, pos)
        if tag == 0 and length == 0:
            break
        if tag == 0x01000000 and length:
            n += 1
        pos += 8 + (length * 4 if words else length)
    return n


def cc_main(argv):
    """python3 gfx_build.py cc gen|use <port/gfx/pgo> <compile command>: one renderer source in a profile build.
    gen: writes <object>.sha1 (the preprocessed source's SHA-1) and compiles. use: compiles with the profile if the
    SHA-1 is the profiled one and GCC finds every function to fit its counts, else exactly as without a profile;
    <object>.txt says which ("used", or why not)."""
    mode, pgo_dir, cmd = argv[0], argv[1], argv[2:]
    src, obj = cmd[cmd.index('-c') + 1], cmd[cmd.index('-o') + 1]
    plain = [a for a in cmd if a not in PGO_GEN + PGO_USE]
    pre = plain + ['-P']
    pre[pre.index('-c')] = '-E'
    pre[pre.index('-o') + 1] = '-'
    r = subprocess.run(pre, capture_output=True)
    if r.returncode != 0:
        sys.stderr.write(r.stderr.decode(errors='replace'))
        return r.returncode
    digest = hashlib.sha1(r.stdout).hexdigest()
    if mode == 'gen':
        open(obj[:-2] + '.sha1', 'w').write(digest + '\n')
        return subprocess.run(cmd).returncode
    want = os.path.join(pgo_dir, os.path.basename(src)[:-2] + '.sha1')
    note = 'the source changed'
    if os.path.exists(want) and open(want).read().strip() == digest:
        r = subprocess.run([a for a in cmd if a != '-w'], capture_output=True, text=True, errors='replace')
        if r.returncode != 0:
            sys.stderr.write(r.stderr)
            return r.returncode
        stale = sorted(set(STALE.findall(r.stderr)))
        note = 'functions do not fit: ' + ' '.join(stale) if stale else 'used'
    if note != 'used':
        r = subprocess.run(plain)
        if r.returncode != 0:
            return r.returncode
    open(obj[:-2] + '.txt', 'w').write(note + '\n')
    return 0


def pgo_link(port, out):
    """Prints the build's one line about the profile; returns the link's extra flags (the instrumented build's)."""
    mode = pgo_mode(port)
    if mode == 'gen':
        print('PGO: the instrumented build (it writes the counts when it ends; tools/miyoo/pgo.sh)')
        return ['-fprofile-generate', '-Wl,--wrap=_exit']
    if mode == 'off':
        print('PGO: no profile used (none in port/gfx/pgo, or PORT_PGO=0)')
        return []
    stems = [os.path.basename(s)[:-2] for s in sources(port, out)]
    used, funcs, why = [], 0, []
    for s in stems:
        note = os.path.join(out, 'gfx', s + '.gen.txt')
        note = open(note).read().strip() if os.path.exists(note) else 'no profile'
        if note == 'used':
            used.append(s)
            funcs += gcda_functions(os.path.join(port, 'gfx', 'pgo', s + '.gcda'))
        else:
            why.append(f'{s} ({note})')
    print(f'PGO: profile used by {len(used)} of {len(stems)} renderer objects ({funcs} functions)' +
          ('; built without it: ' + ', '.join(why) + '; tools/miyoo/pgo.sh makes a new profile' if why else ''))
    return []


def sources(port, out):
    g = os.path.join(port, 'gfx')
    return [os.path.join(out, 'gen', 'gfx', 'gfx_pc.c'), os.path.join(g, 'vanilla', 'gfx_soft.c'),
            os.path.join(g, 'vanilla', 'gfx_cc.c'), os.path.join(g, 'vanilla', 'miyoo_worker.c'),
            os.path.join(g, 'vanilla', 'gfx_prof.c'), os.path.join(g, 'conker_port.c'),
            os.path.join(g, 'vanilla', 'miyoo_clock.c')]  # the CPU clock


def jobs(cc, arch, common, port, out):
    g = os.path.join(port, 'gfx')
    gen = os.path.join(out, 'gen', 'gfx')
    os.makedirs(gen, exist_ok=True)
    gen_pc = os.path.join(gen, 'gfx_pc.c')
    src_pc = os.path.join(g, 'vanilla', 'gfx_pc.c')
    patcher = os.path.join(port, 'tools', 'patch_mm_gfx.py')
    if (not os.path.exists(gen_pc) or os.path.getmtime(gen_pc) < os.path.getmtime(src_pc)
            or os.path.getmtime(gen_pc) < os.path.getmtime(patcher)):
        subprocess.run(['python3', patcher, src_pc, gen_pc], check=True)
    flags = [cc] + arch + ['-O3', '-g', '-funwind-tables', '-fno-pie', '-fno-math-errno', '-ffp-contract=off',
                           '-std=gnu11', '-fno-strict-aliasing', '-fwrapv', '-fno-common', '-fsigned-char', '-w',
                           '-D_GNU_SOURCE', '-DTARGET_HANDHELD=1', '-DHANDHELD=1', '-DTARGET_MIYOO=1', '-DMIYOO=1',
                           '-DF3DEX_GBI_2', '-DF3DEX_GBI_PL', '-DGBI_DOWHILE', '-D_LANGUAGE_C',
                           '-include', os.path.join(g, 'stub', 'conker_compat.h'),
                           '-I', g, '-I', os.path.join(g, 'stub'), '-I', os.path.join(g, 'vanilla'),
                           '-I', os.path.join(port, 'platform')]
    out_dir = os.path.join(out, 'gfx')
    os.makedirs(out_dir, exist_ok=True)
    mode = pgo_mode(port)
    pgo = os.path.join(g, 'pgo')
    me = os.path.abspath(__file__)
    if mode != 'off':  # the instrumented objects and the ones built with the profile share their names
        stamp = os.path.join(out_dir, 'pgo-mode.txt')
        if not os.path.exists(stamp) or open(stamp).read() != mode:
            for f in glob.glob(os.path.join(out_dir, '*.gen.o')):
                os.remove(f)
            open(stamp, 'w').write(mode)
    result = []
    for src in sources(port, out):
        stem = os.path.basename(src)[:-2]
        cmd, obj = flags, os.path.join(out_dir, stem + '.o')
        prof = os.path.join(pgo, stem + '.gcda')
        if mode == 'gen':  # the counts go to <the object's name>.gcda (GCOV_PREFIX moves them on the device)
            cmd, obj = [sys.executable, me, 'cc', 'gen', pgo] + flags + PGO_GEN, os.path.join(out_dir, stem + '.gen.o')
        elif mode == 'use' and os.path.exists(prof):
            # GCC reads <the object's name>.gcda: a copy of the committed file; a new profile means a new object
            obj = os.path.join(out_dir, stem + '.gen.o')
            local = obj[:-2] + '.gcda'
            if not os.path.exists(local) or open(local, 'rb').read() != open(prof, 'rb').read():
                shutil.copyfile(prof, local)
                if os.path.exists(obj):
                    os.remove(obj)
            cmd = [sys.executable, me, 'cc', 'use', pgo] + flags + PGO_USE
        deps_newer = max(os.path.getmtime(os.path.join(g, 'conker_gfx.inc.c')), os.path.getmtime(src),
                         os.path.getmtime(me))
        if os.path.exists(obj) and os.path.getmtime(obj) < deps_newer:
            os.remove(obj)
        result.append((cmd + ['-c', src, '-o', obj], src, obj, port, 'gfx/' + os.path.basename(src)))
    if mode == 'gen':  # the instrumented build's own file: the counts written at _exit
        src = os.path.join(pgo, 'pgo_dump.c')
        obj = os.path.join(out_dir, 'pgo_dump.gen.o')
        result.append((flags + ['-c', src, '-o', obj], src, obj, port, 'gfx/pgo_dump.c'))
    return result


if __name__ == '__main__':
    sys.exit(cc_main(sys.argv[2:]) if sys.argv[1:2] == ['cc'] else 2)
