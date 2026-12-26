# Cameras

All four cameras work in camera apps, at 30 frames per second: front and ultrawide (Samsung S5KJN1, 4080x3072),
telephoto (S5KHP9, 4080x3072) and main (Sony IMX09A, 4096x3072). The image stabilisers are not used. The ultrawide
answers at I2C address 0x2d and the main sensor at 0x1a, not at the 0x36 and 0x10 of the stock device tree.

- `mt6993-camera.c` receives the picture from the sensor and writes it to memory, one 16-bit word per pixel.
  Nothing of MediaTek's image processor is used. The receiver set-up follows MediaTek's GPL-2.0 driver, and
  `mt6993-camera-regs.h` is the part of its register headers that is needed.
- `wl28681-regulator.c` and `mt6661-ldo-regulator.c` switch the camera's power supplies.
- `vivo-gc1-regulator.c` powers the imaging chip on the main camera's link (see below).
- `pd2502-camera-sensor.c` drives the telephoto and the main sensor. Their register lists are vivo's and not here:
  `get-phone-files.sh` makes `/lib/firmware/pd2502/s5khp9.cam` and `imx09a.cam` from your phone's own files with
  `pmos/camera/sensor2cam.py`. Without its file only that camera is missing.
- `pd2502-camera-lens.c` moves the four focus motors (see below).
- The front and ultrawide sensors use the mainline `s5kjn1` driver with two more supplies (`patches/0021-camera.patch` in
  linux-mt6993).
- [`pmos/camera`](../../pmos/camera) has the service that loads the drivers and the settings for the programs.

libcamera turns the raw frames into pictures on the GPU. It only knows a fixed list of drivers, so this one
gives the name `mtk-seninf` of MediaTek's sensor interface, which is on that list.

Applications get the camera from PipeWire. PulseAudio keeps the sound card on this phone, and
`50-camera-only.conf` keeps WirePlumber away from sound and Bluetooth. `51-camera-names.conf` gives the cameras
the names Main, Ultrawide, Tele and Front.

    apk add libcamera libcamera-ipa pipewire wireplumber pipewire-spa-libcamera \
        xdg-desktop-portal xdg-desktop-portal-phosh snapshot
    rc-update --user add pipewire default      # as the normal user

The camera app cannot save anything while the user has no picture and video folders ("Could not take picture"). As the
normal user:

    mkdir -p ~/Pictures ~/Videos ~/.config
    printf '%s\n' 'XDG_PICTURES_DIR="$HOME/Pictures"' 'XDG_VIDEOS_DIR="$HOME/Videos"' >> ~/.config/user-dirs.dirs

If loading the drivers hangs or the phone goes down while they load, the next start leaves the cameras off; the service
prints how to try again.

The driver was changed after the test below (several ports, power only while a camera runs, sensor clock CAMTG0); the
front camera works with it in the camera app.

All four cameras were checked with the sensors' colour bars: every pixel arrives unchanged.
The 8160x6144 mode is larger than the driver takes.

MediaTek's part comes from OnePlus's GPL-2.0 release for the MT6993,
`OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_mt6993`, branch `oneplus/mt6993_b_16.0_ace_6_ultra`.

## C-PHY notes

- The headers need `HEADER_MODE` 2 and `HEADER_LEN` 4 for three trios. With the D-PHY values only frame starts arrive.
- These sensors send lines without a pause between them (LRTE), which the receiver has to be told.
- The capture block must take 16 pixels per clock.
- Input 4 of the receiver clocks (`osc_d4`) is 130 MHz. That is too slow for the main camera: the lane buffers and then
  the capture block overrun. With C-PHY the driver takes `osc_d2`, 260 MHz.
- The main camera's link also goes to vivo's own imaging chip "GC1". While that has no power it holds two of the three
  lanes down and nothing arrives, although the sensor runs. Its supplies must be on whenever this camera is, and
  nothing else: the chip needs no clock, firmware or commands to stay out of the way.
- BUCK5 of the fifth MT6661 (1.05 V) feeds more than the camera: switching it off restarts the phone.

## Focus

| Camera | Motor | I2C address | Range |
| --- | --- | --- | --- |
| Front | DW9800K | 0x0e | 0-1023 |
| Ultrawide | AW8601 | 0x0c | 0-1023 |
| Telephoto | AK7316 | 0x74 | 0-16383 |
| Main | DW9827C | 0x0c | 0-1023 |

