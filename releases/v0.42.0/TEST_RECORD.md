# v0.42.0 verification for the 800×480 LCD

- Source review: STORAGE → LOGS opens a read-only list of SD log files. The viewer shows the CSV header and bounded row pages, with touch drag/flick navigation and a LATEST reload control. The current `.part` file is included.
- SD access: the background writer and browser share a card mutex. The browser closes each file before releasing the mutex, so writer rotation cannot rename a file still open in the viewer.
- The v0.41.1 whole-kilometre trigger, LIFESPAN counter decoding, CAN polling and CSV columns are unchanged.
- File-list scan runs in a low-priority task, with a bounded cache and a visible limit message. The active `.part` file is pinned first. Each viewer read is bounded and closes the file before allowing writer rotation.
- Build: Arduino ESP32 isolated core 3.2.0, `FlashSize=8M,PSRAM=opi,PartitionScheme=default_8MB`. Compile passed with 1,894,470 sketch bytes and 131,124 global RAM bytes. The 1,894,608-byte image fits the 3,342,336-byte OTA slot, leaving 1,447,728 bytes.
- `esptool image_info` recognized an ESP32-S3 app with a valid checksum and validation hash. Archived image SHA-256: `2813943F84B2EAB7C103473EC4715BCCC8FA4C3DC65F0AA41971A9A455F16AF4`.
- On-device OTA installation, touch scrolling, current `.part` viewing and continued CAN logging: pending owner verification.
