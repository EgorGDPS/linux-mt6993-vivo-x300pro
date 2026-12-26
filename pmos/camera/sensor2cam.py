#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Turn the phone's own camera sensor settings into the file the pd2502-camera-sensor driver loads.

usage: sensor2cam.py <xxx_mipi_raw.bin> <mode number> <first pixels: GRBG RGGB BGGR GBRG> <out>
       sensor2cam.py <xxx_mipi_raw.bin>          list the modes

The input is in /vendor/etc/imgsensor/mt6993/ on Android. Input and output are vivo's data: keep them private.
"""
import struct, sys

# vivo's layout: MediaTek's fw_sensor_global_info and fw_mode_info with 18 and 6 more bytes
GLOBAL, MODE = 561, 649

def parse(d):
    n, = struct.unpack_from('<H', d)
    sec = {k: (o, l) for k, o, l in (struct.unpack_from('<HII', d, 2 + 10 * i) for i in range(n))}
    g = d[sec[4][0]:sec[4][0] + sec[4][1]]
    u32 = lambda o: struct.unpack_from('<I', g, o)[0]
    s = dict(id=u32(0), wide=u32(16), phy=g[22], lanes=g[23] + 1, gain_min=u32(34), gain_max=u32(38),
             gain_type=u32(42), exp_min=u32(74))
    ngain = u32(50)
    p = GLOBAL + 4 * ngain
    p += 20 * g[87] + 8 * g[88] + 4 * g[89]
    init = []
    for _ in range(u32(461)):
        kind, cnt, delay = struct.unpack_from('<IIi', g, p)
        p += 12
        init.append((delay, struct.unpack_from('<%dH' % cnt, g, p)))
        p += 2 * cnt
    m = d[sec[5][0]:sec[5][0] + sec[5][1]]
    modes, p = [], 4
    for _ in range(struct.unpack_from('<I', m)[0]):
        h = m[p:p + MODE]
        p += MODE
        ln, lmd, lsw = struct.unpack_from('<3I', h)
        hdr, _, exps = struct.unpack_from('<3I', h, 16)
        pclk, ll, fl, fps, rate = struct.unpack_from('<QIIHI', h, 28)
        margin, = struct.unpack_from('<I', h, 74)
        gain = struct.unpack_from('<2I', h, 188)
        win = struct.unpack_from('<16H', h, 78)
        nfd, = struct.unpack_from('<I', h, 120)
        pd, sat, dcg, ctle = h[184:188]
        if pd:
            c = struct.unpack_from('<4I', m, p + 76)
            p += 92 + 8 * sum(c[:3])
            for _ in range(c[3]):
                p += 24 + 4 * struct.unpack_from('<I', m, p + 20)[0]
        p += 20 * sat
        if dcg:
            p += 48 + 4 * struct.unpack_from('<I', m, p + 44)[0]
        p += 8 * ctle + 23 * nfd
        regs = struct.unpack_from('<%dH' % ln, m, p)
        p += 2 * (ln + lmd + lsw)
        modes.append(dict(regs=regs, hdr=hdr, exps=exps, pclk=pclk, ll=ll, fl=fl, fps=fps / 10, rate=rate,
                          margin=margin, gain=gain, w=win[14], h=win[15]))
    if p != len(m):
        sys.exit('unknown file layout: mode list ends at %d of %d' % (p, len(m)))
    return s, init, modes

def write(s, init, mode, first, out):
    """little-endian: 'CAM1', 13 words, then (address, value) pairs of 16 bits; address 0xffff = sleep in us"""
    pairs = []
    for delay, r in init:
        pairs += zip(r[::2], r[1::2])
        if delay:
            pairs.append((0xffff, min(delay, 0xfffe)))
    pairs += zip(mode['regs'][::2], mode['regs'][1::2])
    head = struct.pack('<4s2I2H9I', b'CAM1', s['id'], len(pairs), mode['w'], mode['h'], mode['pclk'] // 1000,
                       mode['ll'], mode['fl'], mode['rate'] // 1000, s['gain_type'], *mode['gain'],
                       mode['margin'] | s['exp_min'] << 16,
                       ['GRBG', 'RGGB', 'BGGR', 'GBRG'].index(first) | (s['wide'] == 1) << 8)
    open(out, 'wb').write(head + b''.join(struct.pack('<2H', *p) for p in pairs))

if __name__ == '__main__':
    if len(sys.argv) not in (2, 5):
        sys.exit(__doc__)
    s, init, modes = parse(open(sys.argv[1], 'rb').read())
    if len(sys.argv) == 2:
        print('sensor %x, %s, %d lanes' % (s['id'], 'C-PHY' if s['phy'] == 2 else 'D-PHY', s['lanes']))
        for i, m in enumerate(modes):
            print('%2d  %dx%d  %.1f fps%s' % (i, m['w'], m['h'], m['fps'], '  HDR' if m['hdr'] else ''))
    else:
        write(s, init, modes[int(sys.argv[2])], sys.argv[3], sys.argv[4])
