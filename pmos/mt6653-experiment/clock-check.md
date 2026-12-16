# PD2502 MT6653 bus and clock checks

On Linux build 10 the downstream gen4m driver reaches the end of the ROM patch transfer. The MT6653 E1 fails to acknowledge PATCH_FINISH. The PHY and main RAM firmware downloads normally follow that reply. The phone returned to slot B with the experimental driver unloaded and zero slots in use in the restricted DMA pool.

## How far the download got

The installed normal dx5_2g2a patch has a 224-byte header and two download sections of 70,976 and 315,264 bytes. Each section starts separately. At up to 2,048 bytes per descriptor this gives 35 + 154 descriptors, matching TX16 exactly. The patch payload totals 386,240 bytes.

The first four command responses arrived. TX15 reached 5/5 and TX16 reached 189/189. RX7 stayed at host index 3 and device index 4, with descriptor 4 incomplete. No event 01 for command 07, sequence 5, appeared in three seconds. Consumed descriptors cannot prove the MCU applied the patch.

## Observations across clean boots

Times bracket the change from the last different PC to the first sample at 0x0080c254, relative to entry into the response poll. The link register was 0x0080c1ce at every subsequent sample. Each condition ran once. Extra fabric reads in the second and third tests can also affect timing.

| Capture | Temporary setting | Transition | Result |
| --- | --- | --- | --- |
| bus1 | Normal link power saving | 46.001–48.019 ms | Timeout |
| active | PCIe L0s and L1 disabled | 42.022–44.027 ms | Timeout |
| awake | Active link plus a chip wake request during patch completion | 42.028–44.030 ms | Timeout |

The last two runs sampled the link in L0 throughout. Both ASPM settings read back enabled after each probe. The vendor connectivity wake bit read back 0, then 1, then 0. No boot images, regulators, oscillator settings or memory access permissions changed.

## Initialization and clocks

* The saved Vivo Android boots explicitly skip the optional shared-clock initialization in connv3_clk_init_mt6993. The available MT6993 platform source follows the same branch when co-clock is zero.
* Linux reports 26 MHz reference and MCU bus, 156 MHz APB and 436.8 MHz AXI. The MAC and PHY power gates have no parent rate. Both show enabled. The PCIe always-on status in the awake run matched the corresponding fields in Vivo's active snapshots before, during and after probing.
* All 51 chip samples passed the connectivity and Wi-Fi IP checks. Detector 0xe includes HCLK, OSC and LP_OSC activity. No sampled conninfra timeout or MCU bus interrupt was asserted. The WF2AP sleep violation and AXI clock-gated bits stayed clear. PLL control stayed at 0x02000000. These checks establish activity at the sample times. They cannot establish every frequency or uninterrupted PLL lock.

## Memory and internal bridge

The bootloader and Linux device tree agreed on the reservations. All three boots used 0xe9000000 for the 12 MiB Wi-Fi area and 0xea600000 for the 1 MiB misc area. The advertised misc length was 0x9a100. The matching base and length registers read back before and after each wait. Vivo's archived boots used the alternate layout 16 MiB higher with the same sizes. Linux has also failed on that layout in prior tests.

The memory checker used read-only /dev/mem mappings. It compared all 3,328 pages before loading, during the wait and after failure on each boot. No nonzero byte appeared. Each mid-probe scan started and ended with 3,490 of 12,800 DMA slots in use. The two EMI fault register sets were unchanged. The scans excluded the shared connectivity gap and the DMA pool. The layout check separately reads the LK log. The driver explicitly clears the used misc area. Zero data cannot distinguish a cleared region from one the chip never reached, and snapshots can miss transient writes.

During the stall WF2AP reported read busy, selector 2 held 0xe914ff80 and selector 18 held 0xe9000000. PCIe reported zero outstanding read commands. Endpoint ADT0 read-buffer status bit 16 was set at timeout. This field can include the register inspection itself. Root pending status was clear at the stall and no sampled AXI or TLP error appeared. A busy indication also occurred during normal transfer. Selector 19 held 0xea69a200, 0x100 beyond the advertised misc length but inside the 1 MiB reservation. The available register header omits selector semantics. These values alone cannot establish an invalid access.

The most useful missing comparison is the same WF2AP monitor and endpoint status on a successful Vivo launch around 40–60 ms into the response poll. The existing Android captures show the successful reply at about 157 ms and omit those intermediate samples.
