import runpy
import unittest
import struct
from pathlib import Path

helper = runpy.run_path(str(Path(__file__).resolve().parents[1] / "mt6653-layout"))
layout = helper["layout"]


def reservations(base, scp):
    regions = [
        (base, 0xc00000, "consys_wifi_emi"),
        (base + 0xc00000, 0xa00000, "consys_emi"),
        (base + 0x1600000, 0x100000, "shared-dma-pool_wifi-misc-reserve-memory_dma"),
        (base + 0x1700000, 0x1900000, "shared-dma-pool_wifi-reserve-memory_dma"),
        (scp, 0xae0000, "reserve-memory-scp_share"),
    ]
    return b"PL_L\n" + b"".join(
        f"mblock-R[{i}].start: {addr:#x}, size: {size:#x} map:0 name:{name}\n".encode()
        for i, (addr, size, name) in enumerate(regions)
    )


class LayoutTest(unittest.TestCase):
    def test_ram(self):
        check = helper["check_ram"]
        pool = struct.pack(">QQ", 0xeb800000, 0x800000)
        old = struct.pack(">QQ", 0xeb800000, 0x1000000)
        check(struct.pack(">QQ", 0x80000000, 0x100000) + pool, pool)
        for ram in (b"", pool[:-1], pool * 2, old,
                    pool + struct.pack(">QQ", 0xe9000000, 4096),
                    pool + struct.pack(">QQ", helper["LOG_START"], 4096)):
            with self.assertRaises(ValueError):
                check(ram, pool)
        with self.assertRaises(ValueError):
            check(pool, old)

    def test_full_dma(self):
        for base in (0xe9000000, 0xea000000):
            pool = struct.pack(">QQ", base + 0x1700000, 0x1900000)
            check = helper["check_ram"]
            check(pool, pool, base)
            for wrong in (None, base ^ 0x03000000):
                with self.assertRaises(ValueError):
                    check(pool, pool, wrong)
            with self.assertRaises(ValueError):
                check(pool + pool, pool, base)

    def test_observed(self):
        for base, scp in [(0xe9000000, 0xec000000), (0xe9000000, 0xee000000),
                          (0xea000000, 0xed000000)]:
            self.assertEqual(layout(reservations(base, scp)), base)

    def test_inconsistent(self):
        low = reservations(0xe9000000, 0xec000000)
        high = reservations(0xea000000, 0xed000000)
        for bad in (low + high, high[:-24], low[3:], reservations(0xe8000000, 0xec000000),
                    low.replace(b"0x1900000", b"0x1800000"), reservations(0xea000000, 0xec000000)):
            with self.assertRaises(ValueError):
                layout(bad)


if __name__ == "__main__":
    unittest.main()
