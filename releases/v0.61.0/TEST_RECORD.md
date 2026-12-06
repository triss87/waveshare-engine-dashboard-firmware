# v0.61.0 verification for the 800×480 LCD

- Before release, the LCD at `192.168.1.132` reported v0.60.0 with CAN ready and ECM seen.
- Source review checked the raw ECM odometer conversion, unrounded tyre travelled distance, exact recorded FITTED ODO priority, tyre distance continuity, 5-second live odometer check, and redraw when odometer freshness changes.
- Arduino CLI build passed for `esp32:esp32:esp32s3:FlashSize=8M,PSRAM=opi,PartitionScheme=default_8MB` with the isolated core. Sketch uses 1,951,158 of 3,342,336 app-slot bytes and 100,764 global RAM bytes. App image size is 1,951,296 bytes, SHA-256 `535C79EDB9069063EDBE998DE57421EF69846F2B01427EDFC63B617FBB78217F`.
- On-device v0.61.0 installation and tyre-folder visual comparison remain to be checked on the truck. No tyre records were changed during verification.
