# Fingerprint reader

The vivo X300 Pro has a Goodix GUM5328 ultrasonic sensor under the display. It works with mainline
Linux 7.4: adding and removing fingers, unlocking the lock screen, `sudo`. Tested on one phone at EL2.

## How it works
The sensor is wired to the phone's secure system (Trustonic Kinibi), which reads it, compares fingers
and encrypts the saved ones. Linux only passes messages and tells it when a finger is down.

| Part | Where | Origin |
|---|---|---|
| FF-A, the way to the secure system | `ffa/` | mainline, unchanged, built as modules |
| Trustonic driver | `gud/` | GPL-2.0, OnePlus's public release at `2cc7f460`, FF-A variant, adapted to 7.4 |
| Sensor pins, clock, reset | `goodix/` | written for this port |
| Helper around vivo's library | `android/` | written for this port |
| vivo's library, daemon and secure apps | [android-files.txt](android-files.txt) | **not here**, [from your phone](../../FIRMWARE.md) |
| Service; app and circle on the screen | [pmos/fingerprint](../../pmos/fingerprint), [pmos/apps/fingerprint](../../pmos/apps/fingerprint) | written for this port |

vivo's programs run as root, in their own folder with a `/dev` that has no disks. The secure driver
for RPMB, the protected storage Android uses, is never loaded.

The service speaks `net.reactivated.Fprint`, the interface of fprintd, so `pam_fprintd` works with it.
Adding or removing a finger asks for your password.

## sudo
Alpine's `sudo` cannot ask for a finger, `sudo-rs` can. It replaces `sudo` and brings its own
`/etc/sudoers`, so keep yours. Stay logged in as root in a second terminal until it works:

    cp -a /etc/sudoers /root/sudoers.old
    apk add sudo-rs '!sudo' fprintd-pam
    install -m 440 /root/sudoers.old /etc/sudoers && visudo -c
    install -m 644 fingerprint/sudo.pam /etc/pam.d/sudo      # from the add-ons folder

A finger or the password is accepted. The screen shows where to press and which program asks.

## Limits
- Only for the Android build in [FIRMWARE.md](../../FIRMWARE.md#checksums): the helper calls into one of
  vivo's programs at fixed places. The scripts check this.
- Up to 5 fingers fit.
- The screen must be on. Very short taps can be missed.
- On the PIN page the circle lies over the 0 key.
- There is no picture of the fingerprint: this sensor's configuration has the preview switched off.
