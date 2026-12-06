# Waveshare 7-inch engine dashboard

## Service log upload (v0.64.0)

Each saved maintenance edit creates a fixed 96-byte SRV1 snapshot of all five entries on the SD worker. A one-time recovery snapshot includes the existing NVS values. Stable alternating NVS metadata preserves record identity across power loss; subsequent edits wait for SD catch-up. Existing NVS layout and saved website credential are retained. The background uploader sends pending records with exact device/sequence/CRC acknowledgements, retrying failures without idle service polling. Website service due and remaining distance use the entered due readings and latest uploaded odometer; More details displays all five entries. No service intervals are assumed. Hardware upload and touch/persistence verification await installation; see releases/v0.64.0/TEST_RECORD.md.

## Engine-hours upload (v0.62.0)

The ECM FEE5/SPN247 raw engine-hours count is requested every 10 seconds independently of the Engine page and is captured with each new kilometre event when no more than 20 seconds old. The raw count converts at 0.05 h/bit. Unavailable/stale data is recorded as unavailable, never fabricated as zero.

The original ODO1 log stays unchanged for lookup/history. A device-bound `/logs/telemetry-v1.bin` records new combined samples: 24-byte TEL1 header (magic, version, 32-byte record size, legacy ODO1 baseline index, eFuse ID), then 32-byte CRC records containing stream sequence, UTC, raw odometer, raw fuel, uptime, raw engine hours, original ODO1 index, and CRC32. The SD worker finishes a combined append before taking another odometer event. A crash-orphaned original event is recovered with hours unavailable.

The existing uploader finishes older ODO1 history through the legacy endpoint and uses `/api/telemetry/events` for new combined records. It retains ordered durable acknowledgement/retry and the existing saved credential. The website merges the new stream with its existing odometer history and updates Engine Hours with the sample's recorded time. There is no new idle Internet polling; engine hours on the website updates with kilometre records, including no kilometre record while stationary. Hardware delivery requires installation and a new odometer event.


Target: Waveshare ESP32-S3-Touch-LCD-7 (800×480, 8 MB flash), CAN connected to the 250 kbps engine backbone.

Current firmware version: **v0.64.0**. The 800×480 LCD retains its SD odometer and trip logs, CAN trip counters, and OTA updater. Engine Hours is selectable in the Engine parameter picker. Tyre and odometer logs upload through the configured website connection. See `releases/v0.59.0/TEST_RECORD.md` for build and on-device verification.

The detailed sections below document earlier 800×480 releases and may describe screens that have since changed. The current source and v0.56.0 release record take precedence for the present interface.

## Fuel correction from saved refills (v0.51.0)

Auto Fuel Correction reads `/logs/tripdata.bin` in bounded chunks on the SD worker. Each Refuel Trip reset is a same-level full-refill boundary. For a usable interval, the ECM fuel is the difference between the two full-refill raw totals; actual fuel is the final full fill plus any logged TOP UP entries between those boundaries. The factor is total actual millilitres divided by total ECM millilitres across valid intervals, rounded to five decimals. Skipping pump litres still saves a full-refill boundary but contributes no sample. The first saved boundary cannot produce an exact interval on its own.

The **TOP UP** button in Refuel Trip records a partial fill and its ECM odometer and fuel snapshot without resetting the trip. Enter the litres and tap LOG TOP UP twice to confirm. It is saved as a fixed 160-byte `tripdata.bin` record with trip index 3. A Refuel Trip reset still records only the litres from the final full fill; the scanner adds top-up entries when calculating the interval. A failed SD write keeps the pending top-up for retry after restart and blocks a trip reset until saved.

Turning auto correction on scans the file, including records saved while it was off. After a pumped full-refill trip has been saved and reset, a valid new factor is shown for **APPLY FACTOR** or **KEEP CURRENT**. The factor is unchanged if there is no complete usable interval, the SD scan fails, or the proposal is kept. The factor already occupies bytes 36–39 of every trip record as a little-endian integer in parts per million; it records the factor active when that record was saved. A trip that spans a manual factor change may have accumulated fuel under more than one factor. `GET /diag/fuel-auto` exposes the cached scan status without reading the SD card in the HTTP handler.

