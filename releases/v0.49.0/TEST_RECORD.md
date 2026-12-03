# v0.49.0 verification for the 800×480 LCD

- Before change: the live LCD at `192.168.1.132` reported v0.48.0 with its CAN controller running and receiving frames; this was a read-only check.
- Build: Arduino CLI passed for the target FQBN with 1,902,686 sketch bytes and 93,740 global RAM bytes. The 1,902,832-byte app image fits the 3,342,336-byte OTA slot. SHA-256 is in `MANIFEST.md`.
- Code review: all three resettable cards archive through the existing SD worker; the reset waits for a flushed and verified record. A stable NVS intent and reset epoch support retry after a power cut. Current reset carries accepted CAN increments received during the SD write; Point to Point locations clear in the trip snapshot, while Refuel locations are cleared in a separate checked NVS write. Lifespan and DEF reset paths were left independent.
- File format: `/logs/tripdata.bin` has a 16-byte `TRP1` header and fixed 160-byte CRC32 records. Startup validates only the header and final record and does not scan the directory or whole file. A complete damaged tail blocks new trip archives without blocking odometer logging.
- `git diff --check` passed. On-device installation, touch testing, and a real reset/archive readback remain pending.
