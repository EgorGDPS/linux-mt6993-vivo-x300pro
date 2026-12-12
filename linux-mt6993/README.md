# Mainline Linux for MediaTek MT6993 (Dimensity 9500)

Generic SoC bringup overlay and patchset for **MediaTek MT6993 (Dimensity 9500)** targeting mainline Linux 7.x (`arm64`).

Board-specific device trees, panel/touchscreen drivers, and boot-image packing live in separate device repositories such as [linux-mt6993-vivo-x300pro](https://github.com/EgorGDPS/linux-mt6993-vivo-x300pro).

## Included SoC Support

- **SoC DTSI (`mt6993.dtsi`)**: 8-core CPU topology, GICv3, UART, clocks, pinctrl, SPI, SPMI/PMIF + MT6379/MT6661 PMICs, UFS, USB (MTU3 + eUSB2 repeater), GPUEB mailbox, `gpufreq`/GHPM power domain, Mali-G1-Ultra (`panthor`), and command-mode DSI `simplefb_flush` bridge
- **Clocks**: `clk-mt6993-{apmixed,topckgen,vlpckgen,peri,pd,mfg}`
- **Pinctrl**: `pinctrl-mt6993` + `mt6993-pinfunc.h`
- **GPU & DVFS**:
  - `panthor` Mali-G1-Ultra (`0xe880`, Arch 14.8) with combined `IRQAW` (`GIC_SPI 731`) and CSF firmware (`arm/mali/arch14.8/mali_csffw.bin`)
  - `mtk-mfg-pmdomain` with MT6993 GPUEB/GHPM (`spm-mfg0` + `clk_cfg_6` mux/gate) and 57-step OPP table (`390..1716 MHz`)
- **Display bringup**: `mt6993_simplefb_flush` command-mode DSI bridge (including clearing LK's secondary `ovl_exdma4` overlay buffer)
- **Early boot & debug**: ARM64 EL2/GCS/TCR2/PIE guards and `mt6993_early_ramoops` earlycon

## Usage

```bash
git clone --depth 1 https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git linux-mainline
./scripts/apply_tree.sh linux-mainline

make -C linux-mainline ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- allnoconfig
linux-mainline/scripts/kconfig/merge_config.sh -m -O linux-mainline \
  linux-mainline/.config linux-mainline/arch/arm64/configs/mt6993.config
make -C linux-mainline ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- olddefconfig
make -C linux-mainline ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- -j$(nproc) Image
```
