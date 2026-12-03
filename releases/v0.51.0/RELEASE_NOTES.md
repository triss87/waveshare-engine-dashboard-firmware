# v0.51.0 — 800×480 LCD

Auto Fuel Correction now reads the saved `/logs/tripdata.bin` history. It uses the difference between two full-refill ECM total-fuel readings as the raw interval and compares that with the final full fill plus any logged top-ups. It combines valid intervals by total litres, so one short fill does not carry the same weight as a long interval. The first full refill in the file establishes a baseline and cannot produce a factor by itself.

Refuel Trip has a **TOP UP** button. Enter the litres and tap LOG TOP UP twice to confirm a partial fill with a live ECM odometer and fuel snapshot. The Refuel Trip keeps running. Its next full refill adds those top-ups to the actual fuel for that interval. TOP UP waits for fresh ECM totals; if its SD write is interrupted, the pending entry is retried and a full trip reset waits until it is saved.

When Auto Correction is enabled, the LCD scans the trip file, including records made while it was off. A proposed factor is offered after a new Refuel Trip full-fill amount and trip reset have been saved. **APPLY FACTOR** changes future accumulation; **KEEP CURRENT** leaves the existing factor. A skipped full-fill amount, incomplete history, invalid interval, or failed SD scan leaves the factor unchanged. The 5 MiB scan limit remains in force.

The factor active when each trip record is saved is already in its fixed 160-byte format at bytes 36–39 as a little-endian unsigned value in parts per million. This release keeps that field. The separate TOP UP records use trip index 3 and contain actual litres plus the ECM totals at the top-up.

Install through UPDATE → CHECK → INSTALL when parked, and keep the LCD powered until Home returns. Check that the SD card is mounted before using TOP UP or a trip reset. On-device verification of this version is pending.
