# Files to take from your own phone

Some files belong to MediaTek or vivo and cannot be shared here. Take them from your
phone's stock Android.

## Wi-Fi and Bluetooth firmware

| File (in `/vendor/firmware/`) | For |
|---|---|
| `BT_RAM_CODE_MT6653_dx5_2g2a_1_hdr.bin` | Bluetooth |
| `WIFI_MT6653_PATCH_MCU_dx5_2g2a_1_hdr.bin` | Wi-Fi |
| `WIFI_RAM_CODE_MT6653_dx5_2g2a_1.bin` | Wi-Fi |
| `WIFI_MT6653_PHY_RAM_CODE_dx5_2g2a_1.bin` | Wi-Fi |

All of them go to `/lib/firmware/mediatek/mt6653/` on the phone.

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
