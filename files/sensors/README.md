# Sensors (SCP)

`mt6993_scp_sensors.c` starts the MT6993 sensor coprocessor (SCP) and offers the
accelerometer, gyroscope, compass, light and proximity sensors as polled IIO devices.
The SCP firmware is not included: the phone's bootloader loads it.

```bash
make -C <linux> M=$PWD ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- modules
```

Put the module in `/usr/local/lib/mt6993/`, install `mt6993-sensors.initd` as
`/etc/init.d/mt6993-sensors`, and install `iio-sensor-proxy` for screen rotation and
automatic brightness.

The service reads the phone's own proximity baseline from Android's `nvcfg` partition with `debugfs`
(package `e2fsprogs-extra`), without writing to it, and passes it to the module as `ps_bias`.

- Works: rotation, automatic brightness. Compass and gyroscope give readings.
- Does not work: proximity always reports "far".
- If the firmware crashes, only a phone restart brings the sensors back.
