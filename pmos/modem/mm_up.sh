#!/bin/sh
# mm_up.sh TAG: on the phone. Install ModemManager if needed (while there is no modem port yet, so
# the stock build can't touch it), put the patched daemon in place, start the modem, then the daemon.
TAG=${1:-mm}; cd /root/modem
NEW=/root/mmroot/src/output/src/ModemManager
[ -e /dev/wwan0at0 ] && { echo "modem already running: reboot first"; exit 1; }
[ -x "$NEW" ] || { echo "no patched daemon"; exit 1; }
apk info -e modemmanager >/dev/null || apk add modemmanager 2>&1 | tail -3
[ -e /usr/sbin/ModemManager.stock ] || cp -a /usr/sbin/ModemManager /usr/sbin/ModemManager.stock
if ! cmp -s "$NEW" /usr/sbin/ModemManager; then cp "$NEW" /usr/sbin/ModemManager.new && mv /usr/sbin/ModemManager.new /usr/sbin/ModemManager; fi
strings /usr/sbin/ModemManager 2>/dev/null | grep -qm1 mt6993-dpmaif || grep -q mt6993-dpmaif /usr/sbin/ModemManager || { echo "daemon lacks the plugin"; exit 1; }
# NetworkManager keeps the daemon running through D-Bus; have it up, with the new binary, before the modem
for i in 3 2 1; do [ -f syslog.$i.txt ] && mv syslog.$i.txt syslog.$((i+1)).txt; done; [ -S /dev/log ] || { [ -f syslog.txt ] && mv syslog.txt syslog.1.txt; }; [ -S /dev/log ] || busybox syslogd -O /root/modem/syslog.txt -s 30000 -b 1
for p in $(pidof ModemManager); do kill $p; done
for i in $(seq 30); do sleep 0.3; mmcli -G DEBUG >/dev/null 2>&1 && break; done
./md_start.sh >/dev/null || exit 1
echo $TAG > current_tag
(nohup python3 -u md1d.py 86400 > pkts_$TAG.log 2>&1 < /dev/null &)
for i in $(seq 30); do mmcli -L 2>/dev/null | grep -q /Modem/ && break; sleep 1; done
for i in $(seq 25); do mmcli -m any 2>/dev/null | grep -qE "state: .*(disabled|enabled|registered|failed|connected)" && break; sleep 1; done
mmcli -m any | sed 's/\x1b\[[0-9;]*m//g' | grep -E "state|reason|ports|plugin|lock|operator|access tech|signal"
