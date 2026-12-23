# Port status: vivo X300 Pro (PD2502)

Linux 7.4-rc7 with postmarketOS (Phosh) on slot B, last updated 2026-12-23.
Tested at EL2 unless noted; see the [EL1/EL2 table](README.md#el1-el2-and-kvm).

✅ works  ❗ partial, read the note  ❌ dead (not working or not ported)

## Works

| | Feature | Notes |
|---|---|---|
| ✅ | Boot, 8 CPU cores | EL1 and EL2 |
| ✅ | KVM | EL2 only; a test guest ran on all 8 cores |
| ✅ | Internal storage (UFS) | root filesystem |
| ✅ | GPU (Mali-G1 Ultra) | panthor; runs the desktop |
| ✅ | Display | 1260x2800, 120 Hz, normal screen blanking |
| ✅ | USB to a PC | network and serial (device mode only) |
| ✅ | 4G / 5G mobile data | through a patched ModemManager, see [modem](linux-mt6993/modem/README.md); not started at boot |
| ✅ | Speakers | test sound plays (EL2; not listened to at EL1) |
| ✅ | Phone microphones | all three record; speech checked on the main one (EL2) |
| ✅ | Bluetooth | pairing and music playback, see [files/bluetooth](files/bluetooth) |
| ✅ | Vibration, torch | not tried by hand at EL1 |

## Partial

| | Feature | What is wrong |
|---|---|---|
| ❗ | Wi-Fi | Works, but needs MediaTek's vendor driver, which is not in this repository (only the [changes for 7.4](pmos/mt6653-experiment/wlan-7.4.patch)). Upload link rate is low. |
| ❗ | Touchscreen | Works; fast typing can register some touches twice. |
| ❗ | Headset microphone | Basic call quality only (no wideband). Plain recording was understandable, but Firefox voice messages and Telegram Web calls came out silent or crackling. Fixes made since are not tested with a voice. Use the phone microphone for calls. |
| ❗ | Battery and charging | Charges and reports; the percentage is estimated from voltage, so it is rough. |
| ❗ | Rebooting | The phone can land in fastboot; `fastboot set_active b && fastboot reboot` gets it back. |
| ❗ | Turning the screen off from a shell | `wlr-randr --off` crashes Phosh. |
| ❗ | SMS and phone calls | Not tested. There is no call audio and no IMS/VoLTE. |

## Dead

| | Feature | Notes |
|---|---|---|
| ❌ | Cameras | not ported |
| ❌ | Fingerprint reader | not ported |
| ❌ | NFC | not ported |
| ❌ | Sensors (accelerometer, gyroscope, proximity, light) | behind the SCP co-processor, not ported |
| ❌ | GPS / GNSS | not usable |
| ❌ | USB host (OTG) | not set up |
| ❌ | CPU frequency scaling, thermal management | not set up; affects heat and battery life |
| ❌ | Hardware clock (RTC) | not set up |
| ❌ | Suspend | never tested; do not rely on it |
