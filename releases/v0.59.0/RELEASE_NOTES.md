# v0.59.0 — Engine Hours parameter

ENGINE HOURS is now an option on page 2 of the Engine parameter picker. Select it in any Engine window to monitor the ECM's total engine operating hours, shown to two decimal places. Existing parameter IDs and saved window assignments are unchanged.

The gauge reads J1939 PGN `FEE5` (65253), SPN 247 from ECM source address `00`: the first four payload bytes are a little-endian unsigned count at 0.05 hours per bit. It rejects reserved/unavailable values and stale replies. Because HOURS is an on-request PGN, the LCD asks for it at most once every ten seconds, only while an Engine Hours window is visible. It sends a standard read-only J1939 request; no counter or trip storage is changed.

Archived truck captures show the ECM responding to `FEE5` requests with `F3 41 02 00`, or 7,397.75 hours. These captures came from the earlier public backbone. An on-device check on the LCD's current engine-side connection is still required.

When parked, install through CONNECTION → UPDATE → CHECK → hold INSTALL, keeping the LCD powered until it restarts. Then open Engine, tap a window, go to picker page 2 and choose ENGINE HOURS. The value may take one request/reply cycle to appear; `--` means no fresh valid ECM reply.
