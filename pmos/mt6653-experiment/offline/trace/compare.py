#!/usr/bin/env python3
"""Reproduce the PD2502 comparison from filtered local text records only."""

import argparse
from collections import Counter, defaultdict
from pathlib import Path
import re


# Explicit manifest excludes the invalid sample buffer, the query that aborted
# before PATCH_FINISH, incomplete boots, and duplicates in archived reports.
EARLY = "watch log native dma quiet alternate".split()
INIT = "base mbu1 order1 mask2 rx1 mcu1 hvr1 history1 gen2 power11a quota11".split()
RUNS = [f"{n}-trace" for n in "trial idle drain hint board dfd multi".split()]
RUNS += [f"clock-check/{n}/trace" for n in ("bus1", "active", "awake")]
RUNS += [f"early-emi/{n}/trace" for n in EARLY]
RUNS += [f"init-check/{n}/trace" for n in INIT]

MISC = 0x1600000
STOP = (0x80C254, 0x80C1CE)
MONITORS = [0] + [MISC + n for n in (0x9A200, 0x9A000, 0xAA00, 0xA800,
                                     0xA600, 0xA400, 0xA200)]
SCHED = {0xD6010, *range(0xD6060, 0xD6078, 4)}


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def scheduler_words(offset, final):
    """Apply one refill bit or one queue/priority nibble per step from zero."""
    widths = range(17, 33) if offset == 0xD6010 else range(4, 33, 4)
    return [final & ((1 << width) - 1) for width in widths]


def compare_setup(regs, log):
    stock = [(int(t), int(k, 16), int(v, 16))
             for t, op, k, v in map(str.split, regs.splitlines()) if op == "write"]
    # The sleep-protection write belongs to the post-success L2 path.
    require(stock[-1:] == [(60736, 0x1F5214, 0x800)], "unexpected Android tail")
    android = [(k, v) for _, k, v in stock[:-1]]
    rows = re.findall(r"setup (\d+) chip=\w+ off=(\w+) value=(\w+)", log)
    require("setup count=241 max=1024" in log and
            [int(i) for i, _, _ in rows] == list(range(241)), "incomplete quota11")
    linux = [(int(k, 16), int(v, 16)) for _, k, v in rows]

    # Keep duplicate writes, even when the value stays the same.
    offsets = set(dict(linux))
    extra = [k for k, _ in android if k not in offsets]
    shared = [(k, v) for k, v in android if k in offsets]
    require([k for k, _ in shared] == [k for k, _ in linux], "setup order differs")
    require(shared[-54:] == linux[-54:], "EMI/MBU tail mismatch")
    for k in SCHED:
        left = [v for off, v in shared if k == off]
        right = [v for off, v in linux if k == off]
        require(len(set(left)) == 1 and right == scheduler_words(k, left[-1]),
                f"unexpected scheduler data at {k:#x}")

    mismatches = Counter(k for (k, a), (_, b) in zip(shared, linux) if a != b)
    count = sum(mismatches.values())
    transient = sum(mismatches[k] for k in SCHED)
    print(f"Android setup {len(android)} writes, quota11 {len(linux)} ordered, "
          f"{len(linux)-count} identical, {transient} scheduler differences, "
          f"{count-transient} other differences")
    print("Android-only writes by BAR offset", " ".join(f"{x:06x}" for x in extra))
    print("Other differing offsets and counts", " ".join(
        f"{k:06x}({n})" for k, n in mismatches.items() if k not in SCHED))


def terminal(log):
    tags = re.findall(r"EP tag 02040006 EMI (\w+)/c00000 misc (\w+)/9a100", log)
    require(len(tags) == 2 and tags[0] == tags[1], "missing or changing EMI tags")
    base, misc = [int(s, 16) << 16 for s in tags[0]]
    require(base in (0xE9000000, 0xEA000000) and misc == base + MISC, "EMI layout")
    require(log.count("rings after 0us") == 1, "missing or repeated timeout")
    after = log.split("rings after 0us")[1]
    require("PATCH FINISH EVT failed" in after and "pc=0080c254" in after and
            "fwdl=189/189" in after, "incomplete timeout record")
    rows = [(int(n), int(v, 16) - base)
            for n, v in re.findall(r"monitor (\d+)=(\w+)", after)
            if 18 <= int(n) <= 25]
    require(rows == list(enumerate(MONITORS, 18)), "unexpected WF2AP selectors 18–25")
    return base


