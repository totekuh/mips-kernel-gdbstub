#!/usr/bin/env python3
"""Exercise an already-loaded kgdbstub on physical hardware."""

from __future__ import annotations

import argparse
import os
import subprocess
import time
from pathlib import Path

from qemu_integration import (
    run_gdb,
    run_gdb_watchpoint,
    run_mcp,
    run_rsp_interrupt,
)
from rsp_smoke import RSP


def run_rsp_smoke(host: str, port: int, break_base: str | None) -> None:
    command = [
        os.fspath(Path(__file__).with_name("rsp_smoke.py")),
        "--host",
        host,
        "--port",
        str(port),
    ]
    if break_base:
        command.extend(["--break-base", break_base])
    subprocess.run(command, check=True, timeout=45)


def run_disconnect_cleanup(host: str, port: int, point: str) -> None:
    first = RSP(host, port)
    original = ""
    try:
        if "PacketSize=fff" not in first.send("qSupported"):
            raise AssertionError("disconnect session negotiation failed")
        if not first.send("?").startswith("T02"):
            raise AssertionError("disconnect session did not attach cleanly")
        original = first.send(f"m{int(point, 0):x},4")
        if first.send(f"Z0,{int(point, 0):x},4") != "OK":
            raise AssertionError("disconnect breakpoint insertion failed")
    finally:
        first.close()

    time.sleep(0.5)
    recovered = RSP(host, port)
    try:
        if "PacketSize=fff" not in recovered.send("qSupported"):
            raise AssertionError("stub did not accept a post-disconnect client")
        if recovered.send(f"m{int(point, 0):x},4") != original:
            raise AssertionError("abrupt disconnect left a BREAK in target text")
        if recovered.send("D") != "OK":
            raise AssertionError("post-disconnect detach failed")
    finally:
        recovered.close()
    print("RSP abrupt disconnect cleanup: PASS")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", required=True)
    parser.add_argument("--port", type=int, default=4447)
    parser.add_argument("--point", required=True)
    parser.add_argument("--watch", required=True)
    parser.add_argument("--memory", required=True)
    parser.add_argument("--gdb", default="gdb-multiarch")
    parser.add_argument(
        "--watchpoints",
        choices=("enabled", "disabled", "skip"),
        required=True,
    )
    parser.add_argument("--interrupt-rounds", type=int, default=3)
    parser.add_argument("--capacity-test", action="store_true")
    parser.add_argument("--mcp-python")
    parser.add_argument("--mcp-executable", default="pygdbmi-mcp")
    parser.add_argument("--symbols-json")
    parser.add_argument("--symbols-elf")
    args = parser.parse_args()
    if args.interrupt_rounds < 1:
        parser.error("--interrupt-rounds must be positive")
    if bool(args.symbols_json) != bool(args.symbols_elf):
        parser.error("--symbols-json and --symbols-elf must be provided together")
    if args.symbols_json and not args.mcp_python:
        parser.error("symbol validation requires --mcp-python")

    run_rsp_smoke(args.host, args.port, args.point if args.capacity_test else None)
    run_gdb(args.gdb, args.host, args.port, args.point, args.memory, 45)
    run_disconnect_cleanup(args.host, args.port, args.point)
    for _ in range(args.interrupt_rounds):
        run_rsp_interrupt(args.host, args.port)

    if args.watchpoints != "skip":
        available = run_gdb_watchpoint(
            args.gdb, args.host, args.port, args.watch, 45
        )
        expected = args.watchpoints == "enabled"
        if available != expected:
            raise AssertionError(
                f"watchpoint policy mismatch: expected {args.watchpoints}"
            )

    if args.mcp_python:
        run_mcp(
            args.mcp_python,
            args.mcp_executable,
            args.gdb,
            args.host,
            args.port,
            args.point,
            args.watch,
            args.memory,
            90,
            skip_watchpoints=args.watchpoints != "enabled",
            symbols_json=args.symbols_json,
            symbols_elf=args.symbols_elf,
        )
    print("Physical target integration: PASS")


if __name__ == "__main__":
    main()
