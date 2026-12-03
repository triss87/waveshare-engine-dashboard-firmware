# v0.50.0 — 800×480 LCD

Fixes the false `SD LOG SLOW - RETRY RESET` message. A trip archive queued during a touch was checked against an earlier timestamp from the same loop, making a new SD write appear overdue immediately. The LCD now checks against a fresh time and continues waiting while the SD worker is actually writing.

For Refuel Trip with **ENTER START ODO**, the selected logged odometer and ECM fuel reading are the boundary: the old trip ends there and the new trip begins there. The LCD now asks for actual pumped litres, with a skip option, before archiving and resetting. The old trip record receives the pump amount. The new trip retains distance and fuel accumulated since that earlier reading. For a newly selected historical boundary, the archive end time comes from that odometer-log row when a valid UTC time was recorded.

An already pending v0.49.1 historical archive can be completed with pump litres. If its original no-pump record was written, the LCD appends a CRC-checked pump revision with the same trip ID; the newest record for that ID is authoritative. Storage → Logs now labels its physical count `RECORD ENTRIES` because that recovery can create two entries for one trip. Existing archived fields other than pump litres stay unchanged during this recovery.

Install through UPDATE → CHECK → INSTALL when parked, keeping power connected until Home returns. Leave the current Refuel Trip pending until this version is installed. Then reopen Refuel Trip → SAVE + RESET, review the earlier odometer, enter pumped litres (or skip), and finish the reset. On-device touch and trip-record verification remain pending.
