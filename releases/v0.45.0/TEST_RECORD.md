# v0.45.0 verification for the 800×480 LCD

- Before change: live v0.44.0 at `192.168.1.132` reported SD mounted, log ready, 1,248 bytes and no write failures. The firmware had no HTTP route to retrieve log bytes.
- Source review: each GET reads at most 512 bytes under the logger's SD mutex with a 20 ms lock wait, releases the mutex before HTTP sends, and never scans the log directory or calls `SD.usedBytes()`. The existing writer and CAN polling remain unchanged. The endpoint reports unavailable/busy, EOF, malformed offset, and SD read errors separately.
- Build: Arduino CLI passed with 1,888,662 sketch bytes and 92,084 global RAM bytes. The 1,888,800-byte app image fits the 3,342,336-byte OTA slot.
- Image validation: `esptool image-info` identified a valid ESP32-S3, 8 MB DIO image with valid checksum and hash. The binary contains `0.45.0` and `/diag/log/odometer`; SHA-256 is recorded in `MANIFEST.md`.
- PC downloader: syntax and command-line help passed; live chunk assembly awaits OTA installation.
- On-device OTA installation and binary download: pending.
