# v0.8.0 test record — 3 November 2026

## Verified so far

- The 1,348,944-byte app image in this folder was copied from the final `build_v0.8.0` output. The copy has the same SHA-256: `B1A4263B694924D668E1714D4D1AC4B0F8C3E3FE3EEFB65FFAC83F84E0B477F6`.
- The app-only image was written to the connected LCD on COM5 at offset `0x10000` and esptool verified the flashed hash.
- After a normal reset, the user confirmed that the new UPDATE tile is visible on Home. An eight-second COM5 serial capture showed the dashboard loop running and saved trip totals restored to 717.607 km and 455.775 L; the CAN branch was disconnected during this check, so live gauges were not verified then.

## Superseded before release

- The user requested Wi-Fi selection and password entry directly on the LCD instead of the phone-based setup in this build. v0.8.0 was not published to GitHub. Its exact binary and source files are retained here for provenance.
- The Wireless Update page, global DIM on that page, temporary Wi-Fi setup, HTTPS release check, download integrity, restart, and rollback were not live-tested in this candidate.

This file records only observed results. Update it after the corresponding hardware checks; no DTC clear command is part of this OTA update test.
