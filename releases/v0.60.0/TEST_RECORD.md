# v0.60.0 verification for the 800×480 LCD

- Before release, the LCD at `192.168.1.132` reported v0.59.0 with CAN ready, ECM seen, SD mounted, paths ready, writer running, and zero dropped odometer records.
- Source review checked shared button geometry, Back hitbox, Update-page network pause, tyre NVS migration and move/swap/delete behavior, DEF SD append acknowledgement, reset retry after reboot, and bounded calibration scan.
- Arduino CLI build passed for `esp32:esp32:esp32s3:FlashSize=8M,PSRAM=opi,PartitionScheme=default_8MB` with the isolated core. Sketch uses 1,950,746 of 3,342,336 app-slot bytes and 100,764 global RAM bytes. App image size is 1,950,896 bytes, SHA-256 `63CDF1A01883DB6AC1884E42E33F42ADB58BB55B2F13B000D46F8A99E623243B`.
- On-device v0.60.0 installation, touch appearance, Update-page sync pause, fitted-odometer display, DEF keypad, DEF journal append/retry, and real full-refill calibration remain to be checked on the truck. No DEF refill was fabricated during verification.
