# Cameras

The front and ultrawide cameras (Samsung S5KJN1) work in camera apps: 4080x3072 at 30 frames per second. The I2C
address of the ultrawide is 0x2d, not the 0x36 of the stock device tree.
The telephoto (S5KHP9) sends its colour bars without a wrong bit in the same size and is listed by libcamera; a real
picture has not been checked yet, and there is no focus or image stabiliser control.
The main camera (Sony IMX09A) is not done. It is also a C-PHY sensor, so it should fit the same two drivers.

- `mt6993-camera.c` receives the picture from the sensor and writes it to memory, one 16-bit word per pixel.
  Nothing of MediaTek's image processor is used. The receiver set-up follows MediaTek's GPL-2.0 driver, and
  `mt6993-camera-regs.h` is the part of its register headers that is needed.
- `wl28681-regulator.c` and `mt6661-ldo-regulator.c` switch the camera's power supplies.
- `pd2502-camera-sensor.c` drives the telephoto. Its register list is vivo's and not here: `get-phone-files.sh` makes
  `/lib/firmware/pd2502/s5khp9.cam` from your phone's own files with `pmos/camera/sensor2cam.py`. Without that file
  only this camera is missing.
- The front and ultrawide sensors use the mainline `s5kjn1` driver with two more supplies (`patches/0021-camera.patch` in
  linux-mt6993).
- [`pmos/camera`](../../pmos/camera) has the service that loads the drivers and the settings for the programs.

libcamera turns the raw frames into pictures on the GPU. It only knows a fixed list of drivers, so this one
gives the name `mtk-seninf` of MediaTek's sensor interface, which is on that list.

Applications get the camera from PipeWire. PulseAudio keeps the sound card on this phone, and
`50-camera-only.conf` keeps WirePlumber away from sound and Bluetooth.

    apk add libcamera libcamera-ipa pipewire wireplumber pipewire-spa-libcamera \
        xdg-desktop-portal xdg-desktop-portal-phosh snapshot
    rc-update --user add pipewire default      # as the normal user

If loading the drivers hangs or the phone goes down while they load, the next start leaves the cameras off; the service
prints how to try again.

The driver was changed after the test below (several ports, power only while a camera runs, sensor clock CAMTG0); the
front camera works with it in the camera app.

The front, ultrawide and telephoto cameras were checked with the sensors' colour bars: every pixel arrives unchanged.
The 8160x6144 mode is larger than the driver takes.

MediaTek's part comes from OnePlus's GPL-2.0 release for the MT6993,
`OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_mt6993`, branch `oneplus/mt6993_b_16.0_ace_6_ultra`.

## C-PHY notes

- The headers need `HEADER_MODE` 2 and `HEADER_LEN` 4 for three trios. With the D-PHY values only frame starts arrive.
- These sensors send lines without a pause between them (LRTE), which the receiver has to be told.
- The capture block must take 16 pixels per clock. At 8 and 260 MHz it overruns.
- BUCK5 of the fifth MT6661 (1.05 V) feeds more than the camera: switching it off restarts the phone.

## Colours

libcamera's own `s5kjn1.yaml` was measured on another phone. vivo's matrices for this one are in
`/odm/lib64/libc.vivo.<SENSOR>PD2502_MIPI_RAW.chromatix.ccm.so` (Android, needs root to read). They are vivo's
data, so they are not in this repository; `pmos/camera/ccm2yaml.py` turns your own copy into a libcamera file:

    ccm2yaml.py libc.vivo.S5KJN1WIDEPD2502_MIPI_RAW.chromatix.ccm.so \
                libc.vivo.S5KJN1FRONTPD2502_MIPI_RAW.chromatix.ccm.so > s5kjn1.yaml

Put it in `/etc/libcamera/ipa/softisp/` on the phone. The front and ultrawide cameras share one file, because
libcamera chooses it by sensor model; the script writes the average of the two.
