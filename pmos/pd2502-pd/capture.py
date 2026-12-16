"""Read-only PD test recorder. Never writes to power supplies."""
from pathlib import Path
import time

root = Path("/sys/class")
usb = root / "power_supply/mt6379-usb"
bat = root / "power_supply/mt6379-battery"


def read(path):
    try:
        return path.read_text().strip()
    except OSError:
        return "-"


def single(pattern):
    matches = list(root.glob(pattern))
    return read(matches[0]) if len(matches) == 1 else "-"


print("uptime,mode,contract,negotiated_uv,limit_ua,input_uv,input_ua,health,cell_decic", flush=True)
for _ in range(1200):
    print(round(time.monotonic(), 2), single("typec/port*/power_operation_mode"),
          single("power_supply/tcpm-source-psy-*/online"),
          single("power_supply/tcpm-source-psy-*/voltage_now"),
          read(usb / "input_current_limit"), read(usb / "voltage_now"),
          read(usb / "current_now"), read(bat / "health"), read(bat / "temp"),
          sep=",", flush=True)
    time.sleep(0.5)
