# v0.12.0 engine and torque signals

The mappings below use the ECM's source address `0x00` on this truck. Byte numbers are one-based and refer to the eight-byte J1939 payload. The archived backbone capture confirms the payload positions and availability. On v0.12.0 the user confirmed that all four new Engine choices showed `--`, while older Engine gauges and the live-data footer worked. The separate Trip & Economy torque gauges and smaller header icons worked. The current LCD backbone therefore needs live PGN discovery and, when a selected PGN is absent, a directed request; v0.12.1 adds that request fallback.

| Display | PGN / SPN | Bytes | Conversion | Archived ECM example |
| --- | --- | --- | --- | --- |
| Boost pressure | `FEF6` / 102 | 2 | raw × 2 kPa | `FF 00 47 FF FF FF FF FF` → 0 kPa at idle |
| Charge air temperature | `FEF6` / 105 | 3 | raw − 40 °C | same payload → 31 °C |
| Intake air temperature | `FEF5` / 172 | 6 | raw − 40 °C | `C8 FF FF 14 24 FF FF FF` → unavailable |
| Battery voltage | `FEF7` / 168 | 5–6, little-endian | raw × 0.05 V | `FF FF FF FF 00 01 FF FF` → 12.8 V |
| Driver command | `F004` / 512 | 2 | raw − 125 percent | `50 7D 81 BE 12 00 04 81` → 0% |
| Actual torque | `F004` / 513 | 3 | raw − 125 percent | same payload → 4% |

The sample comes from [`waveshare_COM4_2000000_20260929T121825Z.j1939.csv`](../../live_capture/waveshare_COM4_2000000_20260929T121825Z.j1939.csv). That capture has 2,250 `F004`, 90 `FEF6`, 45 `FEF7`, and 45 `FEF5` ECM frames. Every sampled `FEF5` intake-air byte is `FF`, the J1939 unavailable marker. A later v0.12.1 on-device check showed a plausible Intake Air value, so the live ECM response differs from that archived sample. The LCD does not substitute ambient or manifold temperature for this field.

The ECM definitions describe `Charge_Tmptr` as intake manifold temperature and relate it to `Intake_Manifold_Temperature`, supporting SPN 105 as the charge-air gauge. SPN 52 is **intercooler liquid** temperature, so it is not used for charge air. The torque numbers are percentages of engine reference torque, not N·m. Driver command is the EEC1 driver's-demand torque value, which can include cruise or road-speed governor demand; it is not a direct accelerator-pedal percentage.

Primary protocol references: [SAE J1939-71](https://forge.codesys.com/forge/talk/CODESYS-V2/thread/e3add933b3/dbf2/attachment/SAEJ1939_71.pdf) defines the PGNs, SPNs, bytes and scaling; [California Air Resources Board J1939 example](https://ww2.arb.ca.gov/sites/default/files/barcu/regact/2021/hdim2021/appgsuppchapterb.pdf) gives a decoded `FEF6` example; [DEIF J1939 measurement table](https://documentation.deif.com/r/ie-150-agc-150-engine-communication-4189341302-uk/generic-j1939/general/j1939-measurements) confirms the `FEF5` and `FEF6` positions.
