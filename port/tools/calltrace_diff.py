#!/usr/bin/env python3
"""calltrace_diff.py <native calltrace.txt> <reference calltrace.txt> [options]

Compares the call traces of the hand-written routines (PORT_CALLTRACE on the native port, RT_CALLTRACE on the
reference runtime; port/platform/calltrace_fns.h says what a line holds). The calls at nesting depth 0 (called by
game code) are aligned per frame and routine: the k-th call of a routine in a frame on one side is compared with the
k-th on the other. Prints per routine the calls on each side, how many pairs are identical, and the first differing
call with both sides' fields; nested calls (a traced routine called by another one) are counted apart, since the
port's rewrites call their own helpers directly and the reference goes through the N64 entry points.

Pointers that are not in the heap (@<hex>) are named from each side's symbols (the port's ELF, the N64 ELF) before
comparing. A region's hash covers its raw tokens, so a region holding such pointers can differ in hash only: with a
trace made with "full" (PORT_CALLTRACE=a,b,full) the values themselves are compared. math_random and
math_randomFloat log their caller's return address, compared by function name only.

  --frames a,b        only frames a..b (e.g. up to the last frame both runs reached)
  --native-elf PATH   default port/build/conker-port.elf
  --n64-elf PATH      default conker/build/conker.us.elf
  --show N            print the first N differing calls and the first N suspects (default 1)
  --per-routine       also each routine's first difference and first suspect
"""
import argparse
import os
import re
import struct
import sys
from collections import OrderedDict, defaultdict

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..')


def elf_symbols(path):
    """(address, name) of the defined function and data symbols of a 32-bit ELF, sorted."""
    if not os.path.exists(path):
        return []
    data = open(path, 'rb').read()
    end = '<' if data[5] == 1 else '>'
    shoff, = struct.unpack_from(end + 'I', data, 0x20)
    shentsize, shnum = struct.unpack_from(end + 'HH', data, 0x2E)
    secs = [struct.unpack_from(end + 'IIIIIIIIII', data, shoff + i * shentsize) for i in range(shnum)]
    out = []
    for s in secs:
        if s[1] != 2:
            continue
        st = secs[s[6]]
        for off in range(s[4], s[4] + s[5], 16):
            no, val, size, info, other, shn = struct.unpack_from(end + 'IIIBBH', data, off)
            if shn == 0 or (info & 0xF) not in (0, 1, 2) or not val:
                continue
            name = data[st[4] + no:data.index(b'\0', st[4] + no)].decode(errors='replace')
            if name and not name.startswith(('$', '.L')) and '.' not in name:
                out.append((val, name))
    out.sort()
    return out


class Symbolizer:
    def __init__(self, syms):
        self.addrs = [a for a, _ in syms]
        self.names = [n for _, n in syms]

    def name(self, addr):
        import bisect
        i = bisect.bisect_right(self.addrs, addr) - 1
        if i < 0 or addr - self.addrs[i] > 0x10000:
            return '?'
        off = addr - self.addrs[i]
        return self.names[i] + (f'+{off:x}' if off else '')


def f32(tok):
    """f<hex> -> a readable float"""
    try:
        v = struct.unpack('>f', bytes.fromhex(tok[1:]))[0]
        return f'{v:.9g}'
    except (ValueError, struct.error):
        return tok


def parse(path, sym, lo, hi):
    """[(frame, depth, fn, OrderedDict field -> (summary, values or None))]"""
    rx = re.compile(r'@([0-9a-f]+)')

    def norm(s):
        return rx.sub(lambda m: '@' + sym.name(int(m.group(1), 16)), s)

    calls = []
    for line in open(path, errors='replace'):
        parts = line.split()
        if len(parts) < 3:
            continue
        frame, depth, fn = int(parts[0]), int(parts[1]), parts[2]
        if frame < lo or frame > hi:
            continue
        fields = OrderedDict()
        for p in parts[3:]:
            if '=' not in p:
                continue
            left, right = p.rsplit('=', 1) if ':' in p.split('=', 1)[0] else p.split('=', 1)
            name, vals = (left.split(':', 1) + [None])[:2]
            if vals is not None:
                vals = norm(vals).split(',')
                fields[name] = (right, vals)
            elif name == 'a' and fn.startswith('math_random'):
                # the caller's return address: the function only (the offsets are the two compilers')
                fields[name] = (re.sub(r'\+[0-9a-f]+$', '', norm(right)), None)
            elif name == 'a':
                fields[name] = (norm(right), None)
            else:
                fields[name] = (norm(right), None)
        calls.append((frame, depth, fn, fields))
    return calls


