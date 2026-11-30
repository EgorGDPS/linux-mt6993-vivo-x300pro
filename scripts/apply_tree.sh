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

echo "Done."
