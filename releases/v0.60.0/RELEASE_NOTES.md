# v0.60.0 — controls, fitted odometer, and DEF calibration

All outline buttons have a raised rim like the existing cards. The header Back control now has a left arrow and BACK label; its touch area is unchanged.

Opening CONNECTIONS → UPDATE first lets the website uploader finish its current request and stop. The Update folder appears only after that worker has stopped, and tyre/odometer uploads remain paused while the folder is open. Leaving it allows uploads to resume. OTA CHECK and INSTALL still use Wi-Fi.

NEW records the exact raw ECM odometer for each selected tyre and displays FITTED ODO to the right of life remaining. MOVE and SWAP carry this value with the tyre, while DELETE clears it. Existing tyre records are preserved but display `-- KM` because their original fitting odometer was never stored.

Aftertreatment has DEF REFILL and TOP UP buttons. DEF REFILL asks for the actual pumped litres or offers SKIP & RESET; it writes a 64-byte CRC-protected event to `/logs/defdata.bin` before resetting only the raw UDA-derived DEF interval. TOP UP asks for litres, writes an event, and leaves that interval running. STORAGE → LOGS shows the DEF file. Each event includes the ECM odometer, raw DEF estimate, actual pumped litres when entered, active factor, and time when available. A pending event retries with the same ID after SD or power interruption.

The ECM odometer must be live when saving a DEF event. If the key is off at the pump, turn it on and wait for the odometer display to say LIVE before tapping SAVE.

Settings → DEF CORRECTION has a manual factor keypad and optional Auto Correction. Auto scans at most 5 MiB of the DEF log. The first full refill establishes a tank-level baseline; later full refills can compare raw estimated DEF use against final pumped litres plus intervening top-ups. Skipped pump entries do not change the factor. A new proposal requires approval; the LCD never applies it silently. The displayed DEF estimated total uses the factor; the log retains uncorrected values.

DEF used is integrated from the UDA's broadcast estimated rate, not a measured DEF flow or an ECM cumulative DEF counter. Missing UDA frames can make a calibration interval unreliable. Check a few full-refill intervals before accepting a proposed factor.

When parked, install through CONNECTIONS → UPDATE → CHECK → hold INSTALL. Keep power connected until Home returns. Then check button appearance, Back, tyre FITTED ODO, the DEF file in STORAGE → LOGS, and website sync after leaving UPDATE. Enter actual DEF litres only for a real refill or top-up.