def flight(log, base):
    samples = [(int(t), int(pc, 16), int(lr, 16), int(addr, 16) - base)
               for t, pc, lr, addr in re.findall(
                   r"flight (\d+)us pc=(\w+) lr=(\w+) .*?m18=(\w+)", log)]
    require(len(samples) == len(re.findall(r"flight \d+us ", log)), "malformed samples")
    require(all(a[0] < b[0] for a, b in zip(samples, samples[1:])), "sample order")
    plateau = [i for i, r in enumerate(samples) if r[3] == MONITORS[1]]
    stop = [i for i, r in enumerate(samples) if r[1:3] == STOP]
    require(plateau and stop and plateau == list(range(plateau[0], stop[0])),
            "missing or discontinuous misc plateau")
    require(stop == [i for i, r in enumerate(samples) if r[3] == 0] ==
            list(range(stop[0], len(samples))), "primary and PC transition differ")
    moving = samples[plateau[0]:stop[0]]
    require(len({r[1] for r in moving}) > 1 and len(stop) > 1, "insufficient samples")
    return samples, moving[-1][0] - moving[0][0]


def histories(log):
    """Test the selector-32 alignment hypothesis independently for PC and LR."""
    groups = defaultdict(list)
    for stamp, index, pc, lr in re.findall(r"hist (-?\d+) (\d+) (\w+) (\w+)", log):
        require(int(index) == len(groups[stamp]), "misordered history")
        groups[stamp].append((int(pc, 16), int(lr, 16)))
    require(len(groups) == 4 and all(len(g) == 35 for g in groups.values()),
            "incomplete histories")
    last = groups["0"]
    require(last[34] == STOP and groups["-1"] != last and
            all(last == g for t, g in groups.items() if t != "-1"), "changing history")
    aligned = []
    for k in (0, 1):
        index = (last[32][k] >> 17) & 31
        aligned.append(tuple(last[(index - j) % 32][k] for j in range(32)))
    return tuple(aligned)


def commands(log):
    """Use the command markers themselves, since setup arrays were printed late."""
    events = re.findall(r"\[ *(\d+)\.(\d{6})\].*?(TX CMD|RX EVENT): ID"
                        r"\[0x(\w+)\] SEQ\[(\d+)\] LEN\[(\d+)\]", log)
    return [(int(sec) * 1000000 + int(us), op, int(cmd, 16), int(seq), int(size))
            for sec, us, op, cmd, seq, size in events]


def timing(port, logs):
    restart = commands((port / "init-check/android1.timeline").read_text())
    reference = [r[1:] for r in restart[:10]]
    require(reference[7:] == [("RX EVENT", 1, 4, 12), ("TX CMD", 7, 5, 68),
                              ("RX EVENT", 1, 5, 12)], "Android command sequence")
    archive = commands((port / "android-command.txt").read_text())
    require(len(archive) == 50, "expected five archived Android launches")
    android = [archive[i:i+10] for i in range(0, 50, 10)] + [restart[:10]]
    # hvr1 inserted an extra revision request, so command 5 had another role.
    linux = [commands(log) for name, log in logs.items() if "/hvr1/" not in name]
    for label, runs, expected in (("Android", android, reference),
                                  ("Linux", linux, reference[:-1])):
        require(all([e[1:] for e in run] == expected for run in runs),
                f"{label} command mismatch")
        for start, stop, interval in ((0, 8, "TX1 to TX5"), (7, 8, "RX4 to TX5")):
            gaps = [run[stop][0] - run[start][0] for run in runs]
            print(f"{label} ({len(runs)}) {interval} {min(gaps)}–{max(gaps)} us")


def report(port):
    logs = {name: (port / name).read_text() for name in RUNS}
    quota = logs["init-check/quota11/trace"]
    check = port / "init-check"
    compare_setup((check / "android1.regs").read_text(), quota)
    timing(port, logs)

    layouts, spans, windows, history = Counter(), [], defaultdict(list), []
    for name, log in logs.items():
        try:
            base = terminal(log)
            layouts[hex(base)] += 1
            if "init-check/" in name or ("early-emi/" in name and "/quiet/" not in name):
                samples, span = flight(log, base)
                spans.append(span)
                for t, pc, lr, offset in samples:
                    if pc in (0x80C290, 0x80C298):
                        windows[lr].append(offset)
                    if 0xE0010000 <= pc < 0xE0010000 + 315264:
                        print(f"Section 1 PC {pc:#x} in {name} at {t} us")
            if "gen4m: hist " in log:
                history.append(histories(log))
        except ValueError as err:
            raise ValueError(f"{name}: {err}") from err
    print("Matching timeout snapshots by base", dict(layouts))
    print(len(spans), "misc plateaus with changing PC spanning",
          min(spans), "to", max(spans), "us before the common transition")
    for lr, offsets in sorted(windows.items()):
        print(f"LR {lr:#x}, {len(offsets)} samples, monitor 18 relative to primary "
              f"{min(offsets):#x}–{max(offsets):#x}")
    require(len(history) == 4 and len(set(history)) == 1, "unaligned PC/LR histories")
    print("All four histories align using selector 32 bits 21–17")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", type=Path, help="local directory containing init-check")
    report(parser.parse_args().port)
