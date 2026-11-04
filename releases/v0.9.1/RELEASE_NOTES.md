# Engine Dashboard v0.9.1

This update repairs Wi-Fi changes when the previously saved network is unavailable. The network picker now always opens, even if a scan fails, and keeps Rescan and Enter Network available. The LCD stops the old connection attempt before scanning and retries if the radio is briefly busy.

The Update page identifies connected, connecting, and offline states. A new password is saved only after the LCD connects to that network, so a failed attempt leaves the earlier saved network intact. The v0.9.0 Aftertreatment gauges and other dashboard pages remain available.
