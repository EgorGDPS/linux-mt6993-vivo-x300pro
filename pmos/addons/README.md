# PD2502 add-ons

Wi-Fi, Bluetooth, sound, vibration, torch, sensors, NFC, USB devices, SMS, phone calls, fingerprint, GPS, cameras, hardware video, CPU speed caps and
9 V charging for the
**vivo X300 Pro (PD2502) only**, for a kernel built with the same version of `scripts/build.sh` (`7.4.0-rc7-mt6993-mainline`), with postmarketOS edge and Phosh.

> Unofficial, no warranty, at your own risk. Running the modem uses your SIM card and can cost money.

It has only been used on one phone.

## Install
On the phone, as root, in the unpacked folder:

    apk add modemmanager iio-sensor-proxy alsa-utils py3-gobject3 libadwaita chatty calls \
        python3 erofs-utils e2fsprogs-extra gtk4-layer-shell neard sudo \
        libcamera libcamera-ipa pipewire wireplumber pipewire-spa-libcamera \
        xdg-desktop-portal xdg-desktop-portal-phosh snapshot
    ./install.sh
    ./get-phone-files.sh
    for s in kmod-sets local mt6993-audio mt6993-periph mt6993-nfc neard usb-host mt6993-sensors mt6653-wifi mt6653-bluetooth mt6993-fingerprint \
        mt6993-heal mt6993-sspm cpu-cap gauge-save fast-charge mt6993-gnss mt6993-camera mt6993-video mt6993-modem; do
        rc-update add $s default
    done

`install.sh` keeps a copy of every file it replaces. `get-phone-files.sh` takes the files that
cannot be shared from **your own phone** (use `--slot b` if stock Android is in slot B): Wi-Fi and
Bluetooth firmware, vivo's speaker tuning, fingerprint and GPS programs, the modem's and the fingerprint
sensor's calibration. It only reads the partitions. Never share the copies in `/root/modem/fs` and
`/var/lib/mt6993-fingerprint`.

Then as the normal user, for the camera: `rc-update --user add pipewire default`.

Restart the phone. The desktop user must be called `user` with id 1000, as on the test phone.

## Use
- **Modem:** starts at boot through the `mt6993-modem` service. The "Modem" app shows its state.
- **SMS:** Chatty.
- **Calls:** use Calls. They work on 4G when "VoLTE" is green in the Modem app; otherwise choose
  2G/3G there first.
- **Fingerprint:** open the "Fingerprint" app to add a finger. It then unlocks the lock screen. For
  `sudo` see [files/fingerprint](https://github.com/EgorGDPS/linux-mt6993-vivo-x300pro/blob/linux-7.4/files/fingerprint/README.md#sudo).
- **NFC:** open the "NFC Tags" app. "Read" shows a tag held to the back, "Share" makes the phone a tag
  with your text or link. The chip only searches while the app is open.
- **GPS:** switch on location in Phosh and open a maps app outside. The very first position can take 5 minutes.
- **Camera:** open the "Camera" app (Snapshot) and allow the access it asks for. All four cameras work; autofocus, zoom and night
  mode need the changed app: run `camera-app/build.sh` as root, it builds on the phone. See `camera-app/README.md`.
- **Video:** GStreamer programs use the hardware by themselves. See
  [files/video](https://github.com/EgorGDPS/linux-mt6993-vivo-x300pro/blob/linux-7.4/files/video/README.md).
- **Charging:** 9 V starts by itself with a USB PD charger. See
  [pmos/battery](https://github.com/EgorGDPS/linux-mt6993-vivo-x300pro/blob/linux-7.4/pmos/battery/README.md).
- **Rotation and automatic brightness:** switch them on in Phosh. Keep automatic suspend off.

A fix for hangups that did not reach the other side is included, but has not been tried in a
call yet. If in doubt, make sure the other side hangs up too.

## Source
- Modules, services and programs: https://github.com/EgorGDPS/linux-mt6993-vivo-x300pro, branch
  `linux-7.4`; `scripts/build.sh` builds them. The other `.ko` files come from the kernel source
  of the release.
- Wi-Fi: MediaTek's `gen4m` driver from OnePlus's public release at `2cc7f460` plus
  `wifi/wlan-gen4m-mainline.patch`; BSD-2-Clause and GPL-2.0 files, "Dual BSD/GPL" as a module.
- `ModemManager`: `ModemManager-2c0ecd73.tar.xz` of the release plus
  `linux-mt6993/modem/modemmanager/modemmanager-mtk-ccci.patch`, GPL-2.0-or-later.

GPL-2.0 text: `GPL-2.0.txt`. The Wi-Fi driver's BSD notice: `BSD-2-Clause.txt`.
