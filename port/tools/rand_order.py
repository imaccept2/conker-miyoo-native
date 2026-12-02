#!/usr/bin/env python3
"""rand_order.py -- the order in which IDO and GCC make the random-number calls of one statement.

C leaves the order of calls inside one expression open (function arguments, operands of one operator), and every
call to the generator advances gRandomState, so IDO and GCC can hand the same values to different places. This tool reads each compiler's real order from its own object code:

1. Scan: every statement of game C (outside TARGET_MIYOO blocks) with two or more calls that draw: math_random,
   math_randomU8, math_randomFloat, every function whose body calls one (transitively, over conker/src and
   port/hasm), and every macro whose body does. `--kind alloc` lists heap allocation (heap_alloc and its callers).
2. IDO (the N64 build's command, conker-n64-arm64 image): IDO's line table is per statement, so a copy renames
   each listed call to an extern of its own with the same prototype (`math_random__ro3_2`, declared at the top of
   the function); the relocations then name the calls. GCC (build_port.py's command without the f2i wrapper,
   conker-miyoo-gcc image): a copy with a line break before each listed call; GCC's line table names them.
   Both copies must give the original's .text (IDO: jal fields masked); `text!` flags any that does not.
3. The address order of those calls is the compiler's order (straight-line code: the execution order).

  port/tools/rand_order.py [--kind rand|alloc] [--only SUBSTR] [-v] [--no-compile]
      prints the statements that differ or have flags other than cond (-v: all) and writes
      port/build/rand_order/<kind>.tsv (<kind>-only.tsv with --only, a comma-separated list of path parts)

Orders are the statement's calls numbered in source order, nested calls included (an argument's call always comes
before the call it is an argument of). Flags: `cond` (?:, && or || in the statement: some calls are conditional,
address order need not be execution order: check by hand), `miss<compiler>` (a call not found: inlined, folded or
not compiled), `dup<compiler>` (a call found twice), `text!<compiler>` (the copy's code differs from the original's).
Statements already rewritten in TARGET_MIYOO blocks are not listed (the scan skips both branches); the nine that
differed use PORT_RAND_FLIPS_RL (port/include/port_game.h).
"""
import json
import os
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
GAME = os.path.join(ROOT, 'conker')
WORK = os.path.join(ROOT, 'port', 'build', 'rand_order')
BASE = {'rand': {'math_random', 'math_randomU8', 'math_randomFloat'}, 'alloc': {'heap_alloc'}}
IDENT_CALL = re.compile(r'\b([A-Za-z_]\w*)\s*\(')
KEYWORDS = {'if', 'while', 'for', 'switch', 'return', 'sizeof', 'do', 'else', 'case'}
MACRO_DEFS = {}  # path -> macro name -> (params, body) of the macros that draw


# ---------------------------------------------------------------- source scanning (host)
def blank(text):
    """Comments and string/char literals replaced by spaces (newlines kept), so offsets stay valid."""
    out = list(text)
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if text.startswith('/*', i):
            j = text.find('*/', i + 2)
            j = n if j < 0 else j + 2
        elif text.startswith('//', i):
            j = text.find('\n', i)
            j = n if j < 0 else j
        elif c in '"\'':
            j = i + 1
            while j < n and text[j] != c and text[j] != '\n':
                j += 2 if text[j] == '\\' else 1
            j += 1
        else:
            i += 1
            continue
        for k in range(i, min(j, n)):
            if out[k] != '\n':
                out[k] = ' '
        i = j
    return ''.join(out)


