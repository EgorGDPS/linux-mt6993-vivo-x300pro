#!/usr/bin/env python3
"""Keep /dev/wwan0at0 open, timestamp everything it says into at.log, and send
the lines written to the /run/atcmd FIFO. Keeps URCs that at.py would miss."""
import os, select, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from atsafe import SAFE

if not os.path.exists('/run/atcmd'):
    os.mkfifo('/run/atcmd')
fd = os.open('/dev/wwan0at0', os.O_RDWR | os.O_NOCTTY)
fifo = os.open('/run/atcmd', os.O_RDWR)		# O_RDWR: never sees EOF
log = open('at.log', 'a', buffering=1)
t0, rx, cmds = time.monotonic(), b'', b''

def say(s):
    log.write(f'{time.monotonic() - t0:8.2f} {s}\n')

while True:
    for f in select.select([fd, fifo], [], [])[0]:
        if f == fd:
            rx += os.read(fd, 4096)
            *lines, rx = rx.split(b'\n')
            for l in lines:
                if l.strip():
                    say(l.decode('ascii', 'replace').strip())
            continue
        cmds += os.read(fifo, 4096)
        *lines, cmds = cmds.split(b'\n')
        for c in (l.decode().strip() for l in lines):
            if not SAFE.match(c):
                say(f'!! refused: {c}')
                continue
            say(f'> {c}')
            os.write(fd, c.encode() + b'\r')