## SD odometer log

With an SD card mounted, `/logs/odometer-v1.bin` receives one 16-byte entry when the accepted ECM odometer moves into a new whole kilometre. This snapshots the same high-resolution ECM odometer and uncorrected total fuel shown in LIFETIME, without another fuel request. The trip fuel adjustment does not affect the log. A 16-byte header identifies version 1 and its record size. Every record contains four little-endian unsigned 32-bit values in order: UTC seconds (zero if time is unavailable), raw odometer in 0.005 km counts, raw total fuel in 0.001 L counts (`0xFFFFFFFF` if unavailable or stale), and uptime milliseconds. The first valid odometer reading after startup sets the baseline, so the LCD does not invent a record for kilometres travelled while it was off. The writer creates the file before the first kilometre entry, keeps it across reboots, and trims an incomplete final record before appending. Its one-time migration removes old odometer and drive CSV files and v0.43.0 segmented binary files from `/logs` in a low-priority task; it leaves `/images`, `/videos`, `/sync`, and other files alone.

`/logs/tyredata.bin` is the tyre activity journal. A 24-byte TYR1 header identifies the format and this LCD; each 400-byte little-endian record has a CRC32, NVS sequence, action, affected positions, time, current virtual kilometres, all 42 tyre-position states, and five life limits. NEW, MOVE, SWAP, DELETE and life-limit changes add one record after the NVS state is saved. A one-time snapshot records existing tyres on upgrade, and a recovery snapshot catches up after an interrupted append. No odometer-driven records are added. The LCD blocks a new tyre change while the SD journal is unavailable or a prior change awaits its SD write. STORAGE → LOGS shows the file, entry count, website sync state, and pending records. With that screen open and unlocked, `GET /diag/log/tyre-last` returns the latest 400-byte record on the LCD's local network. `python tools/decode_tyredata.py <tyredata.bin> --latest-full` validates a complete copied log.

Firmware v0.58.1 stops idle checkpoint polling and releases the uploader task before OTA HTTPS, then resumes it afterward. This preserves credentials and logs while recovering OTA heap; the display/CAN loop does not wait.

Firmware v0.58.0 also uploads every saved odometer-v1.bin record through the same HTTPS worker and credential. Original ODO1 bytes remain on SD; the wire envelope adds a 1-based file-position sequence and CRC. Up to 16 queued records catch up per request; newly saved records are sent on the next worker pass. The server checkpoint is verified against SD after boot or server data loss. The website retains the full odometer journal and refreshes the selected registration's odometer card every five seconds. No new pairing is required for an already configured LCD. Actual v0.58.0 delivery needs installation and hardware verification.

The v0.57.0 uploader sends the oldest unacknowledged tyre journal record directly to `https://gmt016.com`, with verified TLS and a device credential stored once in NVS. It waits for network time in its own low-priority task, refuses redirects, and retries from SD after outages. The server stores each record before acknowledging its device ID, sequence and CRC. The legacy local receiver address is migrated to the cloud destination using the existing credential; no further pairing is required. Actual delivery and LCD resource use must be checked after installation; see the release test record.

The byte layout for importers is specified in `releases/v0.43.1/BINARY_FORMAT.md`.
If the SD card is inserted after an update, tap STORAGE → RECHECK to mount it and start the one-time cleanup and logger.

From STORAGE, tap LOGS to see `odometer-v1.bin`, `tripdata.bin`, and `tyredata.bin` with cached status and counts. The tyre journal and odometer log exist as soon as the SD card mounts. The LCD does not scan their contents on this page. Entries remain fixed-size binary records for later import.

