# v0.46.0 verification for the 800×480 LCD

- Before change: the LCD reported v0.45.0 over Wi-Fi at `192.168.1.132` with its SD card mounted. The downloaded ODO1 binary log had 90 aligned records, including odometer and raw ECM fuel values.
- Source review: all three resettable counters offer the choice. An entered whole kilometre uses the matching recorded rollover; an entered three-decimal reading must match that row within 0.02 km. Missing SD/fuel, stale ECM totals, a later logged start, and save failures show an error without applying the requested reset. The current reset path preserves the existing refill prompt.
- Lookup: runs in the SD writer task, reads at most 5 MiB from the newest records backward in 1 KiB blocks, and releases the SD mutex between blocks. No change to the CAN polling or kilometre logging trigger.
- Persistence: the recalculated trip is saved with its start display hidden, then its start reading is saved, then the display is enabled. A power interruption mid-save can leave START ODO hidden; it cannot show a newly selected start paired with an older trip total.
- Example using two actual log records: 454089.085 km / 293131.343 L to 454090.015 km / 293131.781 L produces 0.930 km and 0.46056576 L at factor 1.05152.
- Build: Arduino CLI passed for the target FQBN with 1,894,634 sketch bytes and 93,260 global RAM bytes. The 1,894,784-byte app image fits the 3,342,336-byte OTA slot. SHA-256 is recorded in `MANIFEST.md`.
- Code formatting: `git diff --check` passed.
- On-device installation and touch verification: pending user installation. After updating, verify that holding RESET opens the choice, CURRENT ODO follows the existing reset/refill path, and an entered logged kilometre shows its review before applying. Do not apply a trip reset solely for this check unless desired.
