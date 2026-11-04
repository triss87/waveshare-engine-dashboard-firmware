# Diagnostics scan and saved History — current v0.10.2

## Five tabs

| LCD tab | Data source | Meaning |
| --- | --- | --- |
| ACTIVE | J1939 DM1, PGN `FECA` | Currently active DTCs |
| INACTIVE | J1939 DM2, PGN `FECB` | Previously active DTCs |
| EMIS | J1939 DM23, PGN `FDB5` | Emission-related, previously MIL-on DTCs |
| PERMANENT | J1939 DM28, PGN `FD80` | OBD permanent DTCs reported by the module |
| HISTORY | LCD nonvolatile storage | Completed scan snapshots saved by this dashboard |

J1939 DM6 Pending (`FECF`) is still requested in every full scan and is included in the saved snapshot count and DTC detail. It has no dedicated tab in this layout.

## Scan controls

- Opening Diagnostics, changing tabs, and changing module send no diagnostic read request.
- SCAN ALL on ACTIVE or HISTORY manually performs one full scan of DM1, DM2, DM6, DM23, and DM28 for the selected module.
- REFRESH on INACTIVE, EMIS, or PERMANENT manually requests that tab's PGN.
- Leaving Diagnostics stops any unfinished manual sweep or queued request. Trip fuel and speed reads still run globally. Engine-only reads remain confined to Engine.
- Passive DM1 broadcasts may update ACTIVE without the LCD transmitting a request. That is reception, not an automatic scan.

## Saved History

After all five categories reply to a manually requested full scan, the LCD compares the source, DTCs, and category counts with the last saved snapshot. It saves a new snapshot only when those data change, so identical manual repeats do not write flash. The first complete scan is saved even when all categories contain zero DTCs. A timeout or refusal in any category prevents that incomplete scan from being stored as a complete snapshot.

The LCD retains the eight most recent changed snapshots. Each snapshot stores the selected module source address, an increasing scan number, resettable trip distance at the scan, counts for all five J1939 categories, and up to 24 SPN/FMI/category entries. If more than 24 entries exist, the detail page indicates truncation. HISTORY filters snapshots to the selected source. Tap a snapshot to page through its saved DTC details. These are past observations; they do not reflect current ECM fault state and cannot be selected as a clear target.

The LCD has no verified wall clock in this firmware. The scan number provides order; trip distance is only a travel marker and can return to zero after a trip reset. The History archive is stored separately from trip and Engine window settings in the `dtcscans` NVS namespace. It is not erased by a DM3, DM11, or DM22 acknowledgement.

**Historical verification:** v0.7.0 was flashed and hash-verified on COM5. The user confirmed all five tabs, a saved History entry and its DTC detail page, DIM/wake there, and History persistence after RESET. Its now-removed AUTO control was tested at that time; the serial log recorded two complete automatic full scans with ECM `00` returning 0 Active, 8 Inactive, 0 Pending, 7 Emis, and 0 Permanent entries. No DTC clear command was transmitted during development. See the v0.10.2 test record for the manual-only behavior.
