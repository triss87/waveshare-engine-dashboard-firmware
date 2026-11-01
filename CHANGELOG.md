# Changelog

Every released dashboard update receives a new version, a Git commit and tag, and an archived firmware image. Earlier work is recorded here as the initial baseline; it was not separately versioned at the time.

## 0.3.0 — 2026-11-02

- Added zero to six configurable Engine live windows with tap-to-select parameters.
- Added RPM, coolant temperature, oil temperature, oil pressure, actual and commanded fuel rail pressure, fuel rate, and vehicle speed.
- Saved Engine window count and assignments across power cycles.
- Gated Engine-specific parsing and read requests to the Engine page; trip FEF1/FEF2 remain active on every page.
- Preserved global DIM and touch-to-wake on the Engine page and parameter picker.
- Verified all six live windows, saved layout, Engine-only request gating, trip accumulation on Home, and DIM/touch-to-wake on the parameter picker on COM5.
- Updated the COM5 log-capture helper to leave DTR/RTS inactive so opening the serial port does not reset the LCD.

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
