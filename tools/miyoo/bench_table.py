#!/usr/bin/env python3
"""The table of tools/miyoo/bench.sh: per scene of devrun1, from a collected run folder.

    bench_table.py headless|play <folder> [--windows]

Reads <folder>/run.log (headless) or conker.log (play), samples.txt and bench.log (tools/miyoo/bench-device.sh),
audio.log (play). Sources: the [bench] lines (PORT_BENCH=1, every 300 frames: wall time a frame, audio HLE, process
CPU, the boot clock), the [gfx] table printed at exit (renderer wall time per 300 frames), the [play] 5 s lines (play
mode), the sampler's 1 s blocks (cpu0/cpu1 of /proc/stat, each thread's utime+stime, the clock).
--windows also prints every 300-frame window (headless) or 5 s line (play)."""
import os
import re
import sys

# Scenes of devrun1 by graphics frame [first, last), on 300-frame windows (the [gfx] and [bench] windows). Found from
# the approved shots (~/.cache/conker-ref/out-session/devrun1) and the first-play log.
SCENES = [
    ("boot: logos", 1200, 1800),
    ("intro: Conker's chair, throne room", 3000, 5700),
    ("  of it: the throne room, wide", 4500, 5700),
    ("Berri's house (phone call)", 6000, 7200),
    ("vomit (leaving the bar)", 8700, 9600),
    ("rain outside the bar", 9900, 11700),
    ("Panther King's chair", 12000, 13200),
    ("light: START pause", 13500, 14400),
    ("morning on the grass", 14700, 16500),
]

RE_BENCH = re.compile(r'^\[bench\] frames (\d+)-(\d+): ([\d.]+) ms a frame \(wall\), audio HLE ([\d.]+) ms a frame '
                      r'\(wall; (\d+) tasks, CPU ([\d.]+)\), process CPU ([\d.]+) ms a frame; boot clock ([\d.]+) s')
RE_GFX = re.compile(r'^\[gfx\]\s+(\d+)\s+([\d.]+)\s+([\d.]+) \|\s+([\d.]+)\s+([\d.]+)\s+([\d.]+)\s+([\d.]+)\s+([\d.]+) \|')
RE_PLAY = re.compile(r'^\[play\] (\d+) s, frame (\d+): (\d+) frames ([\d.]+) fps, (\d+) VIs \((\d+) late\); ms a frame: '
                     r'logic ([\d.]+), renderer ([\d.]+) \(max ([\d.]+)\), present ([\d.]+) \+ blit ([\d.]+), idle ([\d.]+)')


def read(path):
    try:
        with open(path, errors='replace') as f:
            return f.read().splitlines()
    except OSError:
        return []


def parse(mode, d):
    log = read(os.path.join(d, 'run.log' if mode == 'headless' else 'conker.log'))
    bench, gfx, play = [], {}, []
    for l in log:
        m = RE_BENCH.match(l)
        if m:
            a, b = int(m[1]), int(m[2])
            bench.append(dict(a=a, b=b, n=b - a, wall=float(m[3]), hle=float(m[4]), tasks=int(m[5]),
                              hlecpu=float(m[6]), cpu=float(m[7]), t=float(m[8])))
            continue
        m = RE_GFX.match(l)
        if m:
            gfx[int(m[1])] = dict(mean=float(m[2]), max=float(m[3]), r3d=float(m[4]), r2d=float(m[5]), tex=float(m[6]),
                                  comp=float(m[7]), clr=float(m[8]))
            continue
        m = RE_PLAY.match(l)
        if m:
            play.append(dict(s=int(m[1]), f=int(m[2]), n=int(m[3]), fps=float(m[4]), vis=int(m[5]), late=int(m[6]),
                             logic=float(m[7]), rend=float(m[8]), rmax=float(m[9]), pres=float(m[10]), blit=float(m[11]),
                             idle=float(m[12])))
    prev = 0
    for p in play:
        p['dur'] = p['s'] - prev
        prev = p['s']
    # samples: T <uptime> <kHz>; C cpuN user nice system idle iowait irq softirq steal...; P <pid> <tid> (<comm>) utime stime cpu
    samples, cur = [], None
    for l in read(os.path.join(d, 'samples.txt')):
        f = l.split()
        if not f:
            continue
        if f[0] == 'T' and len(f) >= 3:
            cur = dict(t=float(f[1]), khz=int(f[2]), cpu={}, thr={})
            samples.append(cur)
        elif cur is None:
            continue
        elif f[0] == 'C' and len(f) >= 9:
            v = [int(x) for x in f[2:10]]
            cur['cpu'][f[1]] = (sum(v), v[3] + v[4])
        elif f[0] == 'P' and len(f) >= 7:
            cur['thr'][(int(f[1]), int(f[2]))] = (f[3].strip('()'), int(f[4]) + int(f[5]))
    return log, bench, gfx, play, samples


