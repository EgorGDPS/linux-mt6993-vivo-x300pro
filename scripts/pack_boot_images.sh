#!/usr/bin/env bash
set -euo pipefail

ARTIFACTS_DIR="${1:?Usage: pack_boot_images.sh <artifacts-dir-with-Image.gz-and-dtb>}"
REPO_DIR="$(cd "$(dirname "$0")/.." && pwd)"
WORK_DIR="$(mktemp -d)"
trap 'rm -rf "$WORK_DIR"' EXIT

MAGISKBOOT="${MAGISKBOOT:-$(command -v magiskboot || true)}"
if [ -z "$MAGISKBOOT" ] && [ -x "/home/egorf/VivoX300ProOrangeFox-recovery/prebuilt/magiskboot" ]; then
    MAGISKBOOT="/home/egorf/VivoX300ProOrangeFox-recovery/prebuilt/magiskboot"
fi
if [ -z "$MAGISKBOOT" ]; then
    echo "ERROR: magiskboot not found in PATH or VivoX300ProOrangeFox-recovery/prebuilt/magiskboot"
    exit 1
fi

IMAGE_GZ="$(realpath "$ARTIFACTS_DIR/Image.gz")"
DTB_RAW="$(realpath "$ARTIFACTS_DIR/mt6993-vivo-pd2502.dtb")"
OUT_DIR="$(realpath "$ARTIFACTS_DIR")/images"
mkdir -p "$OUT_DIR"

echo "1. Packing Android DT table (dtb.img)..."
python3 "$REPO_DIR/scripts/pack_dt_table.py" "$WORK_DIR/dtb.img" "$DTB_RAW"

echo "2. Building mainline vendor_boot.img (keeping stock platform/recovery ramdisk, replacing DTB)..."
xz -dc "$REPO_DIR/prebuilt/vendor_boot_base.img.xz" > "$WORK_DIR/vendor_boot_base.img"
mkdir -p "$WORK_DIR/vboot"
(
    cd "$WORK_DIR/vboot"
    "$MAGISKBOOT" unpack -n "$WORK_DIR/vendor_boot_base.img" || true
    cp "$WORK_DIR/dtb.img" dtb
    cp "$REPO_DIR/prebuilt/bootconfig" bootconfig
    "$MAGISKBOOT" repack -n "$WORK_DIR/vendor_boot_base.img" "$OUT_DIR/vendor_boot-mainline.img"
)

echo "3. Building mainline boot.img (if stock boot_a.bin is available as template)..."
STOCK_BOOT="${STOCK_BOOT:-/home/egorf/vivox300proDUMP/boot_a.bin}"
if [ -f "$STOCK_BOOT" ]; then
    mkdir -p "$WORK_DIR/boot"
    (
        cd "$WORK_DIR/boot"
        "$MAGISKBOOT" unpack "$STOCK_BOOT"
        gzip -dc "$IMAGE_GZ" > kernel
        "$MAGISKBOOT" repack "$STOCK_BOOT" "$OUT_DIR/boot-mainline.img"
    )
    echo "Built: $OUT_DIR/boot-mainline.img"
else
    echo "Note: $STOCK_BOOT not found; skipping boot-mainline.img repack."
fi

echo "Built: $OUT_DIR/vendor_boot-mainline.img"
ls -lh "$OUT_DIR/"