def pp_mask(text):
    """(start, end, tag) per line: 'pp' for preprocessor lines, 'miyoo' / 'n64' inside a TARGET_MIYOO block (the
    port's or the N64's branch), None for other code."""
    ranges, stack, pos, cont = [], [], 0, False
    for line in text.split('\n'):
        end = pos + len(line) + 1
        s = line.strip()
        if cont or s.startswith('#'):
            was_cont = cont
            cont = line.rstrip().endswith('\\')
            if not was_cont:
                d = s[1:].strip()
                if d.startswith('if'):
                    stack.append('n64' if 'TARGET_MIYOO' in d and (d.startswith('ifndef') or '!defined' in d) else
                                 'miyoo' if 'TARGET_MIYOO' in d else 'other')
                elif d.startswith('el') and stack:
                    stack[-1] = {'miyoo': 'n64', 'n64': 'miyoo'}.get(stack[-1], 'other')
                elif d.startswith('endif') and stack:
                    stack.pop()
            ranges.append((pos, end, 'pp'))
        else:
            ranges.append((pos, end, 'miyoo' if 'miyoo' in stack else 'n64' if 'n64' in stack else None))
        pos = end
    return ranges


def active(code, drop=('n64', 'pp')):
    """Blanked code with preprocessor lines and the N64 branches of TARGET_MIYOO blocks blanked too (braces
    balance)."""
    out = list(code)
    for a, b, tag in pp_mask(code):
        if tag in drop:
            for k in range(a, min(b, len(out))):
                if out[k] != '\n':
                    out[k] = ' '
    return ''.join(out)


def functions(code):
    """(name, body start, body end) of each top-level function definition in blanked code."""
    out, depth, m, start = [], 0, None, 0
    for i, c in enumerate(code):
        if c == '{':
            if depth == 0:
                m = re.search(r'([A-Za-z_]\w*)\s*\([^;{}]*\)\s*$', code[max(0, i - 400):i])
                start = i
            depth += 1
        elif c == '}':
            depth -= 1
            if depth == 0 and m:
                if m.group(1) not in KEYWORDS:
                    out.append((m.group(1), start, i))
                m = None
    return out


def top_blocks(code):
    """(start, end) of each top-level brace block (a statement can only sit in a function body)."""
    out, depth, start = [], 0, 0
    for i, c in enumerate(code):
        if c == '{':
            if depth == 0:
                start = i
            depth += 1
        elif c == '}':
            depth -= 1
            if depth == 0:
                out.append((start, i))
    return out


def source_files():
    for top in (os.path.join(GAME, 'src'), os.path.join(ROOT, 'port', 'hasm')):
        for d, _, fs in sorted(os.walk(top)):
            for f in sorted(fs):
                if f.endswith('.c'):
                    yield os.path.join(d, f)


def drawing_set(kind):
    """The functions that draw (transitively), and per file the macros that do."""
    bodies, macros = {}, {}
    for p in source_files():
        raw = blank(open(p, errors='replace').read())
        code = active(raw)
        for name, a, b in functions(code):
            bodies.setdefault(name, set()).update(IDENT_CALL.findall(code[a:b]))
        for m in re.finditer(r'^[ \t]*#[ \t]*define[ \t]+(\w+)\(([^)]*)\)((?:.*\\\n)*.*)$', raw, re.M):
            macros.setdefault(p, {})[m.group(1)] = (m.group(2), m.group(3).replace('\\\n', ' '))
    draw = set(BASE[kind])
    changed = True
    while changed:
        changed = False
        for name, calls in bodies.items():
            if name not in draw and calls & draw:
                draw.add(name)
                changed = True
    file_macros = {}
    for p, ms in macros.items():
        local = set()
        for _ in range(3):
            for name, (_, body) in ms.items():
                if set(IDENT_CALL.findall(body)) & (draw | local):
                    local.add(name)
        if local:
            file_macros[p] = local
            MACRO_DEFS[p] = {n: ms[n] for n in local}
    return draw, file_macros


