# v0.49.1 verification for the 800×480 LCD

- Before release: the live LCD at `192.168.1.132` reported v0.49.0, CAN reception was active, and the SD card and odometer logger were mounted and running; read-only diagnostic checks.
- Build: Arduino CLI passed for the target FQBN with 1,903,378 sketch bytes and 93,756 global RAM bytes. The 1,903,520-byte image fits the 3,342,336-byte OTA slot. SHA-256 is in `MANIFEST.md`.
- Code review: CURRENT ODO Refuel Trip reset always opens the Enter/Skip prompt. Entered pump litres are accepted separately from calibration preview, then carried into the existing trip archive record. Auto calibration is applied only after a valid proposal. A failed SD write keeps the pump choice fixed in the pending archive intent, and a reboot can recover a proposal from the saved ECM snapshot.
- `git diff --check` passed. On-device touch testing and `tripdata.bin` record readback remain pending until installation and a real refuel reset.
