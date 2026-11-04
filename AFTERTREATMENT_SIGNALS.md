# Aftertreatment live CAN signals

These fields are observed **broadcasts** on the 250 kbps engine-mounted CAN tap. The display only needs to listen; there is no J1939 Request PGN associated with these three live readings. The source addresses below were observed on this truck and should be shown or checked, without assuming every vehicle assigns the same address.

| Gauge | 29-bit CAN ID observed | PGN / source | Payload, 1-based | Engineering value | Observed period |
| --- | --- | --- | --- | --- | --- |
| Outlet NOx, SPN 3226 | `0x18F00F52` | `0xF00F` / `0x52` | bytes 1–2, unsigned little-endian | `raw × 0.05 − 200` ppm | about 50 ms |
| DEF requested rate | `0x18FFC400` | `0xFFC4` / ECM `0x00` | bytes 1–4, unsigned little-endian | `raw / 6000` mL/min | about 200 ms |
| DEF estimated rate | `0x18FFC33D` | `0xFFC3` / UDA `0x3D` | bytes 1–4, unsigned little-endian | `raw / 6000` mL/min | about 200 ms |

`0xFFC3` is the UDA's **estimated average rate over the preceding 200 ms**, not a measured delivery volume. The two proprietary dosing PGNs have no established public SPN number. The five-minute normal-operation capture contains zero in both rate fields throughout; their nonzero scale is supported by ECM firmware arithmetic and calibration definitions, **not yet by a nonzero live sample**. Do not label the estimated rate “actual delivered quantity.” No cumulative delivered-volume field has been verified in these broadcasts. The calibration defines internal `P_UTD_vm_InjTotalAccumCmd` as total urea consumption based on injection rate, but no public CAN mapping for that parameter has been established.

For the v0.10.0 trip display, a fresh valid UDA rate report contributes one 200 ms estimated-volume sample: `raw × 0.01 mL/h × (0.2/3600) h ÷ 1000 mL/L = raw / 1,800,000,000 L`. This runs on every dashboard page and skips missed or invalid reports; it does not fill gaps by holding the last rate. From v0.11.0 the total is labelled `DEF`, persists with trip distance and fuel, and has its own reset in the UDA card. Nonzero-rate accumulation awaits a physical comparison.

## Validity and freshness

- For NOx, the existing decoder treats raw values above `0xFAFF` as unavailable; `0xFFFF` is a common example. A numeric field may still be negative after the −200 ppm offset. Raw `0x0000` mathematically gives −200 ppm; sensor warm-up/status bits have **not** been decoded, so a negative number alone does not prove a fault or a valid gas concentration.
- For either dosing rate, reject a short payload or a raw count above `1,800,000` (the selected calibration's 5 mL/s engineering maximum). Reserved high counts must not be displayed as flow. The ECM receive handler also treats special high counts as invalid.
- Mark dosing readings stale after 1 second without a fresh frame; mark NOx stale after 2 seconds. These are display freshness choices from the earlier passive monitor, not J1939 protocol timeouts. Show an unavailable indication when stale or invalid. Do not hold the last valid number indefinitely.
- Source `0x52` was captured for outlet NOx on this truck. It is an observed address, not proof of a fixed NOx sensor address on every installation. The display can match PGN `0xF00F` and show the sending source.

## Evidence

- [Passive live decoder](../../tools/live_aftertreatment_com4.py): lines 1–6, 22–35, and 51–65 identify the requested/estimated sources, decode both rate fields, and distinguish the UDA estimate from measured volume. [NOx decoder](../../tools/live_nox_com4.py): lines 4–5 and 59–65 give the SPN 3226 byte order and scale.
- [ECM command packer](../../firmware_exports/DS10001cm2250__1_.bin/function_001ad070.txt): lines 32–41 multiply the ECM fixed-point rate by 360000, shift right 11, and place the result in the first four command bytes. [ECM UDA receive handler](../../firmware_exports/DS10001cm2250__1_.bin/recovered_001ac8a0.txt): lines 18–25 and 51–92 reassemble the first four UDA status bytes and convert the rate to an ECM parameter.
- [Calibration definitions](../../definitions/BDG_5.30.0.4_3409280.00_cb0dc8226f.md): lines 43936–43950 define `V_UIM_fl_InjRateCmd_FxPt` in ml/s with a 1/2048 multiplier; lines 29458–29473 define `J39_UD_EstUreaInjRate` and its 200 ms averaging; lines 32920–32939 define the internal cumulative parameter.
- [Recorded CAN frames](../../live_capture/waveshare_COM4_2000000_20261025T142354Z.frames.csv): line 51 has outlet NOx `0x18F00F52`, payload `32214CE005BFFFFF`. Its first two bytes are raw `0x2132` = 8498, or **224.9 ppm**. Lines 3 and 5 show `0x18FFC400` and `0x18FFC33D` with zero rates. The [capture summary](../../live_capture/waveshare_COM4_2000000_20261025T142354Z.summary.json) counts 159 outlet frames and 40 of each dose frame in 8 seconds. The [five-minute analysis](../../LIVE_CAPTURE_2026-10-07_5MIN.md) at line 29 confirms all requested and estimated rate bytes were zero in that longer run.
- [Protocol analysis](../../J1939_PROTOCOL.md): lines 47–59 derive the outgoing rate scale and lines 67–75 map the estimated-rate receive field. Older paragraphs in that running report say the IDs were inferred before the later live captures; the recorded CAN frames above confirm the IDs on this truck.
