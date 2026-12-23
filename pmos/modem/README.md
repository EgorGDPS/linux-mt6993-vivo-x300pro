# Modem app and call sound

For Phosh, on top of [the modem drivers](../../linux-mt6993/modem), which are expected in
`/root/modem` with the patched ModemManager.

| File | Goes to | Role |
|---|---|---|
| `modem-status` | `/usr/local/bin/` | "Modem" app: starts the modem, shows network types, switches data and network mode |
| `io.github.EgorGDPS.ModemStatus.desktop` | `/usr/local/share/applications/` | its launcher |
| `mt6993-modem-start` | `/usr/local/sbin/` | the one command the app runs as root |
| `mt6993-modem.sudoers` | `/etc/sudoers.d/z-mt6993-modem` | allows that for `user`; the `z-` makes it sort after the `wheel` rule, which would win otherwise |
| `mm_up.sh` | `/root/modem/` | puts the patched ModemManager in place and starts the modem |
| `mt6993-callaudio` | `/usr/local/bin/` | takes the place of `callaudiod`: earpiece, speaker and mute buttons, separate call volume |
| `org.mobian_project.CallAudio.service` | `/usr/local/share/dbus-1/services/` | starts it on demand |

`mm_up.sh` takes the patched daemon from `/root/mmroot/src/output/src/ModemManager`, where it
was built on the test phone; change `NEW` if yours is elsewhere.

**Calls need 2G or 3G.** Choose that in the app first.

## Call loudness

Mixer controls of the sound driver, for example `amixer -c0 cset name='...' 4`:

- `Voice Call Mic Boost`: 0 to 4, 6 dB each, default 3. Speaker mode uses one step more.
- `Voice Call Speaker Mic Extra`: 0 to 12 dB more in speaker mode, default 4.

vivo's tuning for the earpiece is not included. Without it, the driver runs the earpiece
on the music profile; that build has not been tried on the phone.
