#!/usr/bin/env bash
set -euo pipefail

ARTIFACTS_DIR="$(realpath "${1:?Usage: pack_boot_images.sh <artifacts-dir-with-Image.gz-and-dtb>}")"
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

    if [ -f "$ARTIFACTS_DIR/busybox" ] && [ -d "vendor_ramdisk" ]; then
        echo "   Building clean BusyBox initramfs (bin/busybox + /sbin/mainline_init) into vendor_ramdisk/ramdisk.cpio..."
        cat << 'EOF' > "$WORK_DIR/mainline_init"
#!/bin/busybox sh
/bin/busybox mkdir -p /proc /sys /dev /sys/kernel/config /sys/fs/pstore /tmp
/bin/busybox mount -t proc proc /proc
/bin/busybox mount -t sysfs sysfs /sys
/bin/busybox mount -t devtmpfs devtmpfs /dev
/bin/busybox mount -t configfs none /sys/kernel/config
/bin/busybox mount -t pstore pstore /sys/fs/pstore 2>/dev/null || true

echo "=== MT6993 MAINLINE LINUX USERSPACE ===" > /dev/kmsg
/bin/busybox dmesg > /dev/tty0 2>/dev/null || true

UDC=$(/bin/busybox ls /sys/class/udc 2>/dev/null | /bin/busybox head -n 1)
if [ -n "$UDC" ]; then
    G=/sys/kernel/config/usb_gadget/g1
    /bin/busybox mkdir -p "$G/strings/0x409" "$G/configs/c.1/strings/0x409" "$G/functions/acm.usb0"
    echo 0x18d1 > "$G/idVendor"
    echo 0x4ee7 > "$G/idProduct"
    echo "vivo" > "$G/strings/0x409/manufacturer"
    echo "X300 Pro Mainline" > "$G/strings/0x409/product"
    echo "MT6993" > "$G/strings/0x409/serialnumber"
    echo "ACM" > "$G/configs/c.1/strings/0x409/configuration"
    /bin/busybox ln -s "$G/functions/acm.usb0" "$G/configs/c.1/"
    echo "$UDC" > "$G/UDC"
    /bin/busybox sleep 1
    if [ -c /dev/ttyGS0 ]; then
        /bin/busybox dmesg > /dev/ttyGS0
        while true; do
            /bin/busybox sh -i < /dev/ttyGS0 > /dev/ttyGS0 2>&1 || /bin/busybox sleep 1
        done
    fi
fi

while true; do
    /bin/busybox sleep 10
done
EOF
        mkdir -p "$WORK_DIR/initfs/bin" "$WORK_DIR/initfs/sbin" "$WORK_DIR/initfs/proc" "$WORK_DIR/initfs/sys" "$WORK_DIR/initfs/dev" "$WORK_DIR/initfs/tmp"
        cp "$ARTIFACTS_DIR/busybox" "$WORK_DIR/initfs/bin/busybox"
        cp "$WORK_DIR/mainline_init" "$WORK_DIR/initfs/init"
        cp "$WORK_DIR/mainline_init" "$WORK_DIR/initfs/sbin/mainline_init"
        chmod 0755 "$WORK_DIR/initfs/bin/busybox" "$WORK_DIR/initfs/init" "$WORK_DIR/initfs/sbin/mainline_init"
        ( cd "$WORK_DIR/initfs" && find . | cpio -o -H newc --quiet > "$WORK_DIR/ramdisk_raw.cpio" )
        "$MAGISKBOOT" compress=lz4_legacy "$WORK_DIR/ramdisk_raw.cpio" vendor_ramdisk/ramdisk.cpio
    fi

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
