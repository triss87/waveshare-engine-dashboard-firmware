# v0.3.0 hardware verification — 2 November 2026

- Flashed the 435,536-byte app image to COM5 at `0x10000` on the connected Waveshare ESP32-S3-Touch-LCD-7. Esptool verified the flash hash. SHA-256: `2F6DC31062DE622CC21EBDFAFB895B2CBC5AB4B930A6B6876FCFF7178D06A9E2`.
- After normal reset, COM5 reported `FuelDashboard v0.3.0 starting`, successful board/touch/backlight initialization, and `Engine layout loaded: 2 windows`.
- The user saw live RPM and oil pressure, added a third card for actual rail pressure, confirmed all three were live, and confirmed the six-card grid fits.
- The user reduced the layout to five, reset the board, and confirmed the five cards and the third card's rail selection persisted.
- The user added/selected oil temperature, commanded rail pressure, and coolant temperature. All six cards showed plausible live values.
- The ignored local log `build8m/v0.3.0_verification_serial.log` shows `engine_requests=295` unchanged over multiple one-second samples on `page=SELECT PARAMETER`, while `trip_L` increased from 3.826 to 3.828 L. Requests resumed on return to Engine.
- The ignored local log `build8m/v0.3.0_home_gate_serial.log` shows `engine_requests=612` unchanged for more than ten one-second Home samples while FEF1/FEF2 were fresh and `trip_L` increased from 3.864 to 3.872 L. The Home page serial title is `ENGINE DASHBOARD`.
- The user confirmed DIM turns the backlight off and touch wakes it while on the parameter picker, and BACK returns to Engine. COM5 logged `Backlight off by DIM x=690 y=36`, `Backlight on by touch x=640 y=92`, and `Open page: ENGINE`.

Serial captures are ignored by Git but retained in `build8m/` on this machine. The user provided the visual checks; no independent photo of the six-card screen was taken.
