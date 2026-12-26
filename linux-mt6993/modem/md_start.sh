#!/bin/sh
# Boot MD1 once after a clean reboot and leave /dev/md1ccci up.
cd /root/modem
for try in 1 2 3 4; do
  dmesg -c >/dev/null
  insmod ./md1_bringup.ko action=off; rmmod md1_bringup; sleep 0.1
  insmod ./md1_bringup.ko action=mtcmos; rmmod md1_bringup; sleep 0.25
  insmod ./md1_bringup.ko action=status; rmmod md1_bringup
  dmesg | grep -q "pre_boot_sta.*a1=0x0 " && break
  [ $try = 4 ] && { echo "boot0 never cleared (reboot first)"; exit 1; }
done
insmod ./md1_rf.ko action=on || exit 1; rmmod md1_rf
# data path + WWAN device (before the modem runs); md1_ccif_hs2 links against it
for m in gnss wwan mt6993_dpmaif; do
  grep -q "^$m " /proc/modules || insmod ./$m.ko || exit 1
done
insmod ./md1_ccif_hs2.ko prep=1 || exit 1; rmmod md1_ccif_hs2
insmod ./md1_bringup.ko action=letgo; rmmod md1_bringup
insmod ./md1_ccif_hs2.ko skip_pwr=1 serve=1 $HS2_PARAMS
# the modem moves between links 1 (the driver's default, wwan0) and up, and its VoLTE connection holds one
for n in 1 2 3; do [ -d /sys/class/net/wwan$n ] || ip link add dev wwan$n parentdev wwan0 type wwan linkid $((n+1)); done
sync
ls -l /dev/md1ccci
# fresh writable copies of the calibration partitions for this boot
cd /root/modem/fs
for p in nvdata nvcfg protect1 protect2; do
  mountpoint -q $p && umount $p
  cp $p.orig.img $p.work.img && mount -o loop $p.work.img $p
done
mkdir -p md_sec tdrive
# T: is the stock modem configuration overlay (carrier settings, power tables); read-only
mountpoint -q tdrive || mount -t ext4 -o ro,noload /dev/disk/by-partlabel/mcf_ota_b tdrive || echo "no mcf_ota"
ls -d /root/modem/fs/nvdata/md >/dev/null
