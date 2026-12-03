# v0.50.1 verification for the 800×480 LCD

- Before release: live `/diag` reported v0.50.0 with active CAN reception. Live `/diag/storage` reported the SD mounted, the logger running and zero log-write failures. The existing Wi-Fi routes exposed only the odometer binary; the PC did not have the LCD SD card mounted. These readings cannot establish the saved trip's exact values.
- Review: the new accessor checks trip-log readiness, takes the existing 20 ms card lock, opens only `/logs/tripdata.bin`, reads only its final 160-byte record, validates magic/ID/CRC, and closes before the HTTP handler sends it. The route requires an unlocked LCD on Storage → Logs.
- Build: Arduino CLI passed for the target FQBN with 1,906,186 sketch bytes and 93,924 global RAM bytes. The 1,906,336-byte app image fits the 3,342,336-byte OTA slot. SHA-256 is in `MANIFEST.md`.
- `git diff --check` passed. On-device installation and readback of the saved trip remain pending.
