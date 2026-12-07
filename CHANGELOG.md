# Changelog

Every released dashboard update receives a new version, a Git commit and tag, and an archived firmware image. Earlier work is recorded here as the initial baseline; it was not separately versioned at the time.

## 0.64.1 — 2026-12-07

- Resize the Sleep button to match the 118×70 Back button, keeping it aligned to the right edge of the header on every page, including the lock screen. Scale the moon down to the Back arrow's visual size and align its touch area with the smaller button.

## 0.64.0 — 2026-12-07

- Add a device-bound servicedata.bin activity journal with fixed 96-byte CRC snapshots covering A, B, C, transmission and differential records. Save alternating verified log metadata before each NVS state commit so a snapshot retains the same identity across power loss or SD recovery; retain the existing maintenance NVS record layout.
- Capture the existing records once at startup/recovery and append only for changed service details. Hold subsequent edits until the previous state has reached the SD journal. SD and HTTPS work run in background tasks; the main display/CAN loop does not wait for them.
- Send service snapshots through the existing HTTPS connection and credential with exact durable acknowledgements and ordered retry. No new pairing or idle Internet polling is required. The website uses the earliest entered due odometer and the latest received odometer, with all five records under More details.

## 0.63.0 — 2026-12-07

- Add a third four-slot Home page with a Maintenance folder. Its A, B, C, transmission and differential records each allow a last service date, last service odometer and next due odometer to be entered on the LCD.
- Save service records in a separate versioned, CRC-checked NVS record. Dates use DDMMYYYY keypad entry with calendar validation; whole-kilometre odometer entries and 0-to-clear are supported. Show live ECM odometer and due status when fresh, without changing trip or tyre counters or assuming a service interval.

## 0.62.0 — 2026-12-06

- Request/decode ECM engine hours in the background at the existing 10-second request rate, independent of the visible Engine gauge. Capture the exact SPN 247 raw count with each kilometre event; readings older than 20 seconds are unavailable, not zero.
- Add a device-bound TEL1 journal with fixed 32-byte CRC records combining odometer, fuel, UTC, uptime, engine hours and original ODO1 index. Keep the existing ODO1/trip/tyre/DEF formats intact. Recover a crash-orphaned odometer event with engine hours explicitly unavailable.
- Upload combined records using the saved HTTPS credential and exact durable acknowledgements. The legacy odometer stream finishes its older history; new kilometre readings use the combined stream. No idle upload polling or new pairing is required.

## 0.61.0 — 2026-12-06

- In individual tyre folders, calculate an estimated fitting odometer for older active tyre records that lack an exact NEW snapshot: current live ECM odometer minus that tyre's unrounded travelled distance. Label it CALC FIT ODO so it cannot be mistaken for a captured reading.
- Show the estimate only with a fresh validated ECM odometer and trustworthy tyre distance continuity. Refresh the folder when odometer freshness changes. Exact stored FITTED ODO readings for newer tyres retain priority and no tyre records are rewritten.

## 0.60.0 — 2026-12-06

- Give the shared touch buttons a raised rim and replace the small Back glyph with a clear left arrow and BACK label without changing touch targets.
- Stop the website upload worker before opening CONNECTIONS → UPDATE, keep it paused for the entire folder visit, then resume on exit. OTA traffic remains available.
- Record the exact raw ECM odometer when NEW fits a tyre. Preserve that reading through MOVE and SWAP, clear it on DELETE, and show FITTED ODO beside life remaining. Existing tyre records migrate without inventing an earlier fit reading.
- Add separate DEF FULL REFILL and TOP UP actions, actual-litres keypad entry, a fixed 64-byte CRC journal `/logs/defdata.bin`, and optional reviewed DEF auto correction in Settings. A full refill commits its SD event before resetting the raw UDA-derived interval; a top-up keeps the interval running. Auto calibration uses same-level full refill intervals and includes intervening top-ups, with a 5 MiB scan limit.

## 0.59.0 — 2026-12-06

- Add ENGINE HOURS to the Engine parameter picker without changing existing saved window assignments. Decode ECM source 00 PGN `FEE5` SPN 247 as a four-byte little-endian count at 0.05 hours per bit.
- Request the on-demand PGN only while Engine Hours is selected and the Engine page is open, at most once every 10 seconds. Invalid or stale replies show `--`.
- Two archived truck CAN captures show ECM replies of 7,397.75 hours to J1939 requests. The current engine-side LCD tap and new gauge still require an on-device check.

## 0.58.1 — 2026-12-06

