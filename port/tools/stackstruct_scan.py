# Stack structs whose address a function passes on (to a constructor that copies them, memcpy, ..) while some of their
# fields are never set in that function. Host clang's JSON
# AST of every game C file, port flags. One line per struct: file, function, variable, type, the calls that take its
# address (callee#argument), the fields never assigned (padding included). Assignments only: a field filled through a
# pointer or by a callee shows as unset. About 2 minutes.
#   python3 port/tools/stackstruct_scan.py . port/build/stackstruct.txt
import json, os, re, subprocess, sys
from multiprocessing import Pool

REPO = os.path.abspath(sys.argv[1])
OUT = sys.argv[2]
sys.path.insert(0, os.path.join(REPO, 'port', 'tools'))
import build_port as bp
bp.ROOT = REPO
bp.GAME = os.path.join(REPO, 'conker')
bp.PORT = os.path.join(REPO, 'port')
bp.per_file_defines()
RES = subprocess.run(['clang', '-print-resource-dir'], capture_output=True, text=True).stdout.strip()
DEFS = [f for f in bp.CFLAGS if f.startswith('-D')]
INC = ['-I', os.path.join(bp.PORT, 'include'), '-I', '.', '-I', 'include', '-I', 'include/2.0L', '-I',
       'include/2.0L/PR', '-I', 'include/libc', '-I', 'src/libultra/os', '-I', 'src/libultra/audio', '-I',
       'src/libultra/io', '-I', 'src']
FORCE = ['-include', os.path.join(bp.PORT, 'include', 'port_game.h')]


def walk(n, fn, stack):
    fn(n, stack)
    stack.append(n)
    for c in n.get('inner', ()):
        walk(c, fn, stack)
    stack.pop()


