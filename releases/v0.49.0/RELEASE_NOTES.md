# v0.49.0 — 800×480 LCD

Refuel Trip is now a fixed name. Its name editor and footer explanation have been replaced by larger From and To fields. Point to Point 1 and 2 keep their editable names and gain the same save-on-reset behavior. Lifespan remains cumulative.

When you reset one of the three trip cards, the LCD writes its name, From/To, distance, corrected fuel, available ECM readings, and any entered pump litres to `/logs/tripdata.bin` before changing that card. Storage → Logs shows the file and saved-trip count. From and To clear after a successful reset; Point to Point names remain. The Refuel Trip still supplies the existing Trip and Fuel values.

CURRENT ODO requires fresh ECM odometer and total-fuel data. If the SD card or ECM readings are unavailable, the trip stays unchanged and the screen asks you to retry. CAN increments received while the SD write is in progress carry into the new trip. ENTER START ODO retains the existing lookup and backdated new-trip calculation. For a nonoverlapping archive, the entered point must fall inside the current trip; the review screen rejects an earlier point that cannot be split without overlap. A historical corrected-fuel split is flagged as estimated because an adjustable factor may have changed during the trip.

Install through UPDATE → CHECK → INSTALL when parked and keep power connected until Home returns. On-device verification of the new trip screens and SD archive is pending.
