# Mainline Linux Kernel for MediaTek MT6993 / vivo X300 Pro (PD2502)

Upstream-oriented mainline Linux kernel bringup repository for the **vivo X300 Pro (`PD2502`)**, powered by the **MediaTek Dimensity 9500 (`MT6993`)** SoC.

Builds are compiled **natively on ARM64** using GitHub's `ubuntu-24.04-arm` runner (no cross-compilation required).

## Verified Hardware Map (from Stock DTB)

| Component | Base Address / Config | Compatible | Status |
|---|---|---|---|
| **CPUs** | 4x `0x0..0x300`, 3x `0x400..0x600`, 1x `0x700` | `arm,armv9` / `psci` (`smc`) | Added in `mt6993.dtsi` |
| **GICv3** | Dist `0x06800000` (`0x40000`), Redist `0x06880000` (`0x200000`) | `arm,gic-v3` | Added in `mt6993.dtsi` |
| **Arch Timer** | `1000 MHz` (`0x3b9aca00`) | `arm,armv8-timer` | Added in `mt6993.dtsi` |
| **UART0 (Console)** | `0x16000000` (`SPI 325`, `26 MHz`) | `mediatek,mt6577-uart` | Enabled in `mt6993-vivo-pd2502.dts` |
| **Ramoops / Pstore** | `0xaec00000` (`0x310000` bytes) | `ramoops` | Enabled in `mt6993-vivo-pd2502.dts` |
| **USB (MTU3)** | `0x16751000` (`SPI 501`) | `mediatek,mt6993-mtu3`, `mediatek,mtu3` | Stubbed (needs clocks/PHY) |
| **UFS Storage** | `0x16810000` (`SPI 333`) | `mediatek,mt8183-ufshci` | Stubbed (needs clocks/PHY) |

## Repository Structure

```text
├── .github/workflows/build.yml                        # Native ARM64 GitHub Actions build
├── files/
│   └── arch/arm64/
│       ├── boot/dts/mediatek/
│       │   ├── mt6993.dtsi                            # MT6993 SoC device tree
│       │   └── mt6993-vivo-pd2502.dts                 # vivo X300 Pro board device tree
│       └── configs/
│           └── mt6993.config                          # Mainline defconfig fragment
├── patches/                                           # Kernel patches (applied in order)
└── scripts/
    └── apply_tree.sh                                  # Integrates tree into upstream Linux
```

## Building

Push to `main` or trigger **Build Mainline Linux Kernel (ARM64 Native)** via GitHub Actions (`workflow_dispatch`) with any upstream Linux tag/branch (default `v6.13`). Artifacts produced:
- `Image.gz`
- `mt6993-vivo-pd2502.dtb`
- `kernel.config`
