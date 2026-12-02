#!/usr/bin/env python3
"""dl_data_diff.py <native.log> <reference.log> <frame> <native ram_NNNNN.bin> <reference ram_NNNNN.bin> [max]
-- the vertices and matrices a frame's display list loads, compared between the runtimes.

Pairs the frame's commands of the two renderer traces in order (dl_trace_diff.py's lines; the lists must have the
same shape) and, for every G_VTX (0x01), G_MTX (0xDA) and normals array (G_MOVEMEM index 14: 64 bytes), compares the data each side's command points at in that
side's RAM dump taken at the same frame (PORT_RAMDUMP / RT_RAMDUMP: before the frame is drawn). Native vertices are
native structures (little-endian halves), the reference's memory is in N64 byte order; matrices are words on both.
Segment bases follow the lists' G_MOVEWORD segment commands. Prints each differing load with the first differing
vertex or word."""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dl_trace_diff  # noqa: E402

BASE = 0x80000000


def resolve(addr, seg):
    if addr >= BASE:
        return addr
    return seg.get((addr >> 24) & 0xF, 0) + (addr & 0xFFFFFF) if (addr >> 24) & 0xF else addr | BASE


def main():
    nat = [e for e in dl_trace_diff.frame_lines(sys.argv[1], sys.argv[3]) if e[0] == 'dl']
    ref = [e for e in dl_trace_diff.frame_lines(sys.argv[2], sys.argv[3]) if e[0] == 'dl']
    nram, rram = open(sys.argv[4], 'rb').read(), open(sys.argv[5], 'rb').read()
    limit = int(sys.argv[6]) if len(sys.argv) > 6 else 20
    nseg, rseg = {}, {}
    shown = loads = 0
    for i in range(min(len(nat), len(ref))):
        _, _, w0n, w1n = nat[i]
        _, _, w0r, w1r = ref[i]
        op = int(w0n[:2], 16)
        if w0n[:2] != w0r[:2]:
            print(f'{i}: different commands {w0n} {w1n} / {w0r} {w1r}: the lists differ in shape, stopping')
            return
        a0, b0 = int(w0n, 16), int(w0r, 16)
        an, ar = int(w1n, 16), int(w1r, 16)
        if op == 0xDB and (a0 >> 16) & 0xFF == 6:  # G_MOVEWORD G_MW_SEGMENT
            nseg[(a0 & 0xFFFF) // 4] = an | BASE
            rseg[(b0 & 0xFFFF) // 4] = ar | BASE
            continue
        if op == 0x01:
            n = (a0 >> 12) & 0xFF
            pn, pr = resolve(an, nseg) - BASE, resolve(ar, rseg) - BASE
            loads += 1
            for v in range(n):
                vn = struct.unpack_from('<hhhHhhBBBB', nram, pn + 16 * v)
                vr = struct.unpack_from('>hhhHhhBBBB', rram, pr + 16 * v)
                if vn != vr:
                    print(f'{i}: VTX {w0n} native {an:08X} / reference {ar:08X}: vertex {v} of {n}\n'
                          f'    native    {vn}\n    reference {vr}')
                    shown += 1
                    break
        elif op == 0xDC and (a0 & 0xFF) == 0x0E:  # Conker's normals array (bytes in N64 order on both sides)
            pn, pr = resolve(an, nseg) - BASE, resolve(ar, rseg) - BASE
            loads += 1
            if nram[pn:pn + 64] != rram[pr:pr + 64]:
                k = next(j for j in range(64) if nram[pn + j] != rram[pr + j])
                print(f'{i}: NORMALS {w0n} native {an:08X} / reference {ar:08X}: byte {k}')
                shown += 1
        elif op == 0xDA:
            pn, pr = resolve(an, nseg) - BASE, resolve(ar, rseg) - BASE
            loads += 1
            mn = struct.unpack_from('<16I', nram, pn)
            mr = struct.unpack_from('>16I', rram, pr)
            if mn != mr:
                k = next(j for j in range(16) if mn[j] != mr[j])
                print(f'{i}: MTX {w0n} native {an:08X} / reference {ar:08X}: word {k}: {mn[k]:08X} / {mr[k]:08X}')
                shown += 1
        if shown >= limit:
            break
    print(f'{loads} loads compared, {shown} differ' + (' (stopped at the limit)' if shown >= limit else ''))


if __name__ == '__main__':
    main()