- Pause the log uploader in the OTA worker before TLS, stop new uploader requests and release its 16 KiB task stack. Resume automatically after an update check or failure, preserving NVS credentials, cursors and SD logs. The CAN/display loop does not wait for the pause.
- Stop idle checkpoint polling. Tyre uploads/checkpoints run only when SD has unacknowledged activity; odometer checks stop after catch-up until another record is saved.
- Address the observed v0.57.0 HTTPS update failure where minimum internal heap reached 268 bytes. Retain all v0.58.0 odometer upload behavior; actual resource and update checks require hardware verification.

## 0.58.0 — 2026-12-06

- Upload every saved ODO1 odometer record through the existing verified HTTPS worker and device credential. Wrap its original 16 bytes with a file-position sequence and CRC without rewriting the SD log.
- Backfill history in batches of up to 16, accept only exact durable acknowledgements, and verify the server checkpoint against SD after reboot or server data loss. Conflicting SD history stops odometer upload rather than overwriting server records.
- Store the complete odometer history separately from tyre activity. The website odometer card refreshes from the latest record for the selected registration.

## 0.57.0 — 2026-12-06

- Send the existing tyre activity journal directly to https://gmt016.com using certificate and hostname verification with the ESP trust bundle. Device credentials remain in NVS, never in public firmware or browser files.
- Keep ordered background upload, exact durable acknowledgements, retry after outages, and checkpoint replay. Synchronize network time in the low-priority worker before TLS; never block the display or CAN loop. Refuse redirects so device credentials cannot be forwarded to another host.
- Retain private-LAN HTTP origins for local tests. One-time configuration is required; subsequent tyre changes upload automatically while Wi-Fi and the server are reachable.

## 0.56.0 — 2026-12-06

- Add ordered upload of the SD tyre journal to the selected local Truck Website receiver. A low-priority worker sends one validated TYR1 record at a time, accepts only an exact device/sequence/CRC acknowledgement, and retries the oldest unacknowledged record after Wi-Fi, server, or power interruptions. A server checkpoint can trigger replay after server data loss.
- Keep the private-LAN server URL and device token in NVS, unset by default. CONNECTIONS → TYRE WEBSITE SETUP shows the device ID and a one-use, two-minute pairing code required to configure the connection from a PC. STORAGE → LOGS shows sync state and pending record count.
- This version sends only to a configured private IPv4 HTTP server on the truck's Wi-Fi. The local Truck Website has a matching durable receiver and live tyre page; public HTTPS hosting and private website sign-in remain unconfigured.

## 0.55.0 — 2026-12-04

- Reduce Home PREV/NEXT buttons by 10% with matching touch areas, replace Zzz with a crescent sleep icon, and rename the Trip & Economy LIFESPAN card to LIFETIME without changing its counters.
- Add `/logs/tyredata.bin`, a fixed 400-byte, CRC-checked post-change snapshot journal for confirmed NEW, MOVE, SWAP, DELETE and tyre-life limit changes. The existing low-priority SD worker appends it only for tyre activity, plus a one-time/recovery snapshot when NVS is ahead of the log.
- Guard tyre changes until the SD journal is ready and caught up, retain one pending record across retries, and identify this LCD in the log header to reject a foreign card. Show the file and record count in STORAGE → LOGS, and provide a bounded latest-record diagnostic read.
- Website push remains pending selection and configuration of a server ingest endpoint and device authentication; this release does not claim cloud delivery.

## 0.54.1 — 2026-12-03

- Use the same 3D card treatment for CONNECT and CLICK TEST as the other UDA TOOLS cards, and centre the large connection dot in the open area of CONNECT.
- Dim and disable CLICK TEST and DOSE SAMPLING while the external UDA tool is disconnected. Keep UDA STATUS available for live viewing.

## 0.54.0 — 2026-12-03

- Match the four UDA TOOLS cards to the Aftertreatment card dimensions. Show the same live UDA STATUS card in both places, with the same tap route to its detail page.
- Make CONNECT an in-place control with a large red/green connection indicator and CONNECT/CONNECTED label. It remains disconnected until the future tool supplies a verified connection; tapping it now does not claim success.
- Make CLICK TEST an in-place button with AIR SOLENOID beneath it in smaller text. Rename DOSER SAMPLING to DOSE SAMPLING and keep that card as the placeholder folder. No solenoid or dosing command is sent.

## 0.53.0 — 2026-12-03

- Make Aftertreatment's UDA TOOLS button open its own folder rather than the UDA STATUS detail.
- Add four cards in UDA TOOLS: CONNECT, CLICK AIR SOLENOID, DOSER SAMPLING, and UDA STATUS. The first three open empty placeholder folders; UDA STATUS opens the existing live status detail.
- Preserve the Aftertreatment UDA STATUS card and route Back through the folder that opened each page. No solenoid, dosing, or other actuator commands are added.

