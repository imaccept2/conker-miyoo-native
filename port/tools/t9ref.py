#!/usr/bin/env python3
"""Find the table-9 files (ROM table 9, models and anchor sets) that the reference runtime holds in its RAM dumps
and write each one's bytes there for port/platform/check_table9.c (PORT_CHECK_T9REF=<out dir>).

  t9ref.py <rom.z64> <out dir> <ram dump>...     e.g. ~/.cache/conker-ref/out-shared/ram_*.bin

The heap of the reference is offset from the port's by a few KB, so files are matched by content: a 32-byte window
of the file's body, then at least 70% of the file's words equal to the ROM's. The last dump that holds a file wins.
Each output file <id>.bin is a 16-byte header {'T9RF', id, N64 address, size} (little-endian), then the bytes as
the reference held them (N64 byte order). Keep the output outside the repository or in port/build (git-ignored):
it is data from the ROM.
"""
import os
import struct
import sys
import zlib

ROOT = 0xAB1950  # the root ROM table (assets_offsets_table_ROM_START)
HEAP = 0xE9D10   # the heap's start (0x800E9D10): loaded files are there, the program's own tables below


def load(rom, path):
    addr, info = ROOT, 1
    for i in path:
        off, info = struct.unpack_from('>iI', rom, addr + i * 8)
        addr += off
    if info & 0x0FFFFFFF == 0:
        return None
    data = rom[addr:addr + (((info & 0x0FFFFFFF) + 1) & ~1)]
    if (info & 0x70000000) == 0x10000000:
        want = struct.unpack_from('>I', data, 0)[0] & 0x7FFFFFFF
        return zlib.decompressobj(-15).decompress(data[2 if (want >> 16) == 0x1172 else 4:])
    return data


def main():
    rom = open(sys.argv[1], 'rb').read()
    out = sys.argv[2]
    os.makedirs(out, exist_ok=True)
    files = {}
    for i in range(0xAD, 0x1E3):
        d = load(rom, [9, i])
        if not d or len(d) < 64:
            continue
        start = 0  # past the header (anchor sets have none): the vertices
        if not 0x1B0 <= i <= 0x1C4:
            while start + 8 <= len(d) and not struct.unpack_from('>I', d, start + 4)[0] & 0x80000000:
                start += 8
            start += 8
        for o in range(start, len(d) - 32, 16):
            if d[o:o + 32].count(0) < 16:
                files[i] = (d, o)
                break
    found = {}
    for path in sys.argv[3:]:
        ram = open(path, 'rb').read()
        for i, (d, o) in files.items():
            at = ram.find(d[o:o + 32], HEAP) - o
            if at < HEAP:
                continue
            region = ram[at:at + len(d)]
            same = sum(region[k:k + 4] == d[k:k + 4] for k in range(0, len(d) & ~3, 4))
            if same * 10 >= (len(d) // 4) * 7:
                found[i] = (0x80000000 + at, region, os.path.basename(path))
    for i, (addr, region, name) in sorted(found.items()):
        with open(os.path.join(out, '%03X.bin' % i), 'wb') as f:
            f.write(struct.pack('<4I', 0x46523954, i, addr, len(region)) + region)
        print('%03X at %08X (%s), %d bytes' % (i, addr, name, len(region)))


main()
