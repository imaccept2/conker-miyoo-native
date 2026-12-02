"""IDO's float-to-integer conversions for GCC's ARM output (used by build_port.py on game C and port/hasm).

GCC converts a float or double to a 32-bit integer with one VFP instruction (vcvt.s32/u32.f32/f64), which
saturates: negatives give 0 for unsigned targets, NaN gives 0, signed overflow gives 0x80000000 or 0x7FFFFFFF.
The N64 build's code does something else, and the reference runtime executes it in its own way
(~/.cache/conker-ref/port/rt/recomp.h): IDO 5.3 emits trunc.w.s/trunc.w.d for signed targets (s8, s16 and s32:
the result is then narrowed) and, for unsigned targets (u8, u16 and u32: the result is then masked), a
sequence that sets round-to-zero, runs cvt.w.s/cvt.w.d, tests the FCSR flag bits (0x78) and gives -1 when the
result is negative. The reference's cfc1 returns only the rounding mode, so the flag test never fires, and its
trunc.w/cvt.w give 0x7FFFFFFF out of range. The results it gives:
  s32 from f32 or f64: x in [-2^31, 2^31) ? trunc(x) : 0x7FFFFFFF (NaN included)
  u32 from f32:        x in (-1, 2^31) ? trunc(x) : x in [-2^31, -1] ? 0xFFFFFFFF : 0x7FFFFFFF
  u32 from f64:        x in (-1, 2^31) ? trunc(x) : x in [-2147483648.5, -1] ? 0xFFFFFFFF : 0x7FFFFFFF
GCC's fixed-point form (vcvt.s32.f32 sX, sX, #n: (int)(x * 2^n), IDO's mul.s then trunc.w.s) is the same with
x * 2^n, which is exact in single precision or overflows to an infinity that the reference also rejects.

Every such instruction becomes a branch to a stub in the section .text.port_f2i. The stub keeps GCC's
instruction (its in-range result is the reference's), passes the result and the input's bits to a helper in
port/platform/ido_cvt.c that replaces the out-of-range results, and branches back. The call site keeps its
size, so GCC's literal pools stay in range. The helpers and the stub preserve every register but the
destination, and the APSR and FPSCR condition flags (GCC may schedule the conversion between a compare and its
conditional instruction); a conditional vcvt becomes a conditional branch. Any other float-to-integer form
(vector, 16-bit, rounding vcvtr) stops the build, so a new form cannot slip through unconverted.

The other direction differs in one case. IDO converts u32 (and u8, u16) to f32 with cvt.s.w, then, when the sign
bit is set, add.s 2^32: from 2^31 up the value is rounded twice, where GCC's vcvt.f32.u32 rounds once (2^31 + 129
gives 2^31, not 2^31 + 256). vcvt.f32.u32 (and its fixed-point form, the same then times 2^-n, exact) goes
through a stub and helper the same way. s32 to f32 (cvt.s.w, one rounding), s32 and u32 to f64 (cvt.d.w, then
add.d 2^32: exact) and the fixed-point s32 to f32 form (one rounding, then an exact scale) already match.
"""
import re

COND = r'(?:eq|ne|cs|hs|cc|lo|mi|pl|vs|vc|hi|ls|ge|lt|gt|le|al)?'
CVT = re.compile(r'^\tvcvt(' + COND + r')\.([su])32\.f(32|64)\t(s\d+), ([sd]\d+)(?:, #(\d+))?\s*$')
# anything else that converts a float to an integer
OTHER = re.compile(r'^\s*vcvt[a-z]*\.[su](?:8|16|32|64)\.f(?:16|32|64)\b', re.I)
I2F = re.compile(r'^\tvcvt(' + COND + r')\.f32\.u32\t(s\d+), (s\d+)(?:, #(\d+))?\s*$')
VECTOR = re.compile(r'^\s*vcvt[a-z]*\.f(?:16|32)\.[su](?:16|32)\t[dq]\d+', re.I)  # NEON: not handled
HELPER = {('s', '32'): '__port_ido_fix_s32_f32_q%d', ('u', '32'): '__port_ido_fix_u32_f32',
          ('s', '64'): '__port_ido_fix_s32_f64', ('u', '64'): '__port_ido_fix_u32_f64'}