## 0.52.1 — 2026-12-03

- Give interactive controls the rounded outline style used by the Home PREV/NEXT buttons while retaining their labels, sizes, and touch areas.
- Round card corners throughout the interface and remove decorative colour tabs from card edges. The unit group bars in Tyre Management remain as navigation labels.
- Use bright pure green (`#00FF00`) and red (`#FF0000`) for the CAN and SD indicator centres. The LCD uses RGB565 without an alpha channel.

## 0.52.0 — 2026-12-03

- Stop writing Point to Point 2 resets to `tripdata.bin`. Refuel Trip and Point to Point 1 keep their trip records. Current and entered-odometer resets still preserve their counters, location clearing, and restart recovery.
- Give the Tyre Management PREV/NEXT buttons the same rounded outline shape as the Home pager while retaining their size and touch areas.
- Add a UDA TOOLS button beside a narrower DEF ESTIMATED USED card in Aftertreatment. The DEF value stays in its current position; the new button opens the UDA detail screen.
- Replace the Home page 2 UPDATE card with CONNECTION. Its CONNECTIONS folder has UPDATE and WIFI cards for their respective update and network setup screens, with nested back navigation.

## 0.51.1 — 2026-12-03

- Show SD mount state as a second green/red dot beside the CAN traffic dot. The two dots refresh when their states change and remain hidden while selecting tyres.
- Replace numeric page labels with centered pagination dots on Home, Engine parameter selection, and the Tyre Management overview. The active page dot is larger; PREV/NEXT controls keep their existing layout and touch areas.

## 0.51.0 — 2026-12-03

- Rebuild automatic fuel correction from verified `tripdata.bin` history. A bounded SD worker scan deduplicates revised trip records, pairs successive same-level full refills, includes logged top-ups, and calculates a weighted pump/ECM factor. Turning auto correction back on rescans entries saved while it was off. Fewer than two full refill boundaries keep the active factor unchanged.
- Save and reset Refuel Trip before showing a proposed factor. APPLY FACTOR and KEEP CURRENT record the decision; failed SD/NVS work leaves the active factor unchanged or offers a retry. The pre-reset factor remains in each fixed 160-byte trip record at byte 36.
- Add TOP UP to Refuel Trip. A second tap confirms the litres. It logs each partial fill as a fixed tripdata entry with its own ECM odometer/fuel snapshot and pump litres, without resetting the counter. The next full refill's calibration includes those top-up litres.
- Add read-only `/diag/fuel-auto` status for verifying scan totals and proposal state over local Wi-Fi.

## 0.50.1 — 2026-12-03

- Add a bounded read-only diagnostic route for the newest 160-byte `tripdata.bin` record, available only while the unlocked LCD shows Storage → Logs. It lets the saved refill be verified over local Wi-Fi without removing the SD card. The read holds the SD mutex briefly, validates the record CRC, and sends it after releasing the card.

## 0.50.0 — 2026-12-03

- Fix a same-loop unsigned timestamp underflow that falsely reported `SD LOG SLOW - RETRY RESET` immediately after a historical trip archive was queued. Refresh the clock after handling touch, then check archive progress.
- Keep polling the SD worker while a genuinely slow trip append is in progress so a later verified write can finish the reset instead of stranding the trip archive intent.
- Route a backdated Refuel Trip reset through the pumped-fuel prompt. The entered odometer is both the saved trip's end and the new trip's start, using the logged ECM fuel at that boundary.
- Allow a pump amount to be added to an already queued backdated trip that was archived without it. Persist the amended intent and append a checked revision with the same trip ID; the latest record for that ID is authoritative.
- For newly backdated archives, take the trip end time from the matched odometer-log row when its UTC time is valid; do not label the later reset time as the refill time.

## 0.49.1 — 2026-12-03

- Fix Refuel Trip's CURRENT ODO reset so it always offers ENTER PUMP LITRES or SKIP, regardless of the Auto Fuel Correction setting. The first refill after enabling auto correction also offers pump entry.
- Record an entered actual pump amount in the existing optional `tripdata.bin` field before resetting. Auto correction remains optional: only a valid full-to-full ECM interval proposes a new factor; unavailable or out-of-range calibration leaves the factor unchanged without blocking the pump record.
- Keep the SD archive and trip-reset retry flow, prevent changing the pump choice after its archive intent has been saved, and rebuild a pending auto-correction proposal after a restart when the saved ECM snapshot permits it.

## 0.49.0 — 2026-12-03

