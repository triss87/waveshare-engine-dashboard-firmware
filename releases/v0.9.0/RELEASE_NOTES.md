# Engine Dashboard v0.9.0

The Aftertreatment folder now shows outlet NOx in ppm, ECM requested DEF rate in mL/min, and UDA estimated DEF rate in mL/min. It listens to existing CAN broadcasts and shows waiting, unavailable, and stale states instead of keeping old readings. The UDA figure is an estimate, not measured delivered flow.

The existing trip collection, Engine windows, Diagnostics, wireless updater, and global DIM/touch-to-wake are retained. The firmware does not send any new dosing command. Install only while the vehicle is parked and the engine is off, as enforced by the Update screen.

The release image is for the Waveshare ESP32-S3-Touch-LCD-7 with 8 MB flash, using the existing v0.8.3 OTA partition layout. The saved CAN captures include a nonzero outlet NOx reading, but no nonzero DEF dosing rate; those two rates require live confirmation after installation.