def statements(path, names):
    """[(first line, [call offsets], [callee names], text, cond)] of each statement with two or more drawing calls,
    outside TARGET_MIYOO blocks."""
    text = open(path, errors='replace').read()
    code = blank(text)
    tags = pp_mask(code)
    out, start, calls, ti = [], None, [], 0
    for i, c in enumerate(code):
        while tags[ti][1] <= i:
            ti += 1
        if tags[ti][2] is not None:
            continue
        if c in ';{}':
            if len(calls) >= 2:
                seg = code[start:i]
                out.append((text.count('\n', 0, start) + 1, [o for o, _ in calls], [n for _, n in calls],
                            ' '.join(seg.split()), bool(re.search(r'\?|&&|\|\|', seg))))
            start, calls = None, []
            continue
        if start is None and not c.isspace():
            start = i
        if (c.isalpha() or c == '_') and (i == 0 or not (code[i - 1].isalnum() or code[i - 1] == '_')):
            m = re.match(r'([A-Za-z_]\w*)\s*\(', code[i:i + 80])
            if m and m.group(1) in names:
                calls.append((i, m.group(1)))
    return out


def scan(kind, only=None):
    draw, file_macros = drawing_set(kind)
    table = {}
    for p in source_files():
        if not p.startswith(os.path.join(GAME, 'src', 'game')):
            continue
        rel = os.path.relpath(p, GAME)
        if only and not any(o in rel for o in only.split(',')):
            continue
        st = statements(p, draw | file_macros.get(p, set()))
        if st:
            table[rel] = st
    return draw, file_macros, table


# ---------------------------------------------------------------- the two copies (host)
def write_split(rel, sts):
    """The GCC copy: a line break before each listed call. Returns, per statement, each call's new line."""
    text = open(os.path.join(GAME, rel), errors='replace').read()
    offs = sorted(o for s in sts for o in s[1])
    pieces, last = [], 0
    for o in offs:
        pieces += [text[last:o], '\n']
        last = o
    pieces.append(text[last:])
    dst = os.path.join(WORK, 'split', rel)
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    open(dst, 'w').write(''.join(pieces))
    return [[text.count('\n', 0, o) + 1 + offs.index(o) + 1 for o in s[1]] for s in sts]


def check_proto(chunk, name):
    m = re.match(r'^\s*([^(){};=]*?)\b' + name + r'\s*\((.*)\)\s*$', chunk, re.S)
    if not m or 'typedef' in m.group(1):
        return None
    prefix = re.sub(r'\b(static|extern|inline|__inline)\b', '', m.group(1))
    return ' '.join(prefix.split()), ' '.join(m.group(2).split())


def prototype(pp, name):
    """name's declaration as the file sees it after IDO's preprocessor: (text before the name, parameters)."""
    code = '\n'.join(l for l in pp.split('\n') if not l.startswith('#'))
    depth, chunk, found = 0, [], None
    for c in code:
        if c == '{':
            if depth == 0:
                found = found or check_proto(''.join(chunk), name)
                chunk = []
            depth += 1
        elif c == '}':
            depth -= 1
            if depth == 0:
                chunk = []
        elif depth == 0:
            if c == ';':
                r = check_proto(''.join(chunk), name)
                if r:
                    return r
                chunk = []
            else:
                chunk.append(c)
    return found


def tag_name(name, si, k):
    return f'{name}__ro{si}_{k}'


