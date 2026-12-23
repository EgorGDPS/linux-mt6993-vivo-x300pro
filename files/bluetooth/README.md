# MT6653 Bluetooth on PD2502

`btmt6653.ko` drives the Bluetooth half of the MT6653 over UART3 and the UART hub
(bypass mode) and registers a normal `hci0` for BlueZ. Tested on 7.4-rc7 at EL1
and EL2.

Works: pairing, scanning, off/on, A2DP playback (PulseAudio with `pulseaudio-bluez`),
Wi-Fi at the same time. Not working: headset microphone, see below. Not tested: suspend,
long runs.

## Build

Merge `bluetooth.config` into the kernel config, then:

    make -C <kernel> M=$PWD ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- modules

## Files the phone needs (not in this repo)

The firmware belongs to MediaTek/vivo, so take it from your own phone's stock ROM. All
files go to `/lib/firmware/mediatek/mt6653/`.

| File | Stock location | Needed |
|---|---|---|
| `BT_RAM_CODE_MT6653_dx5_2g2a_1_hdr.bin` | `/vendor/firmware/` | yes |
| `CONNXO` | `nvdata`: `/APCFG/APRDEB/CONNXO` | optional, crystal trim of this one phone |

The ROM has other `BT_RAM_CODE_MT6653_*` files. PD2502 uses the `dx5_2g2a` one.

### Firmware, from a `super` dump

`/vendor` is an EROFS image inside `super`. You need a raw dump of `super` and
`erofs-utils`. No root is needed on the PC, and the dump is only read:

    FW=BT_RAM_CODE_MT6653_dx5_2g2a_1_hdr.bin
    OFF=$(./super-offset.py super.bin vendor_a)
    dump.erofs --offset=$OFF --cat --path=/firmware/$FW super.bin > $FW
    sha256sum $FW

Use `vendor_b` if the stock system is in slot B. The file from build
`BP2A.250605.031.A3` (`compiler250726040046`), the one tested here, is 766713 bytes:

    6c078353d19bfefc8696fd1a4b0a8b00015d2c75b9ecb378f5d8424abc00ff50

Another build may have a different version; that is not an error, but it is untested.

### Firmware, other ways (not tried here)

- Rooted stock Android: copy `/vendor/firmware/$FW` with `adb`.
- OTA zip: unpack `vendor` from `payload.bin` with a payload dumper, then run the
  `dump.erofs` command on it without `--offset`.

### Crystal trim and address, from an `nvdata` dump

`nvdata` is ext4 and private to your phone: **don't share it or these files**.

    debugfs -R 'cat /APCFG/APRDEB/CONNXO' nvdata.bin > CONNXO
    debugfs -R 'cat /APCFG/APRDEB/BT_Addr' nvdata.bin | od -An -tx1 -N6

The second command prints the six bytes of the Bluetooth address for the service below.

### Install

    ssh root@<phone> mkdir -p /lib/firmware/mediatek/mt6653
    scp $FW CONNXO root@<phone>:/lib/firmware/mediatek/mt6653/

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

## Headsets: playback only

The headset microphone is not usable yet, so keep headsets on music playback and use the
phone's own microphones. In `/etc/pulse/default.pa`, then restart PulseAudio:

    load-module module-bluetooth-discover enable_msbc=false enable_native_hsp_hs=false enable_native_hfp_hf=false

The headset then only offers the A2DP profile and applications cannot switch it to call mode.

### State of call mode, for whoever continues

The chip has call audio on an I2S wire (I2S6, GPIO237-240), not in HCI packets. The sound
driver `mt6993_spk_audio.ko` runs that wire and `btmt6653.ko` turns it into normal HCI
voice packets, so both modules are needed. The code is in both drivers and does nothing
until a call link is opened. Only the basic call codec (CVSD, 8 kHz) is supported.

- Sound to the headset is clean in CVSD.
- Samples from the headset used to arrive two bits early, because the port ran with the
  speaker port's input timing. That is fixed: a self-test with the output looped back was
  bit-exact. CVSD speech has not been recorded since.
- Galaxy Buds2 Pro often send next to nothing while a call link is open, even when the
  link itself has no errors. The reason is not known. The driver adds up to 30 dB of
  automatic gain (`voice_agc` module parameter turns it off).
- Wideband (mSBC): the chip passes the encoded packets through on the same wire, 30
  16-bit words and 30 idle frames per 7.5 ms, always at the same place in that cycle.
  They decode without errors. Nothing in the drivers uses this yet.
- Galaxy Buds2 Pro close the call link after about a second when they are not worn.

## If Bluetooth doesn't start

The driver tries three times by itself. If the log still ends in `section end failed` or
the chip never answers, its Bluetooth half is hung and only a power cycle of the whole
MT6653 helps. No reboot needed: unload `btmt6653` and the Wi-Fi modules, then

    echo 16910000.pcie > /sys/bus/platform/drivers/mtk-pcie-gen3/unbind
    echo 16910000.pcie > /sys/bus/platform/drivers/mtk-pcie-gen3/bind

and load them again.
