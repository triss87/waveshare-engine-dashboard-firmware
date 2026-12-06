# v0.57.0 verification

- Final sequential Arduino CLI compile passed for the recorded FQBN and isolated 3.2.0 SDK. Generated tyre_sync.cpp matches the final source apart from Arduino's line directive. ESP image header, embedded 0.57.0 version and OTA size limit verified.
- Firmware source review: HTTPS uses the ESP certificate bundle and default hostname verification, network time is required, redirects are disabled, response acknowledgement headers have fixed bounds, exact device/sequence/CRC checks remain, and credentials stay in NVS. The worker stack is 16 KiB; SD read and upload retry remain off the display/CAN loop.
- Server tests passed 8/8: durable append, duplicate ACK, CRC rejection, device/token mapping, restart/partial-tail recovery, ambiguous-write retry, cleared journal and header-only restart.
- Live gmt016.com authenticated device checkpoint returned HTTP 200 for the configured LCD with sequence 0. Missing device credential returned 401; unsigned browser tyre state returned 403; unsigned dashboard redirected to login. No synthetic tyre events were written to production.
- One-time credential configuration on the physical v0.56.0 LCD returned saved; subsequent diagnostics showed configured=true, started=true, and one pending record. The public server has matching protected startup configuration for GMT016.
- Build recovery: an overlapping initial link encountered a toolchain invalid-property-table failure. The duplicate build was stopped; the final sequential compile and image checks passed. Only the final image is archived here.
- Pending on physical v0.57.0: install/boot, TLS heap and stack behavior, actual journal delivery/acknowledgement, dashboard refresh, and outage/restart retry. Do not represent these as passed before hardware verification.
