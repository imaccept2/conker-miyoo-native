#!/usr/bin/env python3
"""fb_check.py <dir> [frame ...] -- play mode's picture on the screen, checked under qemu.

A play-mode run with the framebuffer stand-in (PORT_PLAY=1 PORT_FB=<file> PORT_SHOT=a,b,...) writes, for each listed
frame, the renderer's picture (shot_<frame>.ppm, 320x240) and the page that was shown for it, exactly as it lies in
the framebuffer (fb_<frame>.ppm, 640x480, port/platform/host_play.c). The panel is mounted upside down, so the page
must hold the picture doubled and turned 180 degrees: page pixel (x, y) == picture pixel ((639 - x) * w // 640,
(479 - y) * h // 480). Every pixel is checked. Without frames, every fb_*.ppm in <dir>. Exit 1 on any mismatch.
"""
import glob
import os
import re
import sys


def read_ppm(path):
    d = open(path, 'rb').read()
    parts, pos = [], 0
    while len(parts) < 4:
        while d[pos:pos + 1].isspace():
            pos += 1
        if d[pos:pos + 1] == b'#':
            pos = d.index(b'\n', pos) + 1
            continue
        end = pos
        while not d[end:end + 1].isspace():
            end += 1
        parts.append(d[pos:end])
        pos = end
    w, h = int(parts[1]), int(parts[2])
    return w, h, d[pos + 1:pos + 1 + w * h * 3]


def check(d, frame):
    fb_path, shot_path = os.path.join(d, 'fb_%05d.ppm' % frame), os.path.join(d, 'shot_%05d.ppm' % frame)
    if not os.path.exists(shot_path):
        return 'no renderer picture %s' % shot_path
    fw, fh, fb = read_ppm(fb_path)
    sw, sh, shot = read_ppm(shot_path)
    if (fw, fh) != (640, 480):
        return 'the page is %dx%d, not 640x480' % (fw, fh)
    bad, first = 0, None
    for y in range(fh):
        sy = (fh - 1 - y) * sh // fh
        srow = shot[sy * sw * 3:(sy + 1) * sw * 3]
        frow = fb[y * fw * 3:(y + 1) * fw * 3]
        # the expected row: source columns reversed and scaled
        exp = b''.join(srow[sx * 3:sx * 3 + 3] for sx in ((fw - 1 - x) * sw // fw for x in range(fw)))
        if exp != frow:
            for x in range(fw):
                if exp[3 * x:3 * x + 3] != frow[3 * x:3 * x + 3]:
                    bad += 1
                    if first is None:
                        first = (x, y)
    if bad:
        return '%d of %d pixels differ, first at %s' % (bad, fw * fh, first)
    # a picture that is all one colour would pass trivially: say how many colours it has
    colours = len(set(shot[i:i + 3] for i in range(0, len(shot), 3)))
    return 'ok (%dx%d picture doubled and turned; %d colours)' % (sw, sh, colours)


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    d = sys.argv[1]
    frames = [int(a) for a in sys.argv[2:]] or sorted(
        int(re.search(r'fb_(\d+)\.ppm$', p).group(1)) for p in glob.glob(os.path.join(d, 'fb_*.ppm')))
    if not frames:
        print('fb_check: no fb_*.ppm in %s' % d)
        return 1
    fail = 0
    for f in frames:
        r = check(d, f) if os.path.exists(os.path.join(d, 'fb_%05d.ppm' % f)) else 'no shown page'
        print('fb_check: frame %d: %s' % (f, r))
        fail |= not r.startswith('ok')
    print('fb_check: %s' % ('FAILED' if fail else 'OK'))
    return 1 if fail else 0


if __name__ == '__main__':
    sys.exit(main())
