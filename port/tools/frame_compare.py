#!/usr/bin/env python3
"""frame_compare.py <native.ppm> <reference.ppm> [side-by-side.png] -- how far two frame pictures differ:
identical pixels, pixels differing by more than 8 in any channel, mean absolute difference. With a PNG path,
also writes native | reference | difference (amplified) side by side."""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import importlib.util
spec = importlib.util.spec_from_file_location('ppm_png', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'ppm_png.py'))

def read_ppm(path):
    d = open(path, 'rb').read()
    parts, pos = [], 0
    while len(parts) < 4:
        while d[pos:pos + 1].isspace(): pos += 1
        if d[pos:pos + 1] == b'#':
            pos = d.index(b'\n', pos) + 1; continue
        end = pos
        while not d[end:end + 1].isspace(): end += 1
        parts.append(d[pos:end]); pos = end
    w, h = int(parts[1]), int(parts[2])
    return w, h, d[pos + 1:pos + 1 + w * h * 3]

def write_png(path, w, h, rgb):
    import struct, zlib
    raw = b''.join(b'\0' + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))
    def chunk(t, b): return struct.pack('>I', len(b)) + t + b + struct.pack('>I', zlib.crc32(t + b) & 0xffffffff)
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
                           chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))

def main():
    w1, h1, a = read_ppm(sys.argv[1])
    w2, h2, b = read_ppm(sys.argv[2])
    if (w1, h1) != (w2, h2):
        print(f'different sizes: {w1}x{h1} vs {w2}x{h2}'); return 2
    n = w1 * h1
    same = big = 0
    total = 0
    diff = bytearray(n * 3)
    for i in range(n):
        d = max(abs(a[3*i+k] - b[3*i+k]) for k in range(3))
        total += sum(abs(a[3*i+k] - b[3*i+k]) for k in range(3))
        if d == 0: same += 1
        if d > 8: big += 1
        v = min(255, d * 8)
        diff[3*i:3*i+3] = bytes((v, v, v))
    print(f'{same / n * 100:.2f}% identical, {big / n * 100:.2f}% differ by more than 8, mean abs difference {total / (3 * n):.2f}')
    if len(sys.argv) > 3:
        W = w1 * 3
        out = bytearray(W * h1 * 3)
        for y in range(h1):
            for k, src in enumerate((a, b, diff)):
                out[(y * W + k * w1) * 3:(y * W + (k + 1) * w1) * 3] = src[y * w1 * 3:(y + 1) * w1 * 3]
        write_png(sys.argv[3], W, h1, bytes(out))
    return 0 if same == n else 1

sys.exit(main())
