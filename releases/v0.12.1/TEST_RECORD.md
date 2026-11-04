# v0.12.1 test record — 5 November 2026

## v0.12.0 device finding

- The user confirmed v0.12.0 booted after OTA installation. The Driver Command and Actual Torque cards and the smaller house/Zzz icons work.
- All four new Engine choices showed `--`; older Engine gauges and the LIVE DATA footer worked. This supports missing slow-PGN broadcasts on the current LCD backbone, although a live receive capture is still needed to establish the exact cause.

## v0.12.1 build and source checks

- Compiled for the 8 MB Waveshare ESP32-S3 target with the isolated Arduino ESP32 3.2.0 high-performance SDK. Sketch size: 1,321,486 bytes; global RAM: 87,588 bytes.
- Archived the 1,321,632-byte app image with SHA-256 `9E2C00ABFCA71BE668DA373360827A5EF7B934BCFCD81589635EB369ABB8923C`. `esptool image_info` reports valid ESP32-S3 image checksum and validation hash.
- Source inspection confirms a selected missing `FEF5`, `FEF6`, or `FEF7` can trigger the existing request mode, with one-second request spacing and a 2.5-second received-frame freshness limit. A complete frame with an unavailable field stops repeated requests while fresh. Unselected PGNs add no requests.

## Device checks pending

- No live serial or CAN port is available in this workspace. The requested PGN replies and displayed values require on-device verification after OTA installation.
- The archived ECM capture marked SPN 172 Intake Air unavailable in all 45 `FEF5` frames; this field may still show `--` after requests succeed.
