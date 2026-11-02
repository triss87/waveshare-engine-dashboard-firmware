# Partial RGB updates — v0.3.2 candidate

The `v0.3.1` 20-line bounce-buffer candidate failed long-run visual verification: glitches returned, were milder on Home, and worsened on the 5 Hz Engine page. This new candidate avoids repeated full-frame RGB copies. Its source is on branch `fix/partial-rgb-updates-v0.3.2`; the last tagged release is still `v0.3.0`.

- Compiled on 2 November 2026 with Arduino ESP32 core 3.3.10 and `esp32:esp32:esp32s3:FlashSize=8M,PSRAM=opi,PartitionScheme=default_8MB`.
- App image: `drafts/v0.3.2/FuelDashboard.ino.bin`, 435,968 bytes, SHA-256 `AC1175ACFD8778E280B9172D4BE2D387E96E493B784CEC4C58E0C39A5F747FBA`.
- Flashed app-only to COM5 on 2 November 2026; esptool verified the written hash and reset the LCD. The user confirmed Home and six live Engine windows looked right initially, but reported that the glitch returned within a minute on both Home and Engine. This candidate **failed** long-run visual verification and must not be tagged.
- Full frame is copied once after page changes/layout edits. Subsequent Trip updates copy two value bands (58 and 45 rows). Engine updates copy a 40-row band for one/two large cards or two 30-row bands for three to six cards. The footer copies a 74-row band once per second. Home and empty folders have no other repeated transfer.
- Live Engine/Trip values still update at 5 Hz. CAN requests, trip integration, global DIM, and saved Engine assignments are unchanged. The RGB bounce buffer remains 20 lines.

## Hardware verification required

1. Flash only this app image to COM5 at `0x10000`, verify the written hash, and reset normally. Stored trip and Engine preferences should survive.
2. Confirm the `v0.3.2` label, Home layout, Engine six-window layout, live numbers, Trip & Economy values, DIM/touch-to-wake, and saved selections.
3. Leave the Engine page running long enough to exceed the previous failure time and several minute-spaced trip saves. The user must confirm whether the marks recur; the serial log cannot detect pixels.
4. Navigate Home and back to Engine. If the fault returns, record whether its severity still tracks the page update rate. Then investigate lower RGB pixel clock and an isolated high-performance PSRAM-XIP SDK build.

The unsuccessful `v0.3.1` and `v0.3.2` drafts remain available on their branches. The exact `v0.3.0` release image remains under `releases/v0.3.0/` for rollback. The next step is to address the SDK configuration: installed ESP32 3.3.10 has 32-byte cache lines and PSRAM XIP disabled, whereas Espressif's RGB bounce-buffer guidance calls for 64-byte lines and recommends XIP during flash writes.
