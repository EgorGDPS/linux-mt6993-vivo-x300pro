#!/bin/sh
# install.sh MODULE_DIR: run as root ON THE PHONE. MODULE_DIR holds md1_bringup.ko,
# md1_rf.ko, md1_ccif_hs2.ko, mt6993_dpmaif.ko, wwan.ko and gnss.ko built for the
# running kernel. The patched ModemManager must already be installed.
# Partitions are only ever read.
set -e
MODS=${1:?usage: install.sh MODULE_DIR}
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$HERE/../../linux-mt6993/modem
DEST=/root/modem

mkdir -p $DEST/fs
for m in md1_bringup md1_rf md1_ccif_hs2 mt6993_dpmaif wwan gnss; do
	cp "$MODS/$m.ko" $DEST/
done
cp "$SRC"/*.py "$SRC"/*.sh $DEST/
chmod +x $DEST/*.sh
for p in nvdata nvcfg protect1 protect2; do
	mkdir -p $DEST/fs/$p
	[ -s $DEST/fs/$p.orig.img ] ||
		dd if=/dev/disk/by-partlabel/$p of=$DEST/fs/$p.orig.img bs=1M
done

install -m 755 "$HERE/mt6993-modem-boot" /usr/local/sbin/mt6993-modem-boot
install -m 755 "$HERE/mt6993-modem.initd" /etc/init.d/mt6993-modem
rc-update add mt6993-modem default

nmcli -g NAME con show | grep -qx Mobile ||
	nmcli con add type gsm ifname '*' con-name Mobile apn "${APN:-internet}"
nmcli con mod Mobile connection.autoconnect yes
nmcli radio wwan on
echo "installed; reboot to start the modem"