def write_tagged(rel, sts, draw):
    """The IDO copy: each listed call renamed to an extern of its own, declared at the top of its function; a listed
    macro use becomes a copy of the macro whose drawing calls are renamed. Returns the problems found."""
    path = os.path.join(GAME, rel)
    text = open(path, errors='replace').read()
    funcs = top_blocks(active(blank(text)))  # function bodies, K&R definitions included
    pp = open(os.path.join(WORK, 'pp', rel + '.i'), errors='replace').read()
    edits, decls, problems, protos = [], {}, [], {}
    mdefs = MACRO_DEFS.get(path, {})

    def declare(fstart, name, tag):
        if name not in protos:
            protos[name] = prototype(pp, name)
        if not protos[name]:
            problems.append(f'no prototype for {name}')
            return
        decls.setdefault(fstart, []).append(f'extern {protos[name][0]} {tag}({protos[name][1]});')
    for si, s in enumerate(sts):
        fstart = next((a for a, b in funcs if a < s[1][0] < b), None)
        if fstart is None:
            problems.append(f'line {s[0]}: not inside a function')
            continue
        for k, (o, name) in enumerate(zip(s[1], s[2]), 1):
            tag = tag_name(name, si, k)
            edits.append((o, len(name), tag))
            if name in mdefs:
                params, body = mdefs[name]
                for n in set(IDENT_CALL.findall(body)) & (draw | set(mdefs)):
                    body = re.sub(r'\b' + n + r'(?=\s*\()', tag_name(n, si, k), body)
                    if n not in mdefs:
                        declare(fstart, n, tag_name(n, si, k))
                decls.setdefault(fstart, []).append(f'\n#define {tag}({params}) {body}\n')
            else:
                declare(fstart, name, tag)
    for fstart, ds in decls.items():
        edits.append((fstart + 1, 0, ' ' + ' '.join(dict.fromkeys(ds)) + ' '))
    out = text
    for o, n, rep in sorted(edits, key=lambda e: e[0], reverse=True):
        out = out[:o] + rep + out[o + n:]
    dst = os.path.join(WORK, 'tag', rel)
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    open(dst, 'w').write(out)
    return problems


# ---------------------------------------------------------------- compiling (inside the containers)
def ido_command(rel):
    obj = os.path.join('build', rel + '.o')
    r = subprocess.run(['make', '-n', '-W', rel, obj], capture_output=True, text=True)
    cmd = next(l for l in r.stdout.splitlines() if l.startswith('/opt/ido/'))
    return cmd.replace(f' -o {obj} {rel}', '').replace(' -c ', f' -c -I {os.path.dirname(rel)} ', 1)


def run_all(fn, items):
    with ThreadPoolExecutor(4) as ex:
        for res in ex.map(fn, items):
            for l in res:
                print(l)


def ido_pp(rels):
    def one(rel):
        o = os.path.join(WORK, 'pp', rel + '.i')
        os.makedirs(os.path.dirname(o), exist_ok=True)
        # the N64 build's own cpp line (IDO's -E rejects apostrophes in // comments); for the prototypes only
        flags = re.sub(r'-I (\S+)', r'-I\1', ' '.join(ido_command(rel).split()))
        flags = ' '.join(re.findall(r'(?:^|\s)(-D\S+|-I\S+)', flags))
        p = subprocess.run(f'cpp -nostdinc {flags} -D_LANGUAGE_C -D__sgi {rel} > {o}', shell=True,
                           capture_output=True, text=True)
        return [f'{rel}: IDO cpp failed: {p.stderr[-300:]}'] if p.returncode else []
    run_all(one, rels)


def ido_main(rels):
    def one(rel):
        cmd, res = ido_command(rel), []
        for tag, s in (('orig', rel), ('copy', os.path.join(WORK, 'tag', rel))):
            o = os.path.join(WORK, 'ido', rel + f'.{tag}.o')
            os.makedirs(os.path.dirname(o), exist_ok=True)
            p = subprocess.run(cmd + f' -o {o} {s}', shell=True, capture_output=True, text=True)
            if p.returncode:
                res.append(f'{rel}: IDO failed ({tag}): {p.stderr[-400:]}')
        return res
    run_all(one, rels)
    dump(rels, 'ido', 'mips-linux-gnu-objdump')


def gcc_main(rels):
    sys.path.insert(0, os.path.join(ROOT, 'port', 'tools'))
    import build_port as bp
    bp.per_file_defines()
    sysinc = bp.gcc_include()

    def one(rel):
        res = []
        for tag, s in (('orig', rel), ('copy', os.path.join(WORK, 'split', rel))):
            o = os.path.join(WORK, 'gcc', rel + f'.{tag}.o')
            os.makedirs(os.path.dirname(o), exist_ok=True)
            cmd = bp.compile_cmd(rel[len('src/'):-2], sysinc, s, o)
            cmd = cmd[cmd.index(bp.CC):]
            cmd[1:1] = ['-I', os.path.dirname(rel)]
            p = subprocess.run(cmd, capture_output=True, text=True)
            if p.returncode:
                res.append(f'{rel}: GCC failed ({tag}): {p.stderr[-400:]}')
        return res
    run_all(one, rels)
    dump(rels, 'gcc', bp.CROSS + 'objdump')


