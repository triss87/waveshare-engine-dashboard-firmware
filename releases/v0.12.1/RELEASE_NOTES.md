# Engine Dashboard v0.12.1

The four new Engine choices in v0.12.0 all showed `--` on the LCD, although older engine gauges and the Trip & Economy torque gauges were live. This update requests the relevant ECM PGN when a selected Boost Pressure, Battery Voltage, Intake Air Temperature, or Charge Air Temperature window has received no complete frame for 2.5 seconds. Requests are limited to one per second per PGN and stop while fresh frames arrive. The LCD can enter its existing request mode when one of these new fields is selected and missing.

The Engine serial log now includes last receive and request ages for `FEF5`, `FEF6`, and `FEF7`. This identifies unanswered requests if a reading remains blank. An unavailable `FF` Intake Air field still shows `--`.

v0.12.0's separate driver-command and actual-torque cards and the smaller house/Zzz icons were confirmed working on the LCD. This corrective app image awaits an on-device request-and-reply check. The update preserves saved Engine choices, trip and DEF totals, Wi-Fi credentials, and scan history.
