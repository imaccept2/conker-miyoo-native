#!/usr/bin/env python3
"""Dump the RDP's images from ares (an accurate N64 emulator) through its GDB server, for comparing the native
renderer's RAM images.

    ares_gdb_dump.py <port> <out dir> <hit,hit,...> [--break ADDR] [--fb]

Connects to ares's debug server (started with --setting DebugServer/Enabled=true --setting DebugServer/Port=<port>
--setting Boot/AwaitGDBClient=true), puts a breakpoint on flare_sampleDepths (the game samples the depth buffer
there, on each graphics task's done message: the RDP has finished that task's images), and at each listed hit
writes z_<hit>.bin (gZBuffer, 292x216 big-endian halfwords) and, with --fb, fb0/fb1_<hit>.bin (the two frame
buffers) and idx_<hit>.txt (gDrawBufferIndex). Addresses from conker/build/conker.us.map. Needs no window input.
"""
import os
import socket
import sys

W, H = 292, 216
SYM = {'flare_sampleDepths': 0x1517E1AC, 'gZBuffer': 0x800BE9C4, 'gFramebuffers': 0x8002AAE8,
       'gDrawBufferIndex': 0x800BE9C0}


class Gdb:
    def __init__(self, port):
        self.s = socket.create_connection(('127.0.0.1', port), timeout=600)
        self.buf = b''
        self.ack = True
        self.s.sendall(b'+')

    def _read(self):
        while True:
            i = self.buf.find(b'$')
            if i >= 0:
                j = self.buf.find(b'#', i)
                if j >= 0 and len(self.buf) >= j + 3:
                    pkt = self.buf[i + 1:j]
                    self.buf = self.buf[j + 3:]
                    if self.ack:
                        self.s.sendall(b'+')
                    return pkt.decode('latin-1')
            d = self.s.recv(65536)
            if not d:
                raise EOFError('ares closed the connection')
            self.buf += d

    def cmd(self, data, reply=True):
        cs = sum(data.encode('latin-1')) & 0xFF
        self.s.sendall(('$%s#%02x' % (data, cs)).encode('latin-1'))
        return self._read() if reply else None

    def cont(self):
        """Continue to the next breakpoint: ares also stops (signal 11) on every CPU exception the game takes (its
        TLB refills), so those are passed through."""
        while True:
            r = self.cmd('c')
            if not (r.startswith('S0b') or r.startswith('T0b')):
                return r

    def mem(self, addr, n, wide):
        out = bytearray()
        while n > 0:
            k = min(n, 2048)
            a = (addr | 0xFFFFFFFF00000000) if wide and addr >= 0x80000000 else addr
            r = self.cmd('m%x,%x' % (a, k))
            if len(r) != 2 * k:
                raise IOError('read %08x,%x: %r' % (addr, k, r[:40]))
            out += bytes.fromhex(r)
            addr += k
            n -= k
        return bytes(out)


def main():
    port, outdir, hits = int(sys.argv[1]), sys.argv[2], sorted(int(h) for h in sys.argv[3].split(','))
    brk = SYM['flare_sampleDepths']
    if '--break' in sys.argv:
        brk = int(sys.argv[sys.argv.index('--break') + 1], 16)
    want_fb = '--fb' in sys.argv
    os.makedirs(outdir, exist_ok=True)
    g = Gdb(port)
    print('qSupported:', g.cmd('qSupported')[:120])
    if g.cmd('QStartNoAckMode') == 'OK':
        g.ack = False
    wide = False
    try:
        g.mem(SYM['gZBuffer'], 4, False)
    except IOError:
        wide = True
    for kind in ('Z0', 'Z1'):
        addr = brk | (0xFFFFFFFF00000000 if wide and brk >= 0x80000000 else 0)
        r = g.cmd('%s,%x,4' % (kind, addr))
        print('breakpoint', kind, hex(brk), '->', r)
        if r == 'OK':
            break
    hit = int(sys.argv[sys.argv.index('--offset') + 1]) if '--offset' in sys.argv else 0
    # ares re-hits a breakpoint it stands on, and its single step does not stop: leave each hit through a second
    # breakpoint on the next instruction, then put the first back.
    bp, bp2 = '%x,4' % addr, '%x,4' % (addr + 4)
    for target in hits:
        while hit < target:
            if hit > 0:
                g.cmd('z0,' + bp)
                g.cmd('Z0,' + bp2)
                g.cont()
                g.cmd('z0,' + bp2)
                g.cmd('Z0,' + bp)
            r = g.cont()
            if not (r.startswith('T') or r.startswith('S')):
                print('stop reply', r[:80])
            hit += 1
        word = lambda a: int.from_bytes(g.mem(a, 4, wide), 'big')
        z = word(SYM['gZBuffer'])
        idx = g.mem(SYM['gDrawBufferIndex'], 1, wide)[0]  # u8
        open(os.path.join(outdir, 'z_%05d.bin' % hit), 'wb').write(g.mem(z, W * H * 2, wide))
        if want_fb:
            for k in range(2):
                fb = word(SYM['gFramebuffers'] + 4 * k)
                open(os.path.join(outdir, 'fb%d_%05d.bin' % (k, hit)), 'wb').write(g.mem(fb, W * H * 2, wide))
            open(os.path.join(outdir, 'idx_%05d.txt' % hit), 'w').write('%d %08x\n' % (idx, z))
        print('hit %d: gZBuffer %08x, gDrawBufferIndex %d' % (hit, z, idx), flush=True)
    g.cmd('D', reply=False)


if __name__ == '__main__':
    main()
