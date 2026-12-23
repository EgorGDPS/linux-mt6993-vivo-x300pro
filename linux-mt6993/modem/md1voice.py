"""Call sound: tells MD1's speech engine to start and stop, and sets our sound driver to match.

Runs inside md1d.py, which owns the modem's channels (audio is ch 5 out, 4 in, queue 0).
Commands come over a unix socket, one per line, answered with "ok" or "error ...":
  on earpiece | on speaker | off | mic on | mic off | status
and for tests (hex numbers): raw ID PARAM | info OFFSET VALUE (changes the start message)
Message layout as in the vendor HAL (SpeechMessengerNormal, SpeechDriverNormal).
"""
import os, socket, struct, subprocess, threading, time

SOCK = '/run/mt6993-voice.sock'
OWNER = 1000			# the phone's user
CH_TX, QUEUE = 5, 0
SPH_ON, SPH_OFF, SPH_MODE = 0x2f20, 0x2f21, 0x2f2b
CODEC_INFO, CODEC_INFO_ACK = 0xaf90, 0x2f90
ACK = 0x8000			# 0x2f20 is answered by 0xaf20
APP = {'earpiece': 0, 'speaker': 2}
CTL = {'earpiece': 'Earpiece', 'speaker': 'Speaker', 'off': 'Off'}

def log(*a):
    print('voice:', *a, flush=True)

def mixer(name, value):
    r = subprocess.run(['amixer', '-q', '-c0', 'cset', f'name={name}', value],
                       capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError(f'{name}={value}: {r.stderr.strip()}')

class Voice:
    def __init__(self, fd, send_raw):
        self.fd, self.send_raw = fd, send_raw
        self.mode, self.mic = 'off', True
        self.acks, self.cv = {}, threading.Condition()
        self.patch = {}
        self.tx = threading.Lock()		# numbers must reach the modem in order

    def start(self):
        if os.path.exists(SOCK):
            os.unlink(SOCK)
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.bind(SOCK); os.chmod(SOCK, 0o600); os.chown(SOCK, OWNER, -1); s.listen(2)
        threading.Thread(target=self.serve, args=(s,), daemon=True).start()

    def serve(self, s):
        while True:
            c, _ = s.accept()
            with c:
                c.settimeout(5)
                try:
                    cmd = c.recv(100).decode().split()
                    out = self.command(cmd)
                except Exception as e:
                    log('failed:', e); out = f'error {e}'
                try:
                    c.sendall((out + '\n').encode())
                except OSError:
                    pass

    # called from md1d's main loop for every packet on ch 4
    def rx(self, d0, d1, resv, body):
        if d0 == 0xffffffff:
            mid, p16, info = d1 >> 16, d1 & 0xffff, f'p32={resv:#x}'
        else:
            mid, p16, info = resv >> 16, resv & 0xffff, body[:48].hex(' ', 2)
        log(f'modem says {mid:#06x} p16={p16:#x} {info}')
        with self.cv:
            self.acks[mid] = p16; self.cv.notify_all()
        if mid == CODEC_INFO:
            self.mailbox(CODEC_INFO_ACK)

    def mailbox(self, mid, p16=0):
        with self.tx:
            self.send_raw(self.fd, QUEUE, CH_TX, 0xffffffff, mid << 16 | p16, 0, b'')

    def request(self, mid, info=None, p16=0):
        with self.cv:
            self.acks.pop(mid | ACK, None)
        if info is None:			# mailbox message, no payload
            self.mailbox(mid, p16)
        else:
            pay = struct.pack('<3H', 0xa2a2, 0x19, len(info)) + info
            with self.tx:
                self.send_raw(self.fd, QUEUE, CH_TX, 0, 16 + len(pay), mid << 16 | len(pay), pay)
        with self.cv:
            ok = self.cv.wait_for(lambda: mid | ACK in self.acks, 3)
        log(f'{mid:#06x}', 'answered' if ok else 'NOT answered')
        return ok

    def info(self, mode):
        b = bytearray(0x80)
        b[0] = APP[mode]
        b[2] = 3			# 48 kHz, as set in the sound driver
        b[0x54] = 2			# two smart amplifiers
        for o, v in self.patch.items():
            b[o] = v
        return bytes(b)

    def command(self, cmd):
        if cmd == ['status']:
            return f'ok {self.mode} mic {"on" if self.mic else "off"}'
        if len(cmd) == 2 and cmd[0] == 'on' and cmd[1] in APP:
            return self.set(cmd[1])
        if cmd == ['off']:
            return self.set('off')
        if cmd in (['mic', 'on'], ['mic', 'off']):
            self.mic = cmd[1] == 'on'
            mixer('Voice Call Mic Switch', cmd[1])
            return 'ok'
        if len(cmd) == 3 and cmd[0] == 'raw':
            return 'ok' if self.request(int(cmd[1], 16), p16=int(cmd[2], 16)) else 'error no answer'
        if len(cmd) == 3 and cmd[0] == 'info':
            self.patch[int(cmd[1], 16) & 0x7f] = int(cmd[2], 16) & 0xff
            return 'ok'
        return 'error unknown command'

    def set(self, mode):
        old = self.mode
        if mode == old:
            return 'ok'
        if mode == 'off':
            ok = self.request(SPH_OFF)
            mixer('Voice Call', 'Off')
        else:
            if old == 'off':
                self.mic = True; mixer('Voice Call Mic Switch', 'on')
            mixer('Voice Call', CTL[mode])
            ok = self.request(SPH_ON if old == 'off' else SPH_MODE, self.info(mode))
        self.mode = mode
        return 'ok' if ok else 'error modem did not answer'
