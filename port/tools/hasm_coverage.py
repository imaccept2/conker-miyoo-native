#!/usr/bin/env python3
"""Coverage of the C rewrites of the hand-written assembly (port/hasm/*.c) on replays.

Build and run the instrumented port (PORT_COVERAGE=1 tools/miyoo/port-try.sh <VIs> PORT_INPUT=<replay> ...); the
program writes port/build/out/hasm-coverage.txt ("address count": calls per function of port/hasm, from
port/platform/host_coverage.c). This script maps the addresses to names with the port ELF's symbols, and the names
to the original routines of tools/accounting.tsv (origin hasm). A routine is matched to the rewrite function that
has its name, else to the function whose comments name its assembly label (the comment block above a function
first, then its body), else, for a label that no rewrite names (a tail that its predecessor jumps or falls into),
to the rewrite of the routine that ends where it starts. Family = the folder group of the routine's object.

  port/tools/hasm_coverage.py [--elf port/build/conker-port.elf] [--md OUT.md] NAME=coverage.txt [NAME=...]

Prints per family: routines, rewritten, reached per route and in all; the unreached routines by name; the
routines that no rewrite names. --md writes the same as a Markdown note; --detail writes every routine with its
rewrite function and call counts.
"""
import argparse
import datetime
import os
import re
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HASM = os.path.join(ROOT, 'port', 'hasm')
ACCOUNTING = os.path.join(ROOT, 'tools', 'accounting.tsv')

# Folder prefixes (of the routine's object under build/src/) -> family, first match wins.
FAMILIES = [
    ('Collision', ('game/Collision/',)),
    ('Maths', ('game/Math/', 'libultra/gu/')),
    ('MP3 decoder', ('game/Audio/Mp3Decoder/',)),
    ('Bone animation', ('game/Anim/',)),
    ('Display-list culling', ('game/Gfx/',)),
    ('Effects, shadows, waves, view tests', ('game/Prop/', 'game/Shadow/', 'game/Effects/', 'game/View/',
                                            'game/Libc/')),
    ('Script interpreter, code tree, helpers', ('game/Script/', 'game/Zone/', 'game/Debug/')),
    ('Boot and system library (port/platform replaces them)', ('init/', 'libultra/', 'debugger/')),
]


def family_of(folder):
    for name, prefixes in FAMILIES:
        if folder.startswith(prefixes):
            return name
    return 'Other'


# ---------------------------------------------------------------- ELF32 little-endian symbols
def elf_funcs(path):
    """[(value, name, source file of a local or None, global?)] of the FUNC symbols (defined ones)."""
    d = open(path, 'rb').read()
    if d[:4] != b'\x7fELF' or d[4] != 1 or d[5] != 1:
        sys.exit(f'{path}: not a 32-bit little-endian ELF')
    shoff, = struct.unpack_from('<I', d, 0x20)
    shentsize, shnum = struct.unpack_from('<HH', d, 0x2E)
    secs = [struct.unpack_from('<IIIIIIIIII', d, shoff + i * shentsize) for i in range(shnum)]
    out = []
    for s in secs:
        if s[1] != 2:  # SHT_SYMTAB
            continue
        strtab = secs[s[6]]
        st = d[strtab[4]:strtab[4] + strtab[5]]
        cur_file = None
        for off in range(s[4], s[4] + s[5], 16):
            nm, val, size, info, other, shndx = struct.unpack_from('<IIIBBH', d, off)
            name = st[nm:st.index(b'\0', nm)].decode()
            typ, bind = info & 15, info >> 4
            if typ == 4:  # STT_FILE
                cur_file = name
            elif typ == 2 and shndx != 0:
                out.append((val & ~1, name, cur_file if bind == 0 else None, bind != 0))
    return out


# ---------------------------------------------------------------- the rewrites' sources
def comment_line(l):
    t = l.strip()
    return t.startswith('/*') or t.startswith('*') or t.endswith('*/')


def source_regions(path, names):
    """{function name: (header comment text, body text)} for the functions `names` defined in `path`."""
    lines = open(path).read().splitlines()
    defs = []
    for name in names:
        pat = re.compile(r'^[A-Za-z_].*\b' + re.escape(name) + r'\s*\(')
        for i, l in enumerate(lines):
            if not pat.match(l):
                continue
            rest = '\n'.join(lines[i:i + 12])
            if '{' in rest.split(';')[0]:  # a definition, not a prototype
                j = i
                while j > 0 and comment_line(lines[j - 1]):
                    j -= 1
                defs.append((j, i, name))
                break
    defs.sort()
    regions = {}
    for k, (start, line, name) in enumerate(defs):
        end = defs[k + 1][0] if k + 1 < len(defs) else len(lines)
        regions[name] = ('\n'.join(lines[start:line]), '\n'.join(lines[line:end]))
    return regions