def differs(fa, fb):
    """The names of the fields that differ (a region compares by its values when both sides have them)."""
    out = []
    for k in list(fa.keys()) + [k for k in fb.keys() if k not in fa]:
        a, b = fa.get(k), fb.get(k)
        if a is None or b is None:
            out.append(k)
        elif a[1] is not None and b[1] is not None:
            if a[1] != b[1]:
                out.append(k)
        elif a[0] != b[0]:
            out.append(k)
    return out


def show_value(v):
    summary, vals = v
    if vals is None:
        toks = summary.split(',')
        return ','.join(f32(t) if re.fullmatch(r'f[0-9a-f]{8}', t) else t for t in toks)
    return summary


def show_region_diff(a, b):
    va, vb = a[1], b[1]
    if va is None or vb is None:
        return '(hash only: trace with ",full" to see the values)'
    for i, (x, y) in enumerate(zip(va, vb)):
        if x != y:
            ctx_a = ','.join(f32(t) if t.startswith('f') else t for t in va[max(0, i - 2):i + 6])
            ctx_b = ','.join(f32(t) if t.startswith('f') else t for t in vb[max(0, i - 2):i + 6])
            return f'first difference at value {i}: native [{ctx_a}] reference [{ctx_b}]'
    return f'lengths {len(va)} / {len(vb)}'


