# On-device Wi-Fi setup and recovery

## Use the LCD

1. Open **UPDATE** from Home and tap **SET WI-FI** or **CHANGE WI-FI**.
2. Select a visible 2.4 GHz network. If no network appears, tap **RESCAN** or **ENTER NETWORK** and type its exact SSID.
3. Enter the password on the LCD. **SHOW** lets you review it before tapping **CONNECT**. Leave the password blank only for an open network.
4. The Update page shows **CONNECTING**, then **CONNECTED** or an error. A failed password or unavailable network leaves the previous saved credentials intact. Return to **CHANGE WI-FI** to retry.
5. Once connected, tap **CHECK** for firmware releases. Hold **INSTALL** for two seconds when a newer release is offered, with the vehicle parked and engine off.

The LCD does not need a phone setup network or laptop to join an ordinary 2.4 GHz network after v0.9.1 is installed. The password is entered and stored on the LCD; it need not be sent through this chat.

## What v0.9.1 repairs

The v0.9.0 Update page began a Wi-Fi scan while it was still trying to join the old saved network. If the scan call failed, the picker did not open, leaving both **RESCAN** and manual SSID entry inaccessible. v0.9.1 opens the picker first, stops the old association, retries transient scan failures, and always leaves manual entry available. A failed candidate network is never written over the prior saved credentials. After a successful connection, the new SSID and password are stored together in one verified NVS record; legacy separate keys are removed after that record is verified.

The first v0.9.1 repair of a device stranded by the v0.9.0 scan failure used the CH343 COM5 programming cable. Subsequent releases can use the normal HTTPS updater after Wi-Fi has been changed successfully.
