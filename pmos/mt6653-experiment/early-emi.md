# PD2502 MT6653 ROM patch handshake

The MT6653 E1 still does not return event 01, sequence 5, for PATCH_FINISH on Linux build 10. The DMA transfer and the MCU executing the patch are separate milestones. The new tests narrow the failure to the interval after the device consumes the patch and before the PHY and main RAM downloads normally start.

## Transfer verification

The installed ROM patch contains 70,976 and 315,264 payload bytes. The two section CRC32 values were 9ea4f726 and dacfc2a9. All six runs produced the same checksums when the driver recomputed them from the coherent TX16 buffers. All 189 descriptors had the completion bit set. Their addresses, final-segment flags and lengths passed the recorded checks. The destinations, lengths and mode in commands 3 and 4 match Vivo’s recorded values. These comparisons verify the host buffers and completion bits. They cannot prove what bytes the MCU executed.

All runs used the downstream driver, 32 MSI vectors and a 25 MiB restricted DMA pool. Times below bracket the transition to PC 0x0080c254 and LR 0x0080c1ce relative to entering the response poll. Each row is one fresh boot. The samples were buffered until after the response wait.

| Capture | Change | Primary Wi-Fi base | Last different PC to first stable PC |
| --- | --- | --- | --- |
| watch | Early memory and bridge sampling | 0xe9000000 | 46.764–47.205 ms |
| log | One-off host log write check | 0xe9000000 | 46.781–47.228 ms |
| native | Vivo root MAC setting and zero SR hint | 0xe9000000 | 46.788–47.234 ms |
| dma | Also match Vivo WFDMA mode | 0xe9000000 | 46.802–47.252 ms |
| quiet | Poll the coherent event descriptor alone for 225 ms | 0xe9000000 | Already stopped at 225.017 ms |
| alternate | Same settings as dma, with the log write guard | 0xea000000 | 46.806–47.250 ms |

The five high-rate traces captured 663 samples in the first 61 ms. They show the link register in the first patch region, including 0x00901f1a. WF2AP monitor 18 moved through the primary and misc ranges before returning to the exact primary base at the stall. The arbiter then reported read busy and PCIe reported no outstanding reads. Monitor 2 varied between boots. The debug selector alone does not identify a blocked transaction.

In the alternate boot the bootloader reserved 0xea000000, 0xeb600000 and 0xeb700000 for Wi-Fi, misc and DMA. Those addresses match the five archived Vivo launches. Both Linux layouts timed out at the same instruction. Android returned event 01 after roughly 157 ms. The local-only RX7 poll left descriptor 4 incomplete beyond that interval. No live mainline driver was involved.

## Memory access observations

All /dev/mem access was read-only. The first 2.5 MiB of primary EMI were sampled at 16 KiB intervals along with in-range monitor locations during the early poll. No sampled word was nonzero. One boot had two nonzero bytes in the misc page at offset 0x7d000 before initialization. That page was zero during and after startup. The existing port clears the used misc allocation, as Vivo does in halAllocHifMemForWiFiMisc. This change is not evidence of a radio write.

The discarded log test attempted two temporary word stores through the driver's own mapped log payload at offsets 0x1ac000 and 0x1b5000. Neither value was visible on immediate readback before sending the finish command. No marker was visible afterward. During the probe the first EMI controller's address word was 0x691ac000, matching the first location relative to DRAM. The status word changed from 0x1000 to 0x201000. MediaTek's emimpu_violation_irq filters this bit using hp_mask 0x600000. This is **not a confirmed MPU violation**. All five other runs failed with unchanged EMI status. Permissions were left intact and the test was removed from the clean build.

The optional guard patch rejects host writes through emi_mem_write that overlap the 64 KiB firmware log window on these two LK layouts. It also propagates emi_mem_write failures from wlanDownloadEMISection. This is a precaution for the experimental driver. The ROM patch uses a different path. The guard does not change device permissions or fix the timeout.

## What remains

The archived Android messages cover the command and successful reply but lack the intermediate MCU and bridge samples. The most useful next comparison is to observe PC, LR and WF2AP across 40–60 ms on a working Vivo boot and check whether it passes through 0x0080c254. The present data cannot distinguish a firmware wait from a failed internal transaction.
