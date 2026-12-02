#!/usr/bin/env python3
"""Compare the RDP's images in RAM: the native port's (from a PORT_RAMDUMP file) against ares's (ares_gdb_dump.py).

    rdp_image_compare.py depth <a> <b>          two depth images: decoded depth, cleared pixels, differences
    rdp_image_compare.py ppm <image> <out.ppm>  an RGBA5551 image as a picture (also a depth image, as grey)

An image is a file of 292x216 big-endian halfwords (ares_gdb_dump.py's z_/fb_ files), or <ramdump>@<hex address>
for a native RAM dump (8 MB from 0x80000000), or <ramdump>@<hex address of a pointer>* to follow a pointer
(e.g. ram_01200.bin@800be9c4* for gZBuffer). The depth format is the RDP's: 3-bit exponent, 11-bit mantissa, 2 bits
of dz, decoded with the game's gZDecodeTable (game/Camera/ZRowCopy/zrowcopy.c) into its depth units (0..0x7FFF).
Only the 288 columns from column 2 are compared (the picture; the game clears depth there).
"""
import struct
import sys

W, H, X0, VW = 292, 216, 2, 288
ZDEC = [(6, 0x00000), (5, 0x20000), (4, 0x30000), (3, 0x38000), (2, 0x3C000), (1, 0x3E000), (0, 0x3F000), (0, 0x3F800)]


def load(spec):
    if '@' in spec:
        path, addr = spec.split('@')
        ram = open(path, 'rb').read()
        follow = addr.endswith('*')
        a = int(addr.rstrip('*'), 16) & 0x7FFFFF
        if follow:
            a = struct.unpack('<I', ram[a:a + 4])[0] & 0x7FFFFF  # a native word: little-endian
        data = ram[a:a + W * H * 2]
    else:
        data = open(spec, 'rb').read()[:W * H * 2]
    return struct.unpack('>%dH' % (W * H), data)


def zdec(v):
    s, b = ZDEC[v >> 13]
    return (b + (((v >> 2) & 0x7FF) << s)) >> 3


def depth(a, b):
    pa, pb = load(a), load(b)
    n = both_clear = only_a = only_b = 0
    diffs = []
    for y in range(H):
        for x in range(X0, X0 + VW):
            va, vb = pa[y * W + x], pb[y * W + x]
            n += 1
            ca, cb = va == 0xFFFC, vb == 0xFFFC
            if ca and cb:
                both_clear += 1
            elif ca:
                only_a += 1
            elif cb:
                only_b += 1
            else:
                diffs.append(abs(zdec(va) - zdec(vb)))
    diffs.sort()
    print('pixels %d: both cleared %.1f%%, cleared only in a %.1f%%, only in b %.1f%%, both drawn %.1f%%'
          % (n, 100.0 * both_clear / n, 100.0 * only_a / n, 100.0 * only_b / n, 100.0 * len(diffs) / n))
    if diffs:
        k = len(diffs)
        print('both drawn: |depth a - depth b| median %d, 90th %d, mean %.1f; under 31 %.1f%%, under 300 %.1f%%'
              % (diffs[k // 2], diffs[k * 9 // 10], sum(diffs) / k, 100.0 * sum(d < 31 for d in diffs) / k,
                 100.0 * sum(d < 300 for d in diffs) / k))


def ppm(src, out):
    p = load(src)
    with open(out, 'wb') as f:
        f.write(b'P6\n%d %d\n255\n' % (W, H))
        for v in p:
            r, g, b = (v >> 11) & 31, (v >> 6) & 31, (v >> 1) & 31
            f.write(bytes((r * 255 // 31, g * 255 // 31, b * 255 // 31)))


if __name__ == '__main__':
    {'depth': depth, 'ppm': ppm}[sys.argv[1]](*sys.argv[2:])
