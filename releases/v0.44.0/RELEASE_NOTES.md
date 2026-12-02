# v0.44.0 — 800×480 LCD

Trip & Economy now shows **START ODO** beneath FUEL on Trip Economy and both Point to Point cards. Each counter saves its own starting ECM odometer when the first accepted distance sample establishes the counter's new baseline after reset. The existing trip distance, fuel accumulation, names, reset controls, footer and Lifespan reading remain as before.

Trips created before this version have no stored starting odometer, so they show `--` until that particular counter is reset. A counter waiting for its first accepted ECM distance sample also shows `--`.

The separate server upload/retry design is recorded in `PLANNED_SERVER_SYNC.md`; this version does not upload data. Install on the original 800×480 Waveshare ESP32-S3-Touch-LCD-7 through UPDATE → CHECK → INSTALL when parked. This image is not for the 1024×600 7B.
