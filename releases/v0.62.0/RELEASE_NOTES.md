# v0.62.0 - engine hours with odometer records

Request and capture validated ECM engine hours in the background, independently of the visible Engine gauge. Each new whole-kilometre odometer event captures the exact 0.05-hour raw count when fresh; missing or stale readings remain unavailable.

New fixed 32-byte TEL1 records combine odometer, fuel, time, uptime and engine hours. Original ODO1 records and the existing tyre/trip/DEF formats remain intact. The background SD worker recovers an interrupted combined append without inventing historical engine hours. The HTTPS uploader sends pending records with exact durable acknowledgements and retry using the existing saved device credential. Older odometer history finishes through its existing stream, then new kilometre samples use the combined stream. There is no extra idle Internet polling.

The website's Engine Hours card refreshes from the latest received combined sample alongside the Odometer card. The timestamp indicates when hours was recorded. Hours does not get a new website sample while stationary without a new odometer event.

When parked, install through CONNECTIONS -> UPDATE -> CHECK -> INSTALL with power connected. No new pairing is required. After installation, actual ECM reception, a new kilometre sample and cloud delivery still need hardware verification. All v0.61.0 UI/tyre/DEF behavior is included.
