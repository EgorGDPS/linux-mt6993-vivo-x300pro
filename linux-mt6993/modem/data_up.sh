#!/bin/sh
# data_up.sh [APN]: activate a data connection the way stock does and configure its
# network interface. The modem names the interface: "+EIF: <100*sim + n>, ifup, <family>, <ip>"
# means link n (stock ccmni<n>).  Needs atd.py (startatd.sh) running.
cd /root/modem
APN=${1:-internet}
L=$(wc -l < at.log)
new() { tail -n +$((L + 1)) at.log; }
python3 atc.py "AT+EAPNACT=1,\"$APN\",\"default\",0" wait:1 >/dev/null
EIF=$(new | sed -n 's/.*+EIF: \([0-9]*\), ifup, \([0-9]*\), \([0-9.]*\).*/\1 \2 \3/p' | tail -1)
AID=$(new | sed -n 's/.*+CGEV: ME PDN ACT \([0-9]*\).*/\1/p' | tail -1)
[ -n "$EIF" ] || { echo "activation failed:"; new | tail -5; exit 1; }
set -- $EIF; TRANS=$1; FAM=$2; IP=$3; N=$((TRANS % 100)); DEV=
for d in /sys/class/net/wwan*; do [ "$(cat $d/dev_port)" = $N ] && DEV=${d##*/}; done
[ -n "$DEV" ] || { DEV=wwanl$N; ip link add dev $DEV parentdev wwan0 type wwan linkid $N || exit 1; }
echo "aid=$AID interface=$TRANS family=$FAM ip=$IP -> $DEV"
ip addr flush dev $DEV; ip link set $DEV up mtu 1500; ip addr add $IP/32 dev $DEV
python3 atc.py "AT+EIF=$TRANS,\"ifst\",\"up\",$FAM" "AT+EPDN=$AID,\"ifst\",$((16 + FAM))" AT+CGCONTRDP | grep -vE '> |EDMFAPP'
echo "$DEV $IP $AID" > /run/modem_data
