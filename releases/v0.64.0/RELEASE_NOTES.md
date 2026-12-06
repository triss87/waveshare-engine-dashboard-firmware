# Service maintenance log upload

Adds a fixed 96-byte service snapshot journal and automatic background delivery to the existing gmt016.com receiver. Includes A/B/C Service, Transmission and Differential last date, last odometer and due odometer. Existing saved entries are uploaded once on upgrade; later snapshots follow saved edits. No new pairing is required.

NVS metadata is committed and verified before a state edit, and the SD worker durably appends with readback before another edit is accepted. Retries preserve identical record bytes after reboot. OTA retains uploader pause and normal logging behavior. Existing tyre, odometer and engine-hours formats are unchanged. Global DIM and touch wake are retained.

The website shows the earliest entered due reading and distance remaining from the newest uploaded odometer. More details shows all five entries. Zero fields remain unset. Actual hardware installation, touch, reboot persistence and end-to-end upload remain pending.
