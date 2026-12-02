#!/usr/bin/env python3
"""Pad files for the play-mode tests (port/platform/input_play.c, host_input.c).

  pad_tools.py evdev <replay.txt> <out.bin> [--quit-at FRAME] [--menu-at FRAME[,FRAME...]] [--tricky-at FRAME[,...]]
      A PORT_EVDEV stand-in: the replay's states as the Miyoo's key events (struct input_event, 16 bytes each on
      32-bit ARM; the seconds field is the graphics frame). The stick must be what the d-pad gives (0, +-80, a
      diagonal 57,57; half push 40 or 28,28 with MENU). --quit-at: every key let go a frame before, MENU pressed
      alone at that frame and released 4 frames later (the in-game menu opens), then in the menu DOWN, A, A (EXIT
      GAME, ARE YOU SURE?: the quit). --menu-at: MENU pressed alone at each frame, released a frame later, then A
      (RESUME) 3 frames later, released at 6 (in the menu, whose n-th turn reads the records up to frame + 1 + n);
      pick frames where the replay holds nothing, so the game sees the same pad as without the menu.
      --tricky-at: MENU holds that must open no menu (finding 1 of the first play on the Miyoo): MENU, then RIGHT
      (the half push), a second MENU down with no release between (as an injected event), MENU bouncing (released
      and pressed again 20 ms later), RIGHT let go, MENU bouncing again (30 ms), MENU let go; then at +12 MENU and
      RIGHT down in one frame, MENU let go first, RIGHT 2 frames later. Events within a frame carry microseconds.
  pad_tools.py compare <recording.txt> <replay.txt>
      Checks a PORT_RECORD recording against the replay it recorded: every recorded state is the replay's state
      at that frame, and every change of the replay up to the recording's end was recorded (at its frame, or at
      the game's next controller read). Exit status 0 when they agree.
"""
import struct, sys

NAMES = {'A': 0x8000, 'B': 0x4000, 'Z': 0x2000, 'START': 0x1000, 'DU': 0x0800, 'DD': 0x0400, 'DL': 0x0200,
         'DR': 0x0100, 'L': 0x0020, 'R': 0x0010, 'CU': 0x0008, 'CD': 0x0004, 'CL': 0x0002, 'CR': 0x0001}
# N64 button -> the Miyoo key code that gives it (input_play.c's table, host_input.c's codes)
KEY_OF = {0x8000: 57, 0x4000: 29, 0x0008: 42, 0x0004: 56, 0x0002: 18, 0x0001: 20, 0x2000: 15, 0x0010: 14,
          0x0020: 97, 0x1000: 28}
UP, DOWN, LEFT, RIGHT, MENU = 103, 108, 105, 106, 1


def number(s):
    return int(s, 16) if s.lower().startswith(('0x', '-0x', '+0x')) else int(s)


def buttons(s):
    if s in ('-', '0'):
        return 0
    b = 0
    for part in s.split('+'):
        b |= NAMES[part.upper()] if part.upper() in NAMES else number(part)
    return b


def parse(path):
    """[(frame, buttons, x, y)], as input_script.c reads it."""
    out = []
    for line in open(path):
        f = line.split('#')[0].split()
        if not f:
            continue
        x, y = (number(f[2]), number(f[3])) if len(f) == 4 else (0, 0)
        out.append((number(f[0]), buttons(f[1]), x, y))
    return out


def changes(states):
    """The states that differ from the one before (no buttons, stick centred before the first)."""
    last, out = (0, 0, 0), []
    for f, b, x, y in states:
        if (b, x, y) != last:
            out.append((f, b, x, y))
            last = (b, x, y)
    return out


def keys_of(b, x, y):
    held = {KEY_OF[bit] for bit in KEY_OF if b & bit}
    if b & ~sum(KEY_OF):
        raise SystemExit(f'buttons {b:04X}: the Miyoo has no key for {b & ~sum(KEY_OF):04X} (the N64 d-pad)')
    half = max(abs(x), abs(y)) in (40, 28)
    if half:
        held.add(MENU)
    full = 40 if half else 80
    diag = full * 57 // 80
    for v, neg, pos in ((x, LEFT, RIGHT), (y, DOWN, UP)):
        if v == 0:
            continue
        if abs(v) not in ((diag,) if x and y else (full,)):
            raise SystemExit(f'stick {x} {y}: not a d-pad push')
        held.add(pos if v > 0 else neg)
    return held


A_KEY, B_KEY = 57, 29


