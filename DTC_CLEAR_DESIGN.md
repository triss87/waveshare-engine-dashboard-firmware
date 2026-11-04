# DTC clear controls — v0.6.0 and v0.7.0 candidates

**Status:** v0.7.0 was flashed and its read-only UI verified. No DM3, DM11, or DM22 command has been transmitted by this work. The connected ECM's support and source-address allowlist for these operations are unknown. The user will perform the live clear tests.

## Scope on the LCD

The Diagnostics source selector chooses the target module. `CLEAR ALL` means the selected module only, and runs **DM11 followed by DM3**. It does not broadcast, erase the LCD's saved History, or claim to erase permanent DTCs. The menu offers:

| Control | Request | Scope |
| --- | --- | --- |
| Tap a listed Active DTC, then CLEAR ONE DTC | DM22 control `0x11` | Its SPN/FMI at the selected source |
| Tap a listed Inactive (DM2) or Emis (DM23) DTC, then CLEAR ONE DTC | DM22 control `0x01` | Its SPN/FMI at the selected source |
| CLEAR ACTIVE | Request DM11 `0xFED3` | Active diagnostic data of the selected source |
| CLEAR INACTIVE | Request DM3 `0xFECC` | Previously active diagnostic data of the selected source |
| CLEAR ALL | DM11, then DM3 after positive acknowledgement | Active and previously active data of the selected source; LCD History is retained |

Pending DM6 and Permanent DM28 have no separate direct clear control here. In v0.7.0, Pending is included in full scans and saved History detail; the saved History tab itself has no clear target. The Emis tab's individual clear uses the *previously active* DM22 operation. A legacy conversion-method-1 fault cannot be selected because its SPN cannot be safely reconstructed by the current decoder. The actual collateral effects of DM3/DM11 on readiness, freeze frames, counters, pending faults, or emissions-history faults depend on the ECU implementation; a warning appears before sending.

## CAN frames prepared by the firmware

`SA` below is the chosen module's source address. The LCD uses source address `F8` and 250 kbit/s, 29-bit J1939 CAN IDs.

| Operation | CAN ID | DLC | Payload |
| --- | --- | --- | --- |
| DM3 request | `0x18EA[SA]F8` | 3 | `CC FE 00` |
| DM11 request | `0x18EA[SA]F8` | 3 | `D3 FE 00` |
| DM22 previous DTC request | `0x18C3[SA]F8` | 8 | `01 FF FF FF FF [SPN low] [SPN mid] [SPN high3:FMI5]` |
| DM22 active DTC request | `0x18C3[SA]F8` | 8 | `11 FF FF FF FF [SPN low] [SPN mid] [SPN high3:FMI5]` |

DM3/DM11 expect PGN `0xE800` ACK from the same module and for the same requested PGN. DM22 expects PGN `0xC300` from the same module and the same SPN/FMI, with control `0x02` or `0x12` for positive acknowledgement, `0x03` or `0x13` for a refusal. A generic positive ACK for `C300` alone does not count as completion. A negative ACK or a five-second timeout halts the operation; `CLEAR ALL` never sends DM3 after a DM11 refusal or timeout. If the second stage fails, the LCD reports a partial result.

## Send conditions and UI behavior

- The user must touch the chosen action, review the target and hold the confirmation button for 1.5 seconds. Navigation and DIM remain available, but the confirmation screen cannot be left while a submitted command awaits its acknowledgement.
- Before each send, the LCD requires its CAN controller to be in normal running mode, no detected `F8` source conflict, fresh ECM traffic, fresh vehicle speed below 0.5 km/h, and fresh engine RPM below 0.5. It may request PGN `F004` to refresh the RPM reading. If those conditions are unavailable within six seconds after the hold, nothing is sent and the LCD reports that.
- Outstanding DTC read requests finish before a clear frame is transmitted. Any in-progress manual diagnostic sweep stops when the clear menu opens. The global trip stream remains active.
- After an ACK, displayed fault buckets are invalidated. The user must tap SCAN ALL or REFRESH to reread them. An ACK means the target reported completion; the subsequent manual DTC read is needed to verify what actually changed.
- The firmware sends no repeat clear frames after a transmit failure, refusal, or timeout. It never clears on startup, page entry, source change, or a normal tap.

## Evidence and limits

- [SAE J1939-73 June 2020 preview](https://www.normsplash.com/Samples/SAE/166644571/SAE-J-1939-73-2020-en-2.pdf), pages 99–100, shows DM22 request/response controls, payload examples, and the possibility of refusal or silence from an HD OBD engine.
- [SAE J1939-73 September 2006 document supplied to UNECE](https://unece.org/fileadmin/DAM/trans/doc/2006/wp29/WP29-140-06e.pdf), sections 5.7.3, 5.7.11, and 5.7.22, specifies DM3/DM11 and DM22. Its DM3 example uses a destination-specific PGN request and an ACK.
- [AUTOSAR J1939 Diagnostic Communication Manager R24-11](https://www.autosar.org/fileadmin/standards/R24-11/CP/AUTOSAR_CP_SWS_SAEJ1939DiagnosticCommunicationManager.pdf), sections 7.7.3 and 7.7.7, describes DM3/DM11 handling and acknowledgement.
- Local `DOSER_RESEARCH/DTC_RESEARCH/FINDINGS.md` identifies `C_DM3_Addr` and `C_DM11_Addr` in the ECM calibration definitions. Their values and the ECM's acceptance of source `F8` have **not** been established. Source `F8` was proven for read requests only.

**Primary live unknowns:** Whether the CM2250SN ECM accepts destination-specific DM3 or DM11 from `F8`; whether it implements DM22; whether key-on/engine-off PGN F004 supplies a fresh zero RPM; whether a clear ACK actually removes the expected listed fault; and which other selected modules implement these public requests. A module may legitimately NACK or ignore a standard clear request. This candidate must not be described as a verified clear tool until the user's tests establish those facts.
