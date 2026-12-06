# v0.63.0 — Maintenance folder

Home now has a third page of four equal slots. Its first slot opens MAINTENANCE; the other three slots are empty. MAINTENANCE has records for A, B and C service, transmission, and differential. Open a record to enter its last service date, last service odometer and next due odometer. Dates use `DDMMYYYY`; odometers use whole kilometres. Enter `0` to clear a field.

The records are stored in the LCD's internal nonvolatile memory with a version, checksum and readback on save. They do not change the trip, tyre or ECM odometer totals. When a fresh ECM odometer is available, the folder shows the current whole kilometre and flags a reached due odometer.

The [Kenworth T659 handbook](https://www.kenworth.com.au/wp-content/uploads/2025/03/T659-T909-C509-Legacy-Drivers-Handbook-Sept-2023-Y53-1409.pdf) describes normal on-road A, B and C service intervals of 10,000, 20,000 and 40,000 km in an A–B–A–C cycle. It directs engine oil intervals to the engine manual and allows different schedules for demanding operation. The LCD leaves every due odometer blank until you enter the schedule you use for this truck. Transmission and differential due odometers are also entered separately.

On the 800×480 LCD, install while parked through CONNECTIONS → UPDATE → CHECK → hold INSTALL. After restart, go to Home page 3 → MAINTENANCE. Enter an actual service date and due odometer if you have them, then leave and reopen the folder to confirm the values persisted.
