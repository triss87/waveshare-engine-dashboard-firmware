# v0.45.0 — 800×480 LCD

The SD odometer log can now be downloaded over the LCD's local Wi-Fi in 512-byte pieces using `tools/download_odometer.py`. The endpoint reads only `/logs/odometer-v1.bin` and does not list, delete, or change files. The existing logger and whole-kilometre trigger remain as before.

The PC downloader checks the ODO1 header and assembles a snapshot even if new records are appended during the transfer. Use this on a trusted local Wi-Fi network; the existing diagnostic HTTP service has no sign-in. Install on the 800×480 LCD through UPDATE → CHECK → INSTALL when parked.
