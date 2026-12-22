#!/usr/bin/env python3
"""Send AT queries to /dev/wwan0at0: at.py 'AT+CSQ' ... ; with no args just listen.
Only read-only queries, radio power (CFUN), error verbosity (CMEE) and PDN
setup are allowed: nothing that could touch the SIM's PIN or locks."""
import os, re, select, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from atsafe import SAFE
fd = os.open('/dev/wwan0at0', os.O_RDWR | os.O_NOCTTY)

def drain(wait, stop=False):
    out, end = b'', time.time() + wait
    while time.time() < end:
        if select.select([fd], [], [], 0.2)[0]:
            out += os.read(fd, 4096)
            if stop and re.search(rb'\r\n(OK|ERROR|\+CM[ES] ERROR[^\r]*)\r\n', out):
                break
    return out.decode('ascii', 'replace').replace('\r', '').strip()

args = sys.argv[1:]
for c in args:
    if not SAFE.match(c):
        sys.exit(f'refused: {c!r}')
if not args:
    print(drain(float(os.environ.get('WAIT', 5))))
for c in args:
    os.write(fd, c.encode() + b'\r')
    print(f'> {c}\n{drain(float(os.environ.get("WAIT", 30)), True)}', flush=True)
