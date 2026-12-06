# v0.64.0 verification — 7 December 2026

- Final sequential Arduino CLI compile passed: sketch 1,963,862 / 3,342,336 bytes; globals 101,716 bytes; app image 1964000 bytes.
- ESP image header, embedded version, app-slot fit and SHA-256 verified: 7D54ADC01BD6C1CBFF2181A4C9EE9F7347AFC211A65C3AED47CE918D54EBF39C.
- Website: 22 tests passed including durable service append, sparse initial sequence, duplicate/conflicting replay, partial-tail recovery, lost ACK, same-size corruption, strict leap-date validation, unset fields, overdue calculation, authenticated mapped registration and combined odometer integration. Existing tyre, telemetry and map checks pass.
- Source review covers stable metadata, SD worker isolation, edit back-pressure, CRC/device binding, retry and OTA pause inheritance.
- LCD reported installed v0.63.0 before publication. No real service values changed for testing. v0.64.0 hardware installation, service touch flow, reboot persistence and first actual upload are pending.