- Add `/logs/tripdata.bin` with fixed-size, CRC-protected records for the three resettable trip cards. Each reset waits for the SD worker to flush and verify the trip record before changing its counters; an unavailable card leaves the trip intact. Show the new file in Storage → Logs.
- Make the first card permanently **Refuel Trip** and replace its name and footer explanation fields with editable From and To locations. Point to Point 1 and 2 keep their custom names and existing From/To editors.
- Save the card name, locations, distance, corrected fuel, optional entered pump litres, and available ECM odometer/fuel snapshots at reset; economy can be derived from the distance and fuel. Clear From/To with the reset. An entered earlier start inside the current trip splits the archived trip at the matched logged odometer/fuel snapshot and keeps the existing backdated new-trip calculation. Flag the corrected fuel split as an estimate if the factor may have changed during that trip. Lifespan and DEF accumulation are unchanged.
- Require fresh ECM odometer and total-fuel readings when starting a current-odometer archive. Carry any accepted CAN increments that arrive while the SD worker writes into the new trip.
- Journal each archive intent in NVS and mark the committed reset in the existing trip snapshot so interrupted writes or reboot retries cannot silently duplicate a completed reset.

## 0.48.0 — 2026-12-03

- Give dashboard cards a raised, beveled edge with a light top and left side and shadowed bottom and right side. Apply the treatment to Home and Settings folders, trip cards, engine parameters, aftertreatment and DEF cards, diagnostics, and other plain panels.
- Keep card dimensions, touch areas, text, gauges, and the flat card interior used by live value refreshes unchanged. Leave the photo-backed tyre maps and action buttons as they are.

## 0.47.0 — 2026-12-03

- Enlarge PREV and NEXT buttons and touch targets on both Home pages and in the engine parameter picker, using the space freed by the shared footer.
- Remove the shared LIVE DATA, Trip, Fuel, and DEF footer. Show a green dot beside each visible page title when CAN frames are arriving and a red dot when the CAN controller or traffic is unavailable.
- Show the existing accumulated DEF estimate in a dedicated Aftertreatment gauge. Keep the existing hold-to-reset control and identify the total as an estimate derived from UDA rate messages.

## 0.46.0 — 2026-12-02

- Ask whether a trip reset starts at the current ECM odometer or a logged earlier reading. The current choice retains the existing refuelling and automatic fuel-correction flow.
- For an entered start, find the matching odometer and raw ECM total fuel snapshot in the SD binary log, review the recalculated trip distance and corrected fuel, then hold to apply. A missing or invalid log entry leaves the trip unchanged. Historical trip starts do not change the refuelling calibration interval.
- Search recent log records in the SD writer task, reading at most 5 MiB in small chunks without changing Lifespan CAN polling or kilometre logging.

## 0.45.0 — 2026-12-02

- Add a read-only local HTTP endpoint that returns at most 512 bytes of the SD odometer log per request. A PC tool assembles and validates the binary file without scanning the log folder or streaming the entire file in one LCD request.
- Keep the existing whole-kilometre logger and CAN polling unchanged.

## 0.44.0 — 2026-12-02

- Show each resettable trip counter's saved starting ECM odometer beneath FUEL in Trip & Economy. Capture it at the first accepted odometer sample used after that counter resets, preserving the existing trip accumulation and footer layout.
- Do not invent starting readings for trips created by earlier firmware. They show `--` until independently reset; Lifespan continues to show the ECM's live lifetime odometer.

## 0.43.1 — 2026-12-02

- Move SD mount and RECHECK into a low-priority task after the display and HTTP startup; a stalled card no longer blocks the dashboard loop. An interrupted SD check pauses automatic mounting on the next boot until RECHECK is tapped.
- Remove the SD total/free-space calculation from mount and RECHECK. On the 128 GB card it invokes a FAT free-cluster scan. Show card capacity without claiming a free-space figure.
- Add mount duration, ESP32 reset reason, internal heap and SD recovery status to `/diag/storage`. Create one persistent binary log file at mount and show its cached status in STORAGE → LOGS without listing or decoding entries. Keep the whole-kilometre trigger from v0.43.0.

## 0.43.0 — 2026-12-02

- Replace CSV odometer logging with versioned fixed-size binary files: a 16-byte file header followed by one 16-byte record per observed whole-kilometre crossing. Each record holds the UTC time, raw LIFESPAN odometer, raw LIFESPAN total fuel or a missing-value marker, and uptime.
- On the first successful SD mount after this update, remove the old `odometer-` and `drive-` CSV and `.part` logs from `/logs` before the binary writer starts. Leave the rest of the SD card alone. Decode the new records in STORAGE → LOGS with the existing touch flick controls.

## 0.42.0 — 2026-12-02

