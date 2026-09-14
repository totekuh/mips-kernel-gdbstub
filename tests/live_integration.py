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
from smp_collision import run_smp_break_collision, run_smp_watch_collisions


def run_smp_collision_suite(args: argparse.Namespace) -> None:
    epoch = int(time.monotonic_ns() & 0x7FFFFFFF) or 1
    expected = int(args.expected_cpu_mask, 0)
    run_smp_break_collision(
        args.host,
        args.port,
        int(args.point, 0),
        int(args.break_cpus, 0),
        int(args.break_epoch, 0),
        int(args.break_ready, 0),
        expected,
        epoch,
        args.endian,
    )
    run_smp_watch_collisions(
        args.host,
        args.port,
        int(args.watch, 0),
        int(args.watch_cpus, 0),
        int(args.watch_epoch, 0),
        int(args.watch_ready, 0),
        expected,
        epoch,
        args.endian,
    )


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


def run_running_watch_disconnect_cleanup(
    host: str, port: int, watch: str
) -> None:
    """Drop the socket while a live CP0 watchpoint is about to fire."""
    address = int(watch, 0)
    first = RSP(host, port, timeout=10.0)
    try:
        if "PacketSize=fff" not in first.send("qSupported"):
            raise AssertionError("watch disconnect negotiation failed")
        if not first.send("?").startswith("T02"):
            raise AssertionError("watch disconnect did not attach cleanly")
        if first.send(f"Z2,{address:x},4") != "OK":
            raise AssertionError("watch disconnect insertion failed")
        first.sock.sendall(RSP.frame(b"c"))
        if first._byte() != b"+":
            raise AssertionError("watch disconnect continue was not acknowledged")
    finally:
        first.close()

    # The selftest writes every quarter second; allow the stop/send failure and
    # server-side breakpoint cleanup to finish before checking a new session.
    time.sleep(1.0)
    recovered = RSP(host, port, timeout=10.0)
    try:
        if "PacketSize=fff" not in recovered.send("qSupported"):
            raise AssertionError("stub did not recover from running watch disconnect")
        if not recovered.send("?").startswith("T02"):
            raise AssertionError("post-watch-disconnect attach failed")
        if recovered.send(f"Z2,{address:x},4") != "OK":
            raise AssertionError("running disconnect leaked a hardware watchpoint")
        if recovered.send(f"z2,{address:x},4") != "OK":
            raise AssertionError("post-disconnect watchpoint removal failed")
        if recovered.send("D") != "OK":
            raise AssertionError("post-watch-disconnect detach failed")
    finally:
        recovered.close()
    print("RSP running watchpoint disconnect cleanup: PASS")


def run_watch_capacity(host: str, port: int, watch: str, memory: str) -> None:
    """Verify the live CPU's two usable R/W slots and slot reclamation."""
    addresses = (int(watch, 0), int(memory, 0), int(memory, 0) + 8)
    rsp = RSP(host, port, timeout=10.0)
    try:
        if "PacketSize=fff" not in rsp.send("qSupported"):
            raise AssertionError("watch capacity negotiation failed")
        if not rsp.send("?").startswith("T02"):
            raise AssertionError("watch capacity did not attach cleanly")
        if rsp.send("Z2,0,4") != "E01":
            raise AssertionError("watchpoint accepted a user-space/null address")
        if rsp.send(f"Z2,{addresses[0]:x},4") != "OK":
            raise AssertionError("first hardware watchpoint was rejected")
        if rsp.send(f"Z2,{addresses[0]:x},4") != "OK":
            raise AssertionError("duplicate hardware watchpoint was not idempotent")
        if rsp.send(f"Z2,{addresses[1]:x},4") != "OK":
            raise AssertionError("second hardware watchpoint was rejected")
        if rsp.send(f"Z2,{addresses[2]:x},4") != "E01":
            raise AssertionError("hardware watchpoint capacity was not enforced")
        if rsp.send(f"z2,{addresses[0]:x},4") != "OK":
            raise AssertionError("first hardware watchpoint removal failed")
        if rsp.send(f"Z2,{addresses[2]:x},4") != "OK":
            raise AssertionError("freed hardware watchpoint slot was not reusable")
        for address in addresses[1:]:
            if rsp.send(f"z2,{address:x},4") != "OK":
                raise AssertionError("hardware watchpoint cleanup failed")
        if rsp.send("D") != "OK":
            raise AssertionError("watch capacity detach failed")
    finally:
        rsp.close()
    print("RSP hardware watchpoint capacity/reuse: PASS (2 slots)")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", required=True)
    parser.add_argument("--port", type=int, default=4447)
    parser.add_argument("--point", required=True)
    parser.add_argument("--watch", required=True)
    parser.add_argument("--memory", required=True)
    parser.add_argument("--gdb", default="gdb-multiarch")
    parser.add_argument("--endian", choices=("little", "big"), default="little")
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
    parser.add_argument("--break-cpus")
    parser.add_argument("--break-epoch")
    parser.add_argument("--break-ready")
    parser.add_argument("--watch-cpus")
    parser.add_argument("--watch-epoch")
    parser.add_argument("--watch-ready")
    parser.add_argument("--expected-cpu-mask")
    args = parser.parse_args()
    if args.interrupt_rounds < 1:
        parser.error("--interrupt-rounds must be positive")
    if bool(args.symbols_json) != bool(args.symbols_elf):
        parser.error("--symbols-json and --symbols-elf must be provided together")
    if args.symbols_json and not args.mcp_python:
        parser.error("symbol validation requires --mcp-python")
    smp_args = (
        args.break_cpus,
        args.break_epoch,
        args.break_ready,
        args.watch_cpus,
        args.watch_epoch,
        args.watch_ready,
        args.expected_cpu_mask,
    )
    if any(smp_args) and not all(smp_args):
        parser.error("all SMP collision addresses and --expected-cpu-mask are required")
    if all(smp_args) and args.watchpoints != "enabled":
        parser.error("SMP collision coverage requires enabled watchpoints")

    if all(smp_args):
        run_smp_collision_suite(args)
    run_rsp_smoke(args.host, args.port, args.point if args.capacity_test else None)
    run_gdb(
        args.gdb, args.host, args.port, args.point, args.memory,
        args.endian, 45
    )
    run_disconnect_cleanup(args.host, args.port, args.point)
    if args.watchpoints == "enabled":
        run_watch_capacity(args.host, args.port, args.watch, args.memory)
        run_running_watch_disconnect_cleanup(args.host, args.port, args.watch)
    for _ in range(args.interrupt_rounds):
        run_rsp_interrupt(args.host, args.port)

    if args.watchpoints != "skip":
        available = run_gdb_watchpoint(
            args.gdb, args.host, args.port, args.watch, args.endian, 45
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
            args.endian,
            90,
            skip_watchpoints=args.watchpoints != "enabled",
            symbols_json=args.symbols_json,
            symbols_elf=args.symbols_elf,
        )
    print("Physical target integration: PASS")


if __name__ == "__main__":
    main()
