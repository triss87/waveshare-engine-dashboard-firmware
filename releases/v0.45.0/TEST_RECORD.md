# v0.45.0 verification for the 800×480 LCD

- Before change: live v0.44.0 at `192.168.1.132` reported SD mounted, log ready, 1,248 bytes and no write failures. The firmware had no HTTP route to retrieve log bytes.
- Source review: each GET reads at most 512 bytes under the logger's SD mutex with a 20 ms lock wait, releases the mutex before HTTP sends, and never scans the log directory or calls `SD.usedBytes()`. The existing writer and CAN polling remain unchanged. The endpoint reports unavailable/busy, EOF, malformed offset, and SD read errors separately.
- Build: Arduino CLI passed with 1,888,662 sketch bytes and 92,084 global RAM bytes. The 1,888,800-byte app image fits the 3,342,336-byte OTA slot.
- Image validation: `esptool image-info` identified a valid ESP32-S3, 8 MB DIO image with valid checksum and hash. The binary contains `0.45.0` and `/diag/log/odometer`; SHA-256 is recorded in `MANIFEST.md`.
- PC downloader: syntax and command-line help passed; live chunk assembly awaits OTA installation.
- On-device OTA installation: the LCD reported v0.45.0 over Wi-Fi with SD mounted, logger running, and a 1,456-byte log. The user confirmed installation.
- On-device download: `tools/download_odometer.py` fetched a 1,456-byte snapshot in bounded chunks to `C:\Users\triss\Downloads\odometer-v1-2026-12-02.bin`. SHA-256: `9725349EC9BEFBEB43A872D82BF704BC5C33F42DF9C118CE5C58C59CF8DFD293`. Independent decode found a valid ODO1 header, 90 aligned records, monotonic timestamps and odometer, and no missing fuel values.
- The snapshot contains a gap from 454064.020 km to 454068.105 km: the integer boundaries 454065–454067 are absent. Uptime falls from 3,089,622 ms to 40,096 ms across that gap, showing a device restart during the interval; this download did not introduce the gap.
- After download, `/diag/storage` reported the live file had grown to 1,472 bytes, with one new record since reboot and zero log drops or write failures. `/diag` still showed CAN running, ECM traffic fresh, and zero receive misses, overruns, or bus errors.
