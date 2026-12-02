#!/usr/bin/env python3
"""dl_trace_diff.py <native.log> <reference.log> <frame> [context] [max differences] -- the first display-list command or texture
that differs between the renderer traces of one frame (native PORT_GFX_TRACE=<frame>, reference
CONKER_GFX_TRACE=<frame>, both with OOT_TRACEMAX large enough for the whole frame).

The trace lines are the renderer's own ("dl <addr>: <w0> <w1>", "  texhit/newtex ... hash <h>"); a frame's lines
end at its "[gfx] frame <frame> ->" line. Command addresses are N64 addresses natively and host addresses on the
reference (its RDRAM copy), so both are taken as offsets from the first command of the frame (the reference's\nRDRAM copy sits at 0x80000000 too); commands the renderer copied (host addresses) are compared by their words only. Texture lines are
compared by format, size and content hash only (cache ids and addresses differ between the runtimes)."""
import re
import sys

DL = re.compile(r'^dl (0x[0-9a-fA-F]+|[0-9a-fA-F]+): ([0-9A-F]{8}) ([0-9A-F]{8})')
TEX = re.compile(r'^  (texhit|newtex|reimport tex) .*?fmt (\d+) siz (\d+)(?: (\d+x\d+))? hash ([0-9A-F]{8})(?:->([0-9A-F]{8}))?')


def frame_lines(path, frame):
    """The trace lines of one frame: from the end of the previous shot (or the start) to its shot line."""
    out, end = [], f'[gfx] frame {frame} ->'
    for line in open(path, errors='replace'):
        if line.startswith(end):
            return out
        if line.startswith('[gfx] frame '):
            out = []
            continue
        m = DL.match(line)
        if m:
            out.append(('dl', int(m.group(1), 16), m.group(2), m.group(3)))
            continue
        m = TEX.match(line)
        if m:
            out.append(('tex', m.group(2), m.group(3), m.group(4) or '', m.group(6) or m.group(5)))
    return out


def main():
    ctx = int(sys.argv[4]) if len(sys.argv) > 4 else 4
    nat = frame_lines(sys.argv[1], sys.argv[3])
    ref = frame_lines(sys.argv[2], sys.argv[3])
    nb = next((e[1] for e in nat if e[0] == 'dl'), 0)
    rb = next((e[1] for e in ref if e[0] == 'dl'), 0)
    # a command the renderer rewrote into its own copy (a host address outside the game's memory): address dropped
    norm = lambda e, b: (('dl', e[1] - b, e[2], e[3]) if 0x80000000 <= e[1] < 0x80800000 or b < 0x80000000
                         else ('dl', -1, e[2], e[3])) if e[0] == 'dl' else e
    n = [norm(e, nb) for e in nat]
    r = [norm(e, rb) for e in ref]
    print(f'native {len(n)} lines, reference {len(r)} lines')
    diffs = 0
    for i in range(min(len(n), len(r))):
        if n[i] != r[i]:
            if diffs == 0:
                for j in range(max(0, i - ctx), i):
                    print(f'   {j:7d} {fmt(n[j], nb)}')
            print(f'N  {i:7d} {fmt(n[i], nb)}\nR  {i:7d} {fmt(r[i], nb)}')
            diffs += 1
            if diffs >= (int(sys.argv[5]) if len(sys.argv) > 5 else 12):
                break
    if diffs == 0:
        print('no difference' + ('' if len(n) == len(r) else ' in the common part'))


def fmt(e, base):
    if e[0] == 'dl':
        return f'dl {base + e[1] if e[1] >= 0 else 0:08X}: {e[2]} {e[3]}'  # N64 address (native base), 0: a copy
    return 'tex fmt %s siz %s %s hash %s' % e[1:]


if __name__ == '__main__':
    main()
