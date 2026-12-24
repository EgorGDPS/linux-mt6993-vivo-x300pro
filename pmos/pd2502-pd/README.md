# PD2502 USB Power Delivery

`mt6379_pd.ko` is a sink-only port driver for Linux TCPM on the MT6379. It asks for 5 V at up to 2 A or
9 V at up to 1.3 A. The service in [pmos/battery](../battery) loads it and makes the phone use the 9 V;
without that service the charge pumps cut the 9 V off. `scripts/build.sh` builds it. On Linux 7.4 it has
negotiated 9 V with one 100 W charger; a laptop port did not answer PD and stays at 5 V.

`policy.h` also lets a test program ask for PPS at 7 to 10 V and 1 to 2 A. Nothing here uses that.

The rest of this file is the development log from the first 5 V builds on Linux 7.3. Where it says that
only 5 V is possible or that 9 V is untested, the text above is newer.

# Development log

Prototypes for the Vivo X300 Pro and 7.3.0-mt6993-mainline. Build 16 includes the PD port node and charger handoff. The modules are separate and the charge pumps remain untouched. Until the PD module binds, the kernel uses the build 13 CC policy.

## Build and verify

The kernel tree needs the build 13 charger (including pd2502-typec.patch), charger-handoff.patch and pd2502-tcpm.h copied to drivers/power/supply. Build Image and modules there first. Run these commands here with the prepared kernel tree and matching Module.symvers.

```sh
export KDIR="$HOME/kernel-build-vivo"
make clean
make -j4
make test dt-check
```

The module build uses ARM64 GCC. The tests use native GCC, Python 3, dtc and fdtget. The simulated register tests compile the same transmit and receive routines as the module. They do not run the TCPM state machine, the SPMI controller or physical hardware.

## USB PD

mt6379_pd.ko registers a sink-only tcpc_dev with Linux TCPM. Vivo's tcpc_mt6379 driver checks VID 29cf and PID 6379, maps TCPCI page zero to SPMI page 4, starts TX at 0x51 and reads long RX frames in two parts. The prototype uses the parent regmap and Linux TCPM for policy and protocol timing. The register reference is the [USB-IF TCPCI specification](https://www.usb.org/sites/default/files/documents/usb-port_controller_specification_rev2.0_v1.0_0.pdf).

The only sink PDO is the stock 0x190c8 (fixed 5 V at up to 2 A). The transmit filter permits requests for object 1 only after seeing a fixed 5 V source offer. The current callback rounds down to the charger's 25 mA steps and checks the result. The fallback is the minimum programmable 100 mA. The driver never sets battery voltage or battery charge current. This is a protocol test and can deliver less power than the existing CC-only driver. It does not implement PPS, source mode, role swaps or proprietary negotiation.

The driver links the charger as its supplier and claims the input policy before TCPM registration. The charger pauses the CC worker, verifies 100 mA and rejects competing input-limit writes. On release, the module restores the original sink registers and returns control to the standalone CC worker. A fallback input limit is distinct from physically disconnecting VBUS. Build 16 includes a diagnostic for each sensor failure during the charging guard checks without changing thresholds. The thermistor reader retries only ENXIO, EREMOTEIO, EAGAIN or EIO twice, waiting 2 to 2.5 ms between attempts. Returned temperatures, invalid words and timeouts are never retried.

preflight.py reads the TCPCI registers through debugfs. capture.py records the contract mode, actual USB readings and battery health. trial.sh expects a temporary bundle under /run/pd14, including checksummed modules built for the same kernel. Its exit trap removes the experimental driver after a bounded trial, even if USB networking goes away. No automatic module loading is configured.

The PMIC driver lacks a nested PD interrupt domain. The prototype polls latched alerts while awake and blocks suspend while bound. Confirm alert latching, vendor PHY setup, VBUS detection, byte order, SPMI burst boundaries, error recovery and timing on a controlled bench before considering use. A register error can prevent fallback from being applied. Hardware testing should start with a current-limited 5 V source and independent USB analyzer. Confirm detach, default current, resets, timeout, invalid frames and thermal stops before any higher-power work.

## Vivo FlashCharge investigation

The PD2502F_EX overlay describes two SC8550V devices at 0x66 on different buses. Android fragment 115 targets i2c13 at 0x16280000 and fragment 116 targets i2c1 at 0x13950000. These are controller addresses, not Linux bus numbers. The current Linux board tree lacks these controller nodes. No I2C clients are instantiated here.

sc8550v_monitor.ko only accepts explicit vivo,pd2502-sc8550v-monitor devices. It matches register 0x13 with mask 0x0f and value 2 from vfcs-cp-dev.ko's cp_dev_list entry for vfcs_sc8550v_func. The read-only vbus_status_raw attribute reads 0x06 as observed in vfcs_sc8550v_get_vbus_stat. No pump control, ADC writes, authentication or FlashCharge handshake is implemented. The Android ADC functions modify a control register before and after each sample, so they are excluded from this passive monitor. The overlay alone cannot confirm the fitted parts.

Before active pump work, establish bus ownership, verify the IDs and fault signals, and obtain the electrical limits, pump sequencing and protocol documentation. The adapter's wattage and the DT maximums alone do not establish a usable high-voltage charging path.

## Offline 9 V experiment

The PD2502 overlay's vivo,charge node sets vivo,9v-ibus-max-ma to 0x514 (1300 mA). The stock vfcs-chg module references this property. This is a ceiling, not a measured contract or evidence that Linux has configured the high-voltage path.

make test runs test-9v.c as a separate host simulation. It models an adapter with fixed 5, 9, 15 and 20 V offers, a 1.3 A request, Accept, PS_RDY and a synthetic voltage check within 5 percent. BASE means the simulation dropped its request. It does not physically reset an adapter. The test also confirms the actual module policy rejects that 9 V request. No code from this simulation is compiled into the driver. The 5 V hardware path, input protection configuration, independent voltage measurements and fallback under faults remain unverified.

## Adapter trial on build 16

The first wall adapter run produced 94 samples in USB Type-C 3.0A mode, averaging 5.000 V and 1.929 A. The 3.0A label is a CC advertisement. No explicit PD contract appeared. The original log collector replaced the TCPM log on each read, including empty reads. The revised collector appends each batch and records the exit status.

The temporary driver now matches the phone's stock BMC PHY setup at offsets 0x80, 0x81, 0x82 and 0x86. Probe saves the original values and verifies each write. Unload restores and checks them. A short laptop trial reached normal USB mode and restored the four original values. No voltage or charging safety threshold was changed.
