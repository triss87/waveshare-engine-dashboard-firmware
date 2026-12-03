# v0.52.1 — 800×480 LCD

Buttons throughout the LCD now use the rounded outline shape of the Home PREV/NEXT controls. The existing labels, button positions, and touch areas are retained. Cards have more pronounced rounded corners, and their decorative colour tabs are gone. The coloured tyre group headings remain because they identify units rather than decorate individual cards.

The CAN and SD indicator centres use bright pure green (`#00FF00`) and red (`#FF0000`). This LCD renders in RGB565, so the fourth zero supplied with each colour is not an alpha channel in the firmware.

This release includes the v0.52.0 CONNECTIONS, UDA button, and Point to Point 2 logging changes. When parked, open the current firmware's update screen, tap CHECK, and hold INSTALL for v0.52.1. On v0.52.0 the route is CONNECTION → UPDATE; on older firmware UPDATE is directly on Home page 2. Keep the LCD powered until Home returns. On-device visual and touch verification of v0.52.1 is pending.
