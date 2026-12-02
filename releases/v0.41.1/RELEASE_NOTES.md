# v0.41.1 — 800×480 LCD

The SD log now writes one row when the ECM odometer enters a new whole kilometre. The row snapshots the full odometer and total fuel values used by LIFESPAN. It does not request a second fuel reading. The first reading after startup sets the starting kilometre.

The one-second drive CSV has been stopped. Existing SD files are retained. The SD writer retries starting if its first start fails.

Install on the original 800×480 Waveshare ESP32-S3-Touch-LCD-7 through UPDATE → CHECK → INSTALL. This image is not for the 1024×600 7B.
