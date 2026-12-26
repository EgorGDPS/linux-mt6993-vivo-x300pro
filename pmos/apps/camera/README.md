# Camera app

GNOME Snapshot 51.0 with 12 megapixel photos, a zoom slider and a night mode, for the four cameras of the PD2502.
`build.sh` downloads the sources, applies the patches, builds on the phone and installs to `/usr/local`:

    ./build.sh

Run it as root with internet. It uses about 5 GB in `/root/camera-app-build`, which you can delete afterwards. Restart
the phone when it is done. The camera drivers and the packages from the [add-ons](../../addons) have to be installed first.

| Patch | For |
| --- | --- |
| `0001-…`, `0002-…` | libcamera 0.8.0, from postmarketOS (`temp/libcamera` in pmaports) |
| `libcamera-autofocus.patch` | the same: autofocus, exposure, zoom, night mode, less noise |
| `pipewiresrc-renegotiate.patch` | PipeWire 1.6.12: sets up a camera stream once instead of three times |
| `snapshot-zoom.patch` | Snapshot: slider, moon button, photos in full size |

Colours and the laser's calibration are different in every phone, see [files/camera](../../../files/camera/README.md#colours):
put your colour files in `/etc/libcamera/ipa/softisp/` before installing. A file in `/usr/local/etc/libcamera/ipa/softisp/`
that already has autofocus settings is kept.

To remove it, delete `snapshot` and `cam` from `/usr/local/bin`, `libcamera*` from `/usr/local/lib`, and
`/usr/local/share/applications/org.gnome.Snapshot.desktop` with
`/usr/local/share/dbus-1/services/org.gnome.Snapshot.service`; the versions of the distribution are still there.
