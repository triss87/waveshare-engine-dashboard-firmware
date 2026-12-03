#!/usr/bin/env python3
"""Validate and inspect a TYR1 /logs/tyredata.bin tyre activity journal."""

import argparse
from datetime import datetime, timedelta, timezone
import math
from pathlib import Path
import struct
import zlib


HEADER_SIZE = 24
RECORD_SIZE = 400
SLOT_COUNT = 42
VALID_MASK = (1 << SLOT_COUNT) - 1
GROUPS = ("steer", "drive", "trailer 1", "dolly", "trailer 2")
ACTIONS = {1: "NEW", 2: "MOVE", 3: "SWAP", 4: "DELETE", 5: "SET LIFE", 6: "RECOVERY"}
MAX_VIRTUAL_KM = 10_000_000


def require(condition, message):
    if not condition:
        raise ValueError(message)


def parse_device_id(value):
    try:
        device_id = int(value, 0)
    except ValueError as exc:
        raise argparse.ArgumentTypeError("device ID must be decimal or 0x-prefixed hex") from exc
    if not 0 < device_id < 1 << 64:
        raise argparse.ArgumentTypeError("device ID must be a nonzero 64-bit value")
    return device_id


def read_header(file, expected_device_id):
    header = file.read(HEADER_SIZE)
    require(len(header) == HEADER_SIZE, f"file is shorter than the {HEADER_SIZE}-byte TYR1 header")
    magic, version, record_size, reserved, device_id = struct.unpack("<4sIIIQ", header)
    require(magic == b"TYR1", f"bad magic {magic!r}; expected TYR1")
    require(version == 1, f"unsupported TYR1 version {version}; expected 1")
    require(record_size == RECORD_SIZE, f"record length {record_size}; expected {RECORD_SIZE}")
    require(reserved == 0, f"header reserved field is {reserved}; expected 0")
    require(device_id != 0, "device ID is zero")
    if expected_device_id is not None:
        require(device_id == expected_device_id,
                f"device ID 0x{device_id:016X} does not match expected 0x{expected_device_id:016X}")
    return device_id


def decode_record(data, index, previous_sequence):
    where = f"record {index} (offset {HEADER_SIZE + (index - 1) * RECORD_SIZE})"
    require(len(data) == RECORD_SIZE, f"{where}: short read ({len(data)} bytes)")
    stored_crc = struct.unpack_from("<I", data, 396)[0]
    calculated_crc = zlib.crc32(data[:396]) & 0xFFFFFFFF
    require(stored_crc == calculated_crc,
            f"{where}: CRC32 0x{stored_crc:08X} does not match 0x{calculated_crc:08X}")

    sequence, action, source, destination, reserved = struct.unpack_from("<IBBBB", data, 0)
    affected_mask, utc_seconds, uptime_ms, virtual_km, active_mask = struct.unpack_from(
        "<QIIdQ", data, 8)
    baselines = struct.unpack_from("<42d", data, 40)
    life_limits = struct.unpack_from("<5I", data, 376)

    require(sequence > previous_sequence,
            f"{where}: sequence {sequence} is not greater than previous {previous_sequence}")
    require(action in ACTIONS, f"{where}: unknown action {action}")
    require(reserved == 0, f"{where}: reserved byte is {reserved}; expected 0")
    require(affected_mask & ~VALID_MASK == 0, f"{where}: affected mask has bits beyond slot 42")
    require(active_mask & ~VALID_MASK == 0, f"{where}: active mask has bits beyond slot 42")
    require(math.isfinite(virtual_km) and 0 <= virtual_km < MAX_VIRTUAL_KM,
            f"{where}: invalid virtual kilometres {virtual_km}")

    if action in (1, 4):
        require(affected_mask != 0 and source == 0 and destination == 0,
                f"{where}: NEW/DELETE requires a nonzero mask and zero source/destination")
    elif action in (2, 3):
        require(1 <= source <= SLOT_COUNT and 1 <= destination <= SLOT_COUNT and source != destination,
                f"{where}: MOVE/SWAP requires two different tyre slots (1..42)")
        expected_mask = (1 << (source - 1)) | (1 << (destination - 1))
        require(affected_mask == expected_mask,
                f"{where}: MOVE/SWAP affected mask does not match source and destination")
    elif action == 5:
        require(source < len(GROUPS) and destination == 0 and affected_mask == 0,
                f"{where}: SET LIFE requires a group (0..4), zero destination and zero mask")
    else:
        require(source == 0 and destination == 0 and affected_mask == 0,
                f"{where}: RECOVERY requires zero source, destination and mask")

    for slot, baseline in enumerate(baselines, 1):
        active = bool(active_mask & (1 << (slot - 1)))
        if active:
            require(math.isfinite(baseline) and 0 <= baseline < MAX_VIRTUAL_KM,
                    f"{where}: slot {slot} has invalid active baseline {baseline}")
        else:
            require(baseline == 0.0,
                    f"{where}: inactive slot {slot} has nonzero baseline {baseline}")
    for group, limit in zip(GROUPS, life_limits):
        require(10 <= limit <= 1_000_000,
                f"{where}: {group} life limit {limit} km is outside 10..1000000")

    return sequence, action, source, destination, affected_mask, utc_seconds, uptime_ms, virtual_km, active_mask, baselines, life_limits


