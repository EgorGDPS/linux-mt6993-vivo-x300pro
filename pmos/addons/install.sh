#!/bin/sh
# Install the PD2502 add-ons on the phone: Wi-Fi, Bluetooth, sound,
# vibration, torch, sensors, SMS and calls, fingerprint, GPS, camera, video, power and fast charging.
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
for f in modules/pd2502-pd/*.ko; do put 644 "$f" "/usr/lib/pd2502-pd/${f##*/}"; done
for f in modules/modem/*.ko; do
	n=${f##*/}
	put 644 "$f" "/root/modem/$n"
	put 644 "$f" "/var/lib/kmod-sets/$KREL/root/modem/$n"
done
for f in modem/*.py modem/*.sh; do put 755 "$f" "/root/modem/${f##*/}"; done
# mm_up.sh swaps this daemon in when the modem starts and keeps the stock one
[ ! -e modem/ModemManager ] || put 755 modem/ModemManager /root/mmroot/src/output/src/ModemManager
for f in services/*.initd; do n=${f##*/}; put 755 "$f" "/etc/init.d/${n%.initd}"; done
for f in mt6993-heal gauge-save fast-charge; do put 755 services/$f /usr/local/sbin/$f; done
put 755 services/hbm-perms.start /etc/local.d/hbm-perms.start
put 755 app/sun-mode-toggle /usr/local/bin/sun-mode-toggle
put 644 app/sun-mode.desktop /usr/share/applications/sun-mode.desktop
for f in nfc-read nfc-tags; do put 755 app/$f /usr/local/bin/$f; done
put 644 app/io.github.EgorGDPS.NfcTags.desktop /usr/share/applications/io.github.EgorGDPS.NfcTags.desktop
put 755 app/nfc-share /usr/local/sbin/nfc-share
put 440 app/nfc-share.sudoers /etc/sudoers.d/z-nfc-share
put 644 app/neard-users.conf /usr/share/dbus-1/system.d/neard-users.conf
put 755 app/modem-status /usr/local/bin/modem-status
put 755 app/mt6993-callaudio /usr/local/bin/mt6993-callaudio
put 755 app/mt6993-modem-start /usr/local/sbin/mt6993-modem-start
put 755 app/mt6993-modem-boot /usr/local/sbin/mt6993-modem-boot
put 440 app/mt6993-modem.sudoers /etc/sudoers.d/z-mt6993-modem
put 644 app/io.github.EgorGDPS.ModemStatus.desktop /usr/share/applications/io.github.EgorGDPS.ModemStatus.desktop
put 644 app/org.mobian_project.CallAudio.service /usr/local/share/dbus-1/services/org.mobian_project.CallAudio.service
# fingerprint; sudo is left alone, see README.md
FP=/var/lib/mt6993-fingerprint
mkdir -p "$D$FP"; chmod 700 "$D$FP"
for f in fphald shim.so; do put 755 fingerprint/$f $FP/root/system/$f; done
for f in mt6993-fingerprintd mt6993-fingerprint-env; do put 755 fingerprint/$f /usr/local/libexec/$f; done
put 755 fingerprint/mt6993-fingerprint.initd /etc/init.d/mt6993-fingerprint
put 755 fingerprint/fingerprint /usr/local/bin/fingerprint
put 644 fingerprint/io.github.EgorGDPS.Fingerprint.desktop /usr/share/applications/io.github.EgorGDPS.Fingerprint.desktop
put 644 fingerprint/mt6993-fingerprint-overlay.desktop /etc/xdg/autostart/mt6993-fingerprint-overlay.desktop
put 644 fingerprint/net.reactivated.Fprint.conf /usr/share/dbus-1/system.d/net.reactivated.Fprint.conf
put 644 fingerprint/io.github.egorgdps.fingerprint.policy /usr/share/polkit-1/actions/io.github.egorgdps.fingerprint.policy
# GPS
put 755 gps/shim.so /var/lib/mt6993-gps/root/system/shim.so
put 755 gps/mt6993-gnssd /usr/local/libexec/mt6993-gnssd
put 755 gps/mt6993-gnss.initd /etc/init.d/mt6993-gnss
put 644 gps/50-mt6993-gnss.conf /etc/geoclue/conf.d/50-mt6993-gnss.conf
# camera
put 755 camera/mt6993-camera.initd /etc/init.d/mt6993-camera
put 644 camera/configuration.yaml /etc/libcamera/configuration.yaml
put 644 camera/50-camera-only.conf /etc/wireplumber/wireplumber.conf.d/50-camera-only.conf
put 644 camera/51-camera-names.conf /etc/wireplumber/wireplumber.conf.d/51-camera-names.conf
put 644 camera/70-mt6993-camera.rules /etc/udev/rules.d/70-mt6993-camera.rules
# video encoder and decoder, memory speed
put 755 video/mt6993-video.initd /etc/init.d/mt6993-video
[ -e "$D/etc/conf.d/mt6993-video" ] || put 644 video/mt6993-video.confd /etc/conf.d/mt6993-video
mkdir -p "$D/root/modem/fs"

[ -d "$BK" ] && echo "old versions are in $BK"
echo "Files are in place. Next: the steps after install.sh in README.md"
