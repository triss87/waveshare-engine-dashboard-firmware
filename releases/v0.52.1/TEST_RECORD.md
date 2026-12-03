# v0.52.1 verification for the 800×480 LCD

- Build: Arduino CLI passed for the target FQBN with 1,912,254 sketch bytes and 96,308 global RAM bytes. The 1,912,400-byte app image fits the 3,342,336-byte OTA slot. The image has an ESP application header and embeds version 0.52.1. SHA-256 is in `MANIFEST.md`.
- Source review: rounded outline rendering is shared by interactive button paths; existing touch hitboxes and labels are retained. Key flash feedback remains active.
- Source review: card corners are rounded and decorative top/left strips have been removed. Tyre unit group bars remain structural labels. The CAN/SD dots alone use pure green/red RGB565, leaving other UI palette colours unchanged.
- On-device installation, screen layout, button touch, key flash, and indicator colour verification: pending.
