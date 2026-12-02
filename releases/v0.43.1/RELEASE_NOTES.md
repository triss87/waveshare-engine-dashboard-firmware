# v0.43.1 — 800×480 LCD

SD mounting and RECHECK now run in a background task after the screen and Wi-Fi diagnostics start. An interrupted SD check is remembered across reboot, so the dashboard starts without retrying the card; tap STORAGE → RECHECK when ready to try it again. The SD mount path no longer asks FAT to calculate used and free space across the 128 GB card. STORAGE shows card capacity and says free space was not scanned.

The logger creates one `/logs/odometer-v1.bin` file when the SD card mounts and appends the same 16-byte kilometre entries there. STORAGE → LOGS shows that file without scanning or displaying its entries.

`/diag/storage` now reports the ESP32 reset reason, internal heap, elapsed SD mount time and whether SD recovery mode is active. These readings help distinguish another watchdog or panic reset from a power drop if the failure recurs.

Install on the original 800×480 Waveshare ESP32-S3-Touch-LCD-7 through UPDATE → CHECK → INSTALL. This image is not for the 1024×600 7B.