- Make STORAGE → LOGS open an on-screen SD log browser. Tap a CSV or current `.part` file to inspect its header and rows; flick vertically to scroll through the file.
- Coordinate bounded browser reads with the background SD writer, and release each file handle before the writer can rotate a log segment. Keep the kilometre logger and CAN polling behavior unchanged.

## 0.41.1 — 2026-12-02

- On the 800×480 LCD, write one odometer CSV row only when the validated ECM odometer enters the next whole kilometre. Snapshot the full high-resolution odometer and the same uncorrected total fuel currently shown in LIFESPAN. The first valid reading after boot establishes the starting kilometre; no intermediate readings are invented.
- Stop creating the unrequested one-second drive CSV. Retain earlier SD files, retry starting the SD writer if it failed during mount, and leave the existing CAN polling and LIFESPAN display behavior intact.

## 0.41.0 — 2026-12-02 (candidate)

- On the original 800×480 LCD, write a separate `/logs/odometer-*.csv` row for each validated high-resolution ECM odometer change received on CAN. Each row records a UTC timestamp, uncorrected ECM odometer kilometres, uncorrected ECM total fuel litres, and uptime; missing clock or stale fuel values stay blank.
- Start background network time sync when the LCD connects to Wi-Fi with an SD card mounted, without requiring an UPDATE check. Keep the existing one-second drive CSV and nonblocking SD writer, and expose odometer row/drop counts through `/diag/storage`.
- A received odometer frame can jump several 5 m counts; the CSV records the observed reading without inventing intervening ECM values.

## 0.40.0 — 2026-12-01

- Port the complete 7B v0.40.0 dashboard to the original 800×480 ESP32-S3-Touch-LCD-7, including the newer trip, tyre, aftertreatment, storage, settings, lock, and Wi-Fi CAN diagnostics screens.
- Keep the original board's RGB timing, CH422G expander, 8 MB OTA partition layout, and separate firmware release feed. Reassert its EXIO5 CAN selector when resetting the TWAI controller; use the board's SPI SD-card wiring and EXIO4 chip select.
- Retain saved trip, Engine layout, and diagnostic scan records where their existing NVS formats match. The new lock setting requires a first-run PIN on this LCD.
- Verification: compile and OTA checks are pending; on-device LCD, touch, CAN, SD, and rollback checks will be recorded in `releases/v0.40.0/TEST_RECORD.md`.

## 0.12.2 — 2026-11-05

- Request the shared `FEF6` boost-pressure PGN every 200 ms while a Boost Pressure Engine window is selected, allowing up to 5 Hz updates on the existing 5 Hz Engine display. Enter request mode for selected Boost even when `FEF6` broadcasts slowly; retain the 1 Hz missing-frame fallback when only Charge Air is selected.
- Add cumulative `FEF6` request and receive counts to the Engine serial log so the actual ECM response rate can be measured. The ECM may answer more slowly than 5 Hz.
- Record the user's v0.12.1 OTA confirmation: all four new Engine choices displayed plausible values. The v0.12.0 torque gauges and smaller icons were also confirmed working.

## 0.12.1 — 2026-11-05

- Correct the four new Engine readings on backbones that carry live EEC1 and older gauges but do not broadcast `FEF5`, `FEF6`, or `FEF7`. When a selected PGN has not arrived for 2.5 seconds, request it from ECM source `00` at most once per second. A received frame, including one with an unavailable field, stops repeat requests while fresh.
- Allow a missing selected new PGN to switch the controller from initial listen-only mode to its existing request mode after the normal three-second observation period. Log receive and request ages on the Engine page for live troubleshooting.
- Preserve the Trip & Economy torque cards and smaller house/Zzz icons, both confirmed working on v0.12.0; no change to Diagnostics, OTA, saved trip data, or DEF accumulation.

## 0.12.0 — 2026-11-05

- Add selectable Boost Pressure (SPN 102), Battery Voltage (SPN 168), Intake Air Temperature (SPN 172), and Charge Air Temperature (SPN 105) to Engine. Keep existing saved parameter numbers and the six-window limit; show all twelve choices in a three-column picker.
- Add Driver Command (SPN 512) and Actual Torque (SPN 513) as separate percentage cards in Trip & Economy. Keep fuel/economy values and their reset behavior.
- Reduce the house and Zzz drawings in the shared header without changing the Home, Back, DIM, or touch-to-wake targets.
- Use observed ECM broadcasts for the six added values. Leave Intake Air blank when its field is unavailable, as in the archived truck capture.

## 0.11.0 — 2026-11-05