To download the log over the LCD's local Wi-Fi, run `python tools/download_odometer.py --host <LCD-IP> --output <output.bin>` on a computer on the same network. The tool reads `GET /diag/log/odometer?offset=N` in 512-byte chunks, validates the ODO1 header, and saves a snapshot of the file. The endpoint does not provide internet access or authentication; use it only on a trusted local network.

Home has two pages of four folders. Page 1 contains **Trip & Economy**, **Engine**, **Aftertreatment**, and **Diagnostics**. Page 2 contains **Connection**, **Tyre Management**, **Storage**, and **Settings**. Connection opens **Update** for OTA releases and **WiFi** for network setup. Trip & Economy has Refuel Trip, two Point to Point counters, and Lifetime; Engine has configurable live windows. Aftertreatment has NOx, DEF, and UDA status readings plus a UDA TOOLS button. UDA TOOLS contains a disconnected CONNECT control, dimmed CLICK TEST / AIR SOLENOID and DOSE SAMPLING cards that are disabled until the external tool connects, and the same live UDA STATUS card as Aftertreatment. Diagnostics displays faults, saved scan History, and a deliberate clear menu. The house icon returns to Home; nested pages show a back arrow. The crescent moon dims the backlight, and the next touch wakes it. CAN monitoring and trip accumulation continue regardless of the open screen, except during installation while flash is being written.

## Aftertreatment (v0.9.0)

The Aftertreatment screen shows three passive CAN readings. **NOx Outlet** uses PGN `F00F` / SPN 3226 in ppm. **DEF Requested** uses ECM `FFC4` source `00`; **UDA Estimated** uses dosing-unit `FFC3` source `3D`. Both rates are displayed in mL/min. The UDA value is an estimate over the preceding 200 ms, not a measured delivered-flow quantity. The screen shows values and freshness without protocol captions beneath the gauges. No dosing command is sent by this screen.

Values appear only for fresh, valid frames. An all-`FF` NOx field or out-of-range DEF rate displays `--` and UNAVAILABLE; a missing or old frame displays WAITING or STALE. NOx and the ECM requested rate are decoded while the folder is open; the UDA estimated rate is decoded on every screen for the trip DEF total. These broadcasts add no requests. Global trip fuel and speed requests continue on this screen.

## Trip DEF estimate (v0.10.0)

The footer places **TRIP** and **FUEL** on the left and **DEF** on the right. The DEF figure is the accumulated UDA estimate in litres, with three decimal places. The UDA sends PGN `FFC3` from source `3D` about every 200 ms. Its first four payload bytes form a little-endian rate at 0.01 mL/h per count. Each fresh, valid, positive report contributes `raw / 1,800,000,000` litres, representing the preceding 200 ms. Missing reports contribute nothing. It remains an estimate, not a measured delivered volume, and nonzero-rate accuracy has not yet been checked against a flow measurement.

From v0.11.0, holding the reset button in Trip & Economy for 1.5 seconds clears only trip distance and fuel used. Holding **HOLD DEF RESET** in the UDA estimated-rate card for 1.5 seconds clears only the DEF estimate. Both actions save the shared record immediately; neither resets the other counter. UDA-based DEF accumulation continues on every page. The saved record still migrates existing distance and fuel totals from the earlier format. The footer no longer shows CAN labels or a frame count; the communication stack still operates as before.

## Wireless Update (v0.8.3)

The first installation of v0.8.1 used the physical COM5 programming cable. v0.8.3 was installed from the LCD over Wi-Fi, without USB programming. On **Wireless Update**, tap **SET WI-FI** or **CHANGE WI-FI**, select a nearby 2.4 GHz network, and enter its password using the LCD keyboard. **ENTER NETWORK** lets you type an SSID manually even when scanning fails or the network is hidden. The network picker remains available when the old saved network is offline; it stops the old connection attempt and can retry a busy radio. The LCD stores replacement credentials only after a successful connection, so a wrong password leaves the previous saved settings intact. The Update screen shows connected, connecting, and offline state. **CHECK** reads the latest release. If it finds a newer compatible version, hold **INSTALL** to download and verify it before restart. The LCD does not install updates automatically.

