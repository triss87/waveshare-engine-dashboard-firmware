# v0.46.0 — 800×480 LCD

Holding RESET on Trip Economy or either Point to Point counter now opens a choice: **CURRENT ODO** resets from the live ECM readings, while **ENTER START ODO** looks up that kilometre in the SD odometer log. The LCD shows the logged odometer and ECM total fuel, the current readings, and the recalculated trip distance and corrected fuel before you hold to apply. You can enter a whole kilometre or the logged reading with three decimals. A missing or unusable log entry leaves the trip unchanged.

The current-odometer path keeps the existing refuelling prompt and automatic fuel correction behavior. A historical trip start does not alter the refill calibration interval. The lookup reads at most 5 MiB of recent log records in small chunks; the Lifespan readings and kilometre logger are unchanged.

Install on the 800×480 LCD through UPDATE → CHECK → INSTALL when parked. The new touch flow still needs confirmation on the LCD after installation.
