# v0.47.0 verification for the 800×480 LCD

- Before change: the live LCD at `192.168.1.132` reported v0.46.0, SD mounted, CAN ready/running, recent received frames and fresh ECM traffic.
- Layout review: both Home pages and the Engine parameter picker use larger PREV/NEXT buttons with matching touch boxes. The 12 parameter choices end at y324, above the picker buttons at y340–460. Home tiles end at y355, above its navigation at y360–460.
- Source review: the shared footer and its divider are removed. The header dot uses CAN controller state plus the age of the last received frame, not ECM odometer or fuel freshness. The existing DEF accumulator and reset behavior are unchanged; the new gauge is labelled as an estimate and refreshed once per second.
- Build: Arduino CLI passed for the target FQBN with 1,894,574 sketch bytes and 93,268 global RAM bytes. The 1,894,720-byte app image fits the 3,342,336-byte OTA slot. SHA-256 is recorded in `MANIFEST.md`.
- Code formatting: `git diff --check` passed.
- On-device installation and touch verification: pending user installation. After updating, check both Home navigation pages, the Engine parameter picker's PREV/NEXT touch areas, the Aftertreatment DEF estimated total, and the CAN dot with and without bus traffic.
