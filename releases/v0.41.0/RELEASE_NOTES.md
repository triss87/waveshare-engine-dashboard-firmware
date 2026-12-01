# v0.41.0 for the 800×480 LCD

Adds a dedicated SD-card CSV for every validated odometer change received from the ECM. The file records UTC date and time, high-resolution odometer kilometres, and the uncorrected ECM total fuel litres. A fourth uptime column identifies rows captured before the clock synchronizes. Missing time or stale fuel is left blank rather than guessed. The existing one-second drive log remains separate.

The LCD starts network clock sync when Wi-Fi connects. Odometer rows are written through the background SD task and flushed about once per second. The `/diag/storage` endpoint reports the number of odometer rows written and dropped, plus clock validity.

The ECM may send a reading that advances several 5 m counts at once; the log records that observed reading without fabricating intermediate values. On-device validation of SD mounting and live CAN logging is pending installation.
