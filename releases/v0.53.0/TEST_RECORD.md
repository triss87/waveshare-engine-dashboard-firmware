# v0.53.0 verification for the 800×480 LCD

- Build: Arduino CLI passed for the target FQBN with 1,912,990 sketch bytes and 96,308 global RAM bytes. The 1,913,136-byte app image fits the 3,342,336-byte OTA slot. The image has an ESP application header and embeds version 0.53.0. SHA-256 is in `MANIFEST.md`.
- Source review: UDA TOOLS routes to its own folder; the three placeholder cards route to empty child pages and UDA STATUS routes to the existing read-only status detail. The Aftertreatment UDA STATUS card still routes directly to that detail.
- Source review: Back navigation returns from child pages to UDA TOOLS, and from UDA TOOLS to Aftertreatment. DIM and touch wake remain global. No actuator command path is added.
- On-device installation, page layout, four card taps, Back/Home/DIM, and status freshness verification: pending.
