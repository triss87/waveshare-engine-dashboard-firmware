#!/usr/bin/env python3
"""Download the LCD's append-only odometer log in bounded HTTP chunks."""

from __future__ import annotations

import argparse
import hashlib
import os
import struct
import tempfile
import time
from pathlib import Path
from urllib.error import HTTPError, URLError
from urllib.request import urlopen


CHUNK_BYTES = 512
HEADER = struct.Struct("<4I")
RECORD = struct.Struct("<4I")


def get_chunk(host: str, offset: int) -> tuple[bytes, int]:
    url = f"http://{host}/diag/log/odometer?offset={offset}"
    for attempt in range(4):
        try:
            with urlopen(url, timeout=5) as response:
                if response.status != 200:
                    raise RuntimeError(f"offset {offset}: HTTP {response.status}")
                size = int(response.headers["X-Log-Size"])
                returned_offset = int(response.headers["X-Log-Offset"])
                if returned_offset != offset:
                    raise RuntimeError(f"offset {offset}: device returned {returned_offset}")
                return response.read(), size
        except HTTPError as error:
            if error.code != 503 or attempt == 3:
                raise RuntimeError(f"offset {offset}: HTTP {error.code}") from error
        except URLError as error:
            if attempt == 3:
                raise RuntimeError(f"offset {offset}: {error.reason}") from error
        time.sleep(0.25 * (attempt + 1))
    raise AssertionError("unreachable retry path")


def download(host: str, output: Path) -> tuple[int, int, str]:
    if output.exists():
        raise FileExistsError(f"refusing to overwrite {output}")
    data = bytearray()
    snapshot_size = None
    while snapshot_size is None or len(data) < snapshot_size:
        chunk, current_size = get_chunk(host, len(data))
        if snapshot_size is None:
            snapshot_size = current_size
            if snapshot_size < HEADER.size or (snapshot_size - HEADER.size) % RECORD.size:
                raise ValueError(f"invalid file size from LCD: {snapshot_size}")
        if current_size < snapshot_size:
            raise RuntimeError("the LCD log shrank during download; retry")
        wanted = min(CHUNK_BYTES, snapshot_size - len(data))
        if len(chunk) < wanted or len(chunk) > CHUNK_BYTES:
            raise RuntimeError(f"offset {len(data)}: expected {wanted} bytes, got {len(chunk)}")
        data.extend(chunk[:wanted])
    magic, version, record_size, reserved = HEADER.unpack_from(data)
    if (magic, version, record_size, reserved) != (0x314F444F, 1, RECORD.size, 0):
        raise ValueError("the downloaded file does not have a valid ODO1 header")
    output.parent.mkdir(parents=True, exist_ok=True)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(dir=output.parent, prefix=output.name + ".",
                                         suffix=".part", delete=False) as file:
            temporary = Path(file.name)
            file.write(data)
            file.flush()
            os.fsync(file.fileno())
        os.replace(temporary, output)
        temporary = None
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)
    digest = hashlib.sha256(data).hexdigest()
    return len(data), (len(data) - HEADER.size) // RECORD.size, digest


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", required=True, help="LCD Wi-Fi IP address")
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    size, records, digest = download(args.host, args.output)
    print(f"Saved {args.output} ({size} bytes, {records} records, SHA-256 {digest})")


if __name__ == "__main__":
    main()
