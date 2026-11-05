# v0.12.2 test record — 5 November 2026

## Earlier on-device findings

- The user installed v0.12.1 by OTA and reported values for all four new Engine parameters. The user said the values looked sensible; exact numbers or a photo were not available.
- The v0.12.0 Trip & Economy torque gauges and smaller house/Zzz icons worked on the LCD.
- The user then reported that Boost Pressure updated about once per second, too slowly for their use.

## Build and source checks

- Compiled for the 8 MB Waveshare ESP32-S3 target with the isolated Arduino ESP32 3.2.0 high-performance SDK. Sketch size: 1,321,562 bytes; global RAM: 87,596 bytes.
- Archived the 1,321,712-byte app image with SHA-256 `6B88F6860A12F526FB461770478D06FB35054D175CAB611A9F95719832EFF8B8`. `esptool image_info` reports valid ESP32-S3 image checksum and validation hash.
- Source inspection confirms selected Boost enters the existing request mode and schedules `FEF6` at intervals no shorter than 200 ms; Charge Air alone retains the 2.5-second missing-frame check and 1 Hz request limit. The existing Engine display redraw interval is 200 ms.

## Device checks pending

- No live LCD or serial port is present in this workspace. The actual ECM `FEF6` response frequency and perceived Boost Pressure update rate require an OTA installation and on-device check.
- The firmware's cumulative `FEF6_rx` and `FEF6_req` serial counts allow a one-second delta measurement if a USB serial capture is later available.