# ---------------------------------------------------------------- variable shifts
# MIPS sllv/srlv/srav shift by the count's low 5 bits (the reference: S32(x << (n & 31)), S32(SIGNED(x) >> (n & 31)));
# an ARM register-specified shift uses the low 8 bits, so 32..255 gives 0 or the sign. Every register-count shift
# (lsl/lsr/asr/ror Rd, Rm, Rs, and the shifted operand of a data-processing instruction, Rm, lsl Rs) becomes a
# branch to a stub that masks the count, `and S, Rs, #31`, into a scratch S and runs the instruction with S. S is
# Rd when Rd is not a source; otherwise a free register is pushed and popped, so every other register and the
# flags stay as they were (and/push/pop set none; the instruction's own flags are the masked shift's).
# 64-bit shifts: IDO calls ll.c (-mips3: dsllv/dsrlv/dsrav, count & 63, reference x << (n & 63)); GCC inlines
# `sub X, A, #32; rsb Y, A, #32`, two shifts by A and two shifted operands by X and Y, which rely on ARM's 32..255
# semantics. Those get count & 63 instead: A's two shifts, and X and Y computed from A & 63.
REG = r'(?:r1[0-5]|r[0-9]|sl|fp|ip|sb|lr)'
SHIFTS = ('lsl', 'lsr', 'asr', 'ror')
DP_RD = ('and', 'eor', 'sub', 'rsb', 'add', 'adc', 'sbc', 'rsc', 'orr', 'bic')
DP_MOV = ('mov', 'mvn')
DP_CMP = ('cmp', 'cmn', 'tst', 'teq')
CONDS = ('eq', 'ne', 'cs', 'hs', 'cc', 'lo', 'mi', 'pl', 'vs', 'vc', 'hi', 'ls', 'ge', 'lt', 'gt', 'le', 'al')
SH_ALONE = re.compile(r'^\t(\w+)\t(' + REG + '), (' + REG + '), (' + REG + r')\s*$')
SH_OPND = re.compile(r'^\t(\w+)\t((?:' + REG + ', )*' + REG + r'), (lsl|lsr|asr|ror) (' + REG + r')\s*$')
SCRATCH = ('r3', 'r2', 'r1', 'r0', 'ip', 'lr', 'r4', 'r5', 'r6', 'r7', 'r8', 'r9')
SUB32 = re.compile(r'^\t(sub|rsb)(s?)(' + '|'.join(CONDS) + r')?\t(' + REG + '), (' + REG + r'), #32\s*$')


def split_mnemonic(m, bases):
    """'orrsne' -> ('orr', 's', 'ne'); None when m is not one of bases with an S flag and a condition."""
    for b in bases:
        if not m.startswith(b):
            continue
        r = m[len(b):]
        for s, c in (('', r), ('s', r[1:] if r[:1] == 's' else None), ('s', r[:-1] if r[-1:] == 's' else None)):
            if c is not None and (c == '' or c in CONDS) and (s == '' or r != c):
                return b, s, c
    return None


def parse_shift(line):
    """(base, s, cond, operands before the count, shift kind or None for lsl/lsr/asr/ror Rd, Rm, Rs, count)"""
    m = SH_ALONE.match(line)
    if m:
        p = split_mnemonic(m.group(1), SHIFTS)
        if p:
            return p + ([m.group(2), m.group(3)], None, m.group(4))
    m = SH_OPND.match(line)
    if m:
        p = split_mnemonic(m.group(1), DP_RD + DP_MOV + DP_CMP)
        ops = m.group(2).split(', ')
        if p and len(ops) == (3 if p[0] in DP_RD else 2):
            return p + (ops, m.group(3), m.group(4))
    return None


def shift_stub(p, mask):
    """The stub's body for a parsed shift with count & mask."""
    base, s, cond, ops, kind, count = p
    has_rd = base not in DP_CMP
    sources = ops[1:] if has_rd else ops
    if has_rd and ops[0] not in sources:
        scratch, save = ops[0], False
    else:
        scratch, save = next(r for r in SCRATCH if r not in ops and r != count), True
    insn = f'\t{base}{s}\t' + ', '.join(ops) + (f', {kind} {scratch}' if kind else f', {scratch}')
    body = [f'\tand\t{scratch}, {count}, #{mask}', insn]
    return ([f'\tpush\t{{{scratch}}}'] + body + [f'\tpop\t{{{scratch}}}']) if save else body


CALL_CLOBBERS = ('r0', 'r1', 'r2', 'r3', 'ip', 'lr')