- Replace the shared header's HOME text with a pixel house icon, BACK text with a pixel back arrow on nested pages, and DIM text with a Zzz icon. Touch areas and global dim/touch-to-wake behavior remain the same.
- Shorten the Aftertreatment gauge label to `NOx` and the footer's estimated DEF total label to `DEF`.
- Add a 1.5-second hold-to-reset control inside the UDA estimated-rate card for the accumulated DEF estimate. The Trip & Economy reset now clears only trip distance and fuel used. Both reset actions persist their respective totals, and UDA estimate accumulation continues on every page.

## 0.10.2 — 2026-11-04

- Make Diagnostics request scans only after the user taps SCAN ALL or REFRESH. Remove the AUTO toggle and ten-second sweep timer, plus scan requests on page entry, tab changes, and module changes. Preserve passive DTC reception and saved History from manually completed full scans.
- Change the Engine guidance to `TAP WINDOW TO CHOOSE PARAMETER` and the visible Aftertreatment spelling from `NOX` to `NOx`.
- Shorten the Home Update card to `WI-FI FIRMWARE`.
- Retain the v0.10.1 startup and OTA fixes, trip counters, and global DIM behavior.

## 0.10.1 — 2026-11-04

- Remove PGN and source-address captions beneath the three Aftertreatment gauges. Their values, units, freshness labels, and internal decoding remain available.
- Remove speed and engine-state checks from Wireless Update installation. A two-second hold remains required; installation pauses the dashboard and restarts it after verification.
- Install the GPIO ISR service before the panel starts to avoid an observed intermittent `ipc1` stack-canary crash while the touch interrupt is registered. This addresses a failure reproduced with the v0.10.0 image both after OTA and direct USB flash.
- Keep the v0.10.0 trip, fuel, and estimated DEF counters and their saved-data migration.

## 0.10.0 — 2026-11-04

- Simplify the on-screen status and Home footer: remove CAN labels and the frame counter, put trip distance and fuel used on the left, and show estimated DEF used in litres on the right.
- Decode the UDA `FFC3` rate on every page and add one 200 ms estimated-volume sample per fresh valid status frame. Save the DEF total with the existing trip totals and clear all three with the Trip & Economy reset hold. Migrate older saved trips without losing distance or fuel.
- Retain the v0.9.1 Wi-Fi switching repair and the existing Aftertreatment, Engine, Diagnostics, and global DIM features. The DEF total is based on the UDA estimate, not a measured volume.

## 0.9.1 — 2026-11-04

- Repair Change Wi-Fi when the saved network is unavailable. Stop the old association before scanning, retry transient scan failures, and always open the network picker with RESCAN and ENTER NETWORK available even if scanning fails.
- Show connected, connecting, and offline states. Keep the previous stored Wi-Fi credentials until a replacement network joins successfully; a failed password no longer overwrites the working settings. Store new credentials as one checked record and read legacy v0.8.x/v0.9.0 settings for migration.
- Make CHECK inactive during a connection attempt, retain the global DIM/touch-to-wake behavior, and include the v0.9.0 Aftertreatment gauges.

## 0.9.0 — 2026-11-03

- Fill the Aftertreatment folder with live outlet NOx, ECM requested DEF dosing rate, and UDA estimated DEF dosing rate gauges. Show source/PGN, units, and waiting, unavailable, or stale states. The UDA estimate is explicitly distinguished from measured delivered flow.
- Decode the NOx sensor and UDA broadcast frames before the ECM-only receive filter; listen for these values only while Aftertreatment is open. Keep Trip & Economy collection on all screens, Engine-only requests gated to Engine, and shared HOME, DIM, and touch-to-wake behavior.
- See `AFTERTREATMENT_SIGNALS.md` and `releases/v0.9.0/TEST_RECORD.md` for source evidence and hardware verification.

## 0.8.3 — 2026-11-03

- Show CHANGE WI-FI on the Update page once a network has been saved. This is the first release intended to be installed directly over Wi-Fi from v0.8.2, validating the complete download, SHA-256 check, inactive-slot install, restart, and settings retention path.
- Installed over Starlink directly from the LCD without USB programming. COM5 logged the completed install, automatic restart, v0.8.3 startup, and `ESP_OK` boot confirmation. Wi-Fi, trip totals, six Engine windows, and two saved DTC scans persisted. The user confirmed the up-to-date CHECK result and DIM/touch-to-wake on the Update page.

## 0.8.2 — 2026-11-03 (wireless installation still to be tested)