From v0.10.1, INSTALL is available regardless of vehicle speed or engine state. The dashboard stops showing live data while the firmware is written and restarts after verification. An interrupted installation can leave the previous app running through the OTA rollback mechanism.

The release feed is pinned to `https://github.com/triss87/waveshare-engine-dashboard-firmware/releases/latest/download/manifest.json`. Release creation and the validated manifest format are documented in `ota/README.md`. The updater uses the inactive 0x330000-byte app partition, verifies a SHA-256 digest before activation, and retains the separate NVS trip/Engine/History settings. Wi-Fi connection, HTTPS manifest retrieval, and a complete wireless install with successful boot confirmation have been verified. Automatic rollback has not been fault-injected.

For the on-screen network-change steps and recovery behavior, see `WIFI_SETUP.md`.

## Diagnostics (v0.4.0 onward)

Diagnostics has five tabs: **Active** (DM1, `FECA`), **Inactive** (previously active DM2, `FECB`), **Emis** (emission-related previously MIL-on DM23, `FDB5`), **Permanent** (DM28, `FD80`), and **History** (LCD-saved scan snapshots). DM6 Pending (`FECF`) remains in a full scan and is counted in History. Entering Diagnostics, switching tabs, and changing module do not request a scan. **SCAN ALL** manually requests all five categories from Active or History; **REFRESH** manually requests the selected live category from the other tabs. The source selector cycles through known ECM/module addresses. Passive DM1 broadcasts may still update the Active list without an outbound request. Each live DTC row displays SPN, FMI, occurrence count, and a short catalog label where available. Multi-packet RTS/CTS/DT/EOM responses are reassembled; a timeout or refusal is shown rather than treating silence as zero faults. **CLEAR** opens the control menu; tapping an Active, Inactive, or Emis fault row preselects it for individual clearing. Saved History rows open a detail page and never select a clear target.

The protocol implementation is based on the actual COM4 read exchanges in [`LIVE_J1939_DTC_TEST_2026-11-02.md`](../../DTC_RESEARCH/LIVE_J1939_DTC_TEST_2026-11-02.md). The installed LCD confirmed ECM replies to its address `F8`, including the 34-byte DM2 and 30-byte DM23 multi-packet responses. The short SPN descriptions are catalog hints, not definitive Cummins fault-code mappings. Trip fuel and speed requests continue globally while Diagnostics is open; Engine-only reads remain gated to Engine. The source selector can display other modules when their diagnostic traffic is seen, but that path has not been tested with a second module. In v0.5.0 the user confirmed 0 Active and 8 DM2 previously active entries; v0.7.0 retains those reads and renames the DM2 tab INACTIVE.

Trip & Economy shows ECM source address `0x00`, PGN `0xFEF2`:

| Display | J1939 field | Payload bytes | Conversion |
| --- | --- | --- | --- |
| Fuel rate | SPN 183 | 1-2 | little-endian count × 0.05 L/h |
| Instantaneous economy | SPN 184 | 3-4 | little-endian count ÷ 512 km/L |
| Vehicle speed for trip economy | SPN 84, PGN FEF1 | 2-3 | little-endian count ÷ 256 km/h |

The third tile shows **resettable trip economy**. It integrates speed to obtain trip distance and fuel rate to obtain trip fuel, then displays `trip km ÷ trip L`. A 1.5-second hold on the Trip & Economy reset button clears trip distance and fuel used; the UDA card has a separate DEF-estimate reset. The totals are saved to nonvolatile storage about once per minute, and immediately on reset, so they survive an ordinary power cycle. This is a derived display value, not the ECM's SPN 185.

The second row shows **Driver Command** (SPN 512) and **Actual Torque** (SPN 513) from ECM PGN `F004` bytes 2 and 3. Each is `raw − 125` percent of the engine reference torque; they are not torque in N·m. Both go blank when the ECM stops sending fresh data. The two new cards do not affect the saved trip or DEF totals.

