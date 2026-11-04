# v0.10.1 test record — 4 November 2026

## Build and source checks

- Compiled for the 8 MB Waveshare ESP32-S3 configuration with the isolated Arduino ESP32 3.2.0 SDK. Sketch size is 1,319,974 bytes and global RAM use is 87,508 bytes.
- Archived the 1,320,112-byte app image with SHA-256 `B3F4355DF7B6C190E263BA2F933B50784BF024B7A619330B79BA330361B879A3`.
- Verified the touch driver treats an already installed GPIO ISR service as expected, preserving its GPIO 4 touch handler. The app now installs that service before `board->begin()`.
- Source inspection confirmed the three PGN/source captions are absent from the Aftertreatment drawing code, and INSTALL has no speed or engine-state gate. A two-second hold remains.
- The public `releases/latest/download/manifest.json` returned v0.10.1, the archived size and SHA-256, and a versioned firmware URL. A separate public download of the app image matched the archive's 1,320,112 bytes and SHA-256 exactly.

## Device checks

- The LCD running v0.10.0 accepted CHECK and the two-second INSTALL hold. COM5 logged the v0.10.1 download, `OTA: installed v0.10.1; restarting`, the v0.10.1 startup, `Board begin success`, and `OTA: boot health confirmation: ESP_OK`. The user confirmed Home showed v0.10.1.
- The user opened Aftertreatment and confirmed that all three PGN/source captions were gone while the readings remained. UPDATE showed `DISPLAY RESTARTS AFTER INSTALL` without a parked or engine-off restriction.
- Two additional normal RESET actions both returned to Home. COM5 logged two further v0.10.1 startups and board initialization successes, without an `ipc1` stack-canary error. Saved trip distance, fuel, and estimated DEF totals loaded after OTA.
- The removal of the truck-state gate was checked in source and UI. An installation while moving or with the engine running was not separately exercised.

## Root-cause evidence and limits

- The exact archived v0.10.0 image failed after OTA and after direct USB flash. Its serial log showed repeated `Stack canary watchpoint triggered (ipc1)` during `board->begin()`, immediately after GT911 touch initialization began. It eventually booted and ran, showing an intermittent startup failure.
- The v0.9.1 image also logged the GT911 address warning but continued successfully. That warning alone is not the crash.
- The GPIO ISR preinstall follows a documented ESP32-S3 Arduino workaround for the same `ipc1` failure path. One OTA boot and two manual resets passed on this unit. An intermittent issue still warrants observation over more cold starts.
- The DEF volume remains an estimate; nonzero-rate accuracy has not been checked against measured flow.
