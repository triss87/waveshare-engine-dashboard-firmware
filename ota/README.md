# Dashboard OTA release assets

The LCD checks a public, stable GitHub Release manifest at:

`https://github.com/triss87/waveshare-engine-dashboard-firmware/releases/latest/download/manifest.json`

Each release must include **both** `manifest.json` and the exact versioned
`FuelDashboard.ino.bin`. The manifest refers to the versioned release URL, so
the device cannot accidentally download a binary from a later `latest` release.
The GitHub repository must exist and have public releases before the LCD can
retrieve these files; a repository or release returning HTTP 404 is not ready.

## Publish a tested version

1. Follow the dashboard's `VERSIONING.md` process: build, verify on the LCD,
   archive `releases/vX.Y.Z/FuelDashboard.ino.bin` and its `MANIFEST.md`, then
   commit and tag that version. Keep earlier releases unchanged.
2. From the dashboard repository, make the OTA JSON asset:

   ```powershell
   python ota/make_manifest.py --version 0.8.3 --firmware releases/v0.8.3/FuelDashboard.ino.bin --output releases/v0.8.3/manifest.json
   ```

   The generator checks the ESP image header, image size against the 0x330000
   byte app slot, and the version, board, size, and SHA-256 in `MANIFEST.md`.
   It refuses to overwrite an existing, different `manifest.json`.
3. Upload **the two files from that same version** to a public GitHub Release
   tagged `vX.Y.Z` in `triss87/waveshare-engine-dashboard-firmware`. For
   example, after creating the repository and authenticating `gh`:

   ```powershell
   gh release create v0.8.3 releases/v0.8.3/FuelDashboard.ino.bin releases/v0.8.3/manifest.json --repo triss87/waveshare-engine-dashboard-firmware --title "v0.8.3" --notes "Dashboard firmware v0.8.3"
   ```

4. Before using the LCD's Install button, check that the `latest/download`
   manifest URL serves this exact JSON and that its versioned firmware URL
   serves the image with the recorded byte length and SHA-256. GitHub may
   redirect release-asset downloads; the LCD's HTTPS client must validate the
   redirected host too.

The LCD should show the available version and require an explicit install
confirmation. It must compare the downloaded bytes with `size` and `sha256`
**before** marking the inactive OTA slot bootable. The two app slots and
`otadata` are already present in the 8 MB partition layout.

The `manifest.json` inside each `releases/vX.Y.Z/` directory is a generated,
version-specific release asset. Never alter an already published release asset
in place.
