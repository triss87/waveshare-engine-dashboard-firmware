# ODO1 binary odometer log

The persistent file is `/logs/odometer-v1.bin`. All fields are little-endian `uint32_t` values with no padding. The first 16 bytes are a header:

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

The file exists after a successful SD mount, even before the first whole-kilometre crossing. The writer trims an incomplete final record after an interrupted write. Records are snapshots of received ECM values at observed whole-kilometre crossings; missing readings are not interpolated.
