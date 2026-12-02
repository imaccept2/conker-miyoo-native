#!/usr/bin/env python3
"""Symbolise a PORT_PROF sample file (port/gfx/vanilla/gfx_prof.c) with the unstripped ELF it came from.

  prof_report.py <prof.bin> <conker-port.elf> [--frames a-b] [--top N] [--lines FUNC] [--callers FUNC]

Per thread (the thread with the most samples first; the main thread's id is the process id that the run log's
[prof] line prints): the top functions by % of that thread's samples and of all samples. --lines FUNC: the hottest
source lines in FUNC (addr2line); --callers FUNC: who called FUNC (the interrupted LR, right for leaf functions).
The symbol tables come from the conker-miyoo-gcc image (nm, addr2line) and are cached next to the ELF."""
import argparse
import bisect
import collections
import os
import struct
import subprocess

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def tool(args, stdin=None):
    cmd = ['docker', 'run', '--rm', '-i', '--platform', 'linux/amd64', '--network', 'none', '-v', ROOT + ':/src',
           '-w', '/src', 'conker-miyoo-gcc'] + args
    return subprocess.run(cmd, input=stdin, capture_output=True, text=True, check=True).stdout


def rel(p):
    return os.path.relpath(os.path.abspath(p), ROOT)


def symbols(elf):
    cache = elf + '.nm'
    if not os.path.exists(cache) or os.path.getmtime(cache) < os.path.getmtime(elf):
        with open(cache, 'w') as f:
            f.write(tool(['arm-linux-gnueabihf-nm', '-n', '--defined-only', rel(elf)]))
    addrs, names = [], []
    for line in open(cache):
        p = line.split()
        if len(p) == 3 and p[1] in 'tTwW' and not p[2].startswith('$'):
            addrs.append(int(p[0], 16)); names.append(p[2])
    return addrs, names


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('prof'); ap.add_argument('elf')
    ap.add_argument('--frames', default=None); ap.add_argument('--top', type=int, default=20)
    ap.add_argument('--lines', default=None); ap.add_argument('--callers', default=None)
    ap.add_argument('--threads', type=int, default=3)
    a = ap.parse_args()
    lo, hi = 0, 1 << 32
    if a.frames:
        x, _, y = a.frames.partition('-'); lo, hi = int(x), int(y or x)
    data = open(a.prof, 'rb').read()
    samples = [s for s in struct.iter_unpack('<4I', data) if lo <= s[0] <= hi]
    addrs, names = symbols(a.elf)

    def fn(pc):
        i = bisect.bisect_right(addrs, pc) - 1
        return names[i] if i >= 0 else '?'

    total = len(samples)
    if not total:
        print('no samples'); return
    by_tid = collections.Counter(s[1] for s in samples)
    frames = sorted(set(s[0] for s in samples))
    print(f'{total} samples, frames {frames[0]}-{frames[-1]} ({len(frames)} frames); threads: ' +
          ', '.join(f'{t} {n * 100.0 / total:.1f}%' for t, n in by_tid.most_common(6)))
    if a.lines or a.callers:
        want = a.lines or a.callers
        pcs = collections.Counter((s[2] if a.lines else s[3]) for s in samples if fn(s[2]) == want)
        n = sum(pcs.values())
        if a.callers:
            c = collections.Counter()
            for pc, k in pcs.items(): c[fn(pc)] += k
            for f, k in c.most_common(a.top): print(f'{k * 100.0 / n:6.1f}%  {f}')
            return
        keys = list(pcs)
        out = tool(['arm-linux-gnueabihf-addr2line', '-e', rel(a.elf)], '\n'.join(f'{k:x}' for k in keys) + '\n').split('\n')
        c = collections.Counter()
        for k, line in zip(keys, out): c[os.path.basename(line.split(' ')[0])] += pcs[k]
        print(f'{want}: {n} samples ({n * 100.0 / total:.1f}% of all)')
        for l, k in c.most_common(a.top): print(f'{k * 100.0 / n:6.1f}%  {l}')
        return
    for tid, tn in by_tid.most_common(a.threads):
        c = collections.Counter(fn(s[2]) for s in samples if s[1] == tid)
        print(f'-- thread {tid}: {tn} samples ({tn * 100.0 / total:.1f}% of all)')
        for f, k in c.most_common(a.top):
            print(f'{k * 100.0 / tn:6.1f}% {k * 100.0 / total:6.1f}%  {f}')


if __name__ == '__main__':
    main()
