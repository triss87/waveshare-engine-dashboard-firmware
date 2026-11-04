# v0.11.0 test record — 5 November 2026

## Build and source checks

- Compiled for the 8 MB Waveshare ESP32-S3 configuration with the isolated Arduino ESP32 3.2.0 SDK. Sketch size is 1,319,966 bytes and global RAM use is 87,516 bytes.
- Archived the 1,320,112-byte app image with SHA-256 `C2F29E224383459FA261E9E483E8418B5AB8DB43C757BC4E58063A9C514A6E72`. ESP image inspection found a valid checksum and validation hash.
- Published the v0.11.0 GitHub release. The public latest manifest reports v0.11.0, and an independent download of its firmware asset matched the manifest's size and SHA-256 exactly.
- Source inspection confirms that Trip & Economy reset changes only distance and fuel, while the UDA-card reset changes only the DEF estimate. Each action saves the record immediately.
- Header icon drawing changes only pixels; the Home/Back and DIM touch rectangles remain unchanged. The DEF reset button uses its own hold timer and does not overlap the gauge value or freshness text.

## Device checks

- The user installed v0.11.0 through the LCD's Wi-Fi update screen and reported that everything was working after restart.
- The icon and reset changes have not been individually itemized in that report; the independent reset paths were checked in source and remain available for a targeted on-device check.

## Limits

- The DEF total is derived from the UDA's estimate, not a measured delivered volume. Accuracy at nonzero flow has not yet been verified against a collection measurement.
- DTC clear behavior and diagnostic scan initiation were not changed or tested in this release.
