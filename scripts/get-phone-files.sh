#!/bin/sh
# Collect the files that can't be shared, from your own phone. Run on the phone
# (postmarketOS) as root. Partitions are only read, never written.
#
#   ./get-phone-files.sh [--slot a|b] [--dest folder]
#
# --slot  the slot that holds stock Android (default a)
# --dest  put everything below this folder instead of / to have a look first
#
# Vendor files (MediaTek, vivo):  not redistributable: Wi-Fi and Bluetooth firmware, speaker tuning
# Private to this one phone:      modem calibration, Bluetooth address, crystal trim
#                                 Never share those.
set -eu
umask 077
SLOT=a; D=
while [ $# -gt 0 ]; do
	case $1 in
	--slot) SLOT=${2:?}; shift 2 ;;
	--dest) D=${2:?}; shift 2 ;;
	*) sed -n '2,14p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 1 ;;
	esac
done
case $SLOT in a|b) ;; *) echo "slot is a or b" >&2; exit 1 ;; esac
[ "$(id -u)" = 0 ] || { echo "run this as root" >&2; exit 1; }
HERE=$(cd "$(dirname "$0")" && pwd)
P=/dev/disk/by-partlabel
OFFSET=$HERE/super-offset.py
[ -f "$OFFSET" ] || OFFSET=$HERE/../files/bluetooth/super-offset.py
for t in dump.erofs python3 debugfs; do
	command -v $t >/dev/null || { echo "$t is missing: apk add erofs-utils python3 e2fsprogs-extra" >&2; exit 1; }
done
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
failed=0

keep() {	# mode file target: only replaces a target that is missing or equal
	if [ -e "$D$3" ] && ! cmp -s "$2" "$D$3"; then
		echo "keeping your existing $3 (the phone's copy differs)"; return
	fi
	(umask 022; mkdir -p "$D$(dirname "$3")")
	cp "$2" "$D$3"; chmod "$1" "$D$3"; echo "ok  $3"
}

vendor() {	# file folder
	if dump.erofs --offset="$VOFF" --cat --path="/firmware/$1" $P/super > "$T/f" 2>/dev/null &&
	   [ "$(wc -c < "$T/f")" -gt 4096 ]; then
		keep 644 "$T/f" "/lib/firmware/$2/$1"
	else
		echo "could not read $1" >&2; failed=1
	fi
}

VOFF=$(python3 "$OFFSET" $P/super "vendor_$SLOT")
for f in BT_RAM_CODE_MT6653_dx5_2g2a_1_hdr.bin WIFI_MT6653_PATCH_MCU_dx5_2g2a_1_hdr.bin \
	 WIFI_RAM_CODE_MT6653_dx5_2g2a_1.bin WIFI_MT6653_PHY_RAM_CODE_dx5_2g2a_1.bin; do
	vendor $f mediatek/mt6653
done
vendor aw88460_acf_PD2502F_EX.bin vivo

# modem: its file requests are answered from copies, see linux-mt6993/modem
FS=/root/modem/fs
mkdir -p "$D$FS"; chmod 700 "$D$FS"
for p in nvdata nvcfg protect1 protect2; do
	mkdir -p "$D$FS/$p"
	if [ -s "$D$FS/$p.orig.img" ]; then
		echo "keeping your existing $FS/$p.orig.img"
	elif dd if=$P/$p of="$D$FS/$p.orig.img.part" bs=4M 2>/dev/null; then
		mv "$D$FS/$p.orig.img.part" "$D$FS/$p.orig.img"; echo "ok  $FS/$p.orig.img"
	else
		rm -f "$D$FS/$p.orig.img.part"; echo "could not read $p" >&2; failed=1
	fi
done

# Bluetooth, from the copy just made
N=$D$FS/nvdata.orig.img
debugfs -R 'cat /APCFG/APRDEB/CONNXO' "$N" > "$T/xo" 2>/dev/null || true
[ -s "$T/xo" ] && keep 644 "$T/xo" /lib/firmware/mediatek/mt6653/CONNXO || echo "no crystal trim found (optional)"
A=$(debugfs -R 'cat /APCFG/APRDEB/BT_Addr' "$N" 2>/dev/null | od -An -tx1 -N6 | tr -d ' \n')
C=/etc/conf.d/mt6653-bluetooth
if [ ${#A} != 12 ] || [ "$A" = 000000000000 ]; then
	echo "no Bluetooth address found: every phone would use the same default one" >&2
elif grep -qs '^bdaddr=' "$D$C"; then
	echo "keeping the bdaddr in $C"
else
	(umask 022; mkdir -p "$D/etc/conf.d"); echo "bdaddr=$(echo "$A" | sed 's/../&:/g;s/:$//')" >> "$D$C"
	chmod 600 "$D$C"; echo "ok  $C"
fi
[ $failed = 0 ] && echo "All files are in place." || { echo "Some files are missing, see above." >&2; exit 1; }