The top-right **Zzz** button switches the LCD backlight off. The display and CAN monitor keep running. Release the button, then touch anywhere on the screen to turn the backlight on again. The backlight is wired as an on/off output through the board's IO expander, so this unit does not offer intermediate brightness levels in the current hardware configuration.

## Engine live windows

Engine live windows were introduced and verified in `v0.3.0` and are retained in the current firmware.

The Engine folder starts with two windows: engine speed and oil pressure. Use **+ ADD** and **- REMOVE** to choose from zero to six windows. Tap any window to assign one of the parameters below. The layout is saved separately from trip totals and restored after power cycling. One window fills the available space; two use side-by-side cards; three or four use a 2×2 grid; five or six use a 3×2 grid. HOME leaves Engine and BACK returns from the parameter picker. DIM remains available in both views.

| Parameter | ECM PGN / SPN | Payload and conversion | Update policy |
| --- | --- | --- | --- |
| Engine speed | `F004` / 190 | bytes 4–5, count × 0.125 rpm | Passive broadcast |
| Coolant temperature | `FEEE` / 110 | byte 1 − 40 °C | Broadcast; request if stale, at most 1 Hz |
| Oil temperature | `FEEE` / 175 | bytes 3–4, count ÷ 32 − 273 °C | Broadcast; request if stale, at most 1 Hz |
| Oil pressure | `FEEF` / 100 | byte 4 × 4 kPa | Request if stale, at most 1 Hz |
| Fuel rail actual | `FEDB` / 157 | bytes 3–4, count × 10 ÷ 256 bar | Request if stale, at most 5 Hz |
| Fuel rail commanded | `FCFD` / 5313 | bytes 5–6, count × 10 ÷ 256 bar | Request if stale, at most 5 Hz |
| Fuel rate | `FEF2` / 183 | bytes 1–2, count × 0.05 L/h | Uses the global trip stream |
| Vehicle speed | `FEF1` / 84 | bytes 2–3, count ÷ 256 km/h | Uses the global trip stream |
| Boost pressure | `FEF6` / 102 | byte 2 × 2 kPa | Broadcast; request while selected, at most 5 Hz |
| Battery voltage | `FEF7` / 168 | bytes 5–6, count × 0.05 V | Broadcast; request if missing, at most 1 Hz |
| Intake air temperature | `FEF5` / 172 | byte 6 − 40 °C | Broadcast; request if missing, at most 1 Hz; `--` when unavailable |
| Charge air temperature | `FEF6` / 105 | byte 3 − 40 °C | Broadcast; request if missing, at most 1 Hz |
| Engine hours | `FEE5` / 247 | bytes 1–4, little-endian count × 0.05 h | On request while selected, at most once per 10 s; stale after 20 s |

Engine-specific values are decoded and their extra read requests are sent only while the Engine folder itself is open; the parameter picker pauses them. Engine Hours uses the on-request J1939 HOURS message. The archived truck captures `waveshare_COM4_2000000_20260929T121724Z.j1939.csv` and `waveshare_COM4_2000000_20260929T121825Z.j1939.csv` show ECM source 00 replying with 7,397.75 hours to `FEE5` requests; reception on the current engine-side LCD tap still needs confirmation. The four temperature, boost and voltage fields were observed as broadcasts in an archived truck capture, but the v0.12.0 LCD showed `--` for all four while older gauges and the data-link footer remained live. In v0.12.1 the LCD began requesting a selected new PGN when no complete frame had arrived for 2.5 seconds; the user confirmed all four choices then displayed plausible values. In v0.12.2 a selected Boost Pressure window requests its shared `FEF6` PGN every 200 ms even when frames are arriving, while Charge Air alone retains the 1 Hz missing-frame fallback. The display already redraws at 5 Hz; the ECM's actual reply rate still needs measurement. Duplicate windows for one PGN share a single request schedule. FEF1/FEF2 continue globally for trip accumulation on all screens. Invalid or stale data displays `--` rather than a numeric value. Charge Air uses the distinct manifold temperature SPN 105, rather than substituting for Intake Air. The new mappings and capture evidence are in `ENGINE_SIGNAL_EVIDENCE.md`; earlier mappings come from `ENGINE_BACKBONE_MONITORING_2026-11-01.md`, `tools/live_fuel_pressure_com4.py`, and `fuel_oil_live_COM4_20261027T213913Z.csv` in `DOSER_RESEARCH`.

