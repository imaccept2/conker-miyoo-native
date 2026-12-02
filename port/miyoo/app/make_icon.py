#!/usr/bin/env python3
"""The app's icon, drawn from nothing (no game art): an 80x80 RGBA PNG, a brown rounded square with an orange
ring and dot. tools/miyoo/pack.sh writes it into the app folder.

  make_icon.py <out.png>
"""
import struct, sys, zlib

N = 80
BG, RING, DOT = (92, 54, 28), (232, 150, 52), (250, 214, 140)


def pixel(x, y):
    cx = cy = (N - 1) / 2
    # rounded square: corner radius 16
    r, ax, ay = 16, abs(x - cx), abs(y - cy)
    qx, qy = max(ax - (cx - r), 0), max(ay - (cy - r), 0)
    if qx * qx + qy * qy > r * r:
        return (0, 0, 0, 0)
    d = ((x - cx) ** 2 + (y - cy) ** 2) ** 0.5
    if 22 <= d <= 30:
        return RING + (255,)
    if d <= 9:
        return DOT + (255,)
    return BG + (255,)


def png(path):
    rows = b''.join(b'\0' + b''.join(bytes(pixel(x, y)) for x in range(N)) for y in range(N))

    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data) & 0xFFFFFFFF)

    data = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', N, N, 8, 6, 0, 0, 0)) + \
        chunk(b'IDAT', zlib.compress(rows, 9)) + chunk(b'IEND', b'')
    open(path, 'wb').write(data)


if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    png(sys.argv[1])