def dump(rels, comp, objdump):
    for rel in rels:
        base = os.path.join(WORK, comp, rel)
        for tag in ('orig', 'copy'):
            if os.path.exists(f'{base}.{tag}.o'):
                subprocess.run([objdump.replace('objdump', 'objcopy'), '-O', 'binary', '-j', '.text',
                                f'{base}.{tag}.o', f'{base}.{tag}.text'])
        if os.path.exists(base + '.copy.o'):
            with open(base + '.dis', 'w') as f:
                subprocess.run([objdump, '-drl' if comp == 'gcc' else '-dr', base + '.copy.o'], stdout=f)


# ---------------------------------------------------------------- reading the objects (host)
INSN = re.compile(r'^\s*([0-9a-f]+):\s+[0-9a-f]{8}\s+(\S+)')
CALL_OPS = {'jal', 'bl', 'blx', 'b'}
RELOC = re.compile(r'^\s*([0-9a-f]+): R_(?:MIPS_26|ARM_CALL|ARM_JUMP24|ARM_PC24)\s+(\S+)')
LINE = re.compile(r'^(\S+\.c):(\d+)')


def calls_in(path, copy_name):
    """[(address, line, target)] of the call instructions of a disassembly (line: in the copy, else None)."""
    out, line, pending = [], None, None
    for l in open(path, errors='replace'):
        m = LINE.match(l)
        if m:
            line = int(m.group(2)) if m.group(1).endswith(copy_name) else None
            continue
        m = RELOC.match(l)
        if m and pending and int(m.group(1), 16) == pending[0]:
            tgt = re.sub(r'[+-]0x[0-9a-f]+$', '', m.group(2))
            if tgt.startswith('.') and pending[2]:  # a call into this object's own .text
                tgt = pending[2]
            out.append((pending[0], pending[1], tgt))
            pending = None
            continue
        m = INSN.match(l)
        if m:
            pending = None
            if m.group(2) in CALL_OPS:
                tm = re.search(r'<([A-Za-z_]\w*)>\s*$', l)
                pending = (int(m.group(1), 16), line, tm.group(1) if tm else None)
    return out


def masked_text(path):
    """.text with the jal targets cleared (renamed calls are externs, the original's may be local)."""
    data = bytearray(open(path, 'rb').read())
    for i in range(0, len(data) - 3, 4):
        if data[i] >> 2 == 3:
            data[i] &= 0xFC
            data[i + 1:i + 4] = b'\0\0\0'
    return bytes(data)


def first_seen(seq):
    out = []
    for k in seq:
        if k not in out:
            out.append(k)
    return out, len(out) != len(seq)


def ido_order(calls, si, n):
    tag = re.compile(r'__ro' + str(si) + r'_(\d+)$')
    return first_seen([int(m.group(1)) for _, _, t in sorted(calls) for m in [tag.search(t)] if m])


def gcc_order(calls, lines, names, draw, macros):
    want = {ln: k for k, ln in enumerate(lines)}
    seq = []
    for _, ln, tgt in sorted(calls):
        k = want.get(ln)
        if k is not None and (tgt == names[k] or (names[k] in macros and tgt in draw)):
            seq.append(k + 1)
    return first_seen(seq)


def docker(image, arch, mount, args):
    env = dict(os.environ, PATH=os.path.expanduser('~/.docker/bin') + ':/opt/homebrew/bin:' + os.environ['PATH'])
    me = os.path.relpath(os.path.abspath(__file__), ROOT)
    return subprocess.Popen(['docker', 'run', '--rm', '--platform', arch, '--network', 'none', '--user',
                             f'{os.getuid()}:{os.getgid()}', '-e', 'HOME=/tmp', '-v', f'{ROOT}:{mount}', '-w',
                             f'{mount}/conker', image, 'python3', f'{mount}/{me}'] + args, env=env)


