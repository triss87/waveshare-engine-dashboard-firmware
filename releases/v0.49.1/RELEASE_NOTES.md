# v0.49.1 — 800×480 LCD

Refuel Trip → SAVE + RESET → CURRENT ODO now always asks for actual pump litres. Enter the amount and choose SAVE & RESET, or choose SKIP & RESET. The amount is saved with that trip in `/logs/tripdata.bin` before the counters reset. The keypad accepts 0.001–10,000.000 L.

Auto Fuel Correction remains a separate setting. With it off, the entered amount is logged and the factor stays unchanged. With it on, a valid full-to-full ECM fuel interval shows a proposed factor for review. If there is no usable interval, the pump amount can still be logged and the factor stays unchanged. The first refill after enabling auto correction establishes its baseline.

The LCD holds the pump choice during SD write retries. If power is lost after the trip record is queued, the reset screen restores the saved pump amount and recalculates the pending factor proposal when the saved ECM reading permits it. ENTER START ODO is for backdating the new trip from an earlier log reading; it does not prompt for a pump amount because the archived trip ends at that earlier reading.

Install through UPDATE → CHECK → INSTALL when parked, keeping power connected until Home returns. On-device touch and archive verification remain pending.
