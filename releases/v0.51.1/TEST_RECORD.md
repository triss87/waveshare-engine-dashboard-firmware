# v0.51.1 verification for the 800×480 LCD

- Build: Arduino CLI passed for the target FQBN with 1,911,870 sketch bytes and 96,300 global RAM bytes. The 1,912,016-byte app image fits the 3,342,336-byte OTA slot. The image has an ESP application header and embeds version 0.51.1. SHA-256 is in `MANIFEST.md`.
- Source review: the second header dot reads the published SD mount flag, tracks changes independently of the CAN dot, and uses the existing header-row refresh. The three page-count labels become a shared centered dot pager. PREV/NEXT touch hitboxes and the tyre selection toolbar remain unchanged. Long custom trip titles use a smaller header font so both dots fit before the back button.
- `git diff --check` passed. On-device installation and visual confirmation of the SD dot and three pagers remain pending. The previous live check still showed firmware v0.50.1 with the SD mounted.
