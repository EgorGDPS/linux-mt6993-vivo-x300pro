#!/usr/bin/env python3
"""Send commands through atd.py and print what the modem said, as soon as each
one is answered. 'wait:N' keeps listening N s, 'until:REGEX:N' stops early."""
import re, sys, time
FINAL = re.compile(r'^\s*[\d.]+ (OK|ERROR|\+CM[ES] ERROR.*|!! refused.*)$')
log = open('/root/modem/at.log'); log.seek(0, 2)

def follow(limit, stop):
    end, part = time.monotonic() + limit, ''
    while time.monotonic() < end:
        part += log.readline()
        if not part.endswith('\n'):
            time.sleep(0.02); continue
        line, part = part.rstrip('\n'), ''
        if 'EDMFAPP' not in line:
            print(line, flush=True)
        if stop.search(line):
            return True
    return False

for a in sys.argv[1:]:
    if a.startswith('wait:'):
        follow(float(a[5:]), re.compile(r'(?!)'))
    elif a.startswith('until:'):
        rx, n = a[6:].rsplit(':', 1)
        follow(float(n), re.compile(rx)) or print(f'   (no {rx} in {n} s)')
    else:
        with open('/run/atcmd', 'w') as f:
            f.write(a + '\n')
        follow(30, FINAL) or print('   (no answer in 30 s)')