- Increase HTTP receive and transmit buffers for GitHub's long response headers and signed release-asset redirect URL. The v0.8.1 LCD reached GitHub over Wi-Fi but its default HTTP buffer reported `Out of buffer`; this version addresses that observed failure.
- Log only the HTTPS hop number and host while checking releases, to diagnose redirects without exposing Wi-Fi credentials or signed CDN URLs. All on-device Wi-Fi setup and dashboard behavior from v0.8.1 remains.
- Flashed and hash-verified on COM5. The LCD reconnected to saved Wi-Fi after reset; the user confirmed CHECK showed latest v0.8.1 and an up-to-date result. Serial logged the GitHub and release-assets HTTPS hops without the earlier buffer error.

## 0.8.1 — 2026-11-03

- Replace phone-based Wi-Fi provisioning with a nearby-network list and touchscreen keyboard on the LCD. Scanning runs asynchronously; the user can rescan, select a visible network, or enter a hidden SSID. The LCD saves credentials separately from trip, Engine, and diagnostic data and starts connecting without blocking the dashboard loop.
- Retain the Wireless Update page, pinned GitHub release feed, HTTPS validation, image-size and SHA-256 checks, inactive-slot installation, and rollback support introduced in the v0.8.0 candidate. Hardware and over-the-air verification are recorded in `releases/v0.8.1/TEST_RECORD.md`.

## 0.8.0 — 2026-11-03 (superseded test build; not published)

- Add **Wireless Update** to Home with the same theme, global DIM button, and touch-to-wake behavior. The update page shows installed and available versions, Wi-Fi setup, Check, Install, and download progress. Installing requires a deliberate hold.
- This test build used a temporary phone/browser Wi-Fi setup network. The user requested direct setup on the LCD instead, so it was superseded before public release. Its exact image and source snapshot remain in `releases/v0.8.0/`.
- Pause CAN traffic and trip persistence during installation; defer OTA boot acceptance until dashboard startup checks pass so the SDK's rollback support remains usable. Keep existing trip, Engine, Diagnostics, and DIM behavior.
- Compile for the 8 MB board using the isolated high-performance Arduino ESP32 3.2.0 SDK. The exact 1,348,944-byte app image was flashed to COM5 and hash-verified. The user confirmed the UPDATE tile appears on Home after reset; serial showed the main loop running and retained trip totals of 717.607 km and 455.775 L. No Wi-Fi or end-to-end download test was run on this candidate.

## 0.7.0 — 2026-11-02

- Change the Diagnostics tab order to Active (DM1), Inactive (DM2), Emis (DM23), Permanent (DM28), and a new saved LCD History view. DM6 Pending remains part of a full scan and is included in saved snapshots.
- Add an AUTO OFF/ON button. Automatic five-category scans default to OFF after reboot; ON starts a scan and repeats it ten seconds after each completion while Diagnostics is open. SCAN ALL remains available for a single manual full scan.
- Save the eight most recent **changed** full-scan snapshots in LCD nonvolatile storage, including source address, trip distance, category counts, and up to 24 SPN/FMI records per snapshot. Identical repeat scans do not write flash. Tap a saved scan for its DTC detail pages.
- Retain the v0.6.0 selected-module clear controls, confirmation hold, global DIM, and trip/Engine behavior. Flashed and hash-verified on COM5. The user confirmed the new tabs, AUTO ON/OFF, saved History and fault details, DIM/wake on History detail, and History persistence after RESET. COM5 logged two complete automatic five-category scans. No clear command was transmitted or tested; ECM acceptance remains unknown.

## 0.6.0 — 2026-11-02 (candidate; clear commands not live-tested)

- Add selected-module clear menu: one displayed SPN/FMI via DM22, active category via DM11, history category via DM3, and a sequential active-then-history action.
- Require a 1.5-second confirmation hold, fresh zero speed and RPM, live ECM/CAN, and a matching acknowledgement. Show rejection, timeout, and incomplete two-step results distinctly.
- Do not offer a direct Pending or Permanent clear. The two-step action does not claim to clear Permanent entries. Source-address authorization and actual ECM support remain unverified.
- Compiled for the 8 MB Waveshare ESP32-S3. The user reserved live clear-command testing for themselves. No clear command was transmitted during development. This candidate is not tagged as a verified release.

## 0.5.0 — 2026-11-02

- While Diagnostics > Active is open, request all five read-only fault categories from the selected source, one at a time: DM1, DM2, DM6, DM23, and DM28. Repeat the sweep ten seconds after it completes.
- Show sweep progress and make the Active button start a fresh full scan. Selecting another tab stops new sweep requests while showing the most recently received data.
- Preserve global trip collection, Engine-only request gating, and DIM/touch-to-wake on every page. No fault clearing or actuation is added.
- Flashed and hash-verified on COM5. Three complete five-category sweeps were logged from ECM `00`, each returning 0 Active, 8 History, 0 Pending, 7 Emissions History, and 0 Permanent entries. The user confirmed SCAN ALL and the History/Emissions History counts on the LCD. Trip fuel continued to accumulate and Engine-only request count stayed flat while Diagnostics was open.

