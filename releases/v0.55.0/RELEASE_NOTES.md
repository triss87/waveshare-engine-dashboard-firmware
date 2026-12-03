# v0.55.0 — 800×480 LCD

Home PREV/NEXT buttons and their touch areas are 10% smaller. The global sleep button shows a crescent moon. Trip & Economy labels the non-resettable ECM totals **LIFETIME**.

Tyre Management now keeps `/logs/tyredata.bin` on the SD card. A confirmed NEW, MOVE, SWAP, DELETE, or tyre-life limit change saves the new tyre state in NVS, then appends a fixed-size, CRC-checked record with its sequence and all 42 position states. The logger creates the file at mount; normal odometer movement adds no record. On first upgrade with existing tyre data, or after an interrupted append, it writes one recovery snapshot. A new tyre change waits until the previous change has reached the SD journal. STORAGE → LOGS shows the journal and count. The bounded `GET /diag/log/tyre-last` endpoint reads its newest record while that screen is open and unlocked. `tools/decode_tyredata.py` validates a copied complete file.

**Automatic server upload and website updates are not active in this release.** The destination and device authentication still need to be selected and configured. The SD journal preserves changes for later ordered upload.

When parked, install through CONNECTION → UPDATE → CHECK → hold INSTALL. Keep power connected until Home returns. Check that Home shows v0.55.0, the moon icon works, Trip & Economy shows LIFETIME, and STORAGE → LOGS shows `tyredata.bin`. On-device verification is pending.
