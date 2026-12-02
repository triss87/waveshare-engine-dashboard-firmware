# v0.42.0 — 800×480 LCD

In STORAGE, tap LOGS to browse the SD card's log files. Tap a file to view its CSV header and rows. Drag or flick vertically to move through the rows, or tap LATEST to reload the newest entries. The current `.part` file is included so a new odometer entry can be inspected after the writer flushes it.

The file list is scanned in the background and shows the active odometer file first. It displays up to 384 odometer files and 128 other log files from the first 1,024 directory entries; a notice appears if that limit is reached. Remaining files can still be read from the SD card on a computer.

This is a read-only browser. The v0.41.1 whole-kilometre logging rule, LIFESPAN counters and CAN requests are unchanged.

Install on the original 800×480 Waveshare ESP32-S3-Touch-LCD-7 through UPDATE → CHECK → INSTALL. This image is not for the 1024×600 7B.
