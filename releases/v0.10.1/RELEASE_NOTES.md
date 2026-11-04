# Engine Dashboard v0.10.1

The three Aftertreatment gauges now show their values, units, and freshness without the PGN and source-address captions. The dashboard still reads the same NOx and DEF reports internally.

Wireless Update no longer checks vehicle speed or engine state. Holding INSTALL for two seconds still starts a checked download and app-only update; the display restarts when installation completes.

The app installs the GPIO interrupt service before panel initialization. This targets an intermittent `ipc1` stack overflow observed when v0.10.0 registered the touch interrupt during boot. The trip, fuel, and estimated DEF totals from v0.10.0 remain saved.