def print_call(label, frame, fn, fa, fb):
    d = differs(fa, fb)
    print(f'{label}: frame {frame} {fn}: fields differing: {" ".join(d)}')
    for k in list(fa.keys()) + [k for k in fb.keys() if k not in fa]:
        a, b = fa.get(k), fb.get(k)
        mark = '*' if k in d else ' '
        sa = show_value(a) if a else '(none)'
        sb = show_value(b) if b else '(none)'
        if sa == sb and k not in d:
            print(f'   {mark} {k:12} {sa}')
        else:
            print(f'   {mark} {k:12} native    {sa}')
            print(f'   {"":14} reference {sb}')
            if a and b and (a[1] is not None or '#' in a[0]):
                print(f'   {"":14} {show_region_diff(a, b)}')


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('native')
    ap.add_argument('reference')
    ap.add_argument('--frames')
    ap.add_argument('--native-elf', default=os.path.join(ROOT, 'port', 'build', 'conker-port.elf'))
    ap.add_argument('--n64-elf', default=os.path.join(ROOT, 'conker', 'build', 'conker.us.elf'))
    ap.add_argument('--show', type=int, default=1)
    ap.add_argument('--per-routine', action='store_true')
    args = ap.parse_args()
    lo, hi = (int(x) for x in args.frames.split(',')) if args.frames else (0, 1 << 30)
    nat = parse(args.native, Symbolizer(elf_symbols(args.native_elf)), lo, hi)
    ref = parse(args.reference, Symbolizer(elf_symbols(args.n64_elf)), lo, hi)

    def top(calls):
        per = defaultdict(list)  # (frame, fn) -> calls in order
        nested = defaultdict(int)
        inner = defaultdict(list)  # (frame, fn, depth) -> nested calls in order
        for frame, depth, fn, fields in calls:
            if depth == 0:
                per[(frame, fn)].append(fields)
            else:
                nested[fn] += 1
                inner[(frame, fn, depth)].append(fields)
        return per, nested, inner

    pn, nn, inn = top(nat)
    pr, nr, inr = top(ref)
    # nested calls: compared where both sides made as many of them at that depth in that frame
    nested_cmp = defaultdict(lambda: [0, 0])  # fn -> pairs, identical
    for key in set(inn) & set(inr):
        if len(inn[key]) == len(inr[key]):
            for fa, fb in zip(inn[key], inr[key]):
                nested_cmp[key[1]][0] += 1
                nested_cmp[key[1]][1] += not differs(fa, fb)
    fns = sorted({k[1] for k in pn} | {k[1] for k in pr} | set(nn) | set(nr))
    # per routine: native calls, reference calls, pairs, identical pairs, pairs with the same inputs, of those identical
    stats = {fn: [0, 0, 0, 0, 0, 0] for fn in fns}
    first_by_fn, suspect_by_fn = {}, {}
    diffs, suspects = [], []
    frames = sorted({k[0] for k in pn} | {k[0] for k in pr})
    seq_diff = None
    for frame in frames:
        for fn in fns:
            a, b = pn.get((frame, fn), []), pr.get((frame, fn), [])
            s = stats[fn]
            s[0] += len(a)
            s[1] += len(b)
            for k, (fa, fb) in enumerate(zip(a, b)):
                s[2] += 1
                d = differs(fa, fb)
                same_in = not [f for f in d if f == 'a' or f.startswith('i.')]
                s[4] += same_in
                if not d:
                    s[3] += 1
                    s[5] += 1
                    continue
                diffs.append((frame, fn, k, fa, fb))
                first_by_fn.setdefault(fn, (frame, k, fa, fb))
                if same_in:
                    suspects.append((frame, fn, k, fa, fb))
                    suspect_by_fn.setdefault(fn, (frame, k, fa, fb))
            if len(a) != len(b) and seq_diff is None:
                seq_diff = (frame, fn, len(a), len(b))
    print(f'frames {frames[0] if frames else "-"}..{frames[-1] if frames else "-"}: native {len(nat)} lines, '
          f'reference {len(ref)} lines (depth 0 compared; inputs: the arguments and what they point to)')
    print(f'{"routine":34} {"native":>7} {"ref":>7} {"pairs":>7} {"same":>7} {"same in":>8} {"-> out":>7}'
          f'   nested: native/ref, pairs/same')
    for fn in fns:
        n, r, p, same, si, so = stats[fn]
        nc = nested_cmp.get(fn, [0, 0])
        print(f'{fn:34} {n:7} {r:7} {p:7} {same:7} {si:8} {so:7}   {nn.get(fn, 0)}/{nr.get(fn, 0)}, {nc[0]}/{nc[1]}')
    tot = [sum(stats[f][i] for f in fns) for i in range(6)]
    print(f'{"all":34} {tot[0]:7} {tot[1]:7} {tot[2]:7} {tot[3]:7} {tot[4]:8} {tot[5]:7}')
    print('(same in: the pairs whose inputs agree; -> out: of those, the ones whose outputs agree too. Same inputs and '
          'other outputs is a suspect: the rewrite, or state the inputs do not cover. Nested pairs: where both sides '
          'made as many calls at that depth in the frame)')
    if seq_diff:
        print(f'first frame where the call counts differ: frame {seq_diff[0]} {seq_diff[1]}: native {seq_diff[2]}, '
              f'reference {seq_diff[3]}')
    diffs.sort(key=lambda d: (d[0], d[2]))
    suspects.sort(key=lambda d: (d[0], d[2]))
    for i, (frame, fn, k, fa, fb) in enumerate(diffs[:args.show]):
        print()
        print_call('first differing call' if i == 0 else f'differing call {i + 1}', frame, f'{fn} (call {k + 1})',
                   fa, fb)
    for i, (frame, fn, k, fa, fb) in enumerate(suspects[:args.show]):
        print()
        print_call('first call with the same inputs and other outputs' if i == 0 else f'suspect {i + 1}', frame,
                   f'{fn} (call {k + 1})', fa, fb)
    if args.per_routine:
        for fn in fns:
            for label, table in (('first difference', first_by_fn), ('first suspect', suspect_by_fn)):
                if fn in table:
                    frame, k, fa, fb = table[fn]
                    print()
                    print_call(f'{label} of {fn}', frame, f'{fn} (call {k + 1})', fa, fb)
    return 1 if diffs or seq_diff else 0


if __name__ == '__main__':
    sys.exit(main())
