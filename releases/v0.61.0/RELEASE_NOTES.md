# v0.61.0 — calculated fit odometer for older tyres

In an individual tyre folder, an active tyre without an exact fitted odometer now shows `CALC FIT ODO`: the current raw ECM odometer minus that tyre's unrounded travelled distance. The value appears only while the ECM odometer is live and the tyre distance record passes its continuity check. If the reading is unavailable, the folder shows a reason instead of inventing a value.

Tyres added with NEW since v0.60.0 retain their exact recorded `FITTED ODO`. This release does not change tyre records or distance accumulation.

`CALC FIT ODO` is an estimate for older records. An earlier ECM odometer reset or replacement can make it inaccurate even if live readings are now available.

On the 800×480 LCD, install through CONNECTIONS → UPDATE → CHECK → hold INSTALL while parked. After restart, open an older active tyre folder and compare `CALC FIT ODO` with LIFETIME odometer minus that tyre's travelled distance. A tyre added since v0.60.0 should still show `FITTED ODO`.
