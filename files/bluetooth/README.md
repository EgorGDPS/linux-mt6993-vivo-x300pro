# MT6653 Bluetooth on PD2502

`btmt6653.ko` drives the Bluetooth half of the MT6653 over UART3 and the UART hub
(bypass mode) and registers a normal `hci0` for BlueZ. Tested on 7.4-rc7 at EL2 only.

Works: pairing, scanning, off/on, A2DP playback (PulseAudio with `pulseaudio-bluez`),
Wi-Fi at the same time. Not tested: headset microphone and calls, suspend, long runs.

## Build

Merge `bluetooth.config` into the kernel config, then:

    make -C <kernel> M=$PWD ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- modules

## Files the phone needs (not in this repo)

In `/lib/firmware/mediatek/mt6653/`, taken from your own phone:

- `BT_RAM_CODE_MT6653_dx5_2g2a_1_hdr.bin`: firmware, required
- `CONNXO`: crystal trim of this one phone, from `nvdata` (APCFG/APRDEB). Optional

## Autostart (OpenRC)

`mt6653-bluetooth.initd` goes to `/etc/init.d/mt6653-bluetooth`. It expects the modules
in `/usr/local/lib/mt6653/bt/` and in the `kmod-sets` directory of the running kernel.
Put the address in `/etc/conf.d/mt6653-bluetooth`:

    bdaddr=aa:bb:cc:dd:ee:ff

Without it the chip uses a default address that is the same on every phone.
If a boot dies while loading, `/var/lib/mt6653-bluetooth.loading` is left behind and the
service skips Bluetooth until that file is deleted.

## Notes

- When the hub wakes, the SSPM firmware moves the UART3 clock from 26 to 208 MHz without
  telling the clock framework. The driver holds the hub awake and assumes 208 MHz.
- After power on the firmware asks for another section with the event
  `04 0e 04 01 01 fe <index>`. If it is ignored, commands with parameters hang.
- Each power on is a full reset and download, about 2 seconds.
- The antenna table in the driver is the stock PD2502 entry `vc536421_qm45655_ps`.
