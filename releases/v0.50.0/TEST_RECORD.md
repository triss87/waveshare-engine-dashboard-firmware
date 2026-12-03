# v0.50.0 verification for the 800×480 LCD

- Before release: the live 800×480 LCD reported v0.49.1. Read-only diagnostics showed CAN reception active, the SD card mounted, the odometer logger running, and zero log-write failures. A bounded 512-byte odometer-log read succeeded. No trip reset or SD mutation was performed during diagnosis.
- Root cause: `loop()` passed a pre-touch `millis()` value to `pollTripArchive()` after `pollTouch()` created a newer `tripArchiveRequestedMs`. Unsigned subtraction wrapped and immediately triggered the 10-second slow-write branch.
- Review: the entered earlier odometer and logged ECM fuel are the archived trip end and next trip start. Refuel Trip now routes through the pump prompt before its historical archive. Recovery of an existing no-pump intent persists the amended record and permits only a same-ID pump-only revision. A historical lookup's UTC is used only when valid; an old pending record is not rewritten.
- Build: Arduino CLI passed for the target FQBN with 1,904,762 sketch bytes and 93,764 global RAM bytes. The 1,904,912-byte app image fits the 3,342,336-byte OTA slot. SHA-256 is in `MANIFEST.md`.
- `git diff --check` passed. On-device touch testing, the historical refill reset, and `tripdata.bin` readback remain pending until installation and a real reset.
