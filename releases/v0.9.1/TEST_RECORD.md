# v0.9.1 test record — 4 November 2026

## Verified before flashing

- Compiled the Wi-Fi recovery image for the same 8 MB Waveshare board, ESP32 core 3.2.0, partition layout, and OTA backend as v0.9.0. The archived image is 1,320,096 bytes with SHA-256 `289494E6D8F99959CE5033876B3A35A0F4058E49D914BA6F1F2EFF38E5E8F918`.
- COM5 identifies the ESP32-S3 and 8 MB PSRAM. A read-only copy of OTA metadata at `0xE000` showed valid selection records with sequence 3 and 2, selecting OTA 0 at `0x10000` as the current v0.9.0 app slot. The new app can be written to that active slot without touching NVS or other partitions.
- Source review identified the observed lockout: the old saved-network connection was still attempting to associate when scanning began, and the UI opened the picker only if scan startup succeeded. The new flow stops association first, retries scan startup, and keeps manual entry available even after scan failure. A replacement password is stored only after connection succeeds.

## Hardware checks

- Wrote the exact archived app image to the active OTA 0 slot at `0x10000` through COM5. Esptool verified the flash hash and left the bootloader active; a normal reset started the new application.
- COM5 logged `FuelDashboard v0.9.1 starting`, board initialization, `Backlight switch ready`, six Engine windows loaded, two saved DTC scans loaded, and `OTA: initialized for v0.9.1`. Saved trip totals were present after restart.
- COM5 logged entry to `SELECT WI-FI` from the Update screen. Network selection and connection were checked later, after the cable was removed.
- Later on 4 November, the user confirmed that the LCD connected to a different Wi-Fi network and that CHECK worked from the Update page. The password was entered only on the LCD. This verifies the network-change path after the USB recovery flash; the COM5 cable was no longer attached, so no serial trace of the association was captured.
- Published v0.9.1 as a GitHub release. The public `latest/download/manifest.json` returned version `0.9.1`, size `1320096`, and SHA-256 `289494e6d8f99959ce5033876b3a35a0f4058e49d914ba6f1f2eff38e5e8f918`.

## Limits

- The v0.9.0 Aftertreatment gauges are retained but live CAN values are outside the scope of this Wi-Fi recovery test. Reconnection to the newly selected Wi-Fi after a power cycle has not yet been checked.
