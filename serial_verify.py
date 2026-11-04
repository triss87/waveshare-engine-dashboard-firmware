"""Capture a short COM5 diagnostic log from the Waveshare fuel dashboard."""

import argparse
import sys
import time

import serial


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", default="COM5")
    parser.add_argument("--seconds", type=float, default=45)
    parser.add_argument("--output", required=True)
    args = parser.parse_args()
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(errors="replace")

    port = serial.serial_for_url(
        args.port, baudrate=115200, timeout=0.25, do_not_open=True
    )
    port.dtr = False
    port.rts = False
    port.open()
    with port, open(args.output, "w", encoding="utf-8") as output:
        deadline = time.monotonic() + args.seconds
        while time.monotonic() < deadline:
            line = port.readline().decode("utf-8", errors="replace").strip()
            if line:
                print(line, file=output, flush=True)
                print(line, flush=True)


if __name__ == "__main__":
    main()
