#!/usr/bin/env python3
"""heapwalk.py <ram.bin> [count] -- the game's heap blocks in a memory dump from 0x80000000, the reference's
(RT_RAMDUMP) or the port's (PORT_RAMDUMP): address, payload size, tag. Block headers are in the N64's byte order on
both sides (the port keeps them so: AllocatorBlock in conker/include/structs.h); the native's gHeapFirstBlock is in
host byte order. The native program prints its own with PORT_HEAPWALK=1."""
import struct, sys
sys.path.insert(0, __file__.rsplit('/', 1)[0])
from n64syms import n64_symbols
ram = open(sys.argv[1], 'rb').read()
count = int(sys.argv[2]) if len(sys.argv) > 2 else 30
syms = n64_symbols()
w = lambda a: struct.unpack_from('>I', ram, a - 0x80000000)[0]
b = w(syms['gHeapFirstBlock'])
if not 0x80000000 <= b < 0x80800000:  # a native dump
    b = struct.unpack_from('<I', ram, syms['gHeapFirstBlock'] - 0x80000000)[0]
for _ in range(count):
    if not b: break
    nxt, prv, ts = w(b), w(b + 4), w(b + 8)
    print(f'{b:08x} payload {b + 12:08x} size {ts & 0xFFFFFF:06x} tag {ts >> 24:02x}')
    b = nxt