## 0.4.0 — 2026-11-02

- Add a read-only Diagnostics screen with Active DM1, History DM2, Pending DM6, Emissions History DM23, and Permanent DM28 tabs.
- Request the selected diagnostic PGN when opened or on REFRESH; refresh Active after ten seconds without a newer DM1. Display SPN, FMI, occurrence count, source address, and response status.
- Reassemble destination-specific J1939 TP responses using CTS and end-of-message acknowledgement; accept broadcast DM1 and multi-packet DM1.
- Keep trip collection running globally, Engine-only reads gated to Engine, and DIM/touch-to-wake available on Diagnostics.
- No fault clearing or actuation command is included. Flashed and hash-verified on COM5. The LCD read 0 active, 8 historical, 0 pending, 7 emissions-historical, and 0 permanent ECM faults from address F8. The user confirmed paging and DIM/wake, while serial showed FEF1/FEF2 and trip fuel continuing on Diagnostics. On the final image, the user confirmed Active stayed at 0 over about 15 seconds and History still showed eight. The ten-second request timing was not serial-measured; other-module discovery was not tested.

## 0.3.4 — 2026-11-02

- Recover the ESP32 CAN controller after it enters bus-off when the CAN wires are disconnected.
- Resume read requests only after fresh ECM traffic returns, preventing repeat bus-off while the bus is unplugged.
- Show the controller recovery state in the footer and include its state and recovery count in serial diagnostics.
- Retain the v0.3.3 high-performance display SDK and existing trip, Engine, DIM, and touch behavior.
- Flashed and hash-verified on COM5. The user disconnected and reconnected the LCD's CAN branch; the gauges resumed without an LCD reset. The serial capture recorded one bus-off recovery and fresh FEF1/FEF2 afterward. The earlier top-left display glitch remains under longer-term observation.

## 0.3.3 — 2026-11-02 (hardware verification pending)

- Build the partial-refresh dashboard with an isolated ESP32 3.2.0 high-performance SDK that enables 64-byte cache lines and PSRAM XIP for the RGB bounce buffer.
- Log the start and duration of each trip-data NVS save to correlate flash writes with visual drift.
- Retain the v0.3.2 partial-screen updates, global trip/CAN behavior, and 20-line RGB bounce buffer.

## 0.3.2 — 2026-11-02 (hardware verification pending)

- Replaced repeated full-screen RGB copies with narrow updates for live values and footer; full-screen copy now occurs only on page changes or layout edits.
- Kept the 20-line bounce buffer from unsuccessful `v0.3.1` candidate and retained 5 Hz live Engine/Trip value updates.
- Preserved the existing CAN requests, trip integration, global DIM, and Engine window settings.

`v0.3.1` was flashed as a test candidate but failed long-run visual verification: the display glitch returned and was worse on 5 Hz pages than on Home. It was not tagged as a release.

## 0.3.0 — 2026-11-02

- Added zero to six configurable Engine live windows with tap-to-select parameters.
- Added RPM, coolant temperature, oil temperature, oil pressure, actual and commanded fuel rail pressure, fuel rate, and vehicle speed.
- Saved Engine window count and assignments across power cycles.
- Gated Engine-specific parsing and read requests to the Engine page; trip FEF1/FEF2 remain active on every page.
- Preserved global DIM and touch-to-wake on the Engine page and parameter picker.
- Verified all six live windows, saved layout, Engine-only request gating, trip accumulation on Home, and DIM/touch-to-wake on the parameter picker on COM5.
- Updated the COM5 log-capture helper to leave DTR/RTS inactive so opening the serial port does not reset the LCD.

## 0.2.0 — 2026-11-02

- Added a Home screen with Trip & Economy, Engine, Aftertreatment, and Diagnostics folders.
- Moved the existing fuel and trip gauges into Trip & Economy.
- Added HOME navigation on each folder screen and a visible firmware version label.
- Kept DIM and touch-to-wake in the shared header across all screens.
- Kept CAN monitoring and trip accumulation active while navigating.

## 0.1.0 — 2026-11-02

Initial versioned release of the firmware flashed to the Waveshare ESP32-S3-Touch-LCD-7 on 2026-11-01.

- Live fuel rate and instantaneous economy from J1939 PGN FEF2.
- Resettable trip economy from integrated FEF1 vehicle speed and FEF2 fuel rate, stored across power cycles.
- Top-right DIM button that switches the backlight off; a subsequent touch wakes it.
- Listen-first CAN operation, followed by read-only FEF1/FEF2 requests when needed.