The firmware starts in CAN listen-only mode. If it sees ECM traffic but no fresh `FEF2` or `FEF1` after three seconds, it switches to normal CAN mode and sends read-only J1939 Requests (`0x18EA00F8`, data `F2 FE 00` for fuel and `F1 FE 00` for speed). Fuel is requested up to 5 Hz and speed up to 2 Hz when needed. The existing COM4 monitor uses source address `F9`, so the dashboard uses `F8`. If `F8` is already present during the initial listen period, the dashboard stays passive. Live rate and instantaneous values go blank after 1.6 seconds without a valid `FEF2` frame; trip accumulation pauses if fuel or speed becomes stale. Version 0.7.0 retains DTC clear requests only after the dedicated confirmation hold; it does not send actuator or calibration commands.

The ECFG establishes that this ECM family implements the LFE/`FEF2` broadcast; SAE J1939-71 defines the byte fields and scale. The older ECM-reported SPN 185 value is still read for serial diagnostics but is no longer used for the third tile.

## RGB display drift investigation

On 2 November 2026 the user reported horizontal display glitches that disappear after RESET but persist across page changes. The `v0.3.1` candidate, which increased the RGB bounce buffer from 10 to 20 lines and reduced static-page full-frame transfers to 1 Hz, was flashed and hash-verified. The glitches returned after a while; they were significantly less visible on Home and more severe again on the 5 Hz Engine page. The unsuccessful `v0.3.1` image and report remain on branch `fix/rgb-drift-v0.3.1` and were not tagged as a release.

