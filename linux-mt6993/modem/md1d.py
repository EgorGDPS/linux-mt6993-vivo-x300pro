#!/usr/bin/env python3
"""AP-side CCCI service for MD1 over /dev/md1ccci. Logs every packet."""
import mmap, os, struct, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import md1fs, md1voice

def hexdump(b, n=480):
    for i in range(0, min(len(b), n), 16):
        c = b[i:i+16]
        print(f"  {i:04x} {c.hex(' ', 4):35s} {''.join(chr(x) if 32 <= x < 127 else '.' for x in c)}")

tx_seq = {}

def send(fd, q, ch, payload, data0=0, resv=0):
    # each direction numbers its own packets per channel; MD asserts on a gap
    ch &= 0xffff
    send_raw(fd, q, ch, data0, 16 + len(payload), resv, payload)

def send_raw(fd, q, ch, data0, data1, resv, payload):
    n = tx_seq.get(ch, 0); tx_seq[ch] = n + 1
    ch |= (0x8000 | (n & 0x7fff)) << 16
    os.write(fd, bytes([q]) + struct.pack('<4I', data0, data1, ch, resv) + payload)

# --- RPC (MD->AP ch 32, reply ch 33), as ccci_md_all.ko rpc_msg_handler ---
def rpc_params(body):
    n, off, out = struct.unpack_from('<I', body, 4)[0], 8, []
    for _ in range(n):
        l = struct.unpack_from('<I', body, off)[0]
        out.append(body[off+4:off+4+l]); off += 4 + ((l + 3) & ~3)
    return out

def rpc_reply(fd, q, ch, op, paras):
    # resv is the MD buffer index of the request and must be echoed
    b = struct.pack('<II', op | 0xffff0000, len(paras))
    for p in paras:
        b += struct.pack('<I', len(p)) + p + bytes(-len(p) & 3)
    send(fd, q, (ch & 0xffff0000) | 33, b, resv=cur_resv)

# GPIO-FDD-BAND-SUPPORT-DETECT-1ST-PIN from the stock dtbo (60; 153 on the other
# board variant). It selects the radio table set, so report the real pin level.
FDD_DETECT_GPIO = 60

def gpio_level(pin):
    os.system('mountpoint -q /sys/kernel/debug || mount -t debugfs none /sys/kernel/debug')
    for l in open('/sys/kernel/debug/pinctrl/1002d000.pinctrl-pinctrl_paris/pins'):
        if l.startswith(f'pin {pin} '):
            return int(l.split(f' {pin:03d}: ')[1][3])      # mode dir out in
    raise RuntimeError(f'no pin {pin}')

def rpc_gpio_adc(data):
    """op 0x4009 v2: pins[10] values[10] adc_num adc_sum. Only pin name 1 is used."""
    req = struct.unpack_from('<H', data, 0)[0]
    out = bytearray(b'\x0f' * 88)
    if req & 1:
        struct.pack_into('<I', out, 0, FDD_DETECT_GPIO)
    if req & 2:
        v = gpio_level(FDD_DETECT_GPIO)
        print(f'  gpio {FDD_DETECT_GPIO} = {v}')
        struct.pack_into('<I', out, 40, v)
    if req & ~3:
        print('  !! ADC request not implemented')
    return [struct.pack('<i', 0), bytes(out)]

# --- AMMS DRDI (op 0x4014), as vendor ccci_rpcd ---
DRDI_SMEM_OFF, DRDI_WIN = 0x128000, 0x10000        # smem user 41

def md_image(name):
    """(file, data offset, size) of a sub-image in the md1img partition."""
    f = open('/dev/disk/by-partlabel/modem_b', 'rb')
    off = 0
    while True:
        f.seek(off); h = f.read(0x200)
        magic, size = struct.unpack_from('<II', h)
        assert magic == 0x58881688, f'no {name} image'
        if h[8:40].rstrip(b'\0') == name:
            return f, off + 0x200, size
        off += 0x200 + ((size + 15) & ~15)

class Drdi:
    def __init__(self, fd):
        self.f, self.base, self.size = md_image(b'md1drdi')
        self.win = mmap.mmap(fd, DRDI_WIN, offset=DRDI_SMEM_OFF)
        self.sets = 0

    def handle(self, req):
        cmd, seq, ver = req[0], req[1], req[4]
        out, status = bytearray(8), 0
        out[1] = seq
        if cmd == 1:
            self.sets = req[5]
            ok = ver == 3 and self.sets <= 15
            for i in range(self.sets):
                a, n = struct.unpack_from('<II', req, 8 + 8*i)
                ok = ok and a + n <= self.size
            out[4] = 3
            if not ok:
                out[0], out[6], status = 0xfe, 0xff, -1
            print(f'  AMMS init seq={seq} sets={self.sets} ok={ok}')
        elif cmd == 2:
            out[4] = 0 if ver == 1 else 0xff
            for i in range(self.sets):
                src, dst, n = struct.unpack_from('<III', req, 8 + 12*i)
                if not n:
                    continue
                if n > DRDI_WIN or dst + n > DRDI_WIN or src + n > self.size:
                    print(f'  !! bad set {src:#x} {dst:#x} {n:#x}'); out[0] = 0xff; break
                self.f.seek(self.base + src)
                self.win[dst:dst+n] = self.f.read(n)
                print(f'  AMMS copy drdi+{src:#x} -> win+{dst:#x} len {n:#x}')
        else:
            print(f'  !! AMMS cmd {cmd}'); out[0] = 0xff
        return [struct.pack('<i', status), bytes(out)]

