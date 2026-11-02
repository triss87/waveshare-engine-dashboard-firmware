# v0.7.0 test record — 2 November 2026

## Verified on the connected Waveshare LCD

- The 477,328-byte app image was written to the ESP32-S3 on COM5 at offset `0x10000`; esptool verified the written hash.
- The user saw the v0.7.0 label, the requested ACTIVE / INACTIVE / EMIS / PERMANENT / HISTORY tabs, and AUTO OFF.
- The user opened saved HISTORY, saw a scan with category counts, and opened its DTC detail page.
- The user switched AUTO ON and OFF. COM5 recorded two complete automatic five-category scans from ECM source `00`, each returning DM1 0, DM2 8, DM6 0, DM23 7, and DM28 0 entries. Fuel and speed read requests continued on Diagnostics.
- DIM turned the backlight off and touch restored it on the saved History detail page. After a normal RESET, the saved scan remained available.

## Explicitly untested

- We did not operate the CLEAR menu's confirmation hold. No DM3, DM11, or DM22 clear frame was transmitted by this work, and we did not erase a DTC.
- Acceptance of source address `F8` for clearing by the connected ECM, its DM22 support, and the actual effects of DM3/DM11 remain unknown. The user reserved live clear tests for themselves.
- Long-term RGB display artifact behavior and second-module clear behavior were not evaluated here.

The local serial captures are `C:\Users\triss\Documents\waveshare_sdk_copy\v0.7.0_startup.log`, `v0.7.0_ui_check.log`, `v0.7.0_scan_history.log`, and `v0.7.0_auto_toggle.log`. They contain read-only CAN diagnostics and no clear command.
