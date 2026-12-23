# Port status: vivo X300 Pro (PD2502)

Linux 7.4-rc7 with postmarketOS (Phosh) on slot B, last updated 2026-12-24.
Tested at EL2 unless noted; see the [EL1/EL2 table](README.md#el1-el2-and-kvm).

✅ works  ❗ partial, read the note  ❌ dead (not working or not ported)

## Works

| | Feature | Notes |
|---|---|---|
| ✅ | Boot, 8 CPU cores | EL1 and EL2 |
| ✅ | KVM | EL2 only; a test guest ran on all 8 cores |
| ✅ | Internal storage (UFS) | root filesystem |
| ✅ | GPU (Mali-G1 Ultra) | panthor; runs the desktop |
| ✅ | Display | 1260x2800, 120 Hz, normal screen blanking; brightness slider up to 65% of the panel's limit, the rest through the `hbm` attribute |
| ✅ | USB to a PC | network and serial (device mode only) |
| ✅ | 4G / 5G mobile data | through a patched ModemManager, see [modem](linux-mt6993/modem/README.md); not started at boot |
| ✅ | SMS | sending and receiving, checked with Chatty |
| ✅ | Rotation, compass, light sensor | screen rotation and automatic brightness work; compass and gyroscope give readings, see [files/sensors](files/sensors) |
| ✅ | Speakers | test sound plays (EL2; not listened to at EL1); needs the [tuning file from your phone](FIRMWARE.md) |
| ✅ | Phone microphones | all three record; speech checked on the main one (EL2) |
| ✅ | Bluetooth | pairing and music playback, see [files/bluetooth](files/bluetooth) |
| ✅ | Fingerprint reader | under the display, ultrasonic; adding fingers, lock screen and `sudo`; needs [files from your phone](FIRMWARE.md); not tested at EL1; see [files/fingerprint](files/fingerprint) |
| ✅ | Vibration, torch | not tried by hand at EL1 |

## Partial

| | Feature | What is wrong |
|---|---|---|
| ❗ | Wi-Fi | Works with MediaTek's vendor driver ([build it](wifi)) and [firmware from your phone](FIRMWARE.md). Upload link rate is low. |
| ❗ | Touchscreen | Works; fast typing can register some touches twice. |
| ❗ | Headset microphone | Not usable; headsets are set up for playback only. Use the phone microphone. See [files/bluetooth](files/bluetooth/README.md#headsets-playback-only). |
| ❗ | Battery and charging | Charges and reports; the percentage is estimated from voltage, so it is rough. |
| ❗ | Rebooting | The phone can land in fastboot; `fastboot set_active b && fastboot reboot` gets it back. |
| ❗ | Turning the screen off from a shell | `wlr-randr --off` crashes Phosh. |
| ❗ | Phone calls | In and out with sound both ways, on **2G and 3G only**: choose that network mode first, on 4G/5G calls end at once (no IMS/VoLTE). Earpiece and speaker mode. If mobile data connected during a call, hanging up did not reach the other side; a fix is in, but has not been tried in a call yet. See [pmos/modem](pmos/modem). |
| ❗ | Proximity sensor | Always reports "far". |

## Dead

| | Feature | Notes |
|---|---|---|
| ❌ | Cameras | not ported |
| ❌ | NFC | not ported |
| ❌ | GPS / GNSS | not usable |
| ❌ | USB host (OTG) | not set up |
| ❌ | CPU frequency scaling, thermal management | not set up; affects heat and battery life |
| ❌ | Hardware clock (RTC) | not set up |
| ❌ | Suspend | never tested; keep it switched off |