def main():
    args = sys.argv[1:]
    if args and args[0] in ('--ido-pp', '--ido', '--gcc'):
        rels = json.load(open(os.path.join(WORK, 'files.json')))
        {'--ido-pp': ido_pp, '--ido': ido_main, '--gcc': gcc_main}[args[0]](rels)
        return 0
    kind = args[args.index('--kind') + 1] if '--kind' in args else 'rand'
    only = args[args.index('--only') + 1] if '--only' in args else None
    draw, file_macros, table = scan(kind, only)
    os.makedirs(WORK, exist_ok=True)
    rels = sorted(table)
    json.dump(rels, open(os.path.join(WORK, 'files.json'), 'w'))
    lines = {rel: write_split(rel, sts) for rel, sts in table.items()}
    if '--no-compile' not in args:
        docker('conker-n64-arm64', 'linux/arm64', '/conker', ['--ido-pp']).wait()
    problems = {rel: write_tagged(rel, sts, draw) for rel, sts in table.items()}
    if '--no-compile' not in args:
        jobs = [docker('conker-n64-arm64', 'linux/arm64', '/conker', ['--ido']),
                docker('conker-miyoo-gcc', 'linux/amd64', '/src', ['--gcc'])]
        for j in jobs:
            j.wait()
    rows = []
    for rel in rels:
        res = {}
        for comp in ('ido', 'gcc'):
            base = os.path.join(WORK, comp, rel)
            a, b = base + '.orig.text', base + '.copy.text'
            mask = masked_text if comp == 'ido' else (lambda p: open(p, 'rb').read())
            same = os.path.exists(a) and os.path.exists(b) and mask(a) == mask(b)
            res[comp] = (same, calls_in(base + '.dis', os.path.basename(rel)) if os.path.exists(base + '.dis') else [])
        macros = file_macros.get(os.path.join(GAME, rel), set())
        for si, ((line, offs, names, text, cond), ls) in enumerate(zip(table[rel], lines[rel])):
            flags, orders = [], {}
            for comp in ('ido', 'gcc'):
                same, calls = res[comp]
                o, dup = ido_order(calls, si, len(names)) if comp == 'ido' else \
                    gcc_order(calls, ls, names, draw, macros)
                orders[comp] = o
                flags += [f'text!{comp}'] * (not same) + [f'miss{comp}'] * (len(o) != len(names)) + \
                    [f'dup{comp}'] * dup
            flags += ['cond'] * cond
            if problems[rel]:
                flags.append('tagprob')
            differ = orders['ido'] != orders['gcc']
            rows.append((f'{rel}:{line}', ' '.join(map(str, orders['ido'])), ' '.join(map(str, orders['gcc'])),
                         'DIFFER' if differ else 'same', ','.join(flags), ' '.join(names), text[:200]))
    table_name = f'{kind}-only.tsv' if only else f'{kind}.tsv'
    with open(os.path.join(WORK, table_name), 'w') as f:
        f.write('where\tido\tgcc\tresult\tflags\tcalls\tstatement\n')
        for r in rows:
            f.write('\t'.join(r) + '\n')
    for rel, pr in problems.items():
        for p in sorted(set(pr)):
            print(f'{rel}: {p}')
    for r in rows:
        if '-v' in args or r[3] == 'DIFFER' or r[4].replace('cond', '').strip(','):
            print(f'{r[0]:62} ido {r[1]:10} gcc {r[2]:10} {r[3]:6} {r[4]}')
    nd = sum(r[3] == 'DIFFER' for r in rows)
    print(f'{len(rows)} statements with two or more {kind} calls in {len(rels)} files, {nd} differ '
          f'({len(draw)} functions draw; table {os.path.relpath(WORK, ROOT)}/{table_name})')
    return 0


if __name__ == '__main__':
    sys.exit(main())
