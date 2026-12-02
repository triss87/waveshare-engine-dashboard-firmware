# v0.44.0 verification for the 800×480 LCD

- Source review: preserve the existing accepted ECM distance increment and per-counter reset skip logic. Persist a separate start odometer for each of the three resettable trip counters, without changing the size of the existing trip snapshot or inventing values for older trips.
- Build: Arduino CLI passed with 1,886,634 sketch bytes and 91,572 global RAM bytes. The 1,886,784-byte app image fits the 3,342,336-byte OTA slot.
- Image validation: `esptool image-info` identified a valid ESP32-S3, 8 MB DIO image with valid checksum and hash. The built image contains `0.44.0` and `START ODO`; SHA-256 is recorded in `MANIFEST.md`.
- Persistence review: reset writes the zeroed counter, existing skip flag, and pending start flag in the same trip snapshot. The first accepted odometer change consumes the existing skip and saves the start raw separately. If that separate write fails, trip accumulation resumes after the single skip and START ODO remains unavailable. Legacy trips and starts inconsistent with the current counter are hidden.
- On-device Trip & Economy layout and per-counter reset check: pending.
