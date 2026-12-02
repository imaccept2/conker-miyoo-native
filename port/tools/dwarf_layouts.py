#!/usr/bin/env python3
"""Structure layouts of the port program, from its debug information (DWARF), for byte-order work.

  dwarf_layouts.py dump <elf> <out.json>        every named struct/union/typedef: size and flattened fields
  dwarf_layouts.py gen <layouts.json> <out.c> T...  C tables of the multi-byte fields of types T (port_layout_T)
  dwarf_layouts.py show <layouts.json> T        print a type's flattened fields

Runs where binutils for ARM are installed (the conker-miyoo-gcc image). A flattened field is
[offset, size, kind, name] with kind 'i' (integer), 'f' (float), 'p' (pointer), 'b' (bit field: then also the
storage unit's offset and size, the bit offset from the unit's least significant bit and the bit size, as GCC
lays them out on a little-endian CPU), 'u' (a union: its size; converters must handle it by hand).
"""
import json
import re
import subprocess
import sys

DIE = re.compile(r'^ <(\d+)><([0-9a-f]+)>: Abbrev Number: \d+ \((DW_TAG_\w+)\)')
ATTR = re.compile(r'^\s+<[0-9a-f]+>\s+(DW_AT_\w+)\s*:\s*(.*)$')


def parse(elf):
    out = subprocess.run(['arm-linux-gnueabihf-readelf', '--debug-dump=info', elf], capture_output=True,
                         text=True, errors='replace').stdout
    dies = {}
    stack = []  # (depth, offset)
    cur = None
    for line in out.splitlines():
        m = DIE.match(line)
        if m:
            depth, off, tag = int(m.group(1)), int(m.group(2), 16), m.group(3)
            while stack and stack[-1][0] >= depth:
                stack.pop()
            parent = stack[-1][1] if stack else None
            cur = {'tag': tag, 'attrs': {}, 'children': [], 'off': off}
            dies[off] = cur
            if parent is not None and parent in dies:
                dies[parent]['children'].append(off)
            stack.append((depth, off))
            continue
        m = ATTR.match(line)
        if m and cur is not None:
            cur['attrs'][m.group(1)] = m.group(2).strip()
    return dies


def attr_int(d, name, default=None):
    v = d['attrs'].get(name)
    if v is None:
        return default
    m = re.search(r'(-?(?:0x)?[0-9a-fA-F]+)\s*$', v)
    if not m:
        m = re.search(r'(-?\d+)', v)
    try:
        return int(m.group(1), 0)
    except Exception:
        return default


def ref(d, name='DW_AT_type'):
    v = d['attrs'].get(name)
    if not v:
        return None
    m = re.search(r'<0x([0-9a-f]+)>', v)
    return int(m.group(1), 16) if m else None


def name_of(d):
    v = d['attrs'].get('DW_AT_name')
    if v is None:
        return None
    return v.split(':')[-1].strip() if 'indirect string' in v else v


