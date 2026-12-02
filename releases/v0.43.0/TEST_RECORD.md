# v0.43.0 verification for the 800×480 LCD

- Source review: the existing whole-kilometre trigger and LIFESPAN raw odometer/fuel snapshot are unchanged. Only SD serialization and the on-screen log decoder change.
- Source review: first-start migration removes only legacy `odometer-` and `drive-` CSV and `.part` files from `/logs` before the new logger starts. New binary files and other SD folders are preserved.
- Build: Arduino ESP32 isolated core 3.2.0, `FlashSize=8M,PSRAM=opi,PartitionScheme=default_8MB`. Compile passed with 1,895,218 sketch bytes and 129,748 global RAM bytes. The 1,895,360-byte image fits the 3,342,336-byte OTA slot, leaving 1,446,976 bytes.
- `esptool image-info` recognized an ESP32-S3 app with a valid checksum and validation hash. Archived image SHA-256: `0D3265AA065BC3036237F0B389B8D6BB73A1AC392CF80FDFC0E90FA1B1212A7F`.
- On-device OTA installation, legacy log removal, binary file creation after a whole-kilometre crossing, decoded entry values, flick scrolling, and continued CAN reception: pending.
