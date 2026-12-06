# v0.57.0 - automatic tyre log delivery to gmt016.com

The existing tyre journal worker now sends changes directly to https://gmt016.com with verified HTTPS. It keeps unsent records on SD, retries the oldest first, and advances only after a durable device/sequence/CRC acknowledgement. Certificate time checks and HTTP requests stay in the low-priority worker; CAN and the display continue independently. Redirects are refused so device credentials cannot be forwarded elsewhere.

A saved v0.56.0 LAN-only configuration is migrated once to gmt016.com using its existing credential. New settings remain in NVS. No device token is included in this release image or website JavaScript. The live server must separately map that credential and device ID to the registration.

For the owner's already-configured GMT016 LCD: when parked, use CONNECTION -> UPDATE -> CHECK -> INSTALL. Keep power connected. After Home returns, no new pairing is required. Actual first HTTPS delivery still needs installation and a hardware check; this release does not claim that delivery has already occurred.

This release uploads the tyre activity journal. It does not add upload of the separate odometer, drive or trip logs.
