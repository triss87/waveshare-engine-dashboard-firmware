# v0.8.1 test record — 3 November 2026

## Verified

- The archived 1,317,184-byte app image has the same SHA-256 as the final build: `C6BE54BFEB8192A82FCEC1369254EF9BA3784B41A24E7E9C151CF0037B7BFA4E`.
- The app-only image was written to the LCD on COM5 at `0x10000`; esptool verified the flashed hash.
- The user confirmed that the LCD's Wi-Fi list displayed their Starlink network. The COM5 log showed the on-screen password page, followed by `OTA: Wi-Fi connected to ...` after credentials were entered on the LCD. The Wi-Fi password was never entered in chat or logged over serial.
- A CHECK action reached the configured GitHub release endpoint over the saved Wi-Fi and returned HTTP 404, as expected before the first public release was published. This establishes network access but not a successful manifest download.
- The dashboard loop continued during Wi-Fi setup and retained trip totals of 717.607 km and 455.775 L. The CAN branch was disconnected, so live gauges were not verified in this check.

## Pending at publication

- Confirm the GitHub `latest/download/manifest.json` URL returns this version's manifest and the versioned binary returns the recorded size and hash.
- Repeat CHECK on the LCD for an up-to-date result, confirm Wi-Fi survives a restart, and test a later version through the wireless Install path with rollback behavior if needed.
- Recheck DIM/touch-to-wake and existing dashboard pages after the new Wi-Fi flow.

No DTC clear command was transmitted as part of this test.
