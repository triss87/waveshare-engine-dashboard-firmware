# v0.40.0 for the 800×480 LCD

Full v0.40.0 dashboard port for the Waveshare ESP32-S3-Touch-LCD-7. It brings the newer trip, tyre management, aftertreatment, settings, storage, lock-screen, and CAN diagnostic features to the original display.

This app image is built for the original LCD's 8 MB flash and separate OTA feed. Its CAN selector and SD card code use that board's CH422G and SPI wiring. Existing trip, Engine layout, and scan-history records are preserved when their saved formats match. The new lock screen asks for a PIN setup on first use.

Install on the 800×480 LCD using UPDATE → CHECK → INSTALL, then keep power connected until Home returns. The port compiled and its image hash was verified; the on-device display, touch, CAN, and SD checks are pending this first installation.
