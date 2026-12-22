#!/bin/sh
# (re)start the AT logger; at.log keeps growing
cd /root/modem
for p in $(ps | awk '/python3 -u atd[.]py/{print $1}'); do kill $p; done; sleep 0.5
setsid python3 -u atd.py >atd.out 2>&1 </dev/null &
sleep 1
