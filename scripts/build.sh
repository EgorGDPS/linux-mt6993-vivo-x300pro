#!/usr/bin/env bash
# Build everything the test phone runs, from public sources:
#
#   scripts/build.sh [--no-wifi] [work folder]      (default: ./build)
#
#   <work>/out/boot.img     kernel, init files and boot shim, for the boot partition
#   <work>/out/addons/      modules, services and programs with install.sh
#
# Needs: gcc-aarch64-linux-gnu, the usual kernel build tools, cpio, curl, git, python3.
# LINUX=<folder>  use this pristine v7.4-rc7 checkout instead of cloning one (it is changed)
# MODEMMANAGER=<file>  add this patched ModemManager, built for the phone (see pmos/modem)
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
WIFI=1
if [ "${1:-}" = --no-wifi ]; then WIFI=0; shift; fi
case ${1:-} in -*) sed -n '2,13p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 1 ;; esac
mkdir -p "${1:-build}"
WORK=$(cd "${1:-build}" && pwd -P)
LINUX=${LINUX:-$WORK/linux}
UNILOADER_COMMIT=33c614e
export ARCH=arm64 CROSS_COMPILE=${CROSS_COMPILE:-aarch64-linux-gnu-}
J=-j${JOBS:-$(nproc)}
kmake() { make -C "$LINUX" LOCALVERSION= "$J" "$@"; }

if [ ! -d "$LINUX" ]; then
	git clone -q --depth 1 --branch v7.4-rc7 \
		https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git "$LINUX"
fi
if [ ! -e "$LINUX/.pd2502-applied" ]; then
	"$REPO/scripts/apply_tree.sh" "$LINUX" "$REPO/linux-mt6993"
	touch "$LINUX/.pd2502-applied"
fi

echo "== init files"
CACHE=$WORK/cache; mkdir -p "$CACHE"
BB=${BUSYBOX:-$CACHE/busybox.static}
if [ ! -s "$BB" ]; then
	M=https://dl-cdn.alpinelinux.org/alpine/edge/main/aarch64
	curl -fsSL -o "$CACHE/APKINDEX.tar.gz" $M/APKINDEX.tar.gz
	V=$(tar -xzOf "$CACHE/APKINDEX.tar.gz" APKINDEX 2>/dev/null |
		awk -F: '/^P:/{p=$2} /^V:/&&p=="busybox-static"&&!v{v=$2} END{print v}')
	curl -fsSL -o "$CACHE/busybox-static.apk" "$M/busybox-static-$V.apk"
	tar -xzOf "$CACHE/busybox-static.apk" bin/busybox.static 2>/dev/null > "$BB" || true
	[ -s "$BB" ] || { echo "could not download busybox-static" >&2; exit 1; }
fi
archive() {	# folder target
	(cd "$1" && find . -mindepth 1 -printf '%P\n' | LC_ALL=C sort |
		cpio -o -H newc -R 0:0 --reproducible --quiet) | gzip -9n > "$2"
}
I=$WORK/init; rm -rf "$I"
mkdir -p "$I/first/pmos/bin" "$I/first/newroot" "$I"/second/{bin,sbin,dev,proc,sys,tmp}
install -m 755 "$BB" "$I/first/pmos/bin/busybox"
install -m 755 "$REPO/boot/pmos_init" "$I/first/pmos_init"
install -m 755 "$BB" "$I/second/bin/busybox"
install -m 755 "$REPO/boot/second-init" "$I/second/init"
install -m 755 "$REPO/boot/second-init" "$I/second/sbin/mainline_init"
archive "$I/first" "$LINUX/pd2502-initramfs.cpio.gz"
archive "$I/second" "$WORK/ramdisk.gz"