def writes(line, reg):
    """Whether an instruction may write reg (a loose test: anything that is not a store, compare or branch and
    names reg first, every register a load-multiple, pop or ldrd names, a call's scratch registers)."""
    m = re.match(r'^\t(\w+)\t(.*)$', line)
    if not m:
        return False
    op, args = m.groups()
    if op.startswith(('ldm', 'pop', 'ldrd')):
        return re.search(r'\b' + reg + r'\b', args) is not None
    if op.startswith('bl'):
        return reg in CALL_CLOBBERS
    if op.startswith(('str', 'cmp', 'cmn', 'tst', 'teq', 'push', 'b', 'v')) and not op.startswith('vmov'):
        return False
    return args.split(',')[0].strip() == reg


def is_code_label(line):
    return bool(re.match(r'^\.L\d+:', line) or re.match(r'^[A-Za-z_]\w*:', line))


def wide_shifts(lines, where):
    """GCC's inline 64-bit shifts: {line index: ('mask63', parsed) | ('scratch', sub/rsb parts) | ('keep', None)}.
    A shifted operand by R is part of one when R was last written (in the same block) by sub/rsb R, A, #32 and the
    opposite one of A is near: it keeps ARM's semantics, its sub/rsb is computed from A & 63. A plain shift by A
    that shares a register with such an operand (the word shifted by A on its own) is masked with 63."""
    roles, parts = {}, []
    for k, line in enumerate(lines):
        p = parse_shift(line)
        if not p or p[4] is None:
            continue
        t = k - 1
        while t >= max(0, k - 24) and not is_code_label(lines[t]) and not writes(lines[t], p[5]):
            t -= 1
        m = SUB32.match(lines[t]) if t >= 0 else None
        if not m or m.group(4) != p[5] or not writes(lines[t], p[5]):
            continue
        a = m.group(5)
        near = [SUB32.match(lines[u]) for u in range(max(0, t - 24), min(len(lines), t + 25))]
        if not any(n and n.group(5) == a and n.group(1) != m.group(1) for n in near):
            continue
        roles[t] = ('scratch', m.groups())
        roles[k] = ('keep', None)
        parts.append((k, t, a, set(p[3])))
    for k, line in enumerate(lines):
        p = parse_shift(line)
        if not p or p[4] is not None or k in roles:
            continue
        for kk, t, a, regs in parts:
            if p[5] == a and abs(kk - k) <= 24 and set(p[3]) & regs:
                roles[k] = ('mask63', p)
                break
    for kk, t, a, regs in parts:
        if not any(r[0] == 'mask63' and r[1][5] == a and abs(k - kk) <= 24 for k, r in roles.items()):
            raise ValueError(f'{where}: a 64-bit shift (line {kk + 1}, count {a}) without its shift by {a}')
    return roles


def rewrite_shifts(text, where=''):
    lines = text.split('\n')
    roles = wide_shifts(lines, where)
    out, stubs, counts = [], [], {}
    for i, line in enumerate(lines):
        role = roles.get(i)
        if role and role[0] == 'keep':
            out.append(line)
            continue
        if role and role[0] == 'scratch':
            op, s, cond, dst, a = role[1]
            body, cond, kind = [f'\tand\t{dst}, {a}, #63', f'\t{op}{s}\t{dst}, {dst}, #32'], cond or '', '64-bit count'
        else:
            p = parse_shift(line)
            if not p:
                out.append(line)
                continue
            mask = 63 if role else 31
            body, cond = shift_stub(p, mask), p[2]
            kind = '64-bit shift' if role else 'shift' if p[4] is None else 'shifted operand'
        n = sum(counts.values())
        counts[kind] = counts.get(kind, 0) + 1
        out += [f'\tb{cond}\t.Lport_sh_{n}', f'.Lport_sh_ret_{n}:']
        stubs += [f'.Lport_sh_{n}:'] + body + [f'\tb\t.Lport_sh_ret_{n}']
    if stubs:
        out += ['\t.pushsection\t.text.port_sh,"ax",%progbits', '\t.arm', '\t.align\t2'] + stubs + ['\t.popsection', '']
    return '\n'.join(out), counts