The installed ESP32 Arduino 3.3.10 SDK has 32-byte data-cache lines and PSRAM XIP disabled. [Espressif's LCD guidance](https://docs.espressif.com/projects/esp-faq/en/latest/software-framework/peripherals/lcd.html) says RGB bounce buffering needs 64-byte cache lines and recommends XIP when flash writes occur. The `v0.3.2` candidate copied only changed horizontal bands, reducing repeated six-window Engine transfer from roughly 3.8 MB/s to 0.6 MB/s while retaining 5 Hz live updates. It was flashed and hash-verified, and the user confirmed the layout and values initially, but the glitch returned within a minute on Home and Engine. This candidate also failed visual verification and remains documented in `DRAFT_V0.3.2.md` on its branch. The subsequent `v0.3.3` candidate used an isolated high-performance SDK; its short visual check passed, and the user continues to watch for a recurrence. That SDK and display code are retained in v0.3.4.

## Hardware and build

- Board: ESP32-S3-Touch-LCD-7. The connected ESP32-S3 reports 8 MB flash and 8 MB OPI PSRAM. Waveshare's current FAQ says to select 16 MB flash, but the connected unit's detected flash capacity is 8 MB, so this build uses 8 MB.
- COM5 is the CH343 UART programming/diagnostic port. Its serial log is 115200 baud.
- The board's onboard CAN transceiver is routed to GPIO20 TX and GPIO19 RX when CH422G EXIO5 is high.
- Use the board's 5 V power input. Set its selectable CAN termination according to the position of the tap on the vehicle bus.
- Compile with Arduino ESP32 core and FQBN `esp32:esp32:esp32s3:FlashSize=8M,PSRAM=opi,PartitionScheme=default_8MB`.
- Source: `FuelDashboard/FuelDashboard.ino` and `FuelDashboard/ota_update.cpp`; the Waveshare board configuration is in the same sketch directory.
- Vendored Waveshare display/IO libraries are under `vendor/libraries`. The `font5x7.h` font comes from Adafruit GFX and its BSD license is in `FuelDashboard/font_license.txt`.

Waveshare's board example: https://github.com/waveshareteam/ESP32-S3-Touch-LCD-7

Waveshare's CAN documentation: https://docs.waveshare.com/docs/ESP32/ESP32-S3/ESP32-S3-Touch-LCD-7/Arduino/Arduino-CAN-Demo

SAE J1939-71 reference: https://forge.codesys.com/forge/talk/CODESYS-V2/thread/e3add933b3/dbf2/attachment/SAEJ1939_71.pdf

## Flashing

Waveshare notes that this board may need manual bootloader entry: hold BOOT, tap RESET, wait a second, then release BOOT. The 8 MB compiled sketch and bootloader files are in `build8m/`. A successful upload should be followed by a normal reset. The serial log starts with `FuelDashboard starting`, then `CAN listen-only 250000`.

## Original version verification on 1 November 2026

The 8 MB image was written to COM5 and its hash verified. After a normal RESET, the user confirmed the dashboard is visible. COM5 serial output reported active CAN requests, ECM traffic, and fresh `FEF2` replies around 165 ms old. Observed examples: fuel rate 2.30-3.90 L/h, instantaneous economy 0.00 km/L while stationary, and ECM-reported average 2.07-2.08 km/L. This confirms live values are reaching the dashboard firmware on the connected backbone.

## DIM update on 1 November 2026

The top-right DIM button and touch-to-wake logic compiled successfully for the connected 8 MB board. The 431,280-byte app image was written at flash offset `0x10000` over COM5; esptool verified its hash. Only the app region was updated, preserving the stored trip data. The pre-DIM sketch is archived as `build8m/FuelDashboard.pre_dim.ino`.

After a normal RESET, COM5 logged `Backlight switch ready` and restored trip totals of 591.235 km and 406.511 L (1.45 km/L). The user confirmed on the unit that tapping DIM turned the backlight off and a subsequent touch brought it back on. COM5 later showed ECM traffic and fresh FEF2/FEF1 replies; the reported fuel rate was 0 L/h during this check.

## Home screen verification on 2 November 2026

The `v0.2.0` app image was flashed to COM5 at offset `0x10000`, and esptool verified the flash hash. After normal RESET, COM5 logged `FuelDashboard v0.2.0 starting`, board and touch initialization, and live FEF1/FEF2 replies. The user confirmed the Home screen displays all four folders. The serial log recorded opening Trip & Economy, Engine, Aftertreatment, and Diagnostics, then returning Home. It also recorded `Backlight off by DIM` and `Backlight on by touch`; the user confirmed the same off/wake behavior within Engine. The previously saved trip state loaded and continued accumulating fuel during this check.

## Engine live-window verification on 2 November 2026

The `v0.3.0` app image was flashed to COM5 at offset `0x10000`; esptool verified the flash hash. After a normal reset, COM5 logged `FuelDashboard v0.3.0 starting` and restored the two default Engine windows. The user confirmed live engine speed and oil pressure, then added a third window and selected live fuel rail actual pressure. Six windows fitted on the screen. After removing one and resetting, the user confirmed five windows and the third window's assignment persisted. The user then selected oil temperature, fuel rail commanded pressure, and coolant temperature; all six displayed plausible live values.

COM5 serial diagnostics showed `engine_requests` increasing on the Engine page, remaining at 295 for several seconds on the parameter picker, and remaining at 612 on Home while FEF1/FEF2 stayed fresh and trip fuel increased from 3.864 to 3.872 L. The user confirmed DIM/touch-to-wake and BACK worked on the parameter picker. The serial logs are retained locally under ignored `build8m/`; the verified app image, hash, and concise test record are archived in `releases/v0.3.0/`.

Version metadata and immutable app images are described in `VERSIONING.md`. Releases through `v0.7.0` have annotated tags. The superseded v0.8.0 test image is archived locally. The unflashed v0.6.0 candidate and unsuccessful display candidates remain separately documented.
