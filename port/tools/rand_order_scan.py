#!/usr/bin/env python3
"""rand_order_scan.py [src dir] -- statements of game C that call the random-number generator more than once in one
expression, outside TARGET_MIYOO blocks: C leaves the order of such calls unspecified (operands of | + * ?:-free
expressions and function arguments), IDO and GCC may differ, and each call advances gRandomState, so the values land
in different places. Calls separated by a sequence point (&&, ||, ?:, comma
operator) are still listed; check them by hand. Prints file:line and the statement."""
import os
import re
import sys

RAND = re.compile(r'\bmath_random(?:Float|Range|Int|Sign)?\w*\s*\(')


def statements(path):
    """(first line, text) of each statement, with comments removed and the active preprocessor branch only
    (TARGET_MIYOO's when a block has one)."""
    stack, buf, start = [], [], None
    text = open(path, errors='replace').read()
    text = re.sub(r'/\*.*?\*/', lambda m: '\n' * m.group(0).count('\n'), text, flags=re.S)
    for n, line in enumerate(text.split('\n'), 1):
        s = line.strip()
        if s.startswith('#'):
            if s.startswith('#if'):
                stack.append('n64' if ('TARGET_MIYOO' in s and (s.startswith('#ifndef') or '!defined' in s)) else
                             'miyoo' if 'TARGET_MIYOO' in s else 'other')
            elif s.startswith('#else') and stack:
                stack[-1] = {'miyoo': 'n64', 'n64': 'miyoo'}.get(stack[-1], 'other')
            elif s.startswith('#endif') and stack:
                stack.pop()
            continue
        if 'n64' in stack:
            continue
        line = re.sub(r'//.*', '', line)
        for ch_part in re.split(r'(;|\{|\})', line):
            if ch_part in (';', '{', '}'):
                if buf:
                    yield start, ' '.join(buf), 'miyoo' in stack
                buf, start = [], None
            elif ch_part.strip():
                if start is None:
                    start = n
                buf.append(ch_part.strip())


def main():
    root = sys.argv[1] if len(sys.argv) > 1 else 'conker/src/game'
    for dirpath, _, files in os.walk(root):
        for f in sorted(files):
            if not f.endswith('.c'):
                continue
            p = os.path.join(dirpath, f)
            for line, stmt, in_port in statements(p):
                if len(RAND.findall(stmt)) >= 2 and not in_port and not stmt.startswith('for'):
                    print(f'{p}:{line}: {stmt[:220]}')


if __name__ == '__main__':
    main()