echo "== kernel"
cp "$REPO/configs/pd2502.config" "$LINUX/.config"
kmake -s olddefconfig
MODS="sound/soundcore.ko sound/core/snd.ko sound/core/snd-timer.ko sound/core/snd-pcm.ko
	drivers/input/ff-memless.ko drivers/hid/uhid.ko drivers/net/wwan/wwan.ko drivers/gnss/gnss.ko
	net/rfkill/rfkill.ko net/wireless/cfg80211.ko crypto/ecc.ko crypto/ecdh_generic.ko crypto/kpp.ko
	net/bluetooth/bluetooth.ko net/bluetooth/bnep/bnep.ko net/bluetooth/hidp/hidp.ko
	net/bluetooth/rfcomm/rfcomm.ko drivers/usb/typec/typec.ko drivers/usb/typec/tcpm/tcpm.ko
	net/nfc/nfc.ko net/nfc/nci/nci.ko drivers/nfc/nxp-nci/nxp-nci.ko drivers/nfc/nxp-nci/nxp-nci_i2c.ko
	drivers/media/mc/mc.ko drivers/media/v4l2-core/videodev.ko drivers/media/v4l2-core/v4l2-async.ko
	drivers/media/v4l2-core/v4l2-fwnode.ko drivers/media/v4l2-core/v4l2-cci.ko
	drivers/media/common/videobuf2/videobuf2-common.ko drivers/media/common/videobuf2/videobuf2-v4l2.ko
	drivers/media/common/videobuf2/videobuf2-memops.ko drivers/media/common/videobuf2/videobuf2-dma-contig.ko
	drivers/media/v4l2-core/v4l2-mem2mem.ko drivers/media/i2c/s5kjn1.ko drivers/dma-buf/heaps/system_heap.ko"
kmake -s Image mediatek/mt6993-vivo-pd2502.dtb
kmake -s $MODS		# only what the phone loads, not the whole configuration
KREL=$(cat "$LINUX/include/config/kernel.release")
[ "$KREL" = 7.4.0-rc7-mt6993-mainline ] || { echo "unexpected kernel version $KREL" >&2; exit 1; }

echo "== boot image"
U=$WORK/uniLoader
if [ ! -d "$U" ]; then
	git clone -q https://github.com/EgorGDPS/uniLoader-mt6993.git "$U"
	git -C "$U" checkout -q $UNILOADER_COMMIT
fi
cp "$LINUX/arch/arm64/boot/Image" "$U/blob/Image"
cp "$LINUX/arch/arm64/boot/dts/mediatek/mt6993-vivo-pd2502.dtb" "$U/blob/dtb"
cp "$WORK/ramdisk.gz" "$U/blob/ramdisk"
make -C "$U" -s ARCH=aarch64 pd2502_defconfig
make -C "$U" -s ARCH=aarch64 "$J"
OUT=$WORK/out; A=$OUT/addons
rm -rf "$OUT"; mkdir -p "$A"/modules/{mt6993,modem,mt6653/bt,pd2502-pd} "$A"/{modem,app,services}
gzip -9nc "$U/uniLoader" > "$WORK/uniLoader.gz"
"$REPO/scripts/pack_boot.py" "$WORK/uniLoader.gz" "$OUT/boot.img"

echo "== other modules"
rm -rf "$WORK/ext"; mkdir -p "$WORK/ext"
cp -r "$REPO/files/sound/mt6993_audio" "$REPO/files/periph" "$REPO/files/usb-host" "$REPO/files/sensors" "$REPO/files/sspm" "$REPO/files/camera" "$REPO/files/video" \
	"$REPO/files/bluetooth" "$REPO/linux-mt6993/modem" "$REPO"/files/fingerprint/{ffa,gud,goodix} \
	"$REPO"/files/gps/{conninfra,gps} "$WORK/ext/"
