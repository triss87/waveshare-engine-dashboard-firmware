# v0.58.1 verification

- Final compile passed for the recorded SDK/FQBN. Generated updater/uploader source, ESP header, embedded version and OTA limit checked.
- OTA pause occurs inside the OTA task. New uploader requests stop while OTA is busy, cooperative task deletion releases its stack, and an idle-task delay allows reclamation. The normal main-loop retry resumes uploads afterward. No credential, cursor or SD log is removed.
- Idle checkpoint polling removed; pending records trigger reconciliation and retry. Server data loss is reconciled with the next pending record.
- Both server streams passed 13 automated tests. Public HTTPS device authentication, private browser state and registration mapping passed. Existing tyre checkpoint 10 was retained; no synthetic production records were submitted.
- Installed v0.57.0 failed HTTPS updating with minimum internal heap 268 bytes. Temporary upload disable plus physical restart restored free heap to 107400 bytes, minimum 102068; CAN and SD remained active.
- Pending hardware checks: v0.58.1 boot, credential restoration after the temporary recovery, odometer catch-up, idle traffic, OTA pause/resume, TLS heap/stack behavior and outage retry.
