# v0.5.0 five-category Diagnostics sweep — 2 November 2026

The 468,400-byte app image was flashed on COM5 at offset `0x10000` and esptool verified its data hash. The app-only flash preserved the bootloader, partitions, trip totals, and Engine window settings. The user confirmed the truck was parked before flashing.

With Diagnostics > Active open, the LCD sent read-only J1939 Requests from source address `F8` to ECM `00`. The captured COM5 log contains **three started and three completed sweeps**. Every sweep sent and received all five PGNs in this order:

| View | Request PGN | Observed entries | Response length |
| --- | --- | ---: | ---: |
| Active / DM1 | `FECA` | 0 | 8 bytes |
| History / DM2 | `FECB` | 8 | 34 bytes via TP |
| Pending / DM6 | `FECF` | 0 | 8 bytes |
| Emissions History / DM23 | `FDB5` | 7 | 30 bytes via TP |
| Permanent / DM28 | `FD80` | 0 | 8 bytes |

The user confirmed **SCAN ALL** appeared and that History and Emissions History showed eight and seven entries on the LCD. COM5 status continued to show fresh `FEF1`/`FEF2` and trip fuel increasing from 18.091 to 18.117 L while Diagnostics was open; Engine-only request count remained at zero. The full capture is `five_category_sweep_serial.log` in this directory. No DTC-clearing or actuator request is sent by this feature.

The current truck had no active fault. Detection latency for a newly activated fault, a non-responding category, and selection of another module were not exercised. Global DIM/touch-to-wake code was retained without changes but was not separately retested on this image.
