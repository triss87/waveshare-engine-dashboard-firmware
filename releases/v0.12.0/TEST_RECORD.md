# v0.12.0 test record — 5 November 2026

## Build and source checks

- Compiled for the 8 MB Waveshare ESP32-S3 target with the isolated Arduino ESP32 3.2.0 high-performance SDK. Sketch size: 1,320,850 bytes; global RAM: 87,564 bytes.
- Archived the 1,320,992-byte app image with SHA-256 `08D39F62BD882D8C3135CDE04EAE390A8803389A78EE3C0FA6F87E19A8829FFA`. `esptool image_info` reports a valid ESP32-S3 image checksum and validation hash.
- Verified the new PGNs, payload bytes, scaling, and intake-air unavailability against the archived truck capture, recorded in `ENGINE_SIGNAL_EVIDENCE.md`.
- Source inspection confirms existing Engine parameter indexes 1–8 are unchanged; new choices are 9–12. The three-column picker occupies y=104–360, above the footer. The Trip & Economy reset and shared Home/DIM touch rectangles are unchanged.

## Device checks pending

- No serial port is present in this workspace at packaging time. The new screen layout, touch selection, live values, and smaller icons require an on-device check after OTA installation.
- The Intake Air field was `FF` in all 45 archived `FEF5` frames, so a numeric reading cannot be verified from that capture.

## Scope

- No changes to Wi-Fi setup, OTA installation, diagnostic requests or fault clearing, trip accumulation, or DEF estimate accumulation.
