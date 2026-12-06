# v0.58.1 - odometer uploads and OTA memory recovery

Includes v0.58.0 background odometer record uploads using the saved device credential. The server durably stores records and the website updates its odometer card. Logs are retained on SD for retry.

Before starting HTTPS, the OTA worker cooperatively stops the uploader, waits for its current request and releases its 16 KiB task stack. Uploading resumes after an update check or failure. This wait happens outside the display/CAN loop. Credentials and SD logs are preserved.

Idle checkpoint polling is removed. Tyre records are sent for tyre changes or retry only; ordinary odometer movement never creates tyre records. Tyre records remain 400 bytes with a 24-byte file header. Odometer SD records remain 16 bytes with a 16-byte header.

When parked, install through CONNECTION -> UPDATE -> CHECK -> INSTALL with power connected. An installed v0.57.0 with exhausted OTA memory may need its uploader temporarily disabled and the LCD restarted before installation, then its saved device credential restored. Physical verification of this fix and odometer delivery remains pending.
