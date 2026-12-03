# v0.52.0 verification for the 800×480 LCD

- Build: Arduino CLI passed for the target FQBN with 1,912,742 sketch bytes and 96,300 global RAM bytes. The 1,912,880-byte app image fits the 3,342,336-byte OTA slot. The image has an ESP application header and embeds version 0.52.0. SHA-256 is in `MANIFEST.md`.
- Source review: Point to Point 2 current and historical resets bypass the SD trip append while retaining the NVS reset intent and counter update. The other trip indices still use the same append path. Existing older records are not deleted.
- Source review: Tyre PREV/NEXT retain their existing bounds and touch areas; their fill shape matches the rounded Home controls. The new UDA button is clear of the DEF total and opens UDA detail. The DEF live redraw remains within its shortened card.
- Source review: CONNECTION routes to separate UPDATE and WIFI cards. The UPDATE page retains CHECK and hold-to-INSTALL, and WIFI returns to CONNECTIONS after saving credentials. DIM and wake behavior are unchanged.
- On-device installation, screen layout, button touch, and trip-reset verification: pending. No reset should be performed just to test this release.
