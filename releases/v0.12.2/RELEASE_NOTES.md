# Engine Dashboard v0.12.2

When Boost Pressure is selected in Engine, the LCD requests its `FEF6` PGN every 200 ms, allowing up to five readings per second on the existing 5 Hz Engine screen. When only Charge Air Temperature is selected, the previous 1 Hz missing-frame request policy remains. No boost requests run outside the Engine page or when Boost is unselected.

The Engine serial log reports cumulative `FEF6` requests and received frames to measure the ECM's actual response rate. Five requests per second do not guarantee five ECM replies or five distinct sensor values.

The user confirmed the v0.12.1 OTA release displayed plausible values for Boost, Battery, Intake Air, and Charge Air. The v0.12.0 Driver Command and Actual Torque cards and smaller house/Zzz icons were also confirmed working. This v0.12.2 cadence change awaits an on-device response check. Saved Engine choices, trip/DEF totals, Wi-Fi credentials, and scan history remain in separate settings storage.
