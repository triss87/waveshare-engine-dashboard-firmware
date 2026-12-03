# v0.48.0 verification for the 800×480 LCD

- Before change: the live LCD at `192.168.1.132` reported v0.47.0.
- Source review: raised card edges stay within existing card bounds. The central fill remains `CARD`, matching live gauge and text clearing on Trip, Engine, Aftertreatment, UDA, and Diagnostics screens. Dynamic diagnostic rows and Update/Wi-Fi panels redraw their own bevels when refreshed. Touch rectangles and text coordinates are unchanged.
- Performance review: each card receives one full fill and narrow highlight/shadow strips. No full-card gradient or extra framebuffer is used.
- Build: Arduino CLI passed for the target FQBN with 1,894,650 sketch bytes and 93,276 global RAM bytes. The 1,894,800-byte app image fits the 3,342,336-byte OTA slot. SHA-256 is recorded in `MANIFEST.md`.
- Code formatting: `git diff --check` passed.
- On-device installation and visual verification: pending user installation. After updating, inspect Home, Trip & Economy, Engine, Aftertreatment, and Diagnostics card edges and confirm live numbers remain clear.
