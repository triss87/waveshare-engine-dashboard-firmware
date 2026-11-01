# Changelog

Every released dashboard update receives a new version, a Git commit and tag, and an archived firmware image. Earlier work is recorded here as the initial baseline; it was not separately versioned at the time.

## 0.2.0 — 2026-11-02

- Added a Home screen with Trip & Economy, Engine, Aftertreatment, and Diagnostics folders.
- Moved the existing fuel and trip gauges into Trip & Economy.
- Added HOME navigation on each folder screen and a visible firmware version label.
- Kept DIM and touch-to-wake in the shared header across all screens.
- Kept CAN monitoring and trip accumulation active while navigating.

## 0.1.0 — 2026-11-02

Initial versioned release of the firmware flashed to the Waveshare ESP32-S3-Touch-LCD-7 on 2026-11-01.

- Live fuel rate and instantaneous economy from J1939 PGN FEF2.
- Resettable trip economy from integrated FEF1 vehicle speed and FEF2 fuel rate, stored across power cycles.
- Top-right DIM button that switches the backlight off; a subsequent touch wakes it.
- Listen-first CAN operation, followed by read-only FEF1/FEF2 requests when needed.
