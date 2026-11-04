# v0.10.2 test record — 4 November 2026

## Build and source checks

- Compiled for the 8 MB Waveshare ESP32-S3 configuration with the isolated Arduino ESP32 3.2.0 SDK. Sketch size is 1,319,418 bytes and global RAM use is 87,500 bytes.
- Archived the 1,319,568-byte app image with SHA-256 `554B425B80A2C867E8EBABEF73C995DEF5B027292305AAE90CDB9D5F0C3815F3`.
- The only remaining `beginDiagSweep()` invocation is inside the Diagnostics SCAN ALL touch branch. The only direct category `queueDiagRequest()` invocation outside sweep execution is inside the REFRESH touch branch. No page-entry, tab-change, source-change, or periodic timer path requests a scan.
- The manual full-sweep state machine and saved History logic remain; passive DM1 reception remains allowed without an outbound request.
- Source inspection confirmed the requested Engine, NOx, and Update labels, and that the AUTO button and its touch action are absent.

## Device checks

- Pending OTA installation and on-screen verification on the connected LCD.

## Limits

- Passive broadcast DM1 may populate Active before a manual scan. It is a received message, not an LCD-initiated diagnostic request.
- The selected-module DTC clear feature is unchanged and was not exercised as part of this update.
