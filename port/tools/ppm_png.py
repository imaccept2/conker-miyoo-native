#!/usr/bin/env python3
"""ppm_png.py <in.ppm> <out.png> [scale] | --sheet <out.png> <cols> <a.ppm> <b.ppm> ...
Binary PPM (P6) to PNG with the standard library only; --sheet tiles several pictures."""
import struct, sys, zlib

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
    raw = b''.join(b'\0' + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))
    def chunk(t, b): return struct.pack('>I', len(b)) + t + b + struct.pack('>I', zlib.crc32(t + b) & 0xffffffff)
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
                           chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))

def main():
    if sys.argv[1] == '--sheet':
        out, cols, files = sys.argv[2], int(sys.argv[3]), sys.argv[4:]
        pics = [read_ppm(f) for f in files]
        w, h = max(p[0] for p in pics), max(p[1] for p in pics)
        rows = (len(pics) + cols - 1) // cols
        W, H = cols * w, rows * h
        canvas = bytearray(W * H * 3)
        for i, (pw, ph, rgb) in enumerate(pics):
            ox, oy = (i % cols) * w, (i // cols) * h
            for y in range(ph):
                canvas[((oy + y) * W + ox) * 3:((oy + y) * W + ox + pw) * 3] = rgb[y * pw * 3:(y + 1) * pw * 3]
        write_png(out, W, H, bytes(canvas))
    else:
        w, h, rgb = read_ppm(sys.argv[1])
        write_png(sys.argv[2], w, h, rgb)

main()
