# Wi-Fi (MT6653)

The phone runs MediaTek's `gen4m` driver. It is built from OnePlus's public GPL release
([android_kernel_modules_and_devicetree_oneplus_mt6993](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_mt6993)
at `2cc7f460`) plus `wlan-gen4m-mainline.patch` in this folder, which ports it to
mainline 7.4 and adds PD2502 support and the vivo antenna table. Each file keeps the
licence in its header (mostly BSD-2-Clause, some GPL-2.0).

## Build

Build the kernel first, then:

    ./build.sh <kernel tree>

It clones the upstream sources into `wifi-build/`, applies the patch and builds
`wlan_drv_gen4m_6993_6653.ko`. Tested on 2026-12-23 from an empty directory.

## Run

You need the firmware from your phone ([FIRMWARE.md](../FIRMWARE.md)) and the kernel's
`rfkill.ko` and `cfg80211.ko`. These are the module parameters used on the test phone:

    insmod rfkill.ko
    insmod cfg80211.ko
    insmod wlan_drv_gen4m_6993_6653.ko radio=1 mt6653_emi=0xe5000000 vivo_mps=1 \
        vivo_l1ss_select=1 vivo_mbu=1 drain_fwdl=1 vivo_wfdma=1 pd2502_platcfg=1 preserve_idle=1

`mt6653_emi` is the address of the Wi-Fi memory that the bootloader reserved. It can
differ between boots and phones; a wrong value can hang the phone. The notes in
[pmos/mt6653-experiment](../pmos/mt6653-experiment) explain where it comes from.
