# v0.8.3 test record — 3 November 2026

## Verified

- The archived 1,317,456-byte app image has the same SHA-256 as the compiled image: `53042459023FC39594F8B815C32045BB56DAF3BFF63A33812DA939E817382B92`.
- The source uses the same board, partition layout, Wi-Fi setup, and updater as the hardware-verified v0.8.2 app. The only firmware changes are the visible version and the SET WI-FI/CHANGE WI-FI button label.
- The public `latest/download/manifest.json` returned v0.8.3. The versioned public firmware download was 1,317,456 bytes and had the recorded SHA-256.
- The v0.8.2 LCD reported v0.8.3 ready after CHECK. With the programming cable used only for serial logging, the user held INSTALL on the LCD. COM5 logged the GitHub and release-assets HTTPS hops, then `OTA: installed v0.8.3; restarting`.
- After the automatic restart, COM5 logged `FuelDashboard v0.8.3 starting` and `OTA: boot health confirmation: ESP_OK`. The user confirmed v0.8.3 appeared on the LCD. No physical reset or USB programming was used for this update.
- Wi-Fi reconnected using saved credentials. The trip totals remained 717.607 km and 455.775 L; six Engine windows and two saved DTC scans loaded after restart. The user confirmed CHECK showed up to date and DIM/touch-to-wake worked on the Update page.

## Limits

- Automatic rollback was not fault-injected, so only successful boot confirmation is proven.
- The CAN branch was disconnected during the OTA test. Live gauges and DTC responses were not rechecked on the truck in this run.
- The user reported no failure during this install. Future remote updates depend on Wi-Fi access and continued availability of the public GitHub release repository.
