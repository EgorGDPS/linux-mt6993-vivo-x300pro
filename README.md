# Mainline Linux for vivo X300 Pro (PD2502)

> ⚠️ **Retired and unmaintained.** This branch gets no more updates, fixes or support. Use
> [`linux-7.4`](../../tree/linux-7.4).
>
> **Disclaimer:** This is an unofficial hobby port with no warranty. Flashing it, or changing the bootloader, can
> lose data or leave the phone unable to start. You do it at your own risk. It is not affiliated with
> or endorsed by vivo or MediaTek.

> **Branch `linux-7.3`: for Linux `v7.3` only.** Each kernel version has its own branch.
> `files/` holds only files that kernel does not have; every change to an existing file is in `patches/`.

Board-specific bringup layer for **vivo X300 Pro (`PD2502`)** built on top of the generic MediaTek MT6993 SoC tree ([EgorGDPS/linux-mt6993](https://github.com/EgorGDPS/linux-mt6993)).

## What Lives Here (Board-Specific)

- **`files/arch/arm64/boot/dts/mediatek/mt6993-vivo-pd2502.dts`**: PD2502 16 GiB RAM map, GPUEB shared reserved-memory (`0xf3680000`), ramoops (`0xaec00000`), simple-framebuffer (`0xfd470000`, `1260x2800`), Goodix GT9916 SPI6 touchscreen, and enabled SoC peripherals (`&gpueb_mbox`, `&gpufreq`, `&gpu`, `&simplefb_flush`, `&ufs0`, `&usb0`)
- **`files/drivers/input/touchscreen/goodix_berlin_core.c`**: Goodix Berlin THP mutual-capacitance frame touch support for the PD2502 GT9916 panel
- **`files/drivers/mfd/mtk-spmi-pmic.c`**: PD2502 MT6661_3 touch LDO rail (`vtouch` 1.8V + `avddvtouch` 3.0V) bringup override
- **`scripts/`**: `apply_tree.sh` (layers on top of `linux-mt6993`), `build_pmos_initramfs.sh`, `pack_boot_images.sh`, `pack_dt_table.py`

All generic MT6993 SoC drivers (`mt6993.dtsi`, clocks, pinctrl, Panthor Mali-G1-Ultra GPU + CSF firmware, `mtk-mfg-pmdomain` GHPM/DVFS, `mt6993_simplefb_flush`, SPMI/PMIF, USB MTU3/eUSB2, earlycon, and kernel patches) live in [EgorGDPS/linux-mt6993](https://github.com/EgorGDPS/linux-mt6993).

## Syncing the generic kernel

Land shared changes in the generic repository first. From the root of this Vivo checkout, import its commits with their original IDs using `git subtree pull --prefix=linux-mt6993 https://github.com/EgorGDPS/linux-mt6993.git linux-7.3`. Keep PD2502 changes in the top-level board layer.

## Usage

`apply_tree.sh` accepts an explicit SoC checkout as its second argument. Without one, it checks for a sibling `linux-mt6993` checkout first, then uses the bundled subtree.

```bash
git clone --depth 1 --branch v7.3 https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git linux-mainline
git clone --branch linux-7.3 https://github.com/EgorGDPS/linux-mt6993.git
git clone --branch linux-7.3 https://github.com/EgorGDPS/linux-mt6993-vivo-x300pro.git

./linux-mt6993-vivo-x300pro/scripts/apply_tree.sh linux-mainline linux-mt6993

make -C linux-mainline ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- defconfig
linux-mainline/scripts/kconfig/merge_config.sh -m -O linux-mainline \
  linux-mainline/.config linux-mainline/arch/arm64/configs/mt6993.config
make -C linux-mainline ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- olddefconfig
make -C linux-mainline ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- -j$(nproc) Image mediatek/mt6993-vivo-pd2502.dtb
```
