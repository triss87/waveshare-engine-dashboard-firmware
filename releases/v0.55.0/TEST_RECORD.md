# v0.55.0 verification for the 800×480 LCD

- Build: Arduino CLI compile passed with the isolated ESP32 core and `esp32:esp32:esp32s3:FlashSize=8M,PSRAM=opi,PartitionScheme=default_8MB`. Sketch uses 1,920,686 bytes of the 3,342,336-byte app slot; global variables use 97,940 bytes.
- Binary: ESP application image header `0xE9`; 1,920,832 bytes; SHA-256 recorded in `MANIFEST.md`.
- Source review: Home PREV/NEXT visual and touch bounds changed together; the global sleep route remains the same; LIFETIME changes the displayed label only. The tyre journal writes post-NVS state on its existing SD worker, validates and flushes each append, rereads the tail before acknowledging, and reconciles an NVS sequence ahead of the file after restart. The latest-record diagnostic reads under the SD mutex. `git diff --check` passed.
- Decoder: synthetic valid, corrupt-CRC, repeated-sequence, partial-tail, and foreign-device-ID cases were checked against `tools/decode_tyredata.py`.
- Website: no ingest endpoint, device credentials, upload retry/ACK, or website state display configured; end-to-end upload is not verified or active.
- On-device installation, screen/touch, SD file creation, NEW/MOVE/SWAP/DELETE journal entries, remount recovery, and actual website delivery: pending. Preserve real tyre records until those checks can be performed deliberately.
