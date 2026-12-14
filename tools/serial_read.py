#!/usr/bin/env python3
"""Minimal stdlib-only serial log reader for macOS USB CDC (/dev/cu.usbmodem*)."""
import argparse
import os
import select
import sys
import termios
import time


def open_serial(port: str, baud: int) -> int:
    fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    attrs = termios.tcgetattr(fd)
    # Raw mode, 8N1, no flow control
    attrs[0] = 0  # iflag
    attrs[1] = 0  # oflag
    attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL  # cflag
    attrs[3] = 0  # lflag
    baud_const = getattr(termios, f"B{baud}", termios.B115200)
    attrs[4] = baud_const
    attrs[5] = baud_const
    attrs[6][termios.VMIN] = 0
    attrs[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    return fd


def main() -> int:
    p = argparse.ArgumentParser(description="Capture serial output from ESP32-S3 USB CDC.")
    p.add_argument("--port", default="/dev/cu.usbmodem101")
    p.add_argument("--baud", type=int, default=115200)
    p.add_argument("--seconds", type=float, default=8.0, help="Capture duration in seconds")
    p.add_argument("--send", default=None, help="Optional ASCII string to send after opening")
    args = p.parse_args()

    # Wait briefly for USB CDC port to re-enumerate after flash/reset
    deadline = time.monotonic() + 5.0
    fd = None
    while time.monotonic() < deadline:
        try:
            fd = open_serial(args.port, args.baud)
            break
        except OSError:
            time.sleep(0.2)

    if fd is None:
        print(f"ERROR: Could not open {args.port}", file=sys.stderr)
        return 1

    try:
        if args.send:
            os.write(fd, args.send.encode("utf-8"))
        end = time.monotonic() + args.seconds
        while time.monotonic() < end:
            remaining = max(0.05, end - time.monotonic())
            r, _, _ = select.select([fd], [], [], min(0.25, remaining))
            if r:
                try:
                    chunk = os.read(fd, 4096)
                    if chunk:
                        sys.stdout.write(chunk.decode("utf-8", errors="replace"))
                        sys.stdout.flush()
                except BlockingIOError:
                    pass
    finally:
        os.close(fd)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
