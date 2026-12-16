#!/bin/sh
# Temporary module only. End this trial even if USB SSH disconnects.
set -eu
cd /run/pd14
uname -v | grep -E '^#(16|17|18|19) '
slotctl status | grep '_b (CRC OK)'
sha256sum -c modules.sha
test "$(cat /sys/class/power_supply/mt6379-battery/health)" = Good
test ! -d /sys/module/mt6379_pd
test -d /sys/module/typec || insmod ./typec.ko
test -d /sys/module/tcpm || insmod ./tcpm.ko
insmod ./mt6379_pd.ko
save_log() {
    for log in /sys/kernel/debug/usb/tcpm-*/log; do
        if test -r "$log"; then
            cat "$log" >> port.log || true
        fi
    done
}
trap 'rc=$?; echo "exit=$rc uptime=$(cat /proc/uptime)"; save_log; rmmod mt6379_pd' EXIT
echo "=== trial $(cat /proc/uptime)" >> port.log
sleep 2
test -r /sys/class/typec/port0/power_operation_mode
for n in $(seq 1 "${1:-12}"); do
    test "$(cat /sys/class/power_supply/mt6379-battery/health)" = Good
    uv=$(cat /sys/class/power_supply/mt6379-usb/voltage_now)
    if test "$uv" -gt 5250000; then
        echo "VBUS above trial limit $uv"
        exit 1
    fi
    test "$(cat /sys/class/power_supply/mt6379-usb/input_current_limit)" -le 2000000
    save_log
    sleep 1
done