def evdev(replay, out, quit_at=None, menu_at=(), tricky_at=()):
    recs, held = [], set()

    def ev(frame, typ, code, value, usec=0):
        recs.append(struct.pack('<iiHHi', frame, usec, typ, code, value))

    extra = []  # (frame, order, code, value): the menu's presses, merged in frame order

    for m in menu_at:
        extra += [(m, 0, MENU, 1), (m + 1, 1, MENU, 0), (m + 3, 2, A_KEY, 1), (m + 6, 3, A_KEY, 0)]
    for t in tricky_at:  # (frame, microseconds, code, value)
        extra += [(t, 0, MENU, 1), (t + 1, 0, RIGHT, 1), (t + 2, 0, MENU, 1), (t + 3, 0, MENU, 0), (t + 3, 20000, MENU, 1),
                  (t + 5, 0, RIGHT, 0), (t + 6, 0, MENU, 0), (t + 6, 30000, MENU, 1), (t + 8, 0, MENU, 0),
                  (t + 12, 0, MENU, 1), (t + 12, 1, RIGHT, 1), (t + 13, 0, MENU, 0), (t + 15, 0, RIGHT, 0)]
    for f, b, x, y in changes(parse(replay)):
        while extra and min(extra)[0] < f:
            e = min(extra); extra.remove(e)
            ev(e[0], 1, e[2], e[3], e[1] if e[1] > 3 else 0); ev(e[0], 0, 0, 0, e[1] if e[1] > 3 else 0)
        new = keys_of(b, x, y)
        for k in sorted(held - new):
            ev(f, 1, k, 0)
        for k in sorted(new - held):
            ev(f, 1, k, 1)
        ev(f, 0, 0, 0)  # SYN_REPORT
        held = new
    for e in sorted(extra):
        ev(e[0], 1, e[2], e[3], e[1] if e[1] > 3 else 0); ev(e[0], 0, 0, 0, e[1] if e[1] > 3 else 0)
    if quit_at is not None:
        for k in sorted(held):
            ev(quit_at - 1, 1, k, 0)
        for f, code, value in ((quit_at, MENU, 1), (quit_at + 4, MENU, 0), (quit_at + 6, DOWN, 1), (quit_at + 7, DOWN, 0),
                               (quit_at + 9, A_KEY, 1), (quit_at + 10, A_KEY, 0), (quit_at + 12, A_KEY, 1),
                               (quit_at + 13, A_KEY, 0)):
            ev(f, 1, code, value)
            ev(f, 0, 0, 0)
    open(out, 'wb').write(b''.join(recs))
    print(f'{len(recs)} events to {out}')


def compare(recording, replay):
    rec, rep = parse(recording), changes(parse(replay))
    if not rec:
        raise SystemExit('the recording is empty')
    end, bad = rec[-1][0], 0

    def state_at(frame):
        s = (0, 0, 0)
        for f, b, x, y in rep:
            if f > frame:
                break
            s = (b, x, y)
        return s

    for f, b, x, y in rec:
        if state_at(f) != (b, x, y):
            print(f'recorded at frame {f}: {b:04X} {x} {y}, the replay has {state_at(f)}')
            bad += 1
    later = same = 0
    for i, (f, b, x, y) in enumerate(rep):
        if f > end:
            break
        nxt = rep[i + 1][0] if i + 1 < len(rep) else 1 << 40
        hits = [r for r in rec if f <= r[0] < nxt and r[1:] == (b, x, y)]
        if not hits:
            print(f'replay change at frame {f} ({b:04X} {x} {y}) not recorded')
            bad += 1
        elif hits[0][0] == f:
            same += 1
        else:
            later += 1
    print(f'{len(rec)} recorded states, {same + later} replay changes up to frame {end}: {same} at the same frame, '
          f'{later} at a later read; {bad} differences')
    return 1 if bad else 0


if __name__ == '__main__':
    a = sys.argv[1:]
    if len(a) >= 3 and a[0] == 'evdev':
        q = int(a[a.index('--quit-at') + 1]) if '--quit-at' in a else None
        m = [int(v) for v in a[a.index('--menu-at') + 1].split(',')] if '--menu-at' in a else []
        t = [int(v) for v in a[a.index('--tricky-at') + 1].split(',')] if '--tricky-at' in a else []
        evdev(a[1], a[2], q, m, t)
    elif len(a) == 3 and a[0] == 'compare':
        sys.exit(compare(a[1], a[2]))
    else:
        sys.exit(__doc__)
