# v0.9.0 test record — 3 November 2026

## Verified before publication

- Compiled for the 8 MB Waveshare ESP32-S3 using the same isolated high-performance Arduino ESP32 3.2.0 SDK, partition scheme, and OTA backend as the installed v0.8.3 release.
- The app image is 1,318,928 bytes with SHA-256 `343C98817A910702F0F1C88B839CA6C2EFA9B41618D8E28A2A48C9E9D1B98EB4`; it is below the 3,342,336-byte OTA app-slot maximum.
- Compared the NOx decoder with a recorded CAN frame `0x18F00F52 32214CE005BFFFFF`: bytes 1–2 decode to 224.9 ppm. The DEF rate scaling was traced through the ECM packer and ECFG; the UDA estimate semantics were traced through the ECM receive handler and calibration definition. See `../../AFTERTREATMENT_SIGNALS.md`.
- `git diff --check` passed. The screen remains passive: no new CAN transmission path was added.
- The published `latest/download/manifest.json` returned v0.9.0. A public download of `FuelDashboard.ino.bin` was 1,318,928 bytes with SHA-256 `343C98817A910702F0F1C88B839CA6C2EFA9B41618D8E28A2A48C9E9D1B98EB4`, matching the archived image.

## Hardware and OTA checks

- The user's 4 November photo of the LCD Update page shows `INSTALLED V0.9.0`, confirming that the v0.9.0 app is running on the board. The programming port was not connected, so the install transport and boot log were not independently observed in this session.
- The same photo shows `Wi-Fi scan could not start` while changing away from an unavailable saved network. This is a separate Wi-Fi setup defect addressed in the next patch version.

## Limits

- The captured FFC4/FFC3 dosing rates were zero. Nonzero live DEF rates and the new gauge rendering have not yet been verified on the LCD.
- The UDA rate is an estimate, not measured delivered quantity. NOx sensor status fields beyond the ppm raw-value marker have not been decoded.
