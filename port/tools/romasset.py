#!/usr/bin/env python3
"""Inspect the game's assets in your own ROM (nothing is written into the repository).

  romasset.py <rom.z64> <i> <j> ...           the entry reached by these table indices: info, size, first bytes
  romasset.py <rom.z64> <i> <j> ... --dump F  also write the (decompressed) data to F (keep it outside the repo)
  romasset.py <rom.z64> <i> <j> ... --words N print N big-endian words

The root table is at assets_offsets_table_ROM_START (0xAB1950 in the US ROM); each entry is (offset, info), both
big-endian; offsets are relative to the table; info bits 0-27 are the size, 28-30 the compression (1 = deflate
with a 4-byte header).
"""
import struct, sys, zlib

ROOT = 0xAB1950

def entry(rom, table, index):
    off, info = struct.unpack_from('>iI', rom, table + index * 8)
    return table + off, info

def walk(rom, path):
    addr, info = ROOT, 1
    for i in path:
        addr, info = entry(rom, addr, i)
    return addr, info

def load(rom, addr, info):
    size = ((info & 0x0FFFFFFF) + 1) & ~1
    data = rom[addr:addr + size]
    if (info & 0x70000000) == 0x10000000:
        want = struct.unpack_from('>I', data, 0)[0] & 0x7FFFFFFF
        skip = 2 if (want >> 16) == 0x1172 else 4
        out = zlib.decompressobj(-15).decompress(data[skip:])
        return out, want
    return data, size

def main():
    rom = open(sys.argv[1], 'rb').read()
    args = sys.argv[2:]
    dump = words = None
    if '--dump' in args:
        i = args.index('--dump'); dump = args[i + 1]; del args[i:i + 2]
    if '--words' in args:
        i = args.index('--words'); words = int(args[i + 1], 0); del args[i:i + 2]
    path = [int(a, 0) for a in args]
    addr, info = walk(rom, path)
    data, want = load(rom, addr, info)
    print(f'path {path}: rom {addr:#x} info {info:#010x} stored {info & 0x0FFFFFFF:#x} data {len(data):#x} (header {want:#x})')
    if words:
        for k in range(0, min(words, len(data) // 4)):
            print(f'  +{k*4:04x}: {struct.unpack_from(">I", data, k*4)[0]:08x}')
    if dump:
        open(dump, 'wb').write(data)

main()
