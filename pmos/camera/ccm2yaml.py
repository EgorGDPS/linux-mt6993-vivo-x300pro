#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Read the colour matrices from the phone's own camera files.

usage: ccm2yaml.py <libc.vivo.*.chromatix.ccm.so> [more files] > sensor.yaml

Writes a libcamera software ISP file with the phone's default look. libcamera picks the file by
sensor model, so two cameras with the same sensor share one: give both files to get the average.
"""
import re, struct, subprocess, sys

def section(d, name):
    shoff, = struct.unpack_from('<Q', d, 0x28)
    size, n, strndx = struct.unpack_from('<HHH', d, 0x3a)
    sh = [struct.unpack_from('<IIQQQQIIQQ', d, shoff + i * size) for i in range(n)]
    for s in sh:
        o = sh[strndx][4] + s[0]
        if d[o:d.index(b'\0', o)].decode() == name:
            return s[3], d[s[4]:s[4] + s[5]]
    sys.exit('no section ' + name)

def looks(path):
    """The code loads a name and a block of 200 numbers, one after the other."""
    d = open(path, 'rb').read()
    ro, data = section(d, '.rodata')
    tx, text = section(d, '.text')
    found, names, page, regs = [], [], {}, {}
    for i in range(0, len(text) - 3, 4):
        w, = struct.unpack_from('<I', text, i)
        pc, rd = tx + i, w & 31
        a = None
        if w & 0x1f000000 == 0x10000000:                       # adr, adrp
            imm = ((w >> 5) & 0x7ffff) << 2 | ((w >> 29) & 3)
            if imm & 1 << 20:
                imm -= 1 << 21
            a = (pc & ~0xfff) + (imm << 12) if w >> 31 else pc + imm
        elif w & 0xffc00000 == 0x91000000 and ((w >> 5) & 31) in regs:   # add rd, rn, #imm
            a = regs[(w >> 5) & 31] + ((w >> 10) & 0xfff)
        elif w & 0x1f == 31:
            continue
        if a is None:
            continue
        regs[rd] = a
        o = a - ro
        if not 0 <= o < len(data):
            continue
        s = data[o:o + 32]
        m = re.match(rb'(zsl[A-Za-z]+)\0', s)
        if m:
            names.append(m[1].decode())
        elif o + 800 <= len(data) and struct.unpack_from('<I', data, o)[0] in (1, 2, 3) and names:
            found.append((names[-1], data[o:o + 800]))
    return found

def matrices(block):
    f, n = struct.unpack('<200f', block), struct.unpack('<200i', block)
    return n[:20], f[:20], [f[i:i + 9] for i in range(20, 200, 9)]

def default_look(path):
    """light temperature -> matrix, for normal indoor brightness"""
    blocks = [b for name, b in looks(path) if name == 'zslPreview']
    if not blocks:
        sys.exit(path + ': no default look')
    n, _, m = matrices(blocks[-1])
    t = n[5:15]                 # five borders, each as a from-to pair, highest first
    for x in (m[0], m[2], m[4]):
        if any(abs(sum(x[i:i + 3]) - 1) > 0.02 for i in (0, 3, 6)):
            sys.exit(path + ': unexpected contents')
    return [((t[8] + t[9]) // 2, m[4]), (t[6], m[4]), (t[7], m[2]), (t[2], m[2]), (t[3], m[0])]

if __name__ == '__main__':
    if len(sys.argv) < 2 or sys.argv[1:] == ['--af']:
        sys.exit(__doc__)
    focus = sys.argv[1] == '--af'       # only for a libcamera with libcamera-autofocus.patch
    tables = [default_look(p) for p in sys.argv[1 + focus:]]
    print('# made by ccm2yaml.py from this phone\'s own files; do not publish')
    print('%YAML 1.1\n---\nversion: 1\nalgorithms:\n  - BlackLevel:\n      blackLevel: 4096\n  - Awb:\n  - Ccm:\n      ccms:')
    for entry in zip(*tables):
        ct = round(sum(e[0] for e in entry) / len(entry))
        x = [sum(v) / len(entry) for v in zip(*(e[1] for e in entry))]
        print('        - ct: %d' % ct)
        for i in (0, 3, 6):
            print('          %s%s%s' % ('ccm: [ ' if i == 0 else '       ', ', '.join('%7.4f' % v for v in x[i:i + 3]), ' ]' if i == 6 else ','))
    print('  - Adjust:\n  - Agc:' + ('\n  - Af:' if focus else '') + '\n...')
