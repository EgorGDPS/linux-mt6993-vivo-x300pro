#!/bin/sh
# Install the PD2502 add-ons on the phone: Wi-Fi, Bluetooth, sound,
# vibration, torch, sensors, SMS and calls.
# Run as root from the unpacked folder. Writes files only, never partitions.
# DESTDIR=/some/folder installs there instead, to have a look first.
set -eu
KREL=7.4.0-rc7-mt6993-mainline
D=${DESTDIR:-}
cd "$(dirname "$0")"
if [ -z "$D" ]; then
	[ "$(id -u)" = 0 ] || { echo "run this as root" >&2; exit 1; }
	[ "$(uname -r)" = "$KREL" ] || { echo "these modules are for $KREL, this is $(uname -r)" >&2; exit 1; }
fi
sha256sum -c SHA256SUMS >/dev/null || { echo "damaged download" >&2; exit 1; }
BK=$D/root/pd2502-addons-backup-$(date +%Y%m%d-%H%M%S)

put() {	# mode source target
	if [ -e "$D$3" ] && ! cmp -s "$2" "$D$3"; then
		mkdir -p "$BK$(dirname "$3")"
		cp -a "$D$3" "$BK$3"
		echo "replaced $3"
	fi
	mkdir -p "$D$(dirname "$3")"
	cp "$2" "$D$3.new"
	chmod "$1" "$D$3.new"
	mv "$D$3.new" "$D$3"
}

for f in modules/mt6993/*.ko; do
	n=${f##*/}
	put 644 "$f" "/usr/local/lib/mt6993/$n"
	# kmod-sets copies this folder over the live one at every start
	put 644 "$f" "/var/lib/kmod-sets/$KREL/usr/local/lib/mt6993/$n"
done
for f in modules/mt6653/*.ko modules/mt6653/bt/*.ko; do
	[ -e "$f" ] || continue
	n=${f#modules/}
	put 644 "$f" "/usr/local/lib/$n"
	put 644 "$f" "/var/lib/kmod-sets/$KREL/usr/local/lib/$n"
done
for f in modules/modem/*.ko; do
	n=${f##*/}
	put 644 "$f" "/root/modem/$n"
	put 644 "$f" "/var/lib/kmod-sets/$KREL/root/modem/$n"
done
for f in modem/*.py modem/*.sh; do put 755 "$f" "/root/modem/${f##*/}"; done
# mm_up.sh swaps this daemon in when the modem starts and keeps the stock one
[ ! -e modem/ModemManager ] || put 755 modem/ModemManager /root/mmroot/src/output/src/ModemManager
for f in services/*.initd; do n=${f##*/}; put 755 "$f" "/etc/init.d/${n%.initd}"; done
put 755 services/hbm-perms.start /etc/local.d/hbm-perms.start
put 755 app/sun-mode-toggle /usr/local/bin/sun-mode-toggle
put 644 app/sun-mode.desktop /usr/share/applications/sun-mode.desktop
put 755 app/modem-status /usr/local/bin/modem-status
put 755 app/mt6993-callaudio /usr/local/bin/mt6993-callaudio
put 755 app/mt6993-modem-start /usr/local/sbin/mt6993-modem-start
put 440 app/mt6993-modem.sudoers /etc/sudoers.d/z-mt6993-modem
put 644 app/io.github.EgorGDPS.ModemStatus.desktop /usr/share/applications/io.github.EgorGDPS.ModemStatus.desktop
put 644 app/org.mobian_project.CallAudio.service /usr/local/share/dbus-1/services/org.mobian_project.CallAudio.service
mkdir -p "$D/root/modem/fs"

[ -d "$BK" ] && echo "old versions are in $BK"
echo "Files are in place. Next: the steps after install.sh in README.md"