class Layouts:
    def __init__(self, dies):
        self.dies = dies

    def size(self, off):
        d = self.dies.get(off)
        if d is None:
            return 4
        t = d['tag']
        if t in ('DW_TAG_typedef', 'DW_TAG_const_type', 'DW_TAG_volatile_type'):
            return self.size(ref(d))
        if t == 'DW_TAG_pointer_type':
            return 4
        if t == 'DW_TAG_array_type':
            n = 1
            for c in d['children']:
                cd = self.dies[c]
                if cd['tag'] == 'DW_TAG_subrange_type':
                    ub = attr_int(cd, 'DW_AT_upper_bound')
                    cnt = attr_int(cd, 'DW_AT_count')
                    n *= (ub + 1) if ub is not None else (cnt or 0)
            return n * self.size(ref(d))
        return attr_int(d, 'DW_AT_byte_size', 0)

    def flatten(self, off, base=0, prefix='', out=None):
        out = [] if out is None else out
        d = self.dies.get(off)
        if d is None:
            return out
        t = d['tag']
        if t in ('DW_TAG_typedef', 'DW_TAG_const_type', 'DW_TAG_volatile_type'):
            return self.flatten(ref(d), base, prefix, out)
        if t == 'DW_TAG_base_type':
            enc = d['attrs'].get('DW_AT_encoding', '')
            out.append([base, attr_int(d, 'DW_AT_byte_size', 0), 'f' if 'float' in enc else 'i', prefix])
        elif t == 'DW_TAG_enumeration_type':
            out.append([base, attr_int(d, 'DW_AT_byte_size', 4), 'i', prefix])
        elif t == 'DW_TAG_pointer_type':
            out.append([base, 4, 'p', prefix])
        elif t == 'DW_TAG_array_type':
            dims = []
            for c in d['children']:
                cd = self.dies[c]
                if cd['tag'] == 'DW_TAG_subrange_type':
                    ub = attr_int(cd, 'DW_AT_upper_bound')
                    cnt = attr_int(cd, 'DW_AT_count')
                    dims.append((ub + 1) if ub is not None else (cnt or 0))
            el = ref(d)
            esz = self.size(el)
            total = 1
            for x in dims:
                total *= x
            for k in range(total):
                self.flatten(el, base + k * esz, f'{prefix}[{k}]', out)
        elif t == 'DW_TAG_structure_type':
            for c in d['children']:
                m = self.dies[c]
                if m['tag'] != 'DW_TAG_member':
                    continue
                mname = name_of(m) or '?'
                loc = attr_int(m, 'DW_AT_data_member_location', 0) or 0
                bits = attr_int(m, 'DW_AT_bit_size')
                if bits is not None:
                    unit = self.size(ref(m))
                    dbo = attr_int(m, 'DW_AT_data_bit_offset')
                    if dbo is not None:  # DWARF 4: from the start of the structure, little-endian order
                        uoff = (dbo // (unit * 8)) * unit
                        bit = dbo - uoff * 8
                    else:  # DWARF 2/3: DW_AT_bit_offset counts from the unit's most significant bit
                        bo = attr_int(m, 'DW_AT_bit_offset', 0)
                        uoff = loc
                        bit = unit * 8 - bo - bits
                    out.append([base + uoff, unit, 'b', f'{prefix}.{mname}' if prefix else mname, bit, bits])
                else:
                    self.flatten(ref(m), base + loc, f'{prefix}.{mname}' if prefix else mname, out)
        elif t == 'DW_TAG_union_type':
            out.append([base, attr_int(d, 'DW_AT_byte_size', 0), 'u', prefix])
        return out


def dump(elf, path):
    dies = parse(elf)
    lay = Layouts(dies)
    types = {}
    for off, d in dies.items():
        if d['tag'] not in ('DW_TAG_structure_type', 'DW_TAG_union_type', 'DW_TAG_typedef'):
            continue
        n = name_of(d)
        if not n or n in types:
            continue
        if d['tag'] != 'DW_TAG_typedef' and attr_int(d, 'DW_AT_declaration') is not None and 'DW_AT_byte_size' not in d['attrs']:
            continue
        sz = lay.size(off)
        if sz == 0:
            continue
        if d['tag'] == 'DW_TAG_union_type':
            fields = [[0, sz, 'u', n]]
        else:
            fields = lay.flatten(off)
        types[n] = {'size': sz, 'fields': fields}
    json.dump(types, open(path, 'w'))
    print(f'{len(types)} types')


def gen(path, out, names):
    types = json.load(open(path))
    with open(out, 'w') as f:
        f.write('/* Generated by port/tools/dwarf_layouts.py from the port program\'s debug information. */\n'
                '#include "conv_layout.h"\n')
        for n in names:
            t = types[n]
            fields = [x for x in t['fields'] if x[1] >= 2 or x[2] in ('b', 'u')]
            if any(x[2] in ('b', 'u') for x in fields):
                print(f'warning: {n} has bit fields or unions: converted as whole words, check by hand')
            seen, items = set(), []
            for x in fields:
                key = (x[0], x[1])
                if key in seen:
                    continue
                seen.add(key)
                items.append(x)
            f.write(f'\nconst PortLayout port_layout_{n} = {{ {t["size"]}, {len(items)}, {{\n')
            for x in items:
                f.write(f'    {{ 0x{x[0]:X}, {x[1]} }}, /* {x[3]} */\n')
            f.write('} };\n')


def show(path, n):
    t = json.load(open(path))[n]
    print(f'{n}: size 0x{t["size"]:X}')
    for x in t['fields']:
        print('  ', x)


if __name__ == '__main__':
    cmd = sys.argv[1]
    if cmd == 'dump':
        dump(sys.argv[2], sys.argv[3])
    elif cmd == 'gen':
        gen(sys.argv[2], sys.argv[3], sys.argv[4:])
    elif cmd == 'show':
        show(sys.argv[2], sys.argv[3])
