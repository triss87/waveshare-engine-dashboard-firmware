# Versioning this dashboard

This folder is its own Git repository. The `VERSION` file, `CHANGELOG.md`, and annotated Git tag record each released state. `releases/vX.Y.Z/` preserves the exact app binary and its SHA-256 hash. Generated Arduino build directories and serial logs remain outside Git.

Use `0.MINOR.PATCH` while the navigation and screens are evolving. Increase MINOR when adding a screen or feature; increase PATCH for a correction to an existing feature. Never reuse a version or overwrite a release folder.

For each update:

1. Change the source and compile for `esp32:esp32:esp32s3:FlashSize=8M,PSRAM=opi,PartitionScheme=default_8MB`. Versions through `v0.3.2` used Arduino ESP32 core 3.3.10. The `v0.3.3` display-fix candidate and subsequent versions use the isolated core 3.2.0 with `esp32-3.2.0-h` SDK documented in `DRAFT_V0.3.3.md`; retain that SDK until a replacement is tested on the LCD.
2. Verify the built app on the board for any feature involving touch, LCD, or CAN. Record what was and was not verified in `README.md` or the release notes.
3. Increment `VERSION`, the firmware's `APP_VERSION`, and its visible version label together. Add a dated entry at the top of `CHANGELOG.md` describing the change.
4. Copy the tested `FuelDashboard.ino.bin` to a new `releases/vX.Y.Z/` folder and record its SHA-256 hash, size, board settings, and flash offset in a manifest. Preserve prior release folders.
5. Commit the source, version metadata, and release binary together; create an annotated `vX.Y.Z` tag on that commit.

The first baseline was `v0.1.0`. Earlier unversioned source snapshots remain in the ignored `build8m/` directory; they are not represented as invented Git releases. The `v0.3.1` and `v0.3.2` display candidates failed visual verification; `v0.3.3` remains a display-fix candidate under long-term observation. The CAN reconnect fix is the `v0.3.4` release and includes the v0.3.3 display changes.
