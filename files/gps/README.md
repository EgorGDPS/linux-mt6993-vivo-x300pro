# GPS

GPS, GLONASS, Galileo and BeiDou on both frequency bands (L1 and L5) with the receiver inside the MT6993.
Tested on one phone, on a balcony: the first position after a phone restart takes 3 to 5 minutes, a later start took 74 seconds; 8 to 13 satellites used.

- `conninfra/` powers the block the receiver sits in. `main.c` is new, the register sequences are MediaTek's.
- `gps/` is MediaTek's GPS driver with small changes for mainline (`shim/`, `Kbuild`, the clock choice in
  `data_link/linux/gps_dl_linux_clock_mng.c`).
- `android/` is a small helper that lets vivo's receiver program `mnld` run without Android.
- [`pmos/gps`](../../pmos/gps) is the service. It runs `mnld` in a closed-off folder and hands its NMEA lines to
  `/run/mt6993-gnss.sock`. GeoClue reads that, so every location app can use it. The receiver is on only
  while something is connected.

`mnld` and its libraries are MediaTek's and vivo's and are not here: get them from your own phone, see
[FIRMWARE.md](../../FIRMWARE.md). The bootloader loads the receiver's own firmware.

The service downloads a public satellite orbit forecast from MediaTek (`vepodownload.mediatek.com`), as Android
does, when its copy is older than 6 hours. It sends no position.

Not working: help from the modem (rough time, position and crystal calibration), so the very first start is slow.
GeoClue shows an accuracy of 0 m when reception is good; the true error is some metres.

MediaTek's files come from OnePlus's GPL-2.0 release for the MT6993,
`OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_mt6993`, branch `oneplus/mt6993_b_16.0_ace_6_ultra`.
