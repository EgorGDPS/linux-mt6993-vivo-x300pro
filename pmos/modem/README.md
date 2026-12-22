# 5G modem autostart (postmarketOS, OpenRC)

**Not yet booted on the phone.** The boot script has only been exercised offline
with stand-ins for the modem. The modem code it starts
([linux-mt6993/modem](../../linux-mt6993/modem/README.md)) is tested when started by hand.

```sh
sudo ./install.sh /path/to/modules   # on the phone
```

- Turn off: `sudo touch /etc/mt6993-modem.disable`
- Log: `/var/log/mt6993-modem.log`
- After two boots in a row that never got healthy it stops trying; remove
  `/var/lib/mt6993-modem/unhealthy` to try again.
- Mobile data autoconnects (APN `internet` unless `APN=` is set) and uses your data
  plan when Wi-Fi is down. Voice calls do not work.
