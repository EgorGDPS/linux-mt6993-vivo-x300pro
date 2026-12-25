#!/bin/sh
# Copy the Wi-Fi and Bluetooth firmware, the speaker tuning, the fingerprint and the GPS programs from your
# own phone's stock Android. They belong to MediaTek, vivo and others and are not in this repository.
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
	SOFF=$(python3 "$HERE/../files/bluetooth/super-offset.py" "$SUPER" "system_$SLOT")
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

# Fingerprint: programs, secure apps and libraries, laid out as the service wants them
n=0
while read -r part path target <&3; do
	case $part in vendor) o=${OFF:-}; a=/vendor$path ;; system) o=${SOFF:-}; a=$path ;; *) continue ;; esac
	t="$OUT/fingerprint/$target"; mkdir -p "$(dirname "$t")"
	case $1 in
	adb) adb pull "$a" "$t" >/dev/null 2>&1 || adb exec-out su -c "cat $a" < /dev/null > "$t" 2>/dev/null || true ;;
	super) dump.erofs --offset="$o" --cat --path="$path" "$SUPER" > "$t" 2>/dev/null || true ;;
	esac
	if [ "$(head -c 4 "$t" 2>/dev/null | od -An -tx1 | tr -d ' ')" = 7f454c46 ] || { [ "${t%bin}" != "$t" ] && [ "$(wc -c < "$t")" -gt 4096 ]; }; then
		chmod 755 "$t"; n=$((n + 1))
	else
		rm -f "$t"; echo "could not read $path" >&2; failed=1
	fi
done 3< "$HERE/../files/fingerprint/android-files.txt"
echo "$n fingerprint files in $OUT/fingerprint"
GK="$OUT/fingerprint/vendor/bin/hw/android.hardware.gatekeeper-service.trustonic"
[ ! -f "$GK" ] || [ "$(sha256sum < "$GK" | cut -c1-64)" = a67a4d706800c8e2b8a526745821d3c511a4b40cce2c51b33040a586515c0abb ] ||
	{ echo "this Android build differs from the tested one: do not use the fingerprint files" >&2; failed=1; }
# GPS: the receiver program and its libraries
n=0
while read -r part path target <&3; do
	case $part in vendor) o=${OFF:-}; a=/vendor$path ;; system) o=${SOFF:-}; a=$path ;; *) continue ;; esac
	t="$OUT/gps/$target"; mkdir -p "$(dirname "$t")"
	case $1 in
	adb) adb pull "$a" "$t" >/dev/null 2>&1 || adb exec-out su -c "cat $a" < /dev/null > "$t" 2>/dev/null || true ;;
	super) dump.erofs --offset="$o" --cat --path="$path" "$SUPER" > "$t" 2>/dev/null || true ;;
	esac
	if [ "$(wc -c < "$t" 2>/dev/null || echo 0)" -gt 500 ]; then
		chmod 755 "$t"; n=$((n + 1))
	else
		rm -f "$t"; echo "could not read $path" >&2; failed=1
	fi
done 3< "$HERE/../files/gps/android-files.txt"
echo "$n GPS files in $OUT/gps"
[ $failed = 0 ] || exit 1
echo
echo "Now copy them to the phone:"
echo "  ssh root@172.16.42.1 mkdir -p /lib/firmware/mediatek/mt6653 /lib/firmware/vivo"
echo "  scp $OUT/*MT6653*.bin root@172.16.42.1:/lib/firmware/mediatek/mt6653/"
echo "  scp $OUT/aw88460_acf_PD2502F_EX.bin root@172.16.42.1:/lib/firmware/vivo/"
echo "  ssh root@172.16.42.1 mkdir -p -m 700 /var/lib/mt6993-fingerprint"
echo "  scp -r $OUT/fingerprint root@172.16.42.1:/var/lib/mt6993-fingerprint/root"
echo "  ssh root@172.16.42.1 mkdir -p /var/lib/mt6993-gps"
echo "  scp -r $OUT/gps root@172.16.42.1:/var/lib/mt6993-gps/root"
echo "The fingerprint sensor also needs its own calibration: run get-phone-files.sh on the phone for that."