mkdir "$WORK/ext/pd2502-pd"; cp "$REPO"/pmos/pd2502-pd/{Makefile,mt6379_pd.c,sc8550v_monitor.c,policy.h,pd2502-tcpm.h} "$WORK/ext/pd2502-pd/"
cp "$LINUX"/drivers/firmware/arm_ffa/{bus,driver,smccc}.c "$LINUX/drivers/firmware/arm_ffa/common.h" "$WORK/ext/ffa/"
cp "$LINUX/drivers/media/common/videobuf2/videobuf2-dma-sg.c" "$WORK/ext/video/"
for d in "$WORK"/ext/*/; do
	X=	# both are built just before
	case $(basename "$d") in gud) X=$WORK/ext/ffa/Module.symvers ;; gps) X=$WORK/ext/conninfra/Module.symvers ;; esac
	kmake -s M="${d%/}" ${X:+KBUILD_EXTRA_SYMBOLS="$X"} KCFLAGS="-fmacro-prefix-map=$WORK/= -fmacro-prefix-map=$LINUX/=" modules
done
if [ $WIFI = 1 ]; then "$REPO/wifi/build.sh" "$LINUX" "$WORK/wifi" > "$WORK/wifi.log" 2>&1 ||
	{ tail -20 "$WORK/wifi.log" >&2; exit 1; }; fi

echo "== add-ons"
strip_to() { "${CROSS_COMPILE}strip" --strip-debug -o "$2/$(basename "$1")" "$1"; }
for m in $MODS; do
	case $m in
	sound/*|drivers/input/*|net/nfc/*|drivers/nfc/*|drivers/media/*|drivers/dma-buf/*) t=mt6993 ;;
	drivers/net/wwan/*|drivers/gnss/*) t=modem ;;
	net/rfkill/*|net/wireless/*) t=mt6653 ;;
	drivers/usb/typec/*) t=pd2502-pd ;;
	*) t=mt6653/bt ;;
	esac
	strip_to "$LINUX/$m" "$A/modules/$t"
done
for m in "$WORK"/ext/{mt6993_audio,periph,usb-host,sensors,sspm,camera,video,ffa,gud,goodix,conninfra,gps}/*.ko; do strip_to "$m" "$A/modules/mt6993"; done
strip_to "$WORK/ext/pd2502-pd/mt6379_pd.ko" "$A/modules/pd2502-pd"
for m in "$WORK"/ext/modem/*.ko; do strip_to "$m" "$A/modules/modem"; done
strip_to "$WORK/ext/bluetooth/btmt6653.ko" "$A/modules/mt6653/bt"
[ $WIFI = 0 ] || strip_to "$WORK/wifi/src/wlan/core/gen4m/wlan_drv_gen4m_6993_6653.ko" "$A/modules/mt6653"
cp "$REPO"/linux-mt6993/modem/{md1d.py,md1fs.py,md1voice.py,md_start.sh} "$REPO/pmos/modem/mm_up.sh" "$A/modem/"
mkdir -p "$A/fingerprint"; cp "$REPO"/pmos/fingerprint/* "$REPO"/pmos/apps/fingerprint/* "$A/fingerprint/"
"$REPO/files/fingerprint/android/build.sh" "$A/fingerprint"
mkdir -p "$A/gps"; cp "$REPO"/pmos/gps/* "$REPO/files/gps/android-files.txt" "$A/gps/"
"$REPO/files/gps/android/build.sh" "$A/gps"
mkdir -p "$A/camera"; cp "$REPO"/pmos/camera/* "$A/camera/"
mkdir -p "$A/video"; cp "$REPO"/pmos/video/* "$A/video/"
mkdir -p "$A/camera-app"; cp "$REPO"/pmos/apps/camera/* "$A/camera-app/"
[ -z "${MODEMMANAGER:-}" ] || cp "$MODEMMANAGER" "$A/modem/ModemManager"
cp "$REPO"/pmos/modem/{mt6993-callaudio,mt6993-modem-start,mt6993-modem-boot,mt6993-modem.sudoers,*.service} "$REPO"/pmos/apps/modem-status/* \
	"$REPO"/pmos/apps/sun-mode/* "$REPO"/pmos/apps/nfc-tags/{nfc-*,io.*,neard-users.conf} "$A/app/"
cp "$REPO"/pmos/system/{mt6993-audio,mt6993-periph,mt6993-nfc,usb-host,mt6653-wifi}.initd "$REPO/pmos/system/hbm-perms.start" \
	"$REPO/pmos/kmod-sets.initd" "$REPO/files/sensors/mt6993-sensors.initd" \
	"$REPO/files/bluetooth/mt6653-bluetooth.initd" "$REPO"/pmos/system/{mt6993-heal,mt6993-sspm,cpu-cap,mt6993-modem}.initd \
	"$REPO"/pmos/battery/{gauge-save,fast-charge}.initd "$REPO/pmos/system/mt6993-heal" \
	"$REPO"/pmos/battery/{gauge-save,fast-charge} "$A/services/"
cp "$REPO"/scripts/get-phone-files.sh "$REPO/files/bluetooth/super-offset.py" \
	"$REPO/files/fingerprint/android-files.txt" "$REPO"/pmos/addons/{install.sh,README.md,BSD-2-Clause.txt} "$A/"
cp "$LINUX/LICENSES/preferred/GPL-2.0" "$A/GPL-2.0.txt"
(cd "$A" && find . -type f ! -name SHA256SUMS -print0 | LC_ALL=C sort -z | xargs -0 sha256sum > SHA256SUMS)
echo; echo "done: $OUT"; ls -l "$OUT/boot.img"; (cd "$A" && find . -type f | wc -l)