def map_routines(routines, rewrite_funcs):
    """routine name -> (file, function) of its rewrite, or None. rewrite_funcs: {file stem: set of names}."""
    regions = {}
    for stem, names in rewrite_funcs.items():
        src = os.path.join(HASM, stem + '.c')
        if os.path.exists(src):
            for name, (head, body) in source_regions(src, names).items():
                regions[(stem, name)] = (head, body)
    by_name = {}
    for stem, names in rewrite_funcs.items():
        for n in names:
            by_name.setdefault(n, (stem, n))
    result = {}
    for r in routines:
        if r in by_name:
            result[r] = by_name[r]
            continue
        word = re.compile(r'(?<![\w.])' + re.escape(r) + r'(?!\w)')
        first = re.compile(r'/\*[\s\-]*' + re.escape(r) + r'(?!\w)')
        best = None
        for key, (head, body) in regions.items():
            score = 0
            if first.search(head):
                score = 5
            elif word.search(head):
                score = 3
            elif first.search(body):
                score = 2
            elif word.search(body):
                score = 1
            if score and (best is None or score > best[0]):
                best = (score, key)
        result[r] = best[1] if best else None
    return result


def read_counts(path):
    counts, lost = {}, 0
    for l in open(path):
        f = l.split()
        if len(f) == 2 and f[0] == 'lost':
            lost += int(f[1])
        elif len(f) == 2:
            a = int(f[0], 16)
            counts[a] = counts.get(a, 0) + int(f[1])
    return counts, lost


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--elf', default=os.path.join(ROOT, 'port', 'build', 'conker-port.elf'))
    ap.add_argument('--md', help='write the Markdown note here')
    ap.add_argument('--detail', help='write every routine with its rewrite and counts here')
    ap.add_argument('--command', default='', help='the regenerate command, for the note')
    ap.add_argument('--note', action='append', default=[], help='a line for the note\'s Notes section')
    ap.add_argument('routes', nargs='+', help='NAME=hasm-coverage.txt (one per replay)')
    a = ap.parse_args()
    routes = [r.split('=', 1) for r in a.routes]

    # the original routines
    routines = []  # (name, folder, family)
    span = {}  # name -> (address, bytes)
    for l in open(ACCOUNTING):
        f = l.rstrip('\n').split('\t')
        if len(f) >= 7 and f[4] == 'hasm':
            folder = os.path.dirname(f[6].replace('build/src/', '', 1)) + '/'
            routines.append((f[0], folder, family_of(folder)))
            span[f[0]] = (int(f[1], 16), int(f[2]))

    # the rewrite functions: FUNC symbols whose source file is port/hasm/*.c (globals from the objects)
    hasm_stems = sorted(f[:-2] for f in os.listdir(HASM) if f.endswith('.c'))
    obj_dir = os.path.join(ROOT, 'port', 'build', 'hasm')
    global_file = {}
    for stem in hasm_stems:
        for ext in ('.cov.o', '.o'):
            o = os.path.join(obj_dir, stem + ext)
            if os.path.exists(o):
                for _, name, _, glob in elf_funcs(o):
                    if glob:
                        global_file[name] = stem
                break
    addr_fn = {}  # address -> (stem, name)
    rewrite_funcs = {s: set() for s in hasm_stems}
    native = set()  # every function name the port defines
    for val, name, src, glob in elf_funcs(a.elf):
        native.add(name)
        stem = global_file.get(name) if glob else (src[:-2] if src and src[:-2] in rewrite_funcs else None)
        if stem:
            rewrite_funcs[stem].add(name)
            addr_fn.setdefault(val, (stem, name))

    mapping = map_routines([r[0] for r in routines], rewrite_funcs)
    # a label no rewrite names, that starts where another routine ends: part of that routine's rewrite
    ends = {a + n: r for r, (a, n) in span.items()}
    tail_of = {}
    for r, _, _ in routines:
        p = r
        while not mapping[r] and r not in native and span[p][0] in ends:
            p = ends[span[p][0]]
            if mapping[p]:
                mapping[r], tail_of[r] = mapping[p], p
    unmapped_native = {r for r, _, _ in routines if not mapping[r] and r in native}

    # counts per rewrite function, per route
    fn_counts = []
    lost_total = 0
    for _, path in routes:
        counts, lost = read_counts(path)
        lost_total += lost
        per = {}
        for addr, n in counts.items():
            if addr in addr_fn:
                per[addr_fn[addr]] = per.get(addr_fn[addr], 0) + n
        fn_counts.append(per)

    fams = [f for f, _ in FAMILIES] + ['Other']
    rows, unreached, unnamed, detail = [], {}, {}, []
    for fam in fams:
        rs = [r for r in routines if r[2] == fam]
        if not rs:
            continue
        mapped = [r for r in rs if mapping[r[0]]]
        reached = [[r for r in mapped if per.get(mapping[r[0]], 0)] for per in fn_counts]
        anyr = [r for r in mapped if any(per.get(mapping[r[0]], 0) for per in fn_counts)]
        fns = {mapping[r[0]] for r in mapped}
        calls = [sum(per.get(fn, 0) for fn in fns) for per in fn_counts]
        rows.append((fam, len(rs), len(mapped), [len(x) for x in reached], len(anyr), calls))
        unreached[fam] = [r[0] for r in mapped if r not in anyr]
        unnamed[fam] = [r[0] for r in rs if not mapping[r[0]]]
        for r in rs:
            fn = mapping[r[0]]
            how = f' (tail of {tail_of[r[0]]})' if r[0] in tail_of else ''
            if not fn and r[0] in unmapped_native:
                how = ' (defined outside port/hasm)'
            detail.append('\t'.join([fam, r[1], r[0], (f'{fn[0]}.c:{fn[1]}' if fn else '-') + how] +
                                    [str(per.get(fn, 0)) if fn else '-' for per in fn_counts]))

    names = [n for n, _ in routes]
    out = []
    out.append('| Family | Routines | Rewritten | ' + ' | '.join(f'Reached: {n}' for n in names) +
               ' | Reached: all | ' + ' | '.join(f'Calls: {n}' for n in names) + ' |')
    out.append('|---|' + '---:|' * (3 + 2 * len(names)))
    for fam, total, mapped, reached, anyr, calls in rows:
        out.append(f'| {fam} | {total} | {mapped} | ' + ' | '.join(map(str, reached)) + f' | {anyr} | ' +
                   ' | '.join(f'{c:,}' for c in calls) + ' |')
    tot = [sum(r[i] for r in rows) for i in (1, 2, 4)]
    out.append(f'| **All** | {tot[0]} | {tot[1]} | ' +
               ' | '.join(str(sum(r[3][i] for r in rows)) for i in range(len(names))) + f' | {tot[2]} | ' +
               ' | '.join(f'{sum(r[5][i] for r in rows):,}' for i in range(len(names))) + ' |')
    table = '\n'.join(out)

    lists = []
    for fam in fams:
        if unreached.get(fam):
            lists.append(f'- **{fam}** ({len(unreached[fam])}): ' + ', '.join(f'`{n}`' for n in unreached[fam]))
    nolist = []
    for fam in fams:
        if not unnamed.get(fam):
            continue
        if fam.startswith('Boot'):  # replaced as a whole, not routine by routine
            n = len([x for x in unnamed[fam] if x in unmapped_native])
            nolist.append(f'- **{fam}** ({len(unnamed[fam])}): not rewritten; {n} of them have a port/platform '
                          'function of the same name')
            continue
        nolist.append(f'- **{fam}** ({len(unnamed[fam])}): ' + ', '.join(
            f'`{x}`' + (' (port/platform defines it)' if x in unmapped_native else '') for x in unnamed[fam]))

    print(table)
    print('\nRewritten but not reached:\n' + ('\n'.join(lists) or '- none'))
    print('\nNo rewrite names them:\n' + ('\n'.join(nolist) or '- none'))
    if lost_total:
        print(f'\nwarning: {lost_total} calls lost (the coverage table was full)')

    if a.detail:
        with open(a.detail, 'w') as f:
            f.write('\t'.join(['family', 'folder', 'routine', 'rewrite'] + names) + '\n' + '\n'.join(detail) + '\n')
    if a.md:
        commit = subprocess.run(['git', '-C', ROOT, 'rev-parse', '--short', 'HEAD'], capture_output=True,
                                text=True).stdout.strip()
        with open(a.md, 'w') as f:
            f.write('# Coverage of the hand-written routines\' C rewrites on the replays\n\n')
            f.write(f'{datetime.date.today().isoformat()}, port/hasm as of commit {commit}. Routes: ' +
                    ', '.join(f'`{n}`' for n in names) + '. A routine (an entry of `tools/accounting.tsv` with '
                    'origin hasm) counts as reached when the port/hasm function that rewrites it ran at least once '
                    '(the function with its name, else the one whose comments name its label; routines that share '
                    'one rewrite function are reached together). Calls: entries of the family\'s rewrite functions.'
                    '\n\n')
            f.write('Function-level: a label inside a reached function counts as reached even if its branch never ran. '
                    'Tails (labels that no rewrite names, which the routine before them jumps or falls into) count '
                    'with that routine.\n\n')
            f.write(table + '\n\n## Rewritten but not reached\n\n' + ('\n'.join(lists) or '- none') + '\n\n')
            f.write('## No rewrite names them\n\n' + ('\n'.join(nolist) or '- none') + '\n\n')
            if a.note:
                f.write('## Notes\n\n' + ''.join(f'- {n}\n' for n in a.note) + '\n')
            if a.command:
                f.write('## Regenerate\n\n```\n' + a.command.strip() + '\n```\n')


if __name__ == '__main__':
    main()
