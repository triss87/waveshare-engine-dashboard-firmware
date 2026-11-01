# Dashboard project instructions

The user requires a distinct recorded version for every addition or update to this dashboard. Before changing firmware or UI, inspect `VERSIONING.md`. For each completed update, bump `VERSION`, keep the firmware's `APP_VERSION` and visible version label in sync, add a `CHANGELOG.md` entry, archive the tested app image and its hash under a new `releases/vX.Y.Z/` directory, commit, and create an annotated tag. Do not overwrite a prior release. Keep the global DIM and touch-to-wake behavior available on every future screen and folder.
