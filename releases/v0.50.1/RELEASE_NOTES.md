# v0.50.1 — 800×480 LCD

Adds a local, read-only way to inspect the newest saved trip record without removing the SD card. While the unlocked LCD shows **Storage → Logs**, `GET /diag/log/trip-last` returns exactly the final 160-byte `tripdata.bin` record. The LCD validates its record ID and CRC before sending it. The SD read holds the existing card mutex for one bounded record and releases it before Wi-Fi sends the response; it does not scan the directory or whole file.

This diagnostic release lets us verify the actual odometer, ECM fuel, corrected trip totals, pumped fuel, route and record flags from the backdated Refuel Trip reset. If the record is a pump revision, its values are authoritative for that trip ID.

Install through UPDATE → CHECK → INSTALL when parked and keep the LCD powered until Home returns. Then unlock it and open Storage → Logs. The trip record can be checked over the LCD's local Wi-Fi connection. On-device verification remains pending until the update is installed.
