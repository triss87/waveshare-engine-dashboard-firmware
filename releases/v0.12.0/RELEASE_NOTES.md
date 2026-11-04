# Engine Dashboard v0.12.0

Engine now offers Boost Pressure, Battery Voltage, Intake Air Temperature, and Charge Air Temperature as four new choices for its six configurable windows. Previously saved window choices keep their existing parameter numbers. The twelve-choice picker uses a three-column layout.

Trip & Economy has a second row with Driver Command and Actual Torque as separate percentages of engine reference torque. The fuel, economy, trip, and DEF counters keep their existing reset behavior. The house and Zzz drawings are smaller while their touch areas remain unchanged.

These readings use ECM broadcasts observed in the archived truck capture. That capture marks Intake Air Temperature unavailable, so that window will show `--` unless the ECM starts reporting SPN 172. See `ENGINE_SIGNAL_EVIDENCE.md` in the source repository for byte mappings and limits.

The app image is built and validated, but the new screen layout and readings await an on-device check after OTA installation.
