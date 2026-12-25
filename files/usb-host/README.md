# USB host power

`mt6379_otg.ko` notices a USB device on the USB-C port, supplies 5 V through the MT6379 and switches the
USB controller to host mode. When the plug is pulled it goes back to being a device for a PC. It stays out of the
way while a charger or PC powers the port.

- Output limit: 0.8 A. `current_step=2` or `3` allows 1.1 or 1.4 A (not tried).
- USB 2 only. No USB PD while supplying power, so docks and monitors do not work.
- The phone does not go to sleep while it powers a device.
