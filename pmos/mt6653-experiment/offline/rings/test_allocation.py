#!/usr/bin/env python3
"""Compile the patched RX allocation and unwind paths against host-only stubs."""

import argparse
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory


def function(text, signature):
    start = text.index("\n" + signature) + 1
    return text[start:text.index("\n}", start) + 2]


def fixture(root):
    hif = root / "wlan/core/gen4m/os/linux/hif/common"
    dma = (hif / "hal_pdma.c").read_text()
    mem = (hif / "hif_mem.c").read_text()
    free = function(dma, "void halWpdmaFreeRing(")
    rx_free = free[free.index("for (i = 0; i < NUM_OF_RX_RING"):free.index("#if CFG_MTK_WIFI_WFDMA_WB")]
    init = function(dma, "bool halHifSwInfoInit(")
    before_publish = init[init.index("if (!halWpdmaAllocRing(prAdapter->prGlueInfo, true)"):
                          init.index("halWpdmaInitRing(prAdapter->prGlueInfo, true)")]
    return "\n".join([
        (Path(__file__).parent / "stubs.h").read_text(),
        function(mem, "void *halZeroCopyPathAllocRxBuf("),
        function(dma, "void halWpdmaGetRxBuf("),
        function(dma, "bool halWpdmaAllocRxRing("),
        """static void halWpdmaFreeRing(struct GLUE_INFO *prGlueInfo)
        {
            struct GL_HIF_INFO *prHifInfo = &prGlueInfo->rHifInfo;
            struct HIF_MEM_OPS *prMemOps = &prHifInfo->rMemOps;
            struct RTMP_RX_RING *pRxRing;
            struct RTMP_DMACB *prRxCell;
            unsigned int i, j;
        """, rx_free, "}",
        """static bool init(struct ADAPTER *prAdapter)
        {
        """, before_publish, "return true; }",
        (Path(__file__).parent / "test_rx.c").read_text(),
    ])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("patched_tree", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory() as d:
        exe = Path(d) / "test-rx"
        subprocess.run(["cc", "-std=gnu11", "-O1", "-g", "-fno-omit-frame-pointer",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                        "-x", "c", "-", "-o", str(exe)], input=fixture(args.patched_tree),
                       text=True, check=True)
        subprocess.run([str(exe)], check=True, env={**os.environ, "ASAN_OPTIONS": "detect_leaks=1"})