def one(rel):
    src = os.path.join(bp.GAME, 'src', rel + '.c')
    cmd = ['clang', '-target', 'armv7a-linux-gnueabihf', '-fsyntax-only', '-std=gnu89', '-nostdinc', '-w',
           '-fsigned-char', '-isystem', RES + '/include'] + DEFS + bp.PER_FILE.get(rel, []) + FORCE + INC + \
          ['-Xclang', '-ast-dump=json', src]
    r = subprocess.run(cmd, cwd=bp.GAME, capture_output=True, text=True)
    if r.returncode or not r.stdout:
        return [f'{rel}: clang failed {r.stderr[:300]!r}']
    tu = json.loads(r.stdout)
    records, typedefs = {}, {}  # id -> (name, kind, [(field name, qualType, record id or None)]); typedef -> id

    def rec_of(t):  # a type node's RecordType decl id
        if t.get('kind') == 'RecordType':
            return t['decl']['id']
        for c in t.get('inner', ()):
            x = rec_of(c)
            if x:
                return x
        return None

    byname = {}

    def collect(n, stack):
        k = n.get('kind')
        if k == 'RecordDecl' and n.get('completeDefinition'):
            # nested record fields: match by the field's type naming an inner record
            inner = [c for c in n.get('inner', ()) if c.get('kind') == 'RecordDecl']
            fl = []
            for c in n.get('inner', ()):
                if c.get('kind') == 'FieldDecl':
                    t = c['type'].get('desugaredQualType', c['type']['qualType'])
                    rid = None
                    m = re.match(r'^(struct|union) (\w+)$', t)
                    if m:
                        rid = ('name', m.group(2))
                    elif 'unnamed' in t or 'anonymous' in t:
                        for ic in inner:
                            if ic.get('loc', {}).get('offset') is not None and str(ic['loc'].get('line', '')) in t:
                                rid = ic['id']
                        if rid is None and inner:
                            rid = inner[-1]['id']
                    fl.append((c.get('name', ''), t, rid))
            records[n['id']] = (n.get('name', ''), n.get('tagUsed'), fl)
            if n.get('name'):
                byname[n['name']] = n['id']
        elif k == 'TypedefDecl':
            for c in n.get('inner', ()):
                x = rec_of(c)
                if x:
                    typedefs[n['name']] = x

    walk(tu, collect, [])

    def resolve(rid):
        if isinstance(rid, tuple):
            return byname.get(rid[1])
        return rid

    def type_rec(t):
        q = t.get('desugaredQualType', t['qualType'])
        m = re.match(r'^(?:struct|union) (\w+)$', q)
        if m and m.group(1) in byname:
            return byname[m.group(1)]
        if t['qualType'] in typedefs:
            return typedefs[t['qualType']]
        return None

    def leaves(rid, prefix, depth=0):
        name, tag, fl = records.get(rid, ('', 'struct', []))
        out = []
        for f, t, sub in fl:
            p = prefix + (f,)
            r = resolve(sub) if sub else None
            if r in records and depth < 4 and '[' not in t:
                if records[r][1] == 'union':
                    out.append((p, t, True))
                else:
                    out.extend(leaves(r, p, depth + 1))
            else:
                out.append((p, t, False))
        return out

    res = []
    for fdecl in tu.get('inner', ()):
        if fdecl.get('kind') != 'FunctionDecl' or not any(c.get('kind') == 'CompoundStmt' for c in fdecl.get('inner', ())):
            continue
        if fdecl.get('loc', {}).get('includedFrom') or fdecl.get('range', {}).get('begin', {}).get('includedFrom'):
            continue
        vars_ = {}  # id -> (name, record id)
        setpaths, addr, whole = {}, {}, {}

        def visit(n, stack):
            k = n.get('kind')
            if k == 'VarDecl' and n.get('storageClass') not in ('static', 'extern') and 'init' not in n:
                rid = type_rec(n['type'])
                if rid and records.get(rid, ('', '', None))[1] == 'struct':
                    vars_[n['id']] = (n['name'], rid, n['type']['qualType'])
            if k == 'DeclRefExpr' and n.get('referencedDecl', {}).get('id') in vars_:
                vid = n['referencedDecl']['id']
                # climb: member chain, then what uses it
                path, i = [], len(stack) - 1
                while i >= 0 and stack[i].get('kind') in ('MemberExpr', 'ImplicitCastExpr', 'ParenExpr', 'ArraySubscriptExpr'):
                    s = stack[i]
                    if s['kind'] == 'MemberExpr' and not s.get('isArrow'):
                        path.append(s['name'])
                    elif s['kind'] == 'ArraySubscriptExpr':
                        # the subscripted thing must be our chain (first child)
                        pass
                    elif s['kind'] == 'ImplicitCastExpr' and s.get('castKind') == 'LValueToRValue':
                        break
                    i -= 1
                user = stack[i] if i >= 0 else {}
                child = stack[i + 1] if i + 1 < len(stack) else n
                uk = user.get('kind')
                setit = False
                if uk in ('BinaryOperator', 'CompoundAssignOperator') and user.get('opcode', '').endswith('=') and \
                        user.get('opcode') not in ('==', '!=', '<=', '>=') and user['inner'][0] is child:
                    setit = True
                elif uk == 'UnaryOperator' and user.get('opcode') in ('&', '++', '--'):
                    setit = True
                    if user.get('opcode') == '&' and not path:
                        # address of the whole struct: who gets it
                        j = i - 1
                        while j >= 0 and stack[j].get('kind') in ('ImplicitCastExpr', 'CStyleCastExpr', 'ParenExpr'):
                            j -= 1
                        callee = '?'
                        if j >= 0 and stack[j].get('kind') == 'CallExpr':
                            c0 = stack[j]['inner'][0]
                            def nm(x):
                                if x.get('kind') == 'DeclRefExpr':
                                    return x['referencedDecl'].get('name', '?')
                                for y in x.get('inner', ()):
                                    r = nm(y)
                                    if r:
                                        return r
                                return None
                            callee = nm(c0) or '?'
                            argi = stack[j]['inner'].index(stack[j + 1]) - 1 if stack[j + 1] in stack[j]['inner'] else -1
                            callee += f'#{argi}'
                        else:
                            callee = (stack[j].get('kind') if j >= 0 else '?')
                        addr.setdefault(vid, []).append(callee)
                        return
                if setit:
                    setpaths.setdefault(vid, set()).add(tuple(path))

        for c in fdecl.get('inner', ()):
            if c.get('kind') == 'CompoundStmt':
                walk(c, visit, [])
        for vid, (vname, rid, tname) in vars_.items():
            if vid not in addr:
                continue
            sp = setpaths.get(vid, set())
            if () in sp:
                continue
            unset = []
            for p, t, isunion in leaves(rid, ()):
                if any(p[:len(s)] == s for s in sp):
                    continue
                if any(s[:len(p)] == p for s in sp):  # part of it set (array element, union member, inner)
                    continue
                unset.append('.'.join(p))
            if unset:
                res.append(f'{rel}\t{fdecl["name"]}\t{vname}\t{tname}\t{",".join(addr[vid])}\t{" ".join(unset)}')
    return res


if __name__ == '__main__':
    names = bp.c_sources()
    with Pool(8) as p:
        out = p.map(one, names)
    lines = [l for r in out for l in r]
    open(OUT, 'w').write('\n'.join(lines) + '\n')
    print(len(names), 'files,', len(lines), 'lines')
