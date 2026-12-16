# PD2502 Wi-Fi firmware startup on Linux build 10

The downstream MT6653 E1 driver consumes five command descriptors and 189 firmware descriptors. The first four replies arrive. PATCH_FINISH (07, sequence 5) lacks the expected event 01. The receive ring stays at host index 3 and hardware index 4 with descriptor 4 incomplete. The driver polls this ring directly.

In five boots with detailed sampling, the Wi-Fi processor was still advancing near 46 ms. At 48 ms and every later sample through timeout, its PC was 0x0080c254 and link register 0x0080c1ce. The WF2AP arbiter changed from idle to read busy, and monitor selector 18 showed the start of the Wi-Fi memory region. PCIe had zero outstanding reads at the sampled stall. The root cause of the blocked access remains unresolved.

The patch, PHY and RAM firmware files matched the Android vendor partition byte for byte. Five Android starts acknowledged the patch around 157 ms. Seven Linux starts timed out around three seconds. Waiting for the firmware ring to drain, preserving an idle MCU, matching Vivo's platform word and allocating 32 MSI vectors did not change the result. The 25 MiB allocation experiment is described in [the DMA notes](README.md).

The local downstream workspace contains the filtered captures, a Python verifier and the experimental patches. No experimental module is loaded at boot. A failed probe requires a fresh boot before another attempt. No Android partitions need to be flashed for this check.

The [bus and clock tests](clock-check.md) include a byte count from the installed patch header and full Wi-Fi memory scans on three boots.

The [early memory captures](early-emi.md) compare TX buffer checksums, both bootloader layouts and an interval without register polling.
