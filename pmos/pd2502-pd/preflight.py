"""Read-only PD2502 TCPCI preflight. No alert acknowledgments or PD messages."""
from pathlib import Path
from time import sleep

root = Path("/sys/class/power_supply")
usb = root / "mt6379-usb"
battery = root / "mt6379-battery"


def read_regs(stream, addr, count):
    stream.seek(addr * 9)
    lines = stream.read(count * 9).splitlines()
    if len(lines) != count:
        raise OSError("Short regmap read")
    for i, line in enumerate(lines):
        if not line.startswith(f"{addr+i:04x}: ".encode()):
            raise OSError("Unexpected regmap layout")
    return bytes(int(line[6:], 16) for line in lines)


if __name__ == "__main__":
    with open("/sys/kernel/debug/regmap/0-0e/registers", "rb", buffering=0) as f:
        if read_regs(f, 0x400, 4) != bytes.fromhex("cf297963"):
            raise SystemExit("Unrecognized controller")
        print("MT6379 VID 29cf PID 6379")
        for _ in range(3):
            role, _, _, cc, power, fault = read_regs(f, 0x41a, 6)
            rx = read_regs(f, 0x42f, 1)[0]
            print(f"role={role:02x} cc={cc:02x} power={power:02x} fault={fault:02x} "
                  f"rx={rx:02x}", (usb / "voltage_now").read_text().strip(), "uV",
                  (battery / "health").read_text().strip())
            if fault & 0x7f:
                raise SystemExit("TCPC fault present")
            sleep(.5)
    print("TCPM supplies", [s.name for s in root.glob("tcpm-source-psy-*")])
