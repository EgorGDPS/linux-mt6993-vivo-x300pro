#!/usr/bin/env bash
set -euo pipefail

KERNEL_DIR="${1:?Usage: apply_tree.sh <linux-src-dir>}"
REPO_DIR="$(cd "$(dirname "$0")/.." && pwd)"

echo "Applying MT6993 mainline bringup files to $KERNEL_DIR..."
cp -rv "$REPO_DIR/files/"* "$KERNEL_DIR/"

DTS_MAKEFILE="$KERNEL_DIR/arch/arm64/boot/dts/mediatek/Makefile"
if ! grep -q "mt6993-vivo-pd2502.dtb" "$DTS_MAKEFILE"; then
    echo 'dtb-$(CONFIG_ARCH_MEDIATEK) += mt6993-vivo-pd2502.dtb' >> "$DTS_MAKEFILE"
    echo "Added mt6993-vivo-pd2502.dtb to $DTS_MAKEFILE"
fi

SOC_MAKEFILE="$KERNEL_DIR/drivers/soc/mediatek/Makefile"
if ! grep -q "mt6993_early_ramoops.o" "$SOC_MAKEFILE"; then
    echo 'obj-$(CONFIG_ARCH_MEDIATEK) += mt6993_early_ramoops.o' >> "$SOC_MAKEFILE"
    echo "Added mt6993_early_ramoops.o to $SOC_MAKEFILE"
fi

if compgen -G "$REPO_DIR/patches/*.patch" > /dev/null; then
    for p in "$REPO_DIR/patches/"*.patch; do
        echo "Applying patch: $(basename "$p")"
        git -C "$KERNEL_DIR" apply "$p"
    done
fi

echo "Injecting early FB color-bar checkpoints into init/main.c..."
python3 - "$KERNEL_DIR/init/main.c" << 'PYEOF'
import sys
path = sys.argv[1]
with open(path, "r") as f:
    src = f.read()

if "mt6993_fb_bar" not in src:
    helper = """
#include <asm/early_ioremap.h>
static __init noinline void mt6993_fb_bar(unsigned int idx, u32 argb)
{
	unsigned long off = (unsigned long)idx * 1260UL * 60UL * 4UL;
	volatile u32 __iomem *fb = (volatile u32 __iomem *)early_memremap(0xfd470000UL + off, 1260UL * 60UL * 4UL);
	unsigned int i;
	if (!fb)
		return;
	for (i = 0; i < 1260U * 60U; i++)
		fb[i] = argb;
	early_memunmap((void *)fb, 1260UL * 60UL * 4UL);
}
"""
    src = src.replace("asmlinkage __visible", helper + "\nasmlinkage __visible", 1)
    src = src.replace("setup_arch(&command_line);", "setup_arch(&command_line);\n\tmt6993_fb_bar(0, 0xFFFF0000U);", 1)
    src = src.replace("init_IRQ();", "init_IRQ();\n\tmt6993_fb_bar(1, 0xFFFFFF00U);", 1)
    src = src.replace("time_init();", "time_init();\n\tmt6993_fb_bar(2, 0xFF0000FFU);", 1)
    src = src.replace("kernel_init_freeable();", "mt6993_fb_bar(3, 0xFF00FF00U);\n\tkernel_init_freeable();", 1)
    with open(path, "w") as f:
        f.write(src)
    print("Injected mt6993_fb_bar checkpoints into init/main.c")
PYEOF

echo "Done."
