# v0.41.1 verification for the 800×480 LCD

- Source review: the odometer CSV trigger uses the accepted high-definition ECM odometer. One kilometre is 200 raw counts; a row is queued only when the integer kilometre increases. The row snapshots the raw odometer and the current raw ECM total fuel counter used by LIFESPAN, with the same fuel availability check as the LIFESPAN screen.
- Source review: removed the one-second drive sample submission and its writer path. Existing `drive-*.csv` files on the card are left in place.
- Build: Arduino ESP32 isolated core 3.2.0, `FlashSize=8M,PSRAM=opi,PartitionScheme=default_8MB`. Compile passed with 1,886,674 sketch bytes and 91,636 global RAM bytes. The 1,886,816-byte image fits the 3,342,336-byte OTA slot, leaving 1,455,520 bytes.
- `esptool image_info` recognized an ESP32-S3 app with valid checksum and validation hash. Archived image SHA-256: `CFFE04C0B956AFE71781F6F5ECEB99268EE93383B5DAEE91620D0C615AF36D42`.
- On-device OTA installation, CAN rollover and SD row check: pending owner verification.
