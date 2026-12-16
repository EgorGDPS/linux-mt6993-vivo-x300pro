# PD2502 combo bring-up

Linux enumerated 14c3:68a0 and 14c3:6653 only. Stock DT uses the UART hub for BT at 24 Mbaud. In btmtk_uart_unify.ko, the 6653 dispatch selects the 66xx callback at .text+0x1b27c. Its download argument is BT_DOWNLOAD (1).

Correlating vivo-power.txt, android-command.txt and vivo-setup.txt by boot and T425 gives the following order in seconds.

- 15.448779 BT and Wi-Fi callbacks registered, triggering pre-calibration
- 15.449054 connv3 reports forced power off
- 15.499251 common power enable complete
- 15.776822 to 15.933340 first successful Wi-Fi PATCH_FINISH
- 16.165858 wlanPhyAction with fgPreCal=0
- 17.115010 BT firmware request
- 18.152754 BT patch failure reported
- 18.514425 to 18.672779 second successful Wi-Fi PATCH_FINISH

The first Wi-Fi success precedes BT download and the PHY action. Check shared power sequencing independently of the BT transport.

Stock PMIC_EN default and clear drive GPIO 251 low. The enable path in connv3_plt_pmic_common_power_ctrl_mt6993 has 30 delay calls before pinctrl_select_state at 0x614cc and 20 after. Linux mtk_pcie_mt6993_power_up requests GPIO 251 high immediately and sleeps 50 ms afterward. Verify the inherited level before changing this. A low interval may already exist. Keep POR GPIO 248 separate. Do not toggle power under a live PCIe link.

## Slot B kernel 11

Applied pd2502-power.patch before link training. GPIO 251 sampled low on request and high after a 30 ms low interval and 20 ms settling time. This reads the GPIO, not the rail voltage. Both PCI functions enumerated. Downstream power11a consumed 189/189 firmware descriptors and 5/5 commands. PATCH_FINISH still timed out at the same PC 0080c254 and LR 0080c1ce as kernel 10. This timing change alone is insufficient. Keep the patch experimental.
