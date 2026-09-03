#!/usr/bin/env python3
"""Run one command through the router's raw BusyBox telnet shell."""

from __future__ import annotations

import argparse
import re
import socket
import sys
import time

MARKER = "__KGDBSTUB_SHELL_RC__="


def strip_telnet(data: bytes) -> bytes:
    """Drop the three-byte WILL/WONT/DO/DONT negotiations telnetd emits."""
    return re.sub(rb"\xff[\xfb-\xfe].", b"", data)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", default="192.168.1.1")
    parser.add_argument("--port", type=int, default=4445)
    parser.add_argument("--timeout", type=float, default=12.0)
    parser.add_argument("--command", required=True)
    args = parser.parse_args()

    deadline = time.monotonic() + args.timeout
    sock = socket.create_connection((args.host, args.port), timeout=args.timeout)
    sock.settimeout(0.25)
    output = bytearray()
    try:
        # Give the tiny telnetd time to fork ash and emit its negotiation.
        time.sleep(0.15)
        body = args.command.rstrip().rstrip(";")
        command = f"{body}\nkgdbstub_rc=$?; echo {MARKER}$kgdbstub_rc\n"
        sock.sendall(command.encode())
        while time.monotonic() < deadline:
            try:
                chunk = sock.recv(4096)
            except TimeoutError:
                continue
            if not chunk:
                break
            output.extend(chunk)
            if re.search(rb"__KGDBSTUB_SHELL_RC__=\d+", strip_telnet(bytes(output))):
                break
    finally:
        sock.close()

    clean = strip_telnet(bytes(output)).decode("utf-8", "replace")
    match = re.search(rf"{re.escape(MARKER)}(\d+)", clean)
    if not match:
        sys.stdout.write(clean)
        raise SystemExit("router shell timed out before returning status")
    visible = clean[: match.start()]
    sys.stdout.write(visible)
    raise SystemExit(int(match.group(1)))


if __name__ == "__main__":
    main()
