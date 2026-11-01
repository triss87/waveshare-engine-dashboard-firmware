# Engine live windows — v0.3.0 draft

The source and app image compile successfully for the connected board model. This build has **not** been flashed or verified on the LCD because COM5 was absent when the build finished on 2 November 2026. The device still runs tagged release `v0.2.0` until the draft image is flashed. Do not tag `v0.3.0` as released before the hardware checks below.

The draft image is `drafts/v0.3.0/FuelDashboard.ino.bin`, SHA-256 `2F6DC31062DE622CC21EBDFAFB895B2CBC5AB4B930A6B6876FCFF7178D06A9E2`, flashed as an app-only image at `0x10000` after manually entering the ESP32-S3 bootloader on COM5. App-only flashing preserves trip and Engine-window preferences. The verified `v0.2.0` release image remains in `releases/v0.2.0/`.

## Hardware verification to finish the release

1. Confirm COM5 is the Waveshare CH343 programming port. Enter bootloader by holding BOOT, tapping RESET, waiting a second, then releasing BOOT. Flash the draft app at offset `0x10000` and verify its hash. Reset normally without BOOT.
2. Confirm the Home screen and global DIM/touch-to-wake still work. Open Engine. The initial layout should have RPM and oil-pressure windows; live values should agree with the truck and should show `--` when data is unavailable.
3. Add windows up to six, tap each to choose a different parameter, remove windows, and use BACK/HOME. Confirm selection and count survive a normal reset without resetting the trip totals.
4. Watch COM5 serial. `engine_requests` should increase for selected oil/rail PGNs while Engine is open, then stop increasing after leaving Engine or opening the picker. FEF1/FEF2 trip replies and trip accumulation should continue in every page.
5. Record the results in `README.md`, remove the pending status from `CHANGELOG.md`, archive the tested binary under `releases/v0.3.0/`, commit, and tag `v0.3.0`.

Selected-only parameter definitions and evidence are listed in `README.md`. Saved capture examples include 901 rpm from F004, 212 kPa oil pressure from FEEF, 100.062 °C oil temperature from FEEE, and about 498/500 bar actual/commanded rail pressure from FEDB/FCFD.
