# ODO1 binary odometer log

Files are `/logs/odometer-v1-<boot-id>-<segment>.part` while open and `.bin` after close. The format is little-endian and has no padding.

| Offset | Bytes | Field | Meaning |
| --- | ---: | --- | --- |
| 0 | 4 | magic | ASCII `ODO1` (`4F 44 4F 31`) |
| 4 | 4 | version | `1` |
| 8 | 4 | record size | `16` |
| 12 | 4 | reserved | `0` |

Each subsequent 16-byte record has:

| Record offset | Bytes | Field | Conversion |
| --- | ---: | --- | --- |
| 0 | 4 | UTC seconds | Unix time; `0` means unavailable |
| 4 | 4 | odometer raw | multiply by `0.005` for kilometres |
| 8 | 4 | ECM total fuel raw | multiply by `0.001` for litres; `0xFFFFFFFF` means unavailable |
| 12 | 4 | uptime milliseconds | Time since this LCD boot |

Ignore any incomplete trailing record after a power interruption. The records are snapshots of received ECM values at an observed whole-kilometre crossing; they do not interpolate missing readings.
