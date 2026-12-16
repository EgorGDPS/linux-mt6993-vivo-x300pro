#!/usr/bin/env python3
"""Compile the patched MT6653 helpers with mock PCI, DMA and MMIO on the host."""

import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

here = Path(__file__).resolve().parent
work = Path.home() / "wifi6653/offline-writeback"
baseline = Path.home() / "wifi6653/port/init-check/quota-tree"
driver = Path("wlan/core/gen4m")
patch = here / "ap-writeback.patch"


def function(source, name):
    # Skip forward declarations. These definitions end with an unindented brace.
    match = re.search(r"^(?:static (?:bool|void)|uint32_t) " + name + r"\([^;{]+\)\n\{.*?^\}",
                      source, re.M | re.S)
    if not match:
        raise ValueError(f"Missing definition of {name}")
    return match[0]


def check(tree, temp):
    root = tree / driver
    hif = root / "os/linux/hif/common"
    common = (hif / "hal_pdma.c").read_text()
    dma = (hif / "include/hif_pdma.h").read_text()
    chip = (root / "chips/mt6653/mt6653.c").read_text()
    definitions = re.findall(
        r"^#define (?:WFDMA_WB_MEMORY_ALIGNMENT|DMA_(?:LOWER_32BITS_MASK|HIGHER_4BITS_MASK|BITS_OFFSET))\s+\S+",
        dma, re.M)
    fields = re.search(r"^struct WFDMA_EMI_RING_IDX_0 \{.*?^\};", dma, re.M | re.S)
    if len(definitions) != 4 or not fields:
        raise ValueError("Unexpected DMA header")
    helpers = [function(common, "pd2502_wb_init")]
    helpers.extend(function(chip, name) for name in (
        "mt6653WfdmaConfigWriteBack", "mt6653ConfigEmiIntMask",
        "mt6653WfdmaTxRingWbExtCtrl", "mt6653WfdmaRxRingWbExtCtrl"))
    macro = re.search(r"^#define HAL_GET_RING_DIDX\(.*?^\} while \(0\)", dma, re.M | re.S)
    if not macro:
        raise ValueError("Missing WB index read")
    helpers.extend([macro[0], function(common, "halWpdmaGetRxDmaDoneCnt")])
    (temp / "driver.inc").write_text("\n".join([*definitions, fields[0], *helpers]))
    exe = temp / "test"
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                    "-Wno-unused-but-set-variable", "-I", temp,
                    "-I", root / "include/chips/coda/mt6653", here / "test.c",
                    "-o", exe], check=True, env=dict(os.environ, TMPDIR=str(temp)))
    subprocess.run([exe], check=True)


def main():
    if len(sys.argv) > 2:
        raise SystemExit("usage: test.py [patched-tree]")
    work.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=work) as path:
        temp = Path(path)
        if len(sys.argv) == 2:
            check(Path(sys.argv[1]).resolve(), temp)
            return
        # Only copy source files named by the patch and two generated register headers.
        files = re.findall(r"^--- a/(wlan/core/gen4m/\S+)$", patch.read_text(), re.M)
        for name in ("hal_common.h", "wf_wfdma_host_dma0.h"):
            files.append(str(driver / "include/chips/coda/mt6653" / name))
        for name in files:
            (temp / name).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(baseline / name, temp / name)
        subprocess.run(["git", "apply", "--whitespace=error", patch], cwd=temp, check=True)
        check(temp, temp)
        subprocess.run(["git", "apply", "-R", patch], cwd=temp, check=True)
        for name in files:
            if (baseline / name).read_bytes() != (temp / name).read_bytes():
                raise ValueError(f"Round trip failed for {name}")
        print("Patch applied and reversed byte-for-byte on quota-tree sources")


if __name__ == "__main__":
    main()
