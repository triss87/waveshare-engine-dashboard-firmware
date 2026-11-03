# v0.8.2 test record — 3 November 2026

## Verified

- The archived 1,317,424-byte app image has the same SHA-256 as the compiled image: `6974AE51480803F4978655642D0C219EF396DE1A3BED5D21FDF0DD06C197DECC`.
- The app-only image was written to COM5 at `0x10000` and esptool verified the flashed hash.
- On a normal reset, the LCD reconnected to its saved Wi-Fi without entering the password again. The user tapped CHECK and confirmed `LATEST 0.8.1` and `Firmware is up to date` while running v0.8.2.
- COM5 logged three successful HTTPS hops: `github.com`, `github.com`, and `release-assets.githubusercontent.com`. It did not log the v0.8.1 `Out of buffer` error. This confirms HTTPS access, release redirects, manifest retrieval, and version comparison on the LCD.
- The public v0.8.1 manifest and firmware asset were independently downloaded to the laptop and matched their recorded size and SHA-256 before this check.

## Pending

- Publish the v0.8.2 release assets and independently verify their public URLs.
- Install a later release using the LCD's Wi-Fi path, then confirm restart, retained settings, and normal dashboard operation. Automatic rollback has not been fault-injected.
- Recheck global DIM/touch-to-wake on the new Wi-Fi pages and live CAN behavior when the LCD is reconnected to the truck.

No DTC clear command was transmitted as part of this test.
