# v0.64.1 verification for the 800×480 LCD

- Before release, the LCD at `192.168.1.132` reported v0.64.0 with CAN ready and ECM seen.
- Source review checked the Sleep and Back button dimensions, moon and arrow visual sizes, and matching Sleep draw/touch bounds in the normal header and lock screen. Tyre pages retain their existing Select control in the Sleep position.
- Arduino CLI build passed for `esp32:esp32:esp32s3:FlashSize=8M,PSRAM=opi,PartitionScheme=default_8MB` with the isolated core. Sketch uses 1,963,862 of 3,342,336 app-slot bytes and 101,716 global RAM bytes. App image size is 1,964,000 bytes, SHA-256 `D1D08B4BC62648016B0FBF22B6666BB91BBE96B55750E8575DDAD761B32BB6F1`.
- On-device v0.64.1 button appearance, Sleep touch, and touch-to-wake remain to be checked after installation.
