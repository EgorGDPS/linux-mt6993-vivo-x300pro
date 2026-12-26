# NFC

The NXP SN220 works with the kernel's `nxp-nci` driver and `neard`, plus the fixes in
[`0020-nfc.patch`](../../../linux-mt6993/patches/0020-nfc.patch).

- `nfc-tags`: the "NFC Tags" app. It uses the chip only while it is open.
- `nfc-read`: prints the contents of a tag in a terminal.
- `nfc-share TEXT` or `nfc-share --link URL` (root): makes the phone a read-only NFC Forum Type 4 tag.
  The kernel has no support for this with NCI chips, so the program takes the chip from the driver, talks to it
  directly and gives it back when it stops. The app starts it through `sudo` (`nfc-share.sudoers`).

Android phones show a shared text by themselves. iPhones do that only for links; texts need an app such as NFC Tools.
Readers may name a wrong maker (for example Fujitsu), because the phone uses a random ID.
