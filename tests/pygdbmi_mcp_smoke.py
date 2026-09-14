#!/usr/bin/env python3
"""Black-box the live kernel stub through the real MCP stdio server."""

from __future__ import annotations

import argparse
import json
import os
import shutil
import sys
from pathlib import Path
from typing import Any

import anyio
from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client


def find_key(value: Any, key: str) -> Any:
    if isinstance(value, dict):
        if key in value:
            return value[key]
        for child in value.values():
            found = find_key(child, key)
            if found is not None:
                return found
    elif isinstance(value, list):
        for child in value:
            found = find_key(child, key)
            if found is not None:
                return found
    return None


async def exercise(args: argparse.Namespace) -> None:
    executable = shutil.which(args.mcp_executable)
    if executable is None:
        raise FileNotFoundError(
            f"MCP executable not found: {args.mcp_executable}"
        )
    parameters = StdioServerParameters(
        command=str(executable),
        env={**os.environ, "PYTHONUNBUFFERED": "1"},
    )
    session_id: str | None = None

    async with stdio_client(parameters, errlog=sys.stderr) as (  # noqa: SIM117
        reader,
        writer,
    ):
        async with ClientSession(reader, writer) as mcp_session:
            initialized = await mcp_session.initialize()
            if "gdb_wait_for_stop" not in initialized.instructions:
                raise AssertionError("unexpected MCP server instructions")
            catalog = await mcp_session.list_tools()
            tool_names = {tool.name for tool in catalog.tools}
            required = {
                "gdb_start",
                "gdb_connect_profile",
                "gdb_registers",
                "gdb_disassemble",
                "gdb_breakpoint",
                "gdb_continue",
                "gdb_wait_for_stop",
                "gdb_memory",
                "gdb_memory_write",
                "gdb_step",
                "gdb_delete_breakpoint",
                "gdb_watchpoint",
                "gdb_interrupt",
                "gdb_stop",
            }
            if args.symbols_json:
                required.update(
                    {"gdb_command", "gdb_context", "gdb_load_symbols_json"}
                )
            if missing := required - tool_names:
                raise AssertionError(f"MCP tool catalog is missing {sorted(missing)}")

            async def call(
                operation: str, name: str, arguments: dict[str, Any]
            ) -> dict[str, Any]:
                reply = await mcp_session.call_tool(name, arguments)
                envelope = reply.structuredContent
                if reply.isError or not isinstance(envelope, dict):
                    raise AssertionError(f"{operation}: MCP transport error: {reply}")
                if not envelope.get("ok"):
                    raise AssertionError(f"{operation}: {envelope.get('error')}")
                return envelope

            async def wait_after(stop_id: int, operation: str) -> dict[str, Any]:
                reply = await call(
                    operation,
                    "gdb_wait_for_stop",
                    {
                        "session_id": session_id,
                        "after_stop_id": stop_id,
                        "timeout_sec": 15,
                    },
                )
                if reply["result"].get("reason") != "stopped":
                    raise AssertionError(f"{operation}: {reply['result']}")
                return reply

            try:
                started = await call(
                    "start",
                    "gdb_start",
                    {
                        "gdb_path": args.gdb,
                        "gdb_args": ["-q", "--nx"],
                        "inferior_tty": False,
                    },
                )
                session_id = started["result"]["session_id"]
                connected = await call(
                    "connect profile",
                    "gdb_connect_profile",
                    {
                        "session_id": session_id,
                        "profile": {
                            "architecture": "mips:isa32r2",
                            "endian": args.endian,
                            "target": f"{args.host}:{args.port}",
                            "commands": ["set confirm off", "set mipsfpu none"],
                        },
                    },
                )
                if connected["session"]["run_state"] != "stopped":
                    raise AssertionError("connect profile did not produce a real stop")

                if args.symbols_json:
                    expected_symbols = len(
                        json.loads(Path(args.symbols_json).read_text(encoding="utf-8"))
                    )
                    imported = await call(
                        "kernel symbol import",
                        "gdb_load_symbols_json",
                        {
                            "session_id": session_id,
                            "file": args.symbols_json,
                            "format": "exports",
                            "binary_path": args.symbols_elf,
                        },
                    )
                    accepted = int(imported["result"].get("accepted", 0))
                    rejected = int(imported["result"].get("rejected", 0))
                    if accepted != expected_symbols or rejected:
                        raise AssertionError(
                            "kernel symbol import lost entries "
                            f"(expected={expected_symbols}, accepted={accepted}, "
                            f"rejected={rejected}): {imported}"
                        )
                    lookup = await call(
                        "kernel symbol lookup",
                        "gdb_command",
                        {
                            "session_id": session_id,
                            "command": "info address kmem_cache_alloc",
                        },
                    )
                    if "kmem_cache_alloc" not in str(lookup["result"]):
                        raise AssertionError(f"imported symbol was not visible: {lookup}")

                registers = (
                    await call(
                        "register read",
                        "gdb_registers",
                        {"session_id": session_id, "names": ["pc", "sp", "a0"]},
                    )
                )["result"]["registers"]
                if not all(int(registers[name], 0) for name in ("pc", "sp")):
                    raise AssertionError(f"invalid initial registers: {registers}")
                await call(
                    "disassemble",
                    "gdb_disassemble",
                    {
                        "session_id": session_id,
                        "start": args.point,
                        "num_bytes": 20,
                    },
                )

                breakpoint = await call(
                    "breakpoint",
                    "gdb_breakpoint",
                    {
                        "session_id": session_id,
                        "location": (
                            "kgdbstub_selftest_point"
                            if args.symbols_json
                            else f"*{args.point}"
                        ),
                    },
                )
                breakpoint_number = int(find_key(breakpoint["result"], "number"))
                baseline = breakpoint["session"]["stop_id"]
                await call(
                    "continue to breakpoint",
                    "gdb_continue",
                    {"session_id": session_id},
                )
                stopped = await wait_after(baseline, "breakpoint stop")
                if args.symbols_json:
                    context = await call(
                        "symbolized stop context",
                        "gdb_context",
                        {
                            "session_id": session_id,
                            "backtrace_depth": 3,
                            "instruction_count": 3,
                            "register_set": "general",
                            "include_locals": False,
                        },
                    )
                    if "kgdbstub_selftest_point" not in str(context["result"]):
                        raise AssertionError(
                            f"breakpoint context was not symbolized: {context}"
                        )

                await call(
                    "memory read",
                    "gdb_memory",
                    {"session_id": session_id, "address": args.memory, "count": 4},
                )
                await call(
                    "memory write",
                    "gdb_memory_write",
                    {
                        "session_id": session_id,
                        "address": args.memory,
                        "bytes_hex": "efbeadde",
                    },
                )
                memory = await call(
                    "memory verify",
                    "gdb_memory",
                    {"session_id": session_id, "address": args.memory, "count": 4},
                )
                if "efbeadde" not in str(memory["result"]).lower():
                    raise AssertionError(
                        f"memory write did not round-trip: {memory['result']}"
                    )

                baseline = stopped["session"]["stop_id"]
                await call(
                    "instruction step",
                    "gdb_step",
                    {"session_id": session_id, "instruction": True},
                )
                await wait_after(baseline, "instruction-step stop")
                await call(
                    "delete breakpoint",
                    "gdb_delete_breakpoint",
                    {
                        "session_id": session_id,
                        "breakpoint_number": breakpoint_number,
                    },
                )

                if not args.skip_watchpoints:
                    for label, options in (
                        ("write watchpoint", {}),
                        ("read watchpoint", {"read": True}),
                        ("access watchpoint", {"access": True}),
                    ):
                        watched = await call(
                            label,
                            "gdb_watchpoint",
                            {
                                "session_id": session_id,
                                "expression": f"*(unsigned int *){args.watch}",
                                **options,
                            },
                        )
                        watch_number = int(find_key(watched["result"], "number"))
                        baseline = watched["session"]["stop_id"]
                        await call(
                            f"continue to {label}",
                            "gdb_continue",
                            {"session_id": session_id},
                        )
                        watch_stop = await wait_after(baseline, f"{label} stop")
                        if "watch" not in str(watch_stop["result"]).lower():
                            raise AssertionError(
                                f"{label} was misreported: {watch_stop['result']}"
                            )
                        baseline = watch_stop["session"]["stop_id"]
                        await call(
                            f"{label} instruction step",
                            "gdb_step",
                            {"session_id": session_id, "instruction": True},
                        )
                        await wait_after(
                            baseline, f"{label} instruction-step stop"
                        )
                        await call(
                            f"delete {label}",
                            "gdb_delete_breakpoint",
                            {
                                "session_id": session_id,
                                "breakpoint_number": watch_number,
                            },
                        )

                await call(
                    "continue before interrupt",
                    "gdb_continue",
                    {"session_id": session_id},
                )
                interrupted = await call(
                    "asynchronous interrupt",
                    "gdb_interrupt",
                    {"session_id": session_id, "timeout_sec": 10},
                )
                if interrupted["session"]["run_state"] != "stopped":
                    raise AssertionError(
                        f"interrupt did not stop target: {interrupted}"
                    )

                await call(
                    "detach",
                    "gdb_stop",
                    {"session_id": session_id, "policy": "detach"},
                )
                session_id = None
            finally:
                if session_id is not None:
                    await mcp_session.call_tool(
                        "gdb_stop", {"session_id": session_id, "policy": "detach"}
                    )

    print(
        f"pygdbmi-mcp stdio smoke: PASS ({len(tool_names)} tools, real server process)"
    )


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", required=True)
    parser.add_argument("--port", type=int, default=4447)
    parser.add_argument("--point", required=True, help="selftest function address")
    parser.add_argument("--watch", required=True, help="selftest data address")
    parser.add_argument("--memory", required=True, help="stable writable test address")
    parser.add_argument("--endian", choices=("little", "big"), default="little")
    parser.add_argument("--mcp-executable", default="pygdbmi-mcp")
    parser.add_argument("--gdb", default="gdb-multiarch")
    parser.add_argument("--symbols-json", help="normalized kallsyms JSON to import")
    parser.add_argument("--symbols-elf", help="symbol companion ELF used by the importer")
    parser.add_argument(
        "--skip-watchpoints",
        action="store_true",
        help="skip CP0 watchpoint cases when the emulated CPU has no IRW bits",
    )
    args = parser.parse_args()
    if bool(args.symbols_json) != bool(args.symbols_elf):
        parser.error("--symbols-json and --symbols-elf must be provided together")
    anyio.run(exercise, args)


if __name__ == "__main__":
    main()