def rewrite(text, where=''):
    """Returns (new assembly text, {kind: count})."""
    text, counts = rewrite_shifts(text, where)
    out, stubs = [], []
    for line in text.split('\n'):
        m = I2F.match(line)
        if m:
            cond, dst, src, fbits = m.groups()
            n = sum(counts.values())
            kind = 'f32.u32' + (f' #{fbits}' if fbits else '')
            counts[kind] = counts.get(kind, 0) + 1
            out += [f'\tb{cond}\t.Lport_f2i_{n}', f'.Lport_f2i_ret_{n}:']
            stubs += [f'.Lport_f2i_{n}:',
                      '\tpush\t{r0, r1, r2, lr}',
                      f'\tvmov\tr1, {src}',                             # the integer, before GCC's instruction
                      f'\tvcvt.f32.u32\t{dst}, {src}' + (f', #{fbits}' if fbits else ''),
                      f'\tvmov\tr0, {dst}',
                      f'\tmov\tr2, #{int(fbits or 0)}',
                      '\tbl\t__port_ido_fix_f32_u32',
                      f'\tvmov\t{dst}, r0',
                      '\tpop\t{r0, r1, r2, lr}',
                      f'\tb\t.Lport_f2i_ret_{n}']
            continue
        if VECTOR.match(line):
            raise ValueError(f'{where}: vector integer-to-float form f2i_rewrite does not handle: {line.strip()}')
        m = CVT.match(line)
        if not m:
            if OTHER.match(line):
                raise ValueError(f'{where}: float-to-integer form f2i_rewrite does not handle: {line.strip()}')
            out.append(line)
            continue
        cond, sign, src_bits, dst, src, fbits = m.groups()
        if fbits and (sign, src_bits) != ('s', '32'):
            raise ValueError(f'{where}: fixed-point form f2i_rewrite does not handle: {line.strip()}')
        n = sum(counts.values())
        kind = f'{sign}32.f{src_bits}' + (f' #{fbits}' if fbits else '')
        counts[kind] = counts.get(kind, 0) + 1
        helper = HELPER[(sign, src_bits)]
        if sign == 's' and src_bits == '32':
            helper %= int(fbits or 0)
        bits = f'r1, {src}' if src_bits == '32' else f'r1, r2, {src}'
        out += [f'\tb{cond}\t.Lport_f2i_{n}', f'.Lport_f2i_ret_{n}:']
        stubs += [f'.Lport_f2i_{n}:',
                  '\tpush\t{r0, r1, r2, lr}',
                  f'\tvmov\t{bits}',                                   # the input's bits, before GCC's instruction
                  f'\tvcvt.{sign}32.f{src_bits}\t{dst}, {src}' + (f', #{fbits}' if fbits else ''),
                  f'\tvmov\tr0, {dst}',
                  f'\tbl\t{helper}',
                  f'\tvmov\t{dst}, r0',
                  '\tpop\t{r0, r1, r2, lr}',
                  f'\tb\t.Lport_f2i_ret_{n}']
    if stubs:
        out += ['\t.pushsection\t.text.port_f2i,"ax",%progbits', '\t.arm', '\t.align\t2'] + stubs + ['\t.popsection', '']
    return '\n'.join(out), counts


def compile_main(cmd):
    """f2i_rewrite.py cc <gcc command with -c SRC -o OBJ>: GCC to assembly, rewrite, assemble. The counts go to
    OBJ.f2i (build_port.py sums them in port/build/f2i-report.txt)."""
    import subprocess
    import sys
    obj = cmd[cmd.index('-o') + 1]
    asm = obj[:-2] + '.f2i.s'
    s = list(cmd)
    s[s.index('-c')] = '-S'
    s[s.index('-o') + 1] = asm
    r = subprocess.run(s)
    if r.returncode != 0:
        return r.returncode
    try:
        text, counts = rewrite(open(asm).read(), asm)
    except ValueError as e:
        sys.stderr.write(f'{asm}: error: {e}\n')
        return 1
    with open(asm, 'w') as f:
        f.write(text)
    r = subprocess.run([cmd[0]] + [f for f in cmd[1:] if f.startswith('-m')] + ['-c', asm, '-o', obj])
    with open(obj + '.f2i', 'w') as f:
        f.write(''.join(f'{k}\t{v}\n' for k, v in sorted(counts.items())))
    return r.returncode


if __name__ == '__main__':
    import sys
    if len(sys.argv) > 2 and sys.argv[1] == 'cc':
        sys.exit(compile_main(sys.argv[2:]))
    if len(sys.argv) == 4 and sys.argv[1] == 'file':
        new, counts = rewrite(open(sys.argv[2]).read(), sys.argv[2])
        open(sys.argv[3], 'w').write(new)
        print(' '.join(f'{k}: {v}' for k, v in sorted(counts.items())))
        sys.exit(0)
    sys.exit('usage: f2i_rewrite.py cc <gcc command> | f2i_rewrite.py file IN.s OUT.s')
