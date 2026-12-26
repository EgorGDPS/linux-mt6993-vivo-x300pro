# MT6993 5G/LTE modem (MD1)

Out-of-tree modules and userspace that boot the MediaTek MD1 modem on mainline
Linux and carry mobile data (LTE + 5G NSA) through ModemManager.

Tested only on vivo X300 Pro (`PD2502`, early silicon, `sw_ver` 1) on Linux 7.3 and 7.4,
about 99 Mbit/s down and 39 up. SMS works. Voice calls work with sound on 4G (VoLTE),
3G and 2G. VoLTE was tested with one operator, Vodafone Turkey.

| File | Role |
|---|---|
| `md1_bringup.c` | power on and release MD1 |
| `md1_rf.c` | MT6661 RF rails (PD2502 values; check your board) |
| `md1_ccif_hs2.c` | CCIF handshake, exposes `/dev/md1ccci` |
| `mt6993_dpmaif.c` | DPMAIF data path and WWAN ports |
| `regs/` | MediaTek's GPL DPMAIF register headers |
| `md1d.py`, `md1fs.py` | answers the modem's FS and RPC requests |
| `md1voice.py` | switches call sound on and off, used by `md1d.py`; needs a sound driver with a `Voice Call` control |
| `md_start.sh` | one-shot modem boot, run on the phone from `/root/modem` |
| `atc.py`, `atd.py`, `at.py`, `atsafe.py` | allow-listed AT tools for debugging |
| `modemmanager/` | ModemManager `mtk-ccci` plugin, against upstream `2c0ecd73` |

## Build

Build the kernel and its modules first (`CONFIG_WWAN=m`, `CONFIG_GNSS=m`), then:

```bash
make -C <linux> M=$PWD ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- modules
```

## Calls

- The modem does not announce incoming calls on the AT port, so the plugin asks for the
  call list every 3 seconds.
- VoLTE: the IMS client is in the modem. `AT+EIMSPDN="onoff",1` and `AT+EIMSCFG=1,0,0,0,1,1`
  (voice, SMS, emergency) turn it on; it then registers by itself, `AT+CIREG?` answers `2,1,5`.
  Its data connection holds one of the modem's links, so `md_start.sh` creates four network
  devices and the plugin finds the right one by address.
- `AT+CCWA` makes the modem leave 4G for 2G, which ends a VoLTE call. GNOME Calls asks for it
  in every call, so the plugin reports call waiting as unsupported.
- Call sound goes straight between the modem and the audio front end (PCM 1, 48 kHz).
  `md1voice.py` takes commands on `/run/mt6993-voice.sock`.
- The modem expects every speech message on its audio channel to be numbered in sequence.
  Only `md1d.py` may send them; a repeated number crashes the modem.
- Do not use the speech loopback (`0x2f13`) while the loudspeaker is on: it howls.
- On 2G a data connection cannot be set up during a call. The modem then stops answering
  AT commands, hangup included, so the plugin waits for the end of the call.

## Safety

- The modem only ever gets **copies** of `nvdata`, `nvcfg`, `protect1` and `protect2`.
  Never write those partitions.
- Use the patched ModemManager only. A stock build probes SIM PIN retries with raw
  card commands.
- On `sw_ver` 1 silicon the `va10` rail must stay off, or the PMIC resets the phone.
- RF and GPIO values (`md1d.py` reads GPIO 60) are from PD2502.

Autostart on a phone is board integration; see the board repository.
