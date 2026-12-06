# v0.56.0 — 800×480 LCD

This build connects the v0.55.0 SD tyre activity journal to the selected local Truck Website project. After setup, the LCD reads one validated TYR1 record at a time, sends the oldest unsent record, and advances its NVS upload cursor only when the server confirms the exact device ID, sequence, and CRC after a durable save. It retries after Wi-Fi, server, or power interruptions and can replay the SD journal if the server loses its copy. Tyre changes still produce journal entries only when tyre-management data changes.

CONNECTIONS has a **TYRE WEBSITE SETUP** button. Its page displays the LCD device ID and a one-use six-digit pairing code valid for two minutes; the private LAN server URL and device token are sent from a PC using that code and stored in NVS. STORAGE → LOGS shows the sync state and pending record count. No server URL or token is built into the firmware, and no token or pairing code is returned by the status endpoint.

The matching server, dashboard and pairing scripts are in `C:\Users\triss\Documents\All Things Cummins\Truck Website`; see `TYRE_SYNC.md`. This release accepts only a configured private IPv4 HTTP server on the same Wi-Fi. The laptop must be on and reachable for immediate delivery; the SD journal retains unsent changes otherwise. The website is still a local preview: internet hosting and real private sign-in are pending.

When parked, install through CONNECTION → UPDATE → CHECK → hold INSTALL. Keep power connected until Home returns and shows v0.56.0. Then open CONNECTIONS → TYRE WEBSITE SETUP to pair with the laptop. On-device UI, SD, and actual network delivery checks are pending.
