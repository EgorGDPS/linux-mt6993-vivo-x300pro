# Cameras

The front camera (Samsung S5KJN1) works in camera apps: 4080x3072 at 30 frames per second.
The ultrawide shows a picture in the camera app and is not tested further (its I2C address is 0x2d, not the 0x36 of
the stock device tree).
The main and telephoto cameras are not done.

- `mt6993-camera.c` receives the picture from the sensor and writes it to memory, one 16-bit word per pixel.
  Nothing of MediaTek's image processor is used. The receiver set-up follows MediaTek's GPL-2.0 driver, and
  `mt6993-camera-regs.h` is the part of its register headers that is needed.
- `wl28681-regulator.c` and `mt6661-ldo-regulator.c` switch the camera's power supplies.
- The sensor uses the mainline `s5kjn1` driver with two more supplies (`patches/0021-camera.patch` in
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

Checked with the sensor's colour bars: every pixel arrives unchanged. The 8160x6144 mode is larger than the driver takes.

MediaTek's part comes from OnePlus's GPL-2.0 release for the MT6993,
`OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_mt6993`, branch `oneplus/mt6993_b_16.0_ace_6_ultra`.

## Colours

libcamera's own `s5kjn1.yaml` was measured on another phone. vivo's matrices for this one are in
`/odm/lib64/libc.vivo.<SENSOR>PD2502_MIPI_RAW.chromatix.ccm.so` (Android, needs root to read). They are vivo's
data, so they are not in this repository; `pmos/camera/ccm2yaml.py` turns your own copy into a libcamera file:

    ccm2yaml.py libc.vivo.S5KJN1WIDEPD2502_MIPI_RAW.chromatix.ccm.so \
                libc.vivo.S5KJN1FRONTPD2502_MIPI_RAW.chromatix.ccm.so > s5kjn1.yaml

Put it in `/etc/libcamera/ipa/softisp/` on the phone. The front and ultrawide cameras share one file, because
libcamera chooses it by sensor model; the script writes the average of the two.
