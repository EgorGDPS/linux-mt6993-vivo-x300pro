#!/bin/sh
# Copy the Wi-Fi and Bluetooth firmware and the speaker tuning from your own phone's stock Android.
# These files are MediaTek/vivo property and are not part of this repository.
#
#   ./extract-firmware.sh adb [output directory]              rooted or readable Android over adb
#   ./extract-firmware.sh super <super.img> [a|b] [output]    raw dump of the super partition
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
FILES="BT_RAM_CODE_MT6653_dx5_2g2a_1_hdr.bin
WIFI_MT6653_PATCH_MCU_dx5_2g2a_1_hdr.bin
WIFI_RAM_CODE_MT6653_dx5_2g2a_1.bin
WIFI_MT6653_PHY_RAM_CODE_dx5_2g2a_1.bin
aw88460_acf_PD2502F_EX.bin"

usage() { sed -n '2,7p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 1; }

case ${1:-} in
adb)
	OUT=${2:-firmware}
	command -v adb >/dev/null || { echo "adb is not installed" >&2; exit 1; }
	;;
super)
	SUPER=${2:?$(usage)}; SLOT=${3:-a}; OUT=${4:-firmware}
	command -v dump.erofs >/dev/null || { echo "dump.erofs is missing (install erofs-utils)" >&2; exit 1; }
	OFF=$(python3 "$HERE/../files/bluetooth/super-offset.py" "$SUPER" "vendor_$SLOT")
	;;
*) usage ;;
esac

mkdir -p "$OUT"
failed=0
for f in $FILES; do
	t="$OUT/$f"
	case $1 in
	adb)
		adb pull "/vendor/firmware/$f" "$t" >/dev/null 2>&1 ||
			adb exec-out su -c "cat /vendor/firmware/$f" > "$t" 2>/dev/null || true
		;;
	super)
		dump.erofs --offset="$OFF" --cat --path="/firmware/$f" "$SUPER" > "$t" 2>/dev/null || true
		;;
	esac
	# every one of these files is far bigger than an error message
	if [ -f "$t" ] && [ "$(wc -c < "$t")" -gt 4096 ]; then
		sha256sum "$t"
	else
		rm -f "$t"; echo "could not read $f" >&2; failed=1
	fi
done
[ $failed = 0 ] || exit 1
echo
echo "Now copy them to the phone:"
echo "  ssh root@172.16.42.1 mkdir -p /lib/firmware/mediatek/mt6653 /lib/firmware/vivo"
echo "  scp $OUT/*MT6653*.bin root@172.16.42.1:/lib/firmware/mediatek/mt6653/"
echo "  scp $OUT/aw88460_acf_PD2502F_EX.bin root@172.16.42.1:/lib/firmware/vivo/"
