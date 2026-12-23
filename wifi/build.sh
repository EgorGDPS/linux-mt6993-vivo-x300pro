#!/bin/sh
# Build the MT6653 Wi-Fi module for Linux 7.4: MediaTek's gen4m driver from OnePlus's
# public GPL release, plus wlan-gen4m-mainline.patch.
#
#   ./build.sh <built kernel tree> [work directory]
set -eu
KDIR=$(cd "${1:?usage: build.sh <built kernel tree> [work directory]}" && pwd -P)
HERE=$(cd "$(dirname "$0")" && pwd)
mkdir -p "${2:-wifi-build}"
WORK=$(cd "${2:-wifi-build}" && pwd -P)

URL=https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_mt6993.git
COMMIT=2cc7f4606b65a9ede42030ee82614dd845b665a1
CONN=vendor/mediatek/kernel_modules/connectivity

if [ ! -d "$WORK/upstream/$CONN/wlan" ]; then
	rm -rf "$WORK/upstream"
	git clone -q --filter=blob:none --no-checkout "$URL" "$WORK/upstream"
	git -C "$WORK/upstream" sparse-checkout set "$CONN"
	git -C "$WORK/upstream" checkout -q "$COMMIT"
fi

rm -rf "$WORK/src"
mkdir -p "$WORK/src/wlan/core"
cp -a "$WORK/upstream/$CONN/wlan/core/gen4m" "$WORK/src/wlan/core/"
patch -d "$WORK/src" -p1 -s < "$HERE/wlan-gen4m-mainline.patch"

make -C "$KDIR" ARCH=arm64 CROSS_COMPILE="${CROSS_COMPILE:-aarch64-linux-gnu-}" LOCALVERSION= \
	M="$WORK/src/wlan/core/gen4m" TOP="$WORK/upstream" \
	MODULE_NAME=wlan_drv_gen4m_6993_6653 SEGMENT=SP MTK_ANDROID_WMT=n \
	CONFIG_CHIP_RESET_SUPPORT=n CONFIG_MTK_WIFI_WFDMA_WB=n CONFIG_MTK_AEE_FEATURE=n \
	CONFIG_MTK_WIFI_PCIE_SR=n CONFIG_PCIE_GEN_SWITCH=n \
	CONFIG_MTK_WIFI_PCIE_CONFIG_SPACE_ACCESS_DBG=n CONFIG_SUPPORT_PCIE_ASPM=n \
	KCFLAGS="-fmacro-prefix-map=$WORK/= -fmacro-prefix-map=$KDIR/=" BRANCH_MAJOR_VERSION=16 TARGET_BUILD_VARIANT=user KBUILD_EXTRA_SYMBOLS= \
	-j"$(nproc)" modules

ls -l "$WORK/src/wlan/core/gen4m/wlan_drv_gen4m_6993_6653.ko"
