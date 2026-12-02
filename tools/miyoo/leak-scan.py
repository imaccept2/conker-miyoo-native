#!/usr/bin/env python3
"""Refuse a program that contains bytes of the ROM (miyoo64's release gate, adopted here).

  tools/miyoo/leak-scan.py [program] [rom]     (defaults: port/build/conker-port.elf, baserom.us.z64)

Finds every run of 48 or more bytes that appears in both, ignoring runs with fewer than 8 distinct byte values
(zeroes, fill patterns). Exit status 0 when there is none, 1 otherwise. Note: the decompilation's own C data (in
host byte order) rarely matches the ROM; text strings can. Each match is listed with the program's section so it
can be judged.
"""
import os, struct, sys

here = os.path.dirname(os.path.abspath(__file__))
prog = sys.argv[1] if len(sys.argv) > 1 else os.path.join(here, '..', '..', 'port', 'build', 'conker-port.elf')
romp = sys.argv[2] if len(sys.argv) > 2 else os.path.join(here, '..', '..', 'baserom.us.z64')
W, STRIDE, MIN_DISTINCT = 32, 16, 8

def sections(data):
    shoff, = struct.unpack_from('<I', data, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from('<HHH', data, 0x2E)
    secs = [struct.unpack_from('<IIIIIIIIII', data, shoff + i * shentsize) for i in range(shnum)]
    names = secs[shstrndx]
    out = []
    for s in secs:
        name = data[names[4] + s[0]:data.index(b'\0', names[4] + s[0])].decode()
        if s[1] != 8 and s[5]:  # not NOBITS
            out.append((s[4], s[4] + s[5], name))
    return out

def where(secs, off):
    for lo, hi, name in secs:
        if lo <= off < hi:
            return name
    return '?'

def main():
    binary = open(prog, 'rb').read()
    rom = open(romp, 'rb').read()
    index = {}
    for j in range(0, len(binary) - W + 1):
        win = binary[j:j + W]
        if len(set(win)) >= MIN_DISTINCT:
            index.setdefault(hash(win), j)
    hits = []
    i = 0
    while i < len(rom) - W:
        win = rom[i:i + W]
        j = index.get(hash(win))
        if j is not None and binary[j:j + W] == win:
            a, b = i, j  # grow the match both ways
            while a > 0 and b > 0 and rom[a - 1] == binary[b - 1]:
                a -= 1; b -= 1
            e, f = i + W, j + W
            while e < len(rom) and f < len(binary) and rom[e] == binary[f]:
                e += 1; f += 1
            if e - a >= 48:
                hits.append((a, b, e - a))
            i = e
            continue
        i += STRIDE
    secs = sections(binary)
    for a, b, n in hits:
        print(f'ROM {a:#09x} = program file offset {b:#08x} ({where(secs, b)}), {n} bytes: {rom[a:a+24]!r}')
    print(f'{len(hits)} match(es) of 48 bytes or more')
    return 1 if hits else 0

sys.exit(main())
