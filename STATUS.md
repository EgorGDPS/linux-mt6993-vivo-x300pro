# Port status: vivo X300 Pro (PD2502)

Linux 7.4-rc7 with postmarketOS (Phosh) on slot B, last updated 2026-12-26.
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
| ✅ | CPU frequency scaling, idle | all three core groups; [`cpu-cap`](pmos/system/cpu-cap.initd) keeps the middle cores at 3.0 GHz and the big one at 3.2 GHz: at full speed one core passes 90 °C in half a second |
| ✅ | Thermal limits | CPU slows from 60 °C and again from 75 °C, and with a warm battery |
| ✅ | Hardware clock (RTC) | keeps time, alarms wake the phone from suspend |
| ✅ | NFC | reads tags and can act as a text or link tag itself, with the "NFC Tags" app; cannot imitate amiibo or MIFARE Classic cards; reading stored text and links from real tags is not tested; see [pmos/nfc](pmos/nfc) |
| ✅ | GPS / GNSS | GPS, GLONASS, Galileo and BeiDou, two bands; the first position after a phone restart takes 3 to 5 minutes; works in location apps through GeoClue; needs [files from your phone](FIRMWARE.md); not tested at EL1; see [files/gps](files/gps) |
| ✅ | USB host (OTG) | powers a plugged-in device with 5 V (up to 0.8 A) and talks to it at USB 2 speed; tried with one device, not with sticks or hubs; see [files/usb-host](files/usb-host) |
| ✅ | Vibration, torch | not tried by hand at EL1 |

## Partial

| | Feature | What is wrong |
|---|---|---|
| ❗ | Wi-Fi | Works with MediaTek's vendor driver ([build it](wifi)) and [firmware from your phone](FIRMWARE.md). Upload link rate is low. |
| ❗ | Touchscreen | Works; fast typing can register some touches twice. To try: `echo 15 > /sys/module/goodix_berlin_core/parameters/thp_release_ms` as root bridges single weak scans (off by default, not tried on the phone yet). |
| ❗ | Headset microphone | Not usable; headsets are set up for playback only. Use the phone microphone. See [files/bluetooth](files/bluetooth/README.md#headsets-playback-only). |
| ❗ | Battery and charging | 5 V, and 9 V USB PD at up to about 11 W through a [service](pmos/battery). No FlashCharge. The percentage counts charge current but only estimates discharge, so it can be a few percent off. |
| ❗ | Suspend | Sleeps and wakes with an alarm or the power key, screen, Wi-Fi, Bluetooth and USB come back. Power use asleep is not measured, and calls and SMS do not wake it: keep automatic suspend off. |
| ❗ | Unexpected resets | The phone sometimes resets on its own; the cause is not known. Wi-Fi is then dead until one more restart, which `mt6993-heal` does by itself. |
| ❗ | Rebooting | After a crash the phone stops in fastboot on purpose; `fastboot set_active b && fastboot reboot` gets it back. A normal restart goes straight to Linux. |
| ❗ | Turning the screen off from a shell | `wlr-randr --off` crashes Phosh. |
| ❗ | Phone calls | In and out with sound both ways, on **2G and 3G only**: choose that network mode first, on 4G/5G calls end at once (no IMS/VoLTE). Earpiece and speaker mode. If mobile data connected during a call, hanging up did not reach the other side; a fix is in, but has not been tried in a call yet. See [pmos/modem](pmos/modem). |
| ❗ | Cameras | Main, ultrawide, telephoto and front work in the camera app: 12 megapixel photos, 1080p video. Autofocus (the main camera also uses the laser distance sensor), automatic exposure, zoom slider up to 100x and a night mode need a [patched libcamera, PipeWire plugin and camera app](files/camera/README.md#focus), built by hand; the new exposure and night mode are checked in a simulation, not measured on pictures. Pictures are noisy in the dark. No image stabiliser. |
| ❗ | Proximity sensor | Always reports "far". |

## Dead

| | Feature | Notes |
|---|---|---|
