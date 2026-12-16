# PD2502 Wi-Fi DMA experiment

Kernel build 10 used lk-dma.patch after the normal board overlay. Apply it to the prepared kernel with git apply. It is opt-in and board-specific. The code reads LK reservation records before arm64 scans RAM. It updates the existing memory and restricted DMA reg properties together. The device tree node retains its original name wifi@eb800000, so read reg to get the physical address. Unknown layouts keep the original 8 MiB pool. The older experimental mt76 module checks for exactly 8 MiB and will reject an expanded pool.

Only the downstream gen4m driver was tested here. Its host guard and the mt6653-layout helper require a match with the current boot's EMI base. Both 25 MiB pools were confirmed in the kernel log and had 12,800 slots of 2 KiB each.

| Pool base | Buffer strategy | Highest observed slots | Outcome |
| --- | --- | --- | --- |
| 0xeb800000 | Original 8 MiB pool | 1637 / 4096 | Patch completion timeout |
| 0xeb700000 | 25 MiB, original allocation strategy | 1637 / 12800 | Patch completion timeout |
| 0xea700000 | 25 MiB, preallocated command, firmware and event buffers | 3490 / 12800 | Patch completion timeout |

The last run used the MediaTek copy routines with 1,024 command and firmware-download buffers and 256 receive-event buffers from Linux managed coherent DMA allocations. RX data stayed on the Linux streaming path. Full Android connectivity services, EMI permission programming and TX CMA were outside this test. Sampling every 2 ms gives an observed peak and can miss short spikes.

The firmware PC repeatedly sampled at 0x0080c254. The PCIe error registers sampled clear. Failed probes released all pool slots. The results make pool capacity an unlikely explanation for the stall.