def utc_text(seconds):
    if not seconds:
        return "unknown"
    instant = datetime(1970, 1, 1, tzinfo=timezone.utc) + timedelta(seconds=seconds)
    return instant.isoformat(timespec="seconds")


def inspect(path, expected_device_id, latest_full):
    size = path.stat().st_size
    require(size >= HEADER_SIZE, f"file is {size} bytes; TYR1 header requires {HEADER_SIZE}")
    require(size <= 0xFFFFFFFF, f"file is {size} bytes; LCD file size limit is 4294967295")
    payload_size = size - HEADER_SIZE
    require(payload_size % RECORD_SIZE == 0,
            f"file has a {payload_size % RECORD_SIZE}-byte partial record tail; expected {RECORD_SIZE}-byte alignment")
    count = payload_size // RECORD_SIZE

    with path.open("rb") as file:
        device_id = read_header(file, expected_device_id)
        print(f"TYR1 version=1 device_id=0x{device_id:016X} record_bytes={RECORD_SIZE} records={count}")
        previous_sequence = 0
        latest = None
        for index in range(1, count + 1):
            latest = decode_record(file.read(RECORD_SIZE), index, previous_sequence)
            (sequence, action, source, destination, mask, utc_seconds, uptime_ms,
             virtual_km, active_mask, _, _) = latest
            previous_sequence = sequence
            if action == 5:
                route = f"group={GROUPS[source]}"
            elif action in (2, 3):
                route = f"src={source} dst={destination}"
            else:
                route = "src=- dst=-"
            print(f"{index:>5} seq={sequence} {ACTIONS[action]:<8} {route} "
                  f"mask=0x{mask:011X} utc={utc_text(utc_seconds)} "
                  f"uptime_ms={uptime_ms} virtual_km={virtual_km:.3f} "
                  f"active={active_mask.bit_count()}")

    if latest_full:
        if latest is None:
            print("No tyre snapshots in file.")
            return
        virtual_km, active_mask, baselines, life_limits = latest[7], latest[8], latest[9], latest[10]
        print("Latest life limits (km): " + ", ".join(
            f"{group}={limit}" for group, limit in zip(GROUPS, life_limits)))
        print("Latest 42 tyre slots:")
        for slot, baseline in enumerate(baselines, 1):
            if active_mask & (1 << (slot - 1)):
                print(f"  {slot:>2}: ACTIVE baseline_km={baseline:.3f} "
                      f"travelled_km={max(0.0, virtual_km - baseline):.3f}")
            else:
                print(f"  {slot:>2}: EMPTY")


def main():
    parser = argparse.ArgumentParser(
        description="Read-only validator for the LCD's /logs/tyredata.bin (TYR1) activity journal.",
        epilog=("Example: python decode_tyredata.py tyredata.bin --latest-full "
                "--device-id 0xAABBCCDDEEFF. The header ID is always checked nonzero; "
                "use --device-id to verify it belongs to a particular LCD."))
    parser.add_argument("file", type=Path, help="downloaded tyredata.bin file")
    parser.add_argument("--device-id", type=parse_device_id,
                        help="expected eFuse device ID, decimal or 0x-prefixed hex")
    parser.add_argument("--latest-full", action="store_true",
                        help="show all 42 slot states and five life limits from the latest snapshot")
    args = parser.parse_args()
    try:
        inspect(args.file, args.device_id, args.latest_full)
    except (OSError, ValueError) as exc:
        parser.exit(2, f"error: {exc}\n")


if __name__ == "__main__":
    main()
