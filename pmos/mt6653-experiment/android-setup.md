# MT6653 startup comparison on PD2502

The stock Android 6.12.23 module matched the local vendor copy by SHA-256. A private trace filtered to mtk_wland_thread recorded 32-bit register accesses during a Wi-Fi restart without buffer overruns. Wi-Fi and background scanning returned to their original enabled states. The device acknowledged PATCH_FINISH sequence 5 after 54.317 ms in this run. The archived boots took about 157 ms. The trace did not sample the MCU program counter.

Linux build 10 ran each manual downstream module once per boot. The first four responses arrived in each run. All 189 patch descriptors were consumed. The event ring stayed at 3/4 and the fifth response timed out.

| Run | Cumulative change | First sample at 0x0080c254 |
| --- | --- | --- |
| base | Record static setup writes | 47.238 ms |
| mbu1 | Initialize the vendor MBU with the reserved 2 KiB block | 47.214 ms |
| order1 | Program the five EMI and tag registers once in stock order and acknowledge ownership | 47.198 ms |
| mask2 | Mask AP MSI through Linux PCI callbacks during polling | 47.214 ms |

The last two runs match the five setup writes and all 49 following MBU writes. The Linux AP vector was masked in mask2. The other vectors differ because the standalone build lacks Android modem integration. Do not copy Android's entire mask into Linux.

The Wi-Fi bridge still reports the primary EMI base at the stall. PCIe outstanding reads were zero at timeout. The adapter status bit at 0x740301d4 was 0x10000 across all four runs. This bit can reflect the status read itself. Compare it before and during the transition before attributing a fault to the adapter.

Run python3 verify.py in the local init-check directory to reproduce the comparisons. The optional patches apply in order after the early-emi build using init.patch, mbu.patch, order.patch and mask.patch. No boot image changes are required.

## Checking for a lost completion

The shipping module's wlanPatchSendComplete zeroes all four bytes at the command address before calling wlanSendInitSetQueryCmd with ID 7, length 4 and expected event 1. In the captured Android startup the next initialization command, sequence 6, follows the successful event by 235.6 ms.

The Linux rx1 test logged the same zero payload and command ring 5/5. At every snapshot before transmission, during polling and at timeout, hardware indices for RX4 through RX8 were 0, 0, 0, 4, 0. All 640 descriptors lacked a completion flag and all CPU indices remained unchanged. This argues against a response posted to the wrong host queue or a missed interrupt. It cannot distinguish a response that never left the chip from a failed DMA write. The ADT read bit was also present before transmission, so it cannot identify the onset of this stall.

Apply rx.patch after mask.patch for the additional instrumentation. The test reads completion flags and register indices without reading incoming data or changing any pointer.

A separate mcu1 run sampled the static MCU DMA0 TX0–6 and RX0 index registers after each good reply and around the missing reply. All 64 pairs read zero, including the four successful controls. These counters cannot distinguish whether the chip attempted to send a reply. The first four successful events validate the host RX7 index as the useful observation point. Apply mcu.patch after rx.patch for this diagnostic.

## Manual ROM commands after all 189 descriptors

The query1 experiment sent QUERY_PENDING_ERROR (04) before PATCH_FINISH. The chip answered in 263 µs with a command result (01) carrying status 0xfe. The vendor helper expected event 03 and aborted. The vendor gen4m header include/wsys_cmd_handler_fw.h at lines 717–722 documents 0xfe in INIT_EVENT_CMD_RESULT.ucStatus as an unsupported command. This applies to query 04 only. The separate download error table in include/nic_init_cmd_event.h assigns 06 to secure boot failure. No such result was received. The source calls wlanImageQueryStatus in nic/nic_pwr_mgt.c only with download acknowledgments disabled. Android’s observed patch sequence omits query 04.

On a separate boot hvr1 sent a read of TOP_HVR as sequence 5 and received 0x03040001 in 263 µs. PATCH_FINISH then became sequence 6. The chip consumed it, RX7 stayed at 4/5 and the MCU again stopped at 0x0080c254. This localizes the timeout to handling PATCH_FINISH. The first five responses do not establish that firmware authentication succeeded.

Apply either query.patch or hvr.patch after mcu.patch. The offline check is verify-commands.py. No command was sent to force execution after a missing acknowledgment.

## MCU history and PCIe speed

Both runs used the downstream module on Linux build 10 with the 25 MiB restricted DMA pool. The first ran at 16 GT/s. The second negotiated 5 GT/s on the dedicated root port and Wi-Fi endpoint before binding. The Android observation of 5 GT/s was made after startup, so its speed during the handshake remains unknown. The Linux endpoint and root port both returned to 16 GT/s when the test ended.

| Run | Last different PC | First PC at 0x0080c254 | Result |
| --- | --- | --- | --- |
| history1 | 47.322 ms | 47.740 ms | No event 01 |
| gen2 | 47.688 ms | 48.343 ms | No event 01 |

The host used the MT6653 vendor PC and link register history selectors 0 through 34. It preserved the debug multiplexer and restored both selectors to 63 after every sample. All 35 pairs of values were unchanged between 80 ms, 1.1 s and timeout within each run. They differed from the pre-command sample. Across runs all 32 PC entries matched after rotation by 28 entries and all 32 link register entries matched after independent rotation by 7. The index words were excluded from that comparison.

The PC history includes 0x00900cb4 and 0x00900cd0, within the first patch destination. Execution appears to reach the downloaded code. The last live PC and link register are in ROM. Static history is evidence against an ordinary polling loop that updates the history buffer. It cannot identify the instruction, prove a blocked read, or rule out a frozen debug block.

At the final transition WF2AP reports read busy and its address monitor shows the primary memory base. The PCIe counter reads zero outstanding. There is no corresponding error in the sampled PCIe or AXI status words. A repeat at lower speed did not resolve the stall.

The local Android vendor_boot_a image contains pcie-mediatek-gen3.ko with SHA-256 d373e4622e2ac8fd1badf9e7df4ea541f49f7a6678c25a49635ff08160dab350. Its mtk_pcie_ep_set_info AXI tag branch sets bit 3 at root port offset 0x3d0 and reads it back. The Linux trace reports 0x10100008 there on both runs. The two direct secure monitor calls in that module occur in power-up and power-down. The stock controller node specifies mediatek,peri-reset-dis, which disables the corresponding optional reset in the reference source. No secure call was added.

The offline verifier is init-check/verify-history.py. Apply history.patch after mcu.patch. The optional link.patch adds a manual test_gen2 parameter. Leave it off by default. Neither diagnostic requires a flash or an automatic module load.

## Build 11 downstream quota comparison

power11a wrote 04900010 to group 0 (0x20026020). quota11 matched Android's 05900010, still 189/189 and PC/LR 0080c254/0080c1ce with no fifth event. The isolated module was not installed. Android also programs WFDMA writeback (BAR offsets d4188, d418c, d4160, d4164). build-standalone disables CONFIG_MTK_WIFI_WFDMA_WB. Use driver-allocated local DMA addresses for any comparison. Android's d42e8 delta 3e000000 is gated by CFG_MTK_MDDP_SUPPORT in mt6653UpdateWfdmaPrdcInt. Both timers are 25 units.
