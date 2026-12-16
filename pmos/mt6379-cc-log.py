"""Read only MT6379 TCPCI role and CC status during USB source changes."""
from pathlib import Path
import time

usb = Path('/sys/class/power_supply/mt6379-usb')
def sample(regs):
    # Vivo tcpc_mt6379 maps TCPCI page 0 to SPMI page 4.
    # One unbuffered debugfs line per register to avoid adjacent reads.
    def read(addr):
        regs.seek(addr * 9)
        line = regs.read(9)
        if not line.startswith(f'{addr:04x}: '.encode()):
            raise ValueError(line)
        return int(line[6:8], 16)
    role, cc = read(0x41a), read(0x41d)
    return role, cc, cc & 3, (cc >> 2) & 3

print('monotonic,role,cc,cc1,cc2,online,voltage_uv,current_ua,limit_ua,battery_ua,cell_decic,health,status', flush=True)
with open('/sys/kernel/debug/regmap/0-0e/registers', 'rb', buffering=0) as regs:
    for _ in range(1800):
        try:
            values = [(usb / key).read_text().strip() for key in
                      ('online', 'voltage_now', 'current_now', 'input_current_limit')]
            values.extend((usb.parent / 'mt6379-battery' / key).read_text().strip()
                          for key in ('current_now', 'temp', 'health', 'status'))
            print(round(time.monotonic(), 2), *sample(regs), *values, sep=',', flush=True)
        except OSError as exc:
            print('#', exc, flush=True)
        time.sleep(1)
