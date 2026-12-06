# v0.63.0 verification for the 800×480 LCD

- Before release, the LCD at `192.168.1.132` reported v0.62.0 with CAN ready and ECM seen.
- Source review checked three-page Home navigation, Maintenance record touch areas, Back and DIM routing, numeric and date keypad validation, fresh ECM odometer display, and separate CRC-checked NVS storage with save readback.
- Arduino CLI build passed for `esp32:esp32:esp32s3:FlashSize=8M,PSRAM=opi,PartitionScheme=default_8MB` with the isolated core. Sketch uses 1,959,790 of 3,342,336 app-slot bytes and 101,484 global RAM bytes. App image size is 1,959,936 bytes, SHA-256 `DCBA0A3BC401C48C70B4F029452C6C01CD9E746B2733E713F0681A72820D3087`.
- On-device v0.63.0 installation, touch layout and persistence after restart remain to be checked on the truck. No maintenance details were invented or saved during verification.
