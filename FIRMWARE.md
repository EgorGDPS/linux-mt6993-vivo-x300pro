# Files to take from your own phone

Some files belong to MediaTek or vivo and cannot be shared here. Take them from your
phone's stock Android.

## On the phone, all at once

From postmarketOS on the phone, as root (tested on the test phone):

    apk add erofs-utils python3 e2fsprogs-extra
    ./get-phone-files.sh             # --slot b if stock Android is in slot B

The script is in `scripts/`, and also in the add-on package of the release. It only reads the
partitions, and it keeps files you already have. `--dest <folder>` puts everything in a folder to
look at first.

| What | From | Why it is not here |
|---|---|---|
| Wi-Fi and Bluetooth firmware | `super`, `vendor/firmware` | MediaTek's, no licence to share it |
| Speaker and earpiece tuning `aw88460_acf_PD2502F_EX.bin` | `super`, `vendor/firmware` | vivo's, no licence to share it |
| Fingerprint programs, secure apps and their libraries ([list](files/fingerprint/android-files.txt)) | `super`, `vendor` and `system` | vivo's, Goodix's and Trustonic's, no licence to share them |
| GPS program `mnld` and its libraries ([list](files/gps/android-files.txt)) | `super`, `vendor` and `system` | MediaTek's and vivo's, no licence to share them |
| Fingerprint sensor calibration | `persist` | private to your phone |
| Modem calibration `nvdata`, `nvcfg`, `protect1`, `protect2` | the partitions | private to your phone |
| Bluetooth address and crystal trim | `nvdata` | private to your phone |

**Never share the private ones**, and never write to those partitions.

Saved fingers are never copied or taken from Android: add them again in the Fingerprint app.

Without the speaker tuning the speakers and the earpiece stay off.

The modem and sensor firmware need no copy: the phone's bootloader loads them. The patched
bootloader for EL2/KVM is vivo's code and is not shared either; everything else works without it.

## Firmware and programs from Android

| File (in `/vendor/firmware/`) | For |
|---|---|
| `BT_RAM_CODE_MT6653_dx5_2g2a_1_hdr.bin` | Bluetooth |
| `WIFI_MT6653_PATCH_MCU_dx5_2g2a_1_hdr.bin` | Wi-Fi |
| `WIFI_RAM_CODE_MT6653_dx5_2g2a_1.bin` | Wi-Fi |
| `WIFI_MT6653_PHY_RAM_CODE_dx5_2g2a_1.bin` | Wi-Fi |
| `aw88460_acf_PD2502F_EX.bin` | speakers, earpiece |

The tuning goes to `/lib/firmware/vivo/` on the phone, all others to `/lib/firmware/mediatek/mt6653/`.

The fingerprint files go to `/var/lib/mt6993-fingerprint/root/`. They only fit the Android build named
below: the scripts check that and leave them out for any other. The sensor's calibration comes only
with `get-phone-files.sh`.

The GPS files go to `/var/lib/mt6993-gps/root/`. GPS calibrates itself and needs nothing private.

### With the script

From a raw dump of the `super` partition (needs `erofs-utils` and Python; tested):

    scripts/extract-firmware.sh super super.img a

Use `b` instead of `a` if stock Android is in slot B.

From Android over `adb`, which may need root (not tested):

    scripts/extract-firmware.sh adb

### Checksums

From build `BP2A.250605.031.A3` (`compiler250726040046`). Another build can differ.

    6c078353d19bfefc8696fd1a4b0a8b00015d2c75b9ecb378f5d8424abc00ff50  BT_RAM_CODE_MT6653_dx5_2g2a_1_hdr.bin
    df461b3ea198332de7e4d6d6db2a2eebe6f26f2abca460b218fc93bdf787cdd4  WIFI_MT6653_PATCH_MCU_dx5_2g2a_1_hdr.bin
    8243f1c95dcb4a06d6d4b9389fa58c8fca8c824946416111600f9011a369603e  WIFI_RAM_CODE_MT6653_dx5_2g2a_1.bin
    d52433409c4812c892d327aa111b376cab4d3919b7b5038666a58b7136ce2ead  WIFI_MT6653_PHY_RAM_CODE_dx5_2g2a_1.bin

## Bluetooth address and crystal trim

These are private to your phone and come from `nvdata`: see
[files/bluetooth](files/bluetooth/README.md). Do not share them.

## Not needed

The GPU firmware is Arm's redistributable file and is already in the repository.
