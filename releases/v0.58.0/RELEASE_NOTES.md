# v0.58.0 - automatic odometer records

Every saved ODO1 record is now sent to gmt016.com using the existing device credential and background HTTPS worker. The LCD keeps the original SD log unchanged, wraps each record with a stable file-position sequence and CRC, and retries until the server durably confirms the exact acknowledgement. Queued history catches up in batches of at most 16; new records follow automatically. A server checkpoint avoids duplicate records after restart and permits replay if server history is lost. A conflicting/replaced SD log is not allowed to overwrite different server history.

The authenticated website now stores a separate complete odometer journal and updates the selected registration's Odometer card from the latest saved reading. It checks for changes every five seconds while the dashboard is visible. ODO1 records are created at observed whole-kilometre advances; this does not create a new one-second logger.

Existing tyre uploads, device configuration, SD logs, display and CAN service are retained. No new pairing is needed. When parked, install through CONNECTION -> UPDATE -> CHECK -> INSTALL, keeping power connected. Actual first odometer upload and on-device resource use still need this installation and verification.
