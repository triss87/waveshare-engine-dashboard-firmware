# v0.43.0 — 800×480 LCD

The odometer log now uses fixed-size binary entries. It still takes one snapshot only when the accepted LIFESPAN odometer enters the next whole kilometre. Each 16-byte entry stores the observed raw odometer, raw ECM total fuel, UTC time if available, and uptime. The file begins with a 16-byte version header.

On its first successful SD mount after this update, the LCD deletes its old `odometer-` and `drive-` CSV and `.part` files from `/logs`, then starts the binary logger. Other SD folders and files are preserved. STORAGE → LOGS shows the decoded entries and retains touch flick scrolling and LATEST.

If the SD card is inserted after installation, tap STORAGE → RECHECK to mount it and run that cleanup.

Install on the original 800×480 Waveshare ESP32-S3-Touch-LCD-7 through UPDATE → CHECK → INSTALL. This image is not for the 1024×600 7B.
