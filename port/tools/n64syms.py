"""The N64 build's symbols (conker/build/conker.us.elf): name -> address."""
import os, struct

def n64_symbols(path=None):
    path = path or os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'conker', 'build', 'conker.us.elf')
    data = open(path, 'rb').read()
    shoff, = struct.unpack_from('>I', data, 0x20)
    shentsize, shnum = struct.unpack_from('>HH', data, 0x2E)
    secs = [struct.unpack_from('>IIIIIIIIII', data, shoff + i * shentsize) for i in range(shnum)]
    out = {}
    for s in secs:
        if s[1] != 2:
            continue
        st = secs[s[6]]
        for off in range(s[4], s[4] + s[5], 16):
            no, val, size, info, other, shn = struct.unpack_from('>IIIBBH', data, off)
            name = data[st[4] + no:data.index(b'\0', st[4] + no)].decode()
            if name:
                out[name] = val
    return out
