# v0.3.4 CAN reconnect test — 2 November 2026

COM5: app-only flash at `0x10000`, esptool data hash verified. Bootloader, partition table, and trip/Engine settings were preserved. After the flash, serial showed `state=1` (RUNNING), fresh FEF1/FEF2, and trip fuel accumulating.

During a 180-second capture, the user disconnected and reconnected only the LCD CAN branch with the truck stationary. The log shows `ECM=0`, frozen frame count 1461, and trip fuel holding at 7.777 L during the later disconnected interval. It then shows:

```text
CAN bus-off recovery started count=1 tx_failed=0 bus_errors=39146
CAN recovery complete; controller restarted
CAN request state=1 recoveries=1 page=ENGINE engine_requests=138 frames=1500 ECM=1 FEF2_age=139 FEF1_age=342 rate=3.00 ... trip_L=7.777 ...
CAN request state=1 recoveries=1 page=ENGINE engine_requests=149 frames=1608 ECM=1 FEF2_age=139 FEF1_age=343 rate=2.95 ... trip_L=7.778 ...
```

The user confirmed: “Reconnected; gauges resumed.” No LCD reset appears between the later stale readings and the recovery/fresh readings. An earlier `rst:0x1 (POWERON)` appears in this capture before the later disconnect sequence; its cause was not determined. The full raw log is `can_reconnect_serial.log` in this release directory.

The top-left RGB display artifact fixed in the preceding candidate has not been conclusively ruled out over longer operation. Continue observing it and issue a separate version if it returns.
