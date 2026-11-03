#!/usr/bin/env python3
"""Create a checked manifest for a versioned ESP32 dashboard release.

The input must be the app-only image from releases/vX.Y.Z/. The adjacent
MANIFEST.md is checked against the actual bytes before any JSON is written.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
from pathlib import Path


BOARD = "waveshare-esp32-s3-touch-lcd-7"
BOARD_LABEL = "Waveshare ESP32-S3-Touch-LCD-7"
CHANNEL = "stable"
REPOSITORY = "triss87/waveshare-engine-dashboard-firmware"
APP_SLOT_SIZE = 0x330000
IMAGE_NAME = "FuelDashboard.ino.bin"
VERSION_RE = re.compile(r"(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\Z")


def required_match(pattern: str, content: str, name: str) -> str:
    match = re.search(pattern, content, re.MULTILINE | re.IGNORECASE)
    if not match:
        raise ValueError(f"release MANIFEST.md has no {name}")
    return match.group(1).strip()


def manifest_for(version: str, firmware: Path) -> dict[str, object]:
    if not VERSION_RE.fullmatch(version):
        raise ValueError("version must be numeric MAJOR.MINOR.PATCH, without a v prefix")
    if firmware.name != IMAGE_NAME or firmware.parent.name != f"v{version}":
        raise ValueError(f"firmware must be releases/v{version}/{IMAGE_NAME}")
    if not firmware.is_file():
        raise ValueError(f"firmware image not found: {firmware}")

    release_notes = firmware.with_name("MANIFEST.md")
    if not release_notes.is_file():
        raise ValueError(f"versioned release metadata not found: {release_notes}")
    notes = release_notes.read_text(encoding="utf-8-sig")
    noted_version = required_match(r"^#\s+v([0-9]+\.[0-9]+\.[0-9]+)\s+app\s+image\s*$", notes, "version")
    noted_file = required_match(r"^-\s*File:\s*`([^`]+)`\s*$", notes, "filename")
    noted_size = required_match(r"^-\s*Size:\s*([0-9,]+)\s+bytes\s*$", notes, "size")
    noted_hash = required_match(r"^-\s*SHA-256:\s*`?([0-9A-Fa-f]{64})`?\s*$", notes, "SHA-256")
    noted_board = required_match(r"^-\s*Board:\s*([^\r\n]+)$", notes, "board")
    if noted_version != version or noted_file != IMAGE_NAME:
        raise ValueError("release metadata version or filename does not match the requested image")
    if BOARD_LABEL.casefold() not in noted_board.casefold():
        raise ValueError(f"release metadata names a different board: {noted_board}")

    image_size = firmware.stat().st_size
    if image_size < 256 or image_size > APP_SLOT_SIZE:
        raise ValueError(f"firmware size {image_size} is outside the 256–{APP_SLOT_SIZE} byte app-slot range")
    with firmware.open("rb") as stream:
        if stream.read(1) != b"\xE9":
            raise ValueError("image is not an ESP application image (missing 0xE9 header)")
        stream.seek(0)
        digest = hashlib.file_digest(stream, "sha256").hexdigest()
    if int(noted_size.replace(",", "")) != image_size:
        raise ValueError(f"release metadata size does not match the image ({image_size} bytes)")
    if noted_hash.casefold() != digest:
        raise ValueError("release metadata SHA-256 does not match the image")

    return {
        "schema": 1,
        "board": BOARD,
        "channel": CHANNEL,
        "version": version,
        "size": image_size,
        "sha256": digest,
        "firmware": f"https://github.com/{REPOSITORY}/releases/download/v{version}/{IMAGE_NAME}",
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--version", required=True, help="release version, e.g. 0.8.0")
    parser.add_argument("--firmware", required=True, type=Path, help="releases/vX.Y.Z/FuelDashboard.ino.bin")
    parser.add_argument("--output", required=True, type=Path, help="path for the release asset manifest.json")
    args = parser.parse_args()
    try:
        result = manifest_for(args.version, args.firmware)
        output = args.output.resolve()
        if output == args.firmware.resolve() or output == args.firmware.with_name("MANIFEST.md").resolve():
            raise ValueError("output may not replace release evidence")
        encoded = json.dumps(result, indent=2, ensure_ascii=True) + "\n"
        if output.exists():
            if output.read_text(encoding="utf-8") != encoded:
                raise ValueError(f"refusing to overwrite existing manifest with different contents: {output}")
            print(f"Already current: {output}")
            return 0
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_text(encoded, encoding="utf-8", newline="\n")
        print(f"Wrote {output} ({result['size']} bytes, SHA-256 {result['sha256']})")
        return 0
    except (OSError, ValueError) as exc:
        print(f"manifest error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