drdi = None

def rpc(fd, q, ch, body):
    global drdi
    op = struct.unpack_from('<I', body, 0)[0]
    paras = rpc_params(body)
    print(f'  RPC op={op:#x} params={[len(p) for p in paras]}')
    if op == 0x4009 and len(paras[0]) == 0x1a9:
        rpc_reply(fd, q, ch, op, rpc_gpio_adc(paras[0]))
        print('  replied')
    elif op == 0x400e and len(paras) == 1:
        # stock get_md_dtsi_val: property of mediatek,md_attr_node, 0x0f.. if absent
        print(f'  dtsi query type={paras[0][0]} {paras[0][2:].split(bytes(1))[0]!r}')
        rpc_reply(fd, q, ch, op, [struct.pack('<i', 0), b'\x0f' * 68])
    elif op == 0x4010 and len(paras) == 1:
        # power/SAR table index: stock ccci_rpcd answers persist.vendor.radio.dynamic.sar_index,
        # 0 by default; the stock NVRAM also has the Type0 tables applied
        print('  power table index 0')
        rpc_reply(fd, q, ch, op, [struct.pack('<i', 0), struct.pack('<i', 0)])
    elif op == 0x400d and len(paras) == 1 and len(paras[0]) == 8:
        # network interface -> uplink hardware queue; without an answer the modem never
        # attaches the interface to its session and drops everything sent on it.
        # 2 = AP uplink queue 0 (the one mt6993_dpmaif uses), 3 = queue 1 (IMS)
        nif, hwq = struct.unpack('<II', paras[0])
        print(f'  link {nif} -> uplink queue {hwq - 2}' + ('' if hwq == 2 else ' !! driver sends on 0'))
        rpc_reply(fd, q, ch, op, [struct.pack('<i', 0), struct.pack('<i', 0)])
    elif op == 0x4016 and len(paras) == 1:          # ECID report
        rpc_reply(fd, q, ch, op, [struct.pack('<i', 0)])
    elif op == 0x4014 and len(paras[0]) == 0xbc:
        drdi = drdi or Drdi(fd)
        rpc_reply(fd, q, ch, op, drdi.handle(paras[0]))
    else:
        print('  !! no handler, status -1 (stock default)'); hexdump(body)
        rpc_reply(fd, q, ch, op, [struct.pack('<i', -1)])

fsrv = md1fs.Fs()

FRAG_MORE, FRAG_BODY = 0x80000000, 3460   # largest CCCI FS body MD1 sends itself
partial = {}
cur_resv = 0

def fs(fd, q, ch, data0, body):
    key = (q, cur_resv)
    if key in partial:                      # continuation: 4-byte op, then the rest
        body = partial.pop(key) + body[4:]
    if data0 & FRAG_MORE:
        partial[key] = body
        return
    op = struct.unpack_from('<I', body, 0)[0]
    try:
        paras = rpc_params(body)
        r = fsrv.handle(op, paras)
    except (struct.error, IndexError, ValueError) as e:
        print(f'  !! FS op {op:#x} failed: {e}'); hexdump(body)
        return
    if r is None:
        print(f'  !! FS op {op:#x} not implemented, params={[len(x) for x in paras]}'); hexdump(body)
        return
    b = struct.pack('<II', op | 0xffff0000, len(r))
    for x in r:
        b += struct.pack('<I', len(x)) + x + bytes(-len(x) & 3)
    head, rest = b[:4], b[4:]
    while len(rest) > FRAG_BODY - 4:
        send(fd, q, (ch & 0xffff0000) | 15, head + rest[:FRAG_BODY - 4], FRAG_MORE, cur_resv)
        rest = rest[FRAG_BODY - 4:]
    send(fd, q, (ch & 0xffff0000) | 15, head + rest, resv=cur_resv)

def main():
    global cur_resv
    fd = os.open('/dev/md1ccci', os.O_RDWR)
    voice = md1voice.Voice(fd, send_raw)
    voice.start()
    t0 = time.time()
    while time.time() - t0 < float(sys.argv[1] if len(sys.argv) > 1 else 10):
        p = os.read(fd, 0x4001)
        if not p:
            continue
        q = p[0]
        if q == 0xff:
            print('EXCEPTION (see dmesg)'); break
        d0, d1, ch, resv = struct.unpack_from('<4I', p, 1)
        cur_resv = resv
        print(f"[{time.time()-t0:6.2f}] q={q} len={len(p)-1} data0={d0:#x} data1={d1:#x} ch={ch:#010x} resv={resv:#x}", flush=True)
        if ch & 0xffff == 0 and d0 == 0xffffffff and d1 == 0:
            print('  MD NORMAL_BOOT (ready)')
        if ch & 0xffff == 32:
            rpc(fd, q, ch, p[17:])
        elif ch & 0xffff == 14:
            fs(fd, q, ch, d0, p[17:])
        elif ch & 0xffff == 4:
            voice.rx(d0, d1, resv, p[17:])
        else:
            hexdump(p[17:])
        sys.stdout.flush()

main()
