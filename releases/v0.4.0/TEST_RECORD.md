# v0.4.0 Diagnostics hardware verification — 2 November 2026

The initial Diagnostics candidate was flashed on COM5 at offset `0x10000`. Esptool verified the written data hash. The bootloader, partition table, trip totals, and Engine window settings were preserved. After the tab test, a final 467,984-byte image adding automatic Active refresh was compiled, flashed at the same app offset, and hash-verified. Its passive COM5 log shows the existing fuel/speed/trip stream continuing. The ten-second Active refresh was not field-tested because the truck was moving; it remains a follow-up check for when the truck is stationary.

The LCD, using J1939 source address `F8`, sent public PGN `EA00` read requests to ECM `00`. Its serial log recorded these successful replies:

| View | PGN | Entries | Response |
| --- | --- | ---: | --- |
| Active | `FECA` | 0 | 8-byte direct frame |
| History | `FECB` | 8 | 34-byte TP transfer |
| Pending | `FECF` | 0 | 8-byte direct frame |
| Emissions History | `FDB5` | 7 | 30-byte TP transfer |
| Permanent | `FD80` | 0 | 8-byte direct frame |

These counts match the earlier COM4 ECM read. On the initial candidate, the user confirmed the eight history entries appeared, that paging showed entries 5–8, and that the other three checked tabs showed 0, 7, and 0. The user also confirmed DIM and touch-to-wake on Diagnostics; the serial log recorded `Backlight off by DIM` and `Backlight on by touch`.

During the Diagnostics checks, serial status showed fresh `FEF1` and `FEF2`, increasing trip fuel, and `engine_requests=0`. The Logs in this folder preserve the COM5 evidence. Module selection beyond ECM `00`, missing-response display, a real active fault, and a longer RGB visual run were not exercised in this release.
