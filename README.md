# Mainline Linux for vivo X300 Pro (PD2502)

<p align="center"><img src="docs/pd2502-back.svg" alt="Illustration of the back of the vivo X300 Pro" width="260"></p>

**What works and what does not: [STATUS.md](STATUS.md)**
Wi-Fi driver: [wifi](wifi). Files to take from your phone: [FIRMWARE.md](FIRMWARE.md).

> ⚠️ **Disclaimer:** This is an unofficial hobby port with no warranty. Flashing it, or changing the bootloader, can
> lose data or leave the phone unable to start. You do it at your own risk. It is not affiliated with
> or endorsed by vivo or MediaTek.

> **Branch `linux-7.4`: for Linux `v7.4-rc7` only.** Each kernel version has its own branch.
> `files/` holds only files that kernel does not have; every change to an existing file is in `patches/`.
>
> Ported from 7.3 and **boots on PD2502; GPU, Wi-Fi and 5G work. Still being tested.** The Wi-Fi
> driver is built from [wifi](wifi).
>
> Linux 7.3 is retired (branch `linux-7.3`, unmaintained): all new work happens on 7.4.

Board-specific bringup layer for **vivo X300 Pro (`PD2502`)** built on top of the generic MediaTek MT6993 SoC tree ([EgorGDPS/linux-mt6993](https://github.com/EgorGDPS/linux-mt6993)).

> **After a crash** the phone stops in fastboot on purpose. This starts Linux again when it is in slot B:
> `fastboot set_active b && fastboot reboot`. A normal restart goes straight to Linux.

## What Lives Here (Board-Specific)

- **`files/arch/arm64/boot/dts/mediatek/mt6993-vivo-pd2502.dts`**: PD2502 16 GiB RAM map, GPUEB shared reserved-memory (`0xf3680000`), ramoops (`0xaec00000`), simple-framebuffer (`0xfd470000`, `1260x2800`), Goodix GT9916 SPI6 touchscreen, and enabled SoC peripherals (`&gpueb_mbox`, `&gpufreq`, `&gpu`, `&simplefb_flush`, `&ufs0`, `&usb0`)
- **`files/drivers/input/touchscreen/goodix_berlin_core.c`**: Goodix Berlin THP mutual-capacitance frame touch support for the PD2502 GT9916 panel
- **`files/drivers/power/supply/`**: MT6379 charger with battery guard, thermistor and percentage without the hardware gauge
- **`pmos/apps/`**: [the apps](pmos/apps) made for this phone, among them the camera app; services are in the other `pmos/` folders
- **`files/video/`**: hardware video encoder and decoder, memory speed and core voltage
- **`pmos/battery/`**: [9 V USB PD charging and the battery count](pmos/battery/README.md); **`files/sspm/`**: client for the power management processor
- **`files/drivers/mfd/mtk-spmi-pmic.c`**: PD2502 MT6661_3 touch LDO rail (`vtouch` 1.8V + `avddvtouch` 3.0V) bringup override
- **`scripts/`**: `build.sh` (everything), `apply_tree.sh` (patches only), `pack_boot.py`, `get-phone-files.sh`. `build_pmos_initramfs.sh`, `pack_boot_images.sh` and `pack_dt_table.py` belong to the first bring-up and are not used by `build.sh`
- **`configs/`, `boot/`**: kernel configuration and init files of the boot image
- **`pmos/`**: services, programs and the add-on installer for postmarketOS

All generic MT6993 SoC drivers (`mt6993.dtsi`, clocks, pinctrl, Panthor Mali-G1-Ultra GPU + CSF firmware, `mtk-mfg-pmdomain` GHPM/DVFS, `mt6993_simplefb_flush`, SPMI/PMIF, USB MTU3/eUSB2, earlycon, and kernel patches) live in [EgorGDPS/linux-mt6993](https://github.com/EgorGDPS/linux-mt6993).

## Syncing the generic kernel

Land shared changes in the generic repository first. From the root of this Vivo checkout, import its commits with their original IDs using `git subtree pull --prefix=linux-mt6993 https://github.com/EgorGDPS/linux-mt6993.git linux-7.4`. Keep PD2502 changes in the top-level board layer.

## Usage

`apply_tree.sh` accepts an explicit SoC checkout as its second argument. Without one, it checks for a sibling `linux-mt6993` checkout first, then uses the bundled subtree.

One command builds everything the test phone runs, from a clean Linux 7.4-rc7:

```bash
git clone --branch linux-7.4 https://github.com/EgorGDPS/linux-mt6993-vivo-x300pro.git
cd linux-mt6993-vivo-x300pro
scripts/build.sh            # needs gcc-aarch64-linux-gnu, kernel build tools, cpio, curl
```

- `build/out/boot.img`: kernel, init files and boot shim ([uniLoader](https://github.com/EgorGDPS/uniLoader-mt6993)) for the boot partition.
- `build/out/addons/`: Wi-Fi, Bluetooth, sound, sensor, modem, fingerprint, GPS and camera modules with their services
  and an `install.sh`; see [pmos/addons](pmos/addons/README.md).

It uses `configs/pd2502.config`, the exact configuration of the test phone's kernel. Use that
file and not `defconfig` plus `mt6993.config`: those give a kernel for the generic tree, with
another display driver and another init.

How close it is, built with the same compiler (GCC 15.2.0): with the same init archive, the kernel
differs from the installed one only in the build time and build IDs. The script downloads Alpine's
current BusyBox, so a fresh build carries a newer package build of the same version (1.38.0 when
last checked) and is not byte-identical. An image built this way was started on the test phone.

Some files belong to vivo or MediaTek and are not here. `scripts/get-phone-files.sh` takes
them from your own phone, see [FIRMWARE.md](FIRMWARE.md).

To only patch a kernel tree, use `scripts/apply_tree.sh <linux tree> [generic tree]`. Without the
second argument it takes a sibling `linux-mt6993` checkout, then the bundled subtree.

## EL1, EL2 and KVM

One kernel image boots at either exception level. The bootloader decides which:
with GenieZone active Linux starts at EL1; with a patched `lk` that disables the
`/trusty` and `/hypervisor` nodes (so GenieZone is skipped) it starts at EL2 and
KVM is available. No kernel or configuration change is needed to switch.

Tested on the Vivo X300 Pro (PD2502), Linux 7.4-rc7:

| | EL1 | EL2 |
|---|---|---|
| KVM | not available (expected) | works: a test guest ran on all 8 cores |
| Wi-Fi | works | works |
| 4G/5G data | works | works |
| GPU (panthor) | driver starts, desktop runs | works |
| Touch, haptics, torch, backlight | drivers start, not tried by hand | work |
| Battery and charger | reported, charging | reported, charging |
| Speakers | sound card appears, not listened to | test sound plays |
| SMS and calls ([pmos/modem](pmos/modem)) | not tested | SMS works; calls work on 4G (VoLTE), 3G and 2G |
| Sensors ([files/sensors](files/sensors)) | not tested | rotation and automatic brightness work; proximity does not |
| Microphones | not tested | recording works on all three, speech clear on the main one |
| Fingerprint ([files/fingerprint](files/fingerprint)) | not tested | lock screen and `sudo` work |
| Bluetooth ([files/bluetooth](files/bluetooth)) | music playback works | pairing and music playback work; headset microphone does not |

CPU frequency scaling, thermal limits, the hardware clock and suspend were tested at EL2 only.

**Changing the bootloader can leave the phone unable to start.** Keep a copy of
the current `lk` partition of the slot you change, and keep a working second slot.
