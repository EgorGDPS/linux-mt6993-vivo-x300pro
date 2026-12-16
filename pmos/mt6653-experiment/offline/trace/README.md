# PD2502 patch completion in saved traces

Run these commands here with the original filtered logs. The unit tests use synthetic data.

```sh
python3 -B -m unittest -v
python3 -B compare.py ~/wifi6653/port
```

## Where execution changes

In **all 16 high-rate Linux runs**, WF2AP selector 18 first settled at misc +0x9a200 while the MCU still changed PC for a sampled span of 4.056–4.488 ms. Its first exact primary-base sample was also the first sample at PC/LR 0x0080c254/0x0080c1ce. Both persisted through the remaining samples. The fields in each sample were read sequentially. The logs cannot resolve which changed first.

All 27 Linux timeouts in the manifest, including the quiet and extra revision-query tests, ended with the same selector values across both layouts.

| Selector | 18 | 19 | 20 | 21 | 22 | 23 | 24 | 25 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Base | primary | misc | misc | misc | misc | misc | misc | misc |
| Offset, hex | 0 | 9a200 | 9a000 | aa00 | a800 | a600 | a400 | a200 |

The misc value 0x9a200 is 256 bytes past the advertised length 0x9a100 and inside the 1 MiB reservation in `early-emi/stock.dts`. Selector 18 moved on from this value. The selector format alone establishes neither an access violation nor the direction or completion of a transaction.

At 44.767 ms `quota11` sampled PC 0xe001a040, inside the second destination [0xe0010000, 0xe005cf80) recorded in `vivo-window.txt`. This is one observation. For `history1`, `gen2`, `power11a` and `quota11`, bits 21–17 of selector 32 align all 32 frozen entries independently for PC and LR. The index interpretation is empirical. Android lacks comparable samples during patch completion.

## Before PATCH_FINISH

The filtered Android restart has 271 setup writes after excluding the post-success L2 write of 0x800 at BAR +0x1f5214. All 241 Linux `quota11` offsets match in order with duplicates preserved. Of those, 155 values match, including the final 54 EMI/MBU writes. Another 51 differ only during setup of seven scheduler registers. Linux builds the same final words from zero one refill bit or mapping nibble at a time. Android repeats the completed words throughout. The cached updates in `chips/common/cmm_asic_connac3x.c` explain how a restart can do this. The 35 remaining differences cover ring addresses, RX counts and indices, prefetch, MSI routing and periodic interrupts. The tool separately lists 30 writes present only in the Android capture, including the MMIO mask write. The filters omit doorbells, most SYSRAM accesses and direct paths outside the instrumented thread or helper.

| Host log interval | 6 Android successes | 26 Linux timeouts |
| --- | --- | --- |
| TX1 to TX5 | 4.589–4.920 ms | 6.465–16.175 ms |
| RX4 to TX5 | 354–410 µs | 857–9,439 µs |

The timing comparison excludes `hvr1`, which moved PATCH_FINISH to sequence 6. These are log timestamps. Linux diagnostics and the explicit ring drain add time, and neither capture records actual doorbell timing. Retain the full selector group and the PC/LR transition when comparing future captures. These records give no reason to change memory permissions or replay stock DMA addresses.
