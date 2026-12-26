# Apps

Made for this phone. The ones marked with a star come with the [add-ons](../addons).

| App | What it does |
| --- | --- |
| [camera](camera) | GNOME Snapshot with 12 megapixel photos, zoom and night mode; `build.sh` builds it on the phone |
| [fingerprint](fingerprint) ★ | add, remove and test fingers; also the circle that shows where to press for `sudo` |
| [modem-status](modem-status) ★ | modem status, mobile data and network mode |
| [nfc-tags](nfc-tags) ★ | read NFC tags, share text or links as a tag |
| [sun-mode](sun-mode) ★ | switches the brightest screen setting on and off |
| [charge-monitor](charge-monitor) | battery and USB voltage, current and temperature |
| [slot-control](slot-control) | choose Android or postmarketOS for the next start |
| [tap-check](tap-check) | shows touches, to look for double ones |
| [touch-targets](touch-targets) | measures how accurate taps are |

To install one without a star, copy the program to `/usr/local/bin` and its `.desktop` file to
`/usr/local/share/applications`. The services behind the apps are in the folders next to this one, for example
[fingerprint](../fingerprint) and [modem](../modem).
