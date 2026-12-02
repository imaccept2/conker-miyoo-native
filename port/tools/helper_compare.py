#!/usr/bin/env python3
"""Checks for the sound helper (port/miyoo/conker-audio.c) and its stand-in files (raw stereo 16-bit frames, with
PATH.gaps listing each run of silence the helper wrote: "<frame offset> <frames>" a line).

    helper_compare.py OUT STREAM [--exact]   OUT minus its silence equals STREAM (a WAV file, e.g. the game's
                                             PORT_AUDIO_OUT, or another stand-in file, also minus its silence), or
                                             a prefix of it (--exact: the whole of it). Samples still in the game's
                                             ring when it exits are never written, so a prefix is expected there.
    helper_compare.py OUT STREAM --resample IN OUT_RATE
                                             the same, STREAM first resampled from IN to OUT_RATE Hz exactly as the
                                             helper does (linear, 16.16; run the helper with --no-declick)
    helper_compare.py --tone HZ RATE OUT     OUT is the helper's test tone: HZ on both sides for 2 s, then the left
                                             only, then the right only, in turn.
Exit status 0 when the check passes."""
import array
import os
import sys


def stream(path):
    """The samples of a WAV file (its data chunk) or of a stand-in file minus the silence the helper listed."""
    data = open(path, 'rb').read()
    if data[:4] == b'RIFF' and data[8:12] == b'WAVE':
        size = int.from_bytes(data[40:44], 'little')
        return data[44:44 + size], 0, 0
    gaps = []
    if os.path.exists(path + '.gaps'):
        gaps = [tuple(int(v) for v in line.split()) for line in open(path + '.gaps') if line.strip()]
    pieces, pos = [], 0
    for off, n in gaps:
        o = off * 4
        if o < pos or data[o:o + n * 4] != bytes(n * 4):
            sys.exit(f'{path}: silence run at frame {off} ({n} frames) is not silent or out of order')
        pieces.append(data[pos:o])
        pos = o + n * 4
    pieces.append(data[pos:])
    return b''.join(pieces), len(gaps), sum(n for _, n in gaps)


def resample(data, rate_in, rate_out):
    """conker-audio.c's ring_push over the whole stream at once (it carries its state across blocks, so the blocks
    do not matter): phase is the 16.16 position of the next output frame after prev, the frame before s[0]."""
    s = array.array('h')
    s.frombytes(data[:len(data) // 4 * 4])
    n = len(s) // 2
    step = (rate_in << 16) // rate_out
    out = array.array('h')
    phase, pl, pr = 0x10000, 0, 0
    k = phase >> 16
    while k < n:
        f = phase & 0xFFFF
        l0, r0 = (s[2 * k - 2], s[2 * k - 1]) if k else (pl, pr)
        out.append(l0 + (((s[2 * k] - l0) * f) >> 16))
        out.append(r0 + (((s[2 * k + 1] - r0) * f) >> 16))
        phase += step
        k = phase >> 16
    return out.tobytes()


def compare(out, ref, exact, rates=None):
    got, runs, quiet = stream(out)
    want, _, _ = stream(ref)
    if rates:
        want = resample(want, *rates)
    print(f'{out}: {len(got) // 4} frames of the stream, {runs} silence runs ({quiet} frames) left out; '
          f'{ref}: {len(want) // 4} frames')
    n = min(len(got), len(want))
    if got[:n] != want[:n]:
        i = next(k for k in range(0, n, 4) if got[k:k + 4] != want[k:k + 4])
        rate = rates[1] if rates else 22050
        print(f'DIFFERENT from frame {i // 4} ({i / 4 / rate:.2f} s at {rate} Hz)')
        return 1
    if len(got) > len(want) or (exact and len(got) != len(want)):
        print(f'DIFFERENT length: {len(got) // 4} frames against {len(want) // 4}')
        return 1
    print(f'identical over all {n // 4} frames' + ('' if n == len(want) else
          f' (the stream has {(len(want) - n) // 4} more at the end: not written before the exit)'))
    return 0


def tone(hz, rate, out):
    got, runs, quiet = stream(out)
    s = array.array('h')
    s.frombytes(got[:len(got) // 4 * 4])
    left, right = s[0::2], s[1::2]
    seg, ok = 2 * rate, True
    for i in range(len(left) // seg):
        part = i % 3
        lo, hi = i * seg, (i + 1) * seg
        lp = max(abs(v) for v in left[lo:hi])
        rp = max(abs(v) for v in right[lo:hi])
        ch = left if part != 2 else right
        cross = sum(1 for k in range(lo + 1, hi) if (ch[k - 1] < 0) != (ch[k] < 0))
        f = cross / 2 / 2.0
        want_l, want_r = part != 2, part != 1
        good = (lp > 5000) == want_l and (rp > 5000) == want_r and abs(f - hz) < 2
        ok &= good
        print(f'  {2 * i}-{2 * i + 2} s: left peak {lp}, right peak {rp}, {f:.1f} Hz {"ok" if good else "WRONG"}')
    print(f'{out}: {len(left)} frames, {runs} silence runs ({quiet} frames) left out: tone {"OK" if ok else "WRONG"}')
    return 0 if ok and len(left) >= seg * 3 else 1


if __name__ == '__main__':
    a = sys.argv[1:]
    if a and a[0] == '--tone':
        sys.exit(tone(float(a[1]), int(a[2]), a[3]))
    if len(a) < 2:
        sys.exit(__doc__)
    r = a.index('--resample') if '--resample' in a else -1
    sys.exit(compare(a[0], a[1], '--exact' in a, (int(a[r + 1]), int(a[r + 2])) if r >= 0 else None))
