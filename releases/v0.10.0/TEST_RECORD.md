# v0.10.0 test record — 4 November 2026

## Build and source checks

- Compiled the same 8 MB Waveshare ESP32-S3 configuration and isolated Arduino ESP32 3.2.0 SDK as the running v0.9.1 app. Sketch size is 1,320,226 bytes and global RAM use is 87,508 bytes; the OTA slot allows 3,342,336 bytes.
- Archived the 1,320,368-byte app image with SHA-256 `436BB4B0B41DD347BA53747DBF504C7DD0D3E9D33EB7E2BD94E44B806E1F4EA9`.
- The UDA rate decoder uses PGN `FFC3`, source `3D`, bytes 1–4 little-endian at 0.01 mL/h per count. ECFG describes this as the UDA's estimated average over the preceding 200 ms. Each valid positive report contributes `raw / 1,800,000,000` litres; missed reports add nothing. See `../../AFTERTREATMENT_SIGNALS.md`.
- Source review and `git diff --check` passed. The new DEF total does not transmit a dosing request or alter the existing request schedule.
- `esptool image-info` recognized the archived file as an 8 MB ESP32-S3 app with valid checksum and validation hash.
- Published GitHub v0.10.0. The public latest manifest returned version `0.10.0`, size `1320368`, and SHA-256 `436bb4b0b41dd347ba53747dbf504c7dd0d3e9d33eb7e2bd94e44b806e1f4ea9`. Downloaded the public app asset separately; its size and SHA-256 matched the archive exactly.

## Device checks

- The running v0.9.1 LCD connected to a replacement Wi-Fi network and CHECK reached the release feed, as reported by the user before this build. This establishes the network path for installing v0.10.0.
- v0.10.0 OTA installation, on-screen layout, trip-record migration, and live nonzero UDA accumulation remain to be checked on the device.

## Limits

- Existing captured UDA rates are zero, so the nonzero-rate scaling and estimated volume have not yet been compared with a physical flow measurement. The counter is labelled `DEF EST` for this reason.
