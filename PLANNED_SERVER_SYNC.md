# Planned server sync

This is a design note for later work. Firmware v0.43.1 does not upload data.

- When a whole-kilometre ECM snapshot is accepted, append its fixed-size record to the existing `/logs/odometer-v1.bin` file and send that record from RAM over Wi-Fi.
- Keep the last consecutively acknowledged record position in small persistent sync state. The existing log is the retry source; do not write a second copy of every record into `/sync`.
- If a send or acknowledgement fails, continue appending new records locally. Retry the oldest unacknowledged record first, and advance the acknowledged position only after the server confirms it.
- Give every record a stable device identity and sequence so the server can accept a resend without duplicating data. Never block CAN reception or the LCD while the network is unavailable.
- Define server authentication, endpoint, acknowledgement format and retention policy before implementation.

The visible SYNC folder is currently only an empty placeholder. It is not required for live sending or for the existing odometer log.
