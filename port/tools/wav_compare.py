#!/usr/bin/env python3
"""wav_compare.py <native.wav> <reference.wav> -- compare two sample streams (PORT_AUDIO_OUT, the reference's RT_WAV).

Both are 16-bit stereo WAV files with a 44-byte header. Prints whether they are identical; otherwise the first and
last differing frame (with its time and retrace, 60 a second), the samples there, the largest difference and the
first runs of differing frames. Exit status 0 when identical.
"""
import struct, sys
from array import array


def load(path):
    data = open(path, 'rb').read()
    samples = array('h')
    samples.frombytes(data[44:44 + (len(data) - 44) // 2 * 2])
    return data[:44], samples


def main():
    ha, a = load(sys.argv[1])
    hb, b = load(sys.argv[2])
    rate = struct.unpack('<I', ha[24:28])[0] or 1
    n = min(len(a), len(b)) // 2
    diff = [i for i in range(n) if a[2 * i] != b[2 * i] or a[2 * i + 1] != b[2 * i + 1]]
    print('frames %d and %d, %d Hz and %d Hz, headers %s' % (len(a) // 2, len(b) // 2, rate,
          struct.unpack('<I', hb[24:28])[0], 'equal' if ha == hb else 'differ'))
    if not diff and len(a) == len(b) and ha == hb:
        print('IDENTICAL (%d bytes of samples)' % (2 * len(a)))
        return 0
    if not diff:
        print('the common part is identical; lengths or headers differ')
        return 1
    f = diff[0]
    print('%d frames differ; first at frame %d (%.3f s, retrace %d), last at %d (%.3f s)' % (
        len(diff), f, f / rate, f * 60 // rate, diff[-1], diff[-1] / rate))
    print('  native   ', list(a[2 * f:2 * f + 12]))
    print('  reference', list(b[2 * f:2 * f + 12]))
    print('largest difference', max(max(abs(a[2 * i] - b[2 * i]), abs(a[2 * i + 1] - b[2 * i + 1])) for i in diff))
    runs, start, prev = [], diff[0], diff[0]
    for i in diff[1:]:
        if i != prev + 1:
            runs.append((start, prev))
            start = i
        prev = i
    runs.append((start, prev))
    print('%d runs; first: %s' % (len(runs), ', '.join('%.3f s (%d frames)' % (s / rate, e - s + 1) for s, e in runs[:8])))
    return 1


if __name__ == '__main__':
    sys.exit(main())
