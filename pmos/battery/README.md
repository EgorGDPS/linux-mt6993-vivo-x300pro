# Battery and charging

Everything here is for the vivo X300 Pro (PD2502). It has been used on one phone. Charging mistakes
can damage a battery: use it at your own risk.

## 9 V charging: `fast-charge`

The kernel alone charges at 5 V. This service loads the [USB PD driver](../pd2502-pd) when a charger
that offers at least 1.5 A is plugged in, and unloads it after unplugging. With a USB PD charger that
offers 9 V it then takes up to 1.3 A at 9 V, vivo's own limit, about 11 W into the phone.

While the 9 V contract is active, it moves the input cutoff of charge pump 0 (SC8550) from 6.5 V to
12 V, because that chip otherwise cuts off everything above 6.5 V, and raises the charge current to
2.8 A. The pumps themselves stay off. It goes back to 5 V settings when the contract ends, and until
the next replug when the battery is below 13 or above 42 C, the input is above 9.6 V, or the
kernel's battery guard reports a fault. The guard keeps working independently.

- vivo FlashCharge is vivo's own protocol and is not supported. PPS through the pumps has only been
  tried with test scripts, which are not here.
- The PD driver blocks suspend while it is loaded, so the phone does not sleep on such a charger.
- `/var/log/fast-charge.log` says what it did.
- `python3 test-fast-charge.py` runs it against a simulated phone, with faults and random unplugging.

## Battery percentage

The hardware gauge (SH366101) is not used. `mt6379-charger.c` counts the charge current with the
MT6379 and calculates the discharge current from the voltage sag (`mt6379-gauge.h`). The temperature
comes from the battery's thermistor on the MT6379 BATON pin (`mt6379-ntc.h`).

`gauge-save` keeps the count over a restart. A saved count older than 15 minutes, or more than 10 %
away from what the voltage says, is ignored.

    D=../../files/drivers/power/supply
    cc -I$D test-gauge.c -lm -o /tmp/t && /tmp/t
    cc -I$D test-ntc.c -lm -o /tmp/t && /tmp/t