def thread_roles(samples, d):
    """Each (pid, tid) to a role: main (tid == the game's pid), worker (the game's busiest unnamed thread), present,
    watch, other (the game's remaining threads), helper (every thread of the sound helper)."""
    if not samples:
        return {}
    game = None
    for l in read(os.path.join(d, 'bench.log')):
        m = re.search(r'game (\d+) started', l)
        if m:
            game = int(m[1])
    first, last = {}, {}
    for s in samples:
        for k, v in s['thr'].items():
            first.setdefault(k, v)
            last[k] = v
    roles, unnamed = {}, []
    for (p, t), (comm, _) in last.items():
        if p != game:
            roles[(p, t)] = 'helper'
        elif t == p:
            roles[(p, t)] = 'main'
        elif comm.startswith('conker-present'):
            roles[(p, t)] = 'present'
        elif comm.startswith('conker-watch'):
            roles[(p, t)] = 'other'
        else:
            unnamed.append((last[(p, t)][1] - first[(p, t)][1], (p, t)))
    unnamed.sort(reverse=True)
    for i, (_, k) in enumerate(unnamed):
        roles[k] = 'worker' if i == 0 else 'other'
    return roles


def load(samples, roles, t0, t1):
    """cpu0/cpu1 busy % and each role's % of one core between the samples nearest t0 and t1; the clock's range."""
    s = [x for x in samples if t0 - 0.6 <= x['t'] <= t1 + 0.6]
    if len(s) < 2:
        return None
    a, b = s[0], s[-1]
    out = {}
    for c in ('cpu0', 'cpu1'):
        if c in a['cpu'] and c in b['cpu']:
            tot = b['cpu'][c][0] - a['cpu'][c][0]
            idle = b['cpu'][c][1] - a['cpu'][c][1]
            out[c] = 100.0 * (tot - idle) / tot if tot > 0 else 0.0
    dt = b['t'] - a['t']
    for role in ('main', 'worker', 'present', 'other', 'helper'):
        j = 0
        for k, r in roles.items():
            if r == role and k in b['thr']:
                j += b['thr'][k][1] - next(x['thr'][k][1] for x in s if k in x['thr'])  # a thread may start later
        out[role] = j / dt if dt > 0 else 0.0  # jiffies (10 ms) per second = % of one core
    khz = [x['khz'] for x in s]
    out['mhz'] = (min(khz) // 1000, max(khz) // 1000, round(sum(khz) / len(khz) / 1000))
    return out


def bench_in(bench, a, b):
    return [w for w in bench if a <= (w['a'] + w['b']) / 2 < b]


def fmt_load(ld, helper):
    if ld is None:
        return 'no samples'
    m = ld['mhz']
    s = f"{ld.get('cpu0', 0):3.0f} {ld.get('cpu1', 0):3.0f} | {ld['main']:3.0f} {ld['worker']:3.0f} {ld['present'] + ld['other']:3.0f}"
    if helper:
        s += f" {ld['helper']:3.0f}"
    return s + (f" | {m[0]}" if m[1] == m[0] else f" | {m[2]} ({m[0]}-{m[1]})")  # the mean when the clock moved


def headless(d, windows):
    log, bench, gfx, _, samples = parse('headless', d)
    roles = thread_roles(samples, d)
    print("headless (devrun1 replayed, every frame drawn, depth on): ms a frame; fps = what the device could draw")
    print(f"{'scene':30} {'frames':>11} {'fps':>5} {'wall':>6} {'logic+':>6} {'render':>6} {'(max)':>6} {'HLE':>5} "
          f"| cpu0 cpu1 % | main wkr oth % | MHz")
    rows = [(n, a, b) for n, a, b in SCENES]
    if bench:
        rows.append(('whole run', bench[0]['a'], bench[-1]['b'] + 1))
    if windows:
        rows += [(f"window {w['a']}", w['a'], w['b']) for w in bench]
    for name, a, b in rows:
        ws = bench_in(bench, a, b)
        if not ws:
            continue
        n = sum(w['n'] for w in ws)
        wall = sum(w['wall'] * w['n'] for w in ws) / n
        hle = sum(w['hle'] * w['n'] for w in ws) / n
        gs = [g for k, g in gfx.items() if a <= k + 150 < b] or [g for k, g in gfx.items() if a - 300 < k <= a]
        rend = sum(g['mean'] for g in gs) / len(gs) if gs else float('nan')
        rmax = max(g['max'] for g in gs) if gs else float('nan')
        t1 = max(w['t'] for w in ws)
        t0 = min(w['t'] - w['wall'] * w['n'] / 1000.0 for w in ws)
        ld = load(samples, roles, t0, t1)
        print(f"{name[:30]:30} {ws[0]['a']:>5}-{ws[-1]['b']:<5} {1000.0 / wall:5.1f} {wall:6.1f} {wall - rend - hle:6.1f} "
              f"{rend:6.1f} {rmax:6.1f} {hle:5.2f} | {fmt_load(ld, False)}")
    footer(d, log, samples)


def play_mode(d, windows):
    log, bench, gfx, play, samples = parse('play', d)
    roles = thread_roles(samples, d)
    print("play mode (devrun1 as key events, real time, on the screen with sound): ms a frame; scene rows are by graphics frame, but play mode does not follow the recording past the start: read them as windows of the run")
    print(f"{'scene':30} {'frames':>11} {'fps':>5} {'logic':>5} {'render':>6} {'(max)':>6} {'pres+blit':>9} {'idle':>5} "
          f"{'HLE':>5} {'late%':>5} | cpu0 cpu1 % | main wkr oth hlp % | MHz")
    rows = [(n, a, b) for n, a, b in SCENES]
    if play:
        rows.append(('whole run', 0, play[-1]['f'] + 1))
    if windows:
        rows += [(f"{p['s']} s", p['f'] - p['n'], p['f']) for p in play]
    for name, a, b in rows:
        ps = [p for p in play if a <= p['f'] - p['n'] / 2 < b] if not name.endswith(' s') else \
             [p for p in play if p['f'] == b]
        if not ps:
            continue
        n = sum(p['n'] for p in ps)
        dur = sum(p['dur'] for p in ps)
        avg = lambda k: sum(p[k] * p['n'] for p in ps) / n if n else 0.0
        ws = bench_in(bench, a, b) if not name.endswith(' s') else []
        hle = sum(w['hle'] * w['n'] for w in ws) / sum(w['n'] for w in ws) if ws else float('nan')
        vis = sum(p['vis'] for p in ps)
        late = 100.0 * sum(p['late'] for p in ps) / vis if vis else 0.0
        t1 = max(w['t'] for w in ws) if ws else None
        t0 = min(w['t'] - w['wall'] * w['n'] / 1000.0 for w in ws) if ws else None
        ld = load(samples, roles, t0, t1) if ws else None
        print(f"{name[:30]:30} {ps[0]['f'] - ps[0]['n']:>5}-{ps[-1]['f']:<5} {n / dur if dur else 0:5.1f} {avg('logic'):5.1f} "
              f"{avg('rend'):6.1f} {max(p['rmax'] for p in ps):6.1f} {avg('pres') + avg('blit'):9.2f} {avg('idle'):5.1f} "
              f"{hle:5.2f} {late:5.1f} | {fmt_load(ld, True)}")
    footer(d, log, samples)
    for l in read(os.path.join(d, 'audio.log')):
        if 'underrun' in l or 'end of stream' in l:
            print('audio.log: ' + l.strip())


def footer(d, log, samples):
    keep = ('[rom]', '[port] ', '[audio] ', '[play] queue', '[play] screen', '[play] wake', '[play] after the wake',
            '[gfx] images', 'worker:', '[clock] at exit', '[clock] 1', '[clock] 8')
    for l in log:
        if l.startswith(keep) and not l.startswith('[audio] audio microcode') or 'mean wall per frame' in l:
            print(l.strip())
    for l in read(os.path.join(d, 'bench.log')):
        print('bench.log: ' + l.strip())
    if samples:
        k = [s['khz'] for s in samples]
        print(f"sampler: {len(samples)} samples over {samples[-1]['t'] - samples[0]['t']:.0f} s; clock {min(k) // 1000} to "
              f"{max(k) // 1000} MHz")


if __name__ == '__main__':
    if len(sys.argv) < 3 or sys.argv[1] not in ('headless', 'play'):
        sys.exit(__doc__)
    (headless if sys.argv[1] == 'headless' else play_mode)(sys.argv[2], '--windows' in sys.argv)