The addresses in the stock device tree are placeholders. A motor has power only while its sensor runs. The AK7316
rejects a position while it is in standby, and reports one only when awake.

`pd2502-tmf8806.c` drives the laser distance sensor (ams-OSRAM TMF8806, on the I2C bus of the NFC chip). It is written
from the public application note AN001069 and needs no firmware. Its supply is LDC0_4 of the third MT6661, which the
stock device tree keeps on without naming a user. The distance is in `in_distance_raw` of the IIO device `tmf8806`, in mm;
reading fails when nothing is in reach. The sensor has no factory calibration under Linux yet.

libcamera 0.8.0 has no autofocus for cameras that use its software image processing.
[`libcamera-autofocus.patch`](../../pmos/apps/camera/libcamera-autofocus.patch) adds it: the lens sweeps over its range, stops
where the middle of the picture is sharpest, and searches again when the scene changes. With the laser it only searches
around the measured distance. It becomes active with an entry `Af` in the colour file (`ccm2yaml.py --af`); for the main
camera:

      - Af:
          min: 200
          max: 850
          laser: true
          far: 295
          near: 649
          nearDistance: 150
          focalLength: 7.0

`far` and `near` are the lens positions for 10 m and `nearDistance` (mm). They are measured for every camera in the
factory and stored in its memory chip (main: I2C 0x50, big endian at 0x22 and 0x24, shifted left by 6), so yours will
differ. Without them the laser is not used for the search.

An unpatched libcamera refuses such a file, so keep the patched one apart, for example with the prefix `/usr/local` and
the settings directory `/usr/local/etc`; musl looks for libraries there first.

## Zoom

The same libcamera patch adds a control `DigitalZoom` (1 to 100). The GPU cuts the middle out of the full sensor picture,
so a 1920 pixel wide picture keeps its detail up to about 2x; beyond that pixels are only blended. It also puts the middle
of the sensor into the middle of the picture; before, 16:9 pictures lost the lower quarter of the sensor.
PipeWire passes the control on by itself. [`snapshot-zoom.patch`](../../pmos/apps/camera/snapshot-zoom.patch) adds a slider
for it to GNOME Snapshot 51.0, and takes pictures with all 12 megapixels while videos stay at 1080p. The script in
[pmos/apps/camera](../../pmos/apps/camera) builds and installs all of it.

[`pipewiresrc-renegotiate.patch`](../../pmos/apps/camera/pipewiresrc-renegotiate.patch) is for PipeWire's GStreamer plugin.
Without it every start of a camera sets up the stream three times, and with 12 megapixels the picture may stay black. The
camera app gets the changed plugin with `GST_PLUGIN_PATH`.

For less noise the GPU averages the sensor pixels that make one output pixel, and blends in some of the picture before
where nothing moves. Focus and exposure are measured in the middle of what the picture shows.

## Exposure and night mode

libcamera's exposure routine for sensors without a gain model starts at the lowest gain and changes by a few percent at a
time, more than 10 seconds in a dark room. The libcamera patch replaces it: the right exposure is worked out at once from
the brightness statistics. A control `NightMode` says how to expose in the dark:

| Value | Longest exposure | Used for |
| --- | --- | --- |
| 0 | one frame at 30 per second | video, and programs that do not set it |
| 1 | 1/15 s, before the gain goes above 8x | photos |
| 2 | 1/5 s (main camera 184 ms), before any gain | the moon button in the camera app |

Longer exposures make longer frames, so the preview slows down to about 5 frames per second in night mode.

## Colours

libcamera's own `s5kjn1.yaml` was measured on another phone. vivo's matrices for this one are in
`/odm/lib64/libc.vivo.<SENSOR>PD2502_MIPI_RAW.chromatix.ccm.so` (Android, needs root to read). They are vivo's
data, so they are not in this repository; `pmos/camera/ccm2yaml.py` turns your own copy into a libcamera file:

    ccm2yaml.py libc.vivo.S5KJN1WIDEPD2502_MIPI_RAW.chromatix.ccm.so \
                libc.vivo.S5KJN1FRONTPD2502_MIPI_RAW.chromatix.ccm.so > s5kjn1.yaml

Put it in `/etc/libcamera/ipa/softisp/` on the phone. The front and ultrawide cameras share one file, because
libcamera chooses it by sensor model; the script writes the average of the two.
