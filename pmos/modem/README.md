# Modem app and call sound

For Phosh, on top of [the modem drivers](../../linux-mt6993/modem), which are expected in
`/root/modem` with the patched ModemManager.

| File | Goes to | Role |
|---|---|---|
| `modem-status` | `/usr/local/bin/` | "Modem" app: starts the modem, shows network types, switches data and network mode |
| `io.github.EgorGDPS.ModemStatus.desktop` | `/usr/local/share/applications/` | its launcher |
| `mt6993-modem-start` | `/usr/local/sbin/` | the one command the app runs as root |
| `mt6993-modem-boot` | `/usr/local/sbin/` | starts the modem at boot, run by the service [`mt6993-modem`](../system/mt6993-modem.initd); skips one boot after the phone went down during a start |
| `mt6993-modem.sudoers` | `/etc/sudoers.d/z-mt6993-modem` | allows that for `user`; the `z-` makes it sort after the `wheel` rule, which would win otherwise |
| `mm_up.sh` | `/root/modem/` | puts the patched ModemManager in place and starts the modem |
| `mt6993-callaudio` | `/usr/local/bin/` | takes the place of `callaudiod`: earpiece, speaker and mute buttons, separate call volume |
| `org.mobian_project.CallAudio.service` | `/usr/local/share/dbus-1/services/` | starts it on demand |

`mm_up.sh` takes the patched daemon from `/root/mmroot/src/output/src/ModemManager`, where it
was built on the test phone; change `NEW` if yours is elsewhere.

Start at boot: `rc-update add mt6993-modem default`. Mobile data then connects by itself if its
NetworkManager connection has `connection.autoconnect yes` and it was not switched off.

Calls work on 4G when "VoLTE" is green in the app, otherwise choose 2G/3G there first.

## Call loudness

Mixer controls of the sound driver, for example `amixer -c0 cset name='...' 4`:

- `Voice Call Mic Boost`: 0 to 4, 6 dB each, default 3. Speaker mode uses one step more.
- `Voice Call Speaker Mic Extra`: 0 to 12 dB more in speaker mode, default 4.

The earpiece and speakers need vivo's tuning file from your own phone, see
[FIRMWARE.md](../../FIRMWARE.md). Without it they stay off.
