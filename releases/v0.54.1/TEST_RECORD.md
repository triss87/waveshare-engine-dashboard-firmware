# v0.54.1 verification for the 800×480 LCD

- Build: Arduino CLI compile passed for `esp32:esp32:esp32s3:FlashSize=8M,PSRAM=opi,PartitionScheme=default_8MB`; sketch 1,913,474 bytes and global RAM 96,308 bytes.
- Previous release: v0.54.0 was compiled and published; its on-device visual verification has not been reported.
- Source review: CONNECT and CLICK TEST use the same `drawCard3D` renderer and 370×132 geometry as the other cards. The connection dot is centred in CONNECT's free right area. The RGB565 half-opacity blend dims CLICK TEST and DOSE SAMPLING while disconnected, and their taps cannot run a command or enter DOSE SAMPLING. UDA STATUS live drawing and its detail route are unchanged. `git diff --check` passed.
- On-device installation, card styling, centred dot, disabled cards, UDA STATUS, Back/Home/DIM, and feedback verification: pending.
