#!/usr/bin/env python3
"""Read saved PD2502 traces and account for the restricted DMA pool offline."""

import argparse
import re
from collections import defaultdict
from pathlib import Path

SLOT = 2048
PAGE = 4096
CAPACITY = 25 * 1024 * 1024 // SLOT
QUEUES = {4: 0, 5: 2, 6: 5, 7: 1, 8: 3}


def require(ok, why):
    if not ok:
        raise ValueError(why)


def slots(depths):
    """Three streaming RX rings, 16-byte coherent descriptors, WB disabled."""
    def desc(n):
        return (n * 16 + PAGE - 1) // PAGE * (PAGE // SLOT)

    fixed = (2 * 512 + 2 * 128) * (PAGE // SLOT)  # TX15/16 + RX7/8 buffers
    fixed += sum(map(desc, [3072] * 6 + [512, 512, 128, 128]))
    return fixed + sum(desc(n) + n * ((2352 + SLOT - 1) // SLOT) for n in depths)


def read_android(root):
    # Negative offsets are relative to misc-size setup, before command 1.
    timeline = (root / "android1.timeline").read_text()
    milestones = ("emi2 base:", "TX CMD: ID[0x03] SEQ[1]", "TX CMD: ID[0x07] SEQ[5]",
                  "RX EVENT: ID[0x01] SEQ[5] LEN[12]", "PATCH FINISH EVT success")
    order = [timeline.index(m) for m in milestones]
    require(order == sorted(order), "Android startup order")
    writes = defaultdict(list)
    for row in (root / "android1.regs").read_text().splitlines():
        us, op, off, value = row.split()
        if op == "write" and int(us) <= 0:
            writes[int(off, 16)].append(int(value, 16))
    require(writes[0x1ab2e4] == [0x9a100], "Android setup anchor")
    return writes


def read_linux(root):
    # pd2502_finish_setup freezes before command 07 and prints after the poll.
    trace = (root / "quota11/trace").read_text()
    writes = defaultdict(list)
    rows = re.findall(r"setup (\d+) chip=\w+ off=(\w+) value=(\w+)", trace)
    n, limit = map(int, re.search(r"setup count=(\d+) max=(\d+)", trace).groups())
    require(n < limit and [int(i) for i, _, _ in rows] == list(range(n)),
            "truncated Linux setup")
    for _, off, value in rows:
        writes[int(off, 16)].append(int(value, 16))
    require("TX CMD: ID[0x07] SEQ[5] LEN[68]" in trace and
            "PATCH FINISH EVT failed" in trace, "Linux command outcome")
    for phase in ("before -1", "after 0"):
        for hw, sw in QUEUES.items():
            cpu, dma = (3, 4) if hw == 7 else (127, 0)
            require(f"rxcheck {phase} q={sw} scanned=128 done=0 cpu={cpu}" in trace
                    and f"rxhw {phase} ring={hw} didx={dma}" in trace, f"RX{hw} {phase}")
    require(f"observed peak {slots([128]*3)} capacity {CAPACITY}"
            in (root / "quota11/result").read_text(), "Linux pool sample")
    return writes


def geometry(writes, android):
    spans = []
    for i in range(16):
        reg = 0xd4500 + i * 16
        if i not in QUEUES:
            require(all(reg + x not in writes for x in (0, 4, 8, 12)), f"unexpected RX{i}")
            continue
        depth = 3072 if android and i <= 6 else 128
        base, = writes[reg]
        require(writes[reg + 4] == [depth, depth], f"RX{i} counts")
        # Both capture filters intentionally discard the RX7 doorbell.
        if i != 7:
            require(writes[reg + 8] == [depth - 1], f"RX{i} CIDX")
        spans.append((base, base + depth * 16))
    for i in range(17):
        reg = 0xd4300 + i * 16
        if i not in (0, 1, 2, 3, 4, 5, 15, 16):
            require(all(reg + x not in writes for x in (0, 4, 8, 12)), f"unexpected TX{i}")
            continue
        depth = 3072 if i < 6 else 512
        base, = writes[reg]
        require(writes[reg + 4] == [depth, depth], f"TX{i} counts")
        spans.append((base, base + depth * 16))
    pool = (writes[0x1ab2ec][-1] << 16) + 0x100000
    require(pool in (0xea700000, 0xeb700000), "pool layout")
    spans.sort()
    end = pool
    for start, stop in spans:
        require(end <= start and stop <= pool + CAPACITY * SLOT, "descriptor overlap/range")
        if android:
            require(end == start, "Android descriptor packing")
        end = stop


def compare(a, l):
    geometry(a, True)
    geometry(l, False)
    for i, v in enumerate((8, 0x800008, 0x1000008, 0x1800004, 0x1c00004)):
        reg = 0xd4690 + 4 * i
        require(a[reg] == l[reg] == [4, v], f"AP RX{i+4} prefetch")
    for i in (0, 1, 2, 3, 4, 5, 15, 16):
        reg = 0xd4600 + 4 * i
        shift = 0x04800000 if i == 15 else 0x02000000
        require(a[reg] == [4, l[reg][-1] + shift], f"AP TX{i} prefetch")
    for reg in (*range(0xd46a4, 0xd46b8, 4), *range(0xd4620, 0xd4634, 4), 0xd4638):
        require(len(a[reg]) == 1 and reg not in l, f"MD prefetch {reg:x}")
    require(a[0xd42e8] == [0, 0x3ff00019] and l[0xd42e8] == [0, 0x01f00019],
            "periodic delay enable bits/time")
    for i, mask in enumerate((0xaa00bb00, 0x99880000, 0x5e00, 0x98000800)):
        reg = 0xd70f0 + i * 4
        require(a[reg] == [l[reg][-1] | mask], f"MSI map {i}")
    require(a[0xd70ac] == [0x0f00087f] and 0xd70ac not in l, "MD interrupt selection")
    for reg, val in ((0xd70e8, 0x67666564), (0xd70ec, 0x68),
                     (0xd42f0, 0x80028002), (0xd42f4, 0x80028002), (0xd42f8, 0x8002)):
        require(a[reg] == [val] and reg not in l, f"AP delay {reg:x}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("init_check", type=Path)
    root = parser.parse_args().init_check
    compare(read_android(root), read_linux(root))
    print("Verified TX/RX descriptors, AP delay, MSI maps and prefetch in Android and quota11.")
    for n in range(4):
        depths = [3072] * n + [128] * (3 - n)
        used = slots(depths)
        print(f"RX4/5/6 {depths} -> {used}/{CAPACITY} slots, spare {CAPACITY-used:+}")


if __name__ == "__main__":
    main()
