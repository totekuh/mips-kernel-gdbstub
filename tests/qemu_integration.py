#!/usr/bin/env python3
"""Boot a target profile in QEMU and test its module through real GDB and RSP."""

from __future__ import annotations

import argparse
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Literal

from rsp_smoke import RSP, expect
from smp_collision import (
    attach_rsp,
    read_word,
    run_smp_break_collision,
    run_smp_watch_collisions,
    wait_word_mask,
    write_word,
)

ByteOrder = Literal["little", "big"]

SELFTEST_RE = re.compile(
    rb"kgdbstub: selftest point=([0-9a-fA-F]+) watch=([0-9a-fA-F]+) "
    rb"memory=([0-9a-fA-F]+)"
)
SMP_SELFTEST_RE = re.compile(
    rb"break_cpus=([0-9a-fA-F]+) break_epoch=([0-9a-fA-F]+) "
    rb"break_ready=([0-9a-fA-F]+).*?watch_cpus=([0-9a-fA-F]+) "
    rb"watch_epoch=([0-9a-fA-F]+) watch_ready=([0-9a-fA-F]+)"
)
TRACE_SELFTEST_RE = re.compile(
    rb"trace_cpus=([0-9a-fA-F]+) trace_epoch=([0-9a-fA-F]+) "
    rb"trace_ready=([0-9a-fA-F]+)"
)
TRACE_ARM_RE = re.compile(
    rb"kgdbstub: (?:one-shot )?trace armed addr=([0-9a-fA-F]+) "
    rb"insn=([0-9a-fA-F]+)"
)
BRANCH_TEST_RE = re.compile(
    rb"kgdbstub: branch_tests "
    rb"bltz=([0-9a-fA-F]+) bgez=([0-9a-fA-F]+) "
    rb"beq=([0-9a-fA-F]+) bne=([0-9a-fA-F]+) "
    rb"blez=([0-9a-fA-F]+) bgtz=([0-9a-fA-F]+) "
    rb"j=([0-9a-fA-F]+) jal=([0-9a-fA-F]+) "
    rb"jr_nop=([0-9a-fA-F]+) jalr_nop=([0-9a-fA-F]+)"
)
TRACE_REPORT_RE = re.compile(
    rb"QEMU_KGDBSTUB_TRACE_BEGIN\r?\n(.*?)"
    rb"QEMU_KGDBSTUB_TRACE_END",
    re.DOTALL,
)
TIMEOUT_REPORT_RE = re.compile(
    rb"QEMU_KGDBSTUB_TIMEOUT_BEGIN\r?\n(.*?)"
    rb"QEMU_KGDBSTUB_TIMEOUT_END",
    re.DOTALL,
)
KERNEL_FAILURE_RE = re.compile(
    rb"(?:Kernel panic|BUG:|WARNING:|\bOops\b|Unable to handle kernel|"
    rb"Kernel bug detected|Call Trace:|"
    rb"---\[ end trace|cut here|soft lockup|hard LOCKUP|rcu[^\n]*detected stall|"
    rb"hung task|blocked for more than|kgdbstub: failed|target did not resume|"
    rb"kgdbstub: module insertion error)",
    re.IGNORECASE,
)


def free_port() -> int:
    # TOCTOU: port can be grabbed between close and QEMU bind.  QEMU's
    # -netdev user accepts no pre-bound fd, so SO_REUSEADDR on the stub
    # side is the only mitigation.  Retrying the whole boot is the fallback.
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        return int(listener.getsockname()[1])


def _diagnose_load_failure(data: bytes) -> str:
    """Extract which init stage failed from guest log."""
    stages = [
        (b"kgdbstub: target=", "target_validate"),
        (b"kgdbstub: vectors hooked", "trap_hook_init"),
        (b"kgdbstub: trace armed", "trace_init"),
        (b"kgdbstub: selftest point=", "selftest_start"),
        (b"kgdbstub: listening on TCP", "gdb_server_start"),
    ]
    last_passed = "none"
    for marker, name in stages:
        if marker in data:
            last_passed = name
    next_stage_idx = [i for i, (m, _) in enumerate(stages) if m in data]
    failed_stage = "unknown"
    if next_stage_idx:
        highest = max(next_stage_idx)
        if highest + 1 < len(stages):
            failed_stage = stages[highest + 1][1]
        else:
            failed_stage = "after " + stages[highest][1]
    return f"last passed: {last_passed}, likely failed: {failed_stage}"


def wait_for_guest(
    log: Path, process: subprocess.Popen[bytes], timeout: float
) -> tuple[str, str, str]:
    deadline = time.monotonic() + timeout
    last = b""
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise RuntimeError(
                f"QEMU exited with {process.returncode}\n{log.read_text(errors='replace')[-8000:]}"
            )
        last = log.read_bytes()
        if len(last) > 1_000_000 and b"QEMU_KGDBSTUB_READY" not in last:
            raise RuntimeError(
                f"guest log exceeded 1MB without READY marker — boot is stuck\n"
                f"{last[-8000:].decode(errors='replace')}"
            )
        failed = re.search(rb"QEMU_KGDBSTUB_(?:OPEN|READ|LOAD)_FAILED", last)
        if failed:
            diag = _diagnose_load_failure(last)
            raise RuntimeError(
                f"guest module loader failed: {failed.group().decode()} ({diag})\n"
                f"{last[-8000:].decode(errors='replace')}"
            )
        match = SELFTEST_RE.search(last)
        if match and b"QEMU_KGDBSTUB_READY" in last:
            groups = match.groups()
            return ("0x" + groups[0].decode(), "0x" + groups[1].decode(), "0x" + groups[2].decode())
        time.sleep(0.1)
    raise TimeoutError(f"guest did not become ready\n{last[-8000:].decode(errors='replace')}")


def wait_for_port(port: int, timeout: float) -> None:
    deadline = time.monotonic() + timeout
    last_error: OSError | None = None
    while time.monotonic() < deadline:
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.2):
                pass
            # Let the stub finish its accept/close cycle before the real client.
            time.sleep(0.05)
            return
        except OSError as exc:
            last_error = exc
            time.sleep(0.1)
    raise TimeoutError(f"GDB port {port} did not open within {timeout}s (last: {last_error})")


def smp_selftest_addresses(log: Path) -> tuple[int, ...]:
    match = SMP_SELFTEST_RE.search(log.read_bytes())
    if not match:
        raise AssertionError("guest log lacks SMP self-test control addresses")
    return tuple(int(group, 16) for group in match.groups())


def trace_selftest_addresses(log: Path) -> tuple[int, ...]:
    match = TRACE_SELFTEST_RE.search(log.read_bytes())
    if not match:
        raise AssertionError("guest log lacks trace self-test control addresses")
    return tuple(int(group, 16) for group in match.groups())


def trace_armed_address(log: Path) -> int:
    # Caller must ensure the arm marker exists (wait_for_guest or
    # wait_for_log_marker) before calling — this does a single read.
    match = TRACE_ARM_RE.search(log.read_bytes())
    if not match:
        raise AssertionError("guest log lacks the armed trace address")
    return int(match.group(1), 16)


def branch_test_addresses(log: Path) -> dict[str, int] | None:
    match = BRANCH_TEST_RE.search(log.read_bytes())
    if not match:
        return None
    names = [
        "bltz",
        "bgez",
        "beq",
        "bne",
        "blez",
        "bgtz",
        "j",
        "jal",
        "jr_nop",
        "jalr_nop",
    ]
    return {name: int(group, 16) for name, group in zip(names, match.groups())}


def wait_for_log_marker(
    log: Path, process: subprocess.Popen[bytes], marker: bytes, timeout: float
) -> bytes:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        data = log.read_bytes()
        if marker in data:
            return data
        if b"QEMU_KGDBSTUB_UNLOAD_FAILED" in data:
            raise AssertionError(
                f"guest failed to unload trace module\n{data[-12000:].decode(errors='replace')}"
            )
        if process.poll() is not None:
            raise RuntimeError(
                f"QEMU exited before {marker!r} ({process.returncode})\n"
                f"{data[-12000:].decode(errors='replace')}"
            )
        time.sleep(0.05)
    raise TimeoutError(
        f"guest did not publish {marker!r}\n{log.read_text(errors='replace')[-12000:]}"
    )


def parse_trace_report(data: bytes) -> dict[str, str]:
    match = TRACE_REPORT_RE.search(data)
    if not match:
        raise AssertionError("guest log lacks a complete trace report")
    fields: dict[str, str] = {}
    for raw_line in match.group(1).replace(b"\r", b"").splitlines():
        key, separator, value = raw_line.partition(b":")
        if separator:
            value = value.strip()
            # Extract the leading scalar token only — printk from other
            # contexts can interleave after the value on the same line
            # (e.g. "1kgdbstub: GDB disconnected").  Keys are exact
            # because each line is split on the first colon.
            scalar = re.match(rb"(?:0x[0-9a-fA-F]+|-?[0-9]+|[A-Za-z_]+)", value)
            fields[key.decode()] = (scalar.group(0) if scalar else value).decode()
    return fields


def parse_timeout_report(data: bytes) -> dict[str, str]:
    match = TIMEOUT_REPORT_RE.search(data)
    if not match:
        raise AssertionError("guest log lacks a complete timeout report")
    fields: dict[str, str] = {}
    for raw_line in match.group(1).replace(b"\r", b"").splitlines():
        key, separator, value = raw_line.partition(b":")
        if separator:
            fields[key.decode()] = value.strip().decode()
    return fields


def run_unresponsive_timeout(host: str, port: int, point: int, endian: ByteOrder) -> None:
    rsp = attach_rsp(host, port)
    try:
        original = read_word(rsp, point, endian)
        if rsp.send(f"Z0,{point:x},4") != "OK":
            raise AssertionError("timeout breakpoint insertion failed")
        rsp.sock.sendall(RSP.frame(b"c"))
        if rsp._byte() != b"+":
            raise AssertionError("timeout continue was not acknowledged")
        stop = rsp.recv_reply()
        if not stop.startswith("T05"):
            raise AssertionError(f"timeout stop was malformed: {stop!r}")

        # Withhold the stop ACK until well after the 300 ms target timeout.
        # The stub's stop_timeout fires, auto-resumes the target, and returns
        # to WAIT_STOP.  Close the socket so the stub detects disconnect and
        # runs detach_target, freeing the port for a recovery client.
        time.sleep(0.8)
    finally:
        rsp.close()

    deadline = time.monotonic() + 2.0
    recovered: RSP | None = None
    attempts = 0
    while time.monotonic() < deadline:
        attempts += 1
        try:
            recovered = RSP(host, port, timeout=0.5)
            if "PacketSize=fff" in recovered.send("qSupported"):
                break
            print(f"  timeout recovery attempt {attempts}: connected but negotiation failed")
            recovered.close()
            recovered = None
        except OSError as exc:
            print(f"  timeout recovery attempt {attempts}: {exc}")
            if recovered:
                recovered.close()
                recovered = None
            time.sleep(0.05)
    if recovered is None:
        raise AssertionError(
            f"stub did not accept a client after timeout ({attempts} attempts in 2s)"
        )
    try:
        restored = read_word(recovered, point, endian)
        if restored != original:
            raise AssertionError(
                f"timeout left BREAK at {point:#x}: {restored:#x} != {original:#x}"
            )
        if recovered.send("D") != "OK":
            raise AssertionError("post-timeout detach failed")
    finally:
        recovered.close()
    print("RSP unresponsive-stop timeout and late continue: PASS")


def trigger_trace_collision(
    host: str,
    port: int,
    hit_cpus: int,
    epoch_address: int,
    ready_address: int,
    trace_address: int,
    expected_cpus: int,
    epoch: int,
    endian: ByteOrder,
) -> None:
    rsp = attach_rsp(host, port, stop=False)
    try:
        write_word(rsp, hit_cpus, 0, endian)
        write_word(rsp, ready_address, 0, endian)
        write_word(rsp, epoch_address, epoch, endian)
        wait_word_mask(rsp, ready_address, expected_cpus, endian=endian)
        reply = rsp.send(f"Z0,{trace_address:x},4")
        if reply == "OK":
            raise AssertionError("RSP breakpoint stole the private trace address")
        if reply != "E10":
            raise AssertionError(f"trace collision expected E10 (EBUSY), got {reply!r}")
        rsp.sock.sendall(RSP.frame(b"c"))
        if rsp._byte() != b"+":
            raise AssertionError("trace rendezvous continue was not acknowledged")
    finally:
        rsp.close()


def validate_trace_report(fields: dict[str, str], expected_collisions: int) -> None:
    required = {
        "state": "complete",
        "hit_count": "1",
        "record_valid": "1",
        "restore_error": "0",
        "current_error": "0",
        "trap_irqs_masked": "0",
    }
    for key, expected in required.items():
        if fields.get(key) != expected:
            raise AssertionError(f"trace report {key}={fields.get(key)!r}, expected {expected!r}")
    if fields.get("current_insn") != fields.get("saved_insn"):
        raise AssertionError(
            f"trace instruction was not restored: {fields.get('current_insn')} "
            f"!= {fields.get('saved_insn')}"
        )
    if fields.get("break_addr") != fields.get("trace_addr"):
        raise AssertionError("captured BREAK address differs from trace address")
    if fields.get("epc") != fields.get("trace_addr"):
        raise AssertionError("trace did not capture the original instruction EPC")
    for key in (
        "cpu",
        "cause",
        "status",
        "trap_status",
        "a0",
        "a1",
        "a2",
        "a3",
        "sp",
        "ra",
    ):
        if key not in fields:
            raise AssertionError(f"trace report omitted {key}")
    collisions = int(fields.get("collision_count", "-1"), 0)
    if collisions < expected_collisions:
        raise AssertionError(f"trace collision count {collisions} < {expected_collisions}")


def wait_for_load_error(
    log: Path,
    process: subprocess.Popen[bytes],
    expected: str,
    timeout: float,
) -> None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        data = log.read_bytes()
        if b"QEMU_KGDBSTUB_LOAD_FAILED" in data:
            if expected.encode() not in data:
                raise AssertionError(
                    f"module load failed for the wrong reason\n"
                    f"{data[-8000:].decode(errors='replace')}"
                )
            assert_guest_log(log, [])
            print(f"QEMU target rejection: PASS ({expected})")
            return
        if process.poll() is not None:
            raise RuntimeError(
                f"QEMU exited before target rejection ({process.returncode})\n"
                f"{data[-8000:].decode(errors='replace')}"
            )
        time.sleep(0.1)
    raise TimeoutError(
        f"guest did not reject the module\n{log.read_text(errors='replace')[-8000:]}"
    )


def assert_guest_log_settled(log: Path, required: list[str], settle: float = 0.5) -> None:
    time.sleep(settle)
    assert_guest_log(log, required)


def assert_guest_log(log: Path, required: list[str]) -> None:
    data = log.read_bytes()
    if failure := KERNEL_FAILURE_RE.search(data):
        raise AssertionError(
            f"dangerous guest log signature: {failure.group().decode()}\n"
            f"{data[-12000:].decode(errors='replace')}"
        )
    text = data.decode(errors="replace")
    for evidence in required:
        if evidence not in text:
            raise AssertionError(f"guest log lacks {evidence!r}\n{text[-12000:]}")


def run_gdb(
    gdb: str,
    host: str,
    port: int,
    point: str,
    memory: str,
    endian: ByteOrder,
    timeout: float,
) -> None:
    commands = f"""
set pagination off
set confirm off
set architecture mips:isa32r2
set endian {endian}
set mipsfpu none
target remote {host}:{port}
info registers pc sp a0
x/6i {point}
set {{unsigned int}}{memory} = 0xdeadbeef
if *(unsigned int *){memory} != 0xdeadbeef
  echo QEMU_GDB_MEMORY_FAILED\\n
  quit 1
end
break *{point}
continue
printf "QEMU_GDB_BP_HIT pc=%lx\\n", $pc
info registers pc sp
stepi
info registers pc
stepi
info registers pc
stepi
info registers pc
stepi
info registers pc
delete breakpoints
detach
quit
"""
    with tempfile.NamedTemporaryFile("w", encoding="utf-8", delete=False) as script:
        script.write(commands)
        script_path = script.name
    try:
        result = subprocess.run(
            [gdb, "-q", "--nx", "--batch", "-x", script_path],
            text=True,
            capture_output=True,
            timeout=timeout,
            check=False,
        )
    finally:
        Path(script_path).unlink(missing_ok=True)
    transcript = result.stdout + result.stderr
    if result.returncode or "QEMU_GDB_MEMORY_FAILED" in transcript:
        raise RuntimeError(f"real GDB regression failed ({result.returncode})\n{transcript}")
    for evidence in ("Breakpoint 1", "detached"):
        if evidence.lower() not in transcript.lower():
            raise RuntimeError(f"GDB transcript lacks {evidence!r}\n{transcript}")
    bp_hit = re.search(r"QEMU_GDB_BP_HIT pc=([0-9a-fA-F]+)", transcript)
    if not bp_hit:
        raise RuntimeError(f"breakpoint hit marker missing from transcript\n{transcript}")
    hit_pc = int(bp_hit.group(1), 16) & 0xFFFFFFFF
    expected_pc = int(point, 0) & 0xFFFFFFFF
    if hit_pc != expected_pc:
        raise RuntimeError(
            f"breakpoint stopped at wrong PC: {hit_pc:#x}, expected {expected_pc:#x}\n{transcript}"
        )
    print(transcript)


def run_gdb_watchpoint(
    gdb: str, host: str, port: int, watch: str, endian: ByteOrder, timeout: float
) -> bool:
    commands = f"""
set pagination off
set confirm off
set architecture mips:isa32r2
set endian {endian}
set mipsfpu none
target remote {host}:{port}
watch *(unsigned int *){watch}
continue
printf "QEMU_GDB_WP_HIT pc=%lx\\n", $pc
stepi
delete breakpoints
detach
quit
"""
    with tempfile.NamedTemporaryFile("w", encoding="utf-8", delete=False) as script:
        script.write(commands)
        script_path = script.name
    try:
        result = subprocess.run(
            [gdb, "-q", "--nx", "--batch", "-x", script_path],
            text=True,
            capture_output=True,
            timeout=timeout,
            check=False,
        )
    finally:
        Path(script_path).unlink(missing_ok=True)
    transcript = result.stdout + result.stderr
    unavailable = (
        "Could not insert hardware watchpoint" in transcript
        or "Could not insert hardware breakpoints" in transcript
    )
    if unavailable:
        print("Hardware watchpoints: SKIP (target/profile rejected insertion)")
        return False
    if result.returncode:
        raise RuntimeError(f"GDB watchpoint regression failed\n{transcript}")
    for evidence in ("watchpoint", "detached"):
        if evidence.lower() not in transcript.lower():
            raise RuntimeError(f"watchpoint transcript lacks {evidence!r}\n{transcript}")
    wp_hit = re.search(r"QEMU_GDB_WP_HIT pc=([0-9a-fA-F]+)", transcript)
    if not wp_hit:
        raise RuntimeError(f"watchpoint hit marker missing from transcript\n{transcript}")
    wp_triggered = re.search(
        r"(?:Hardware watchpoint|watchpoint) \d+.*(?:Old|New) value",
        transcript,
        re.IGNORECASE,
    )
    if not wp_triggered:
        raise RuntimeError(f"watchpoint was not triggered (no value change reported)\n{transcript}")
    print(transcript)
    return True


def run_rsp_interrupt(host: str, port: int) -> None:
    rsp = RSP(host, port)
    try:
        if "PacketSize=fff" not in rsp.send("qSupported"):
            raise AssertionError("interrupt session negotiation failed")
        if not rsp.send("?").startswith("T02"):
            raise AssertionError("interrupt session initial stop was not SIGINT")
        rsp.sock.sendall(RSP.frame(b"c"))
        if rsp._byte() != b"+":
            raise AssertionError("continue packet was not acknowledged")
        # Fixed delay: target must actually resume before Ctrl-C has meaning.
        # No client-observable state to poll — the target is running silently.
        time.sleep(0.2)
        rsp.sock.sendall(b"\x03")
        stop = rsp.recv_reply()
        rsp.sock.sendall(b"+")
        if not stop.startswith("T02"):
            raise AssertionError(f"Ctrl-C stop was not SIGINT: {stop!r}")
        if rsp.send("D") != "OK":
            raise AssertionError("interrupt session detach failed")
    finally:
        rsp.close()
    print("RSP asynchronous Ctrl-C: PASS")


def run_rsp_stopped_tests(host: str, port: int, point: str, endian: ByteOrder) -> None:
    addr = int(point, 0)
    rsp = RSP(host, port, timeout=10.0)
    try:
        if "PacketSize=fff" not in rsp.send("qSupported"):
            raise AssertionError("stopped-tests negotiation failed")
        reason = rsp.send("?")
        if not reason.startswith("T02"):
            raise AssertionError(f"stopped-tests attach was not SIGINT: {reason!r}")
        if rsp.send(f"Z0,{addr:x},4") != "OK":
            raise AssertionError("stopped-tests breakpoint insertion failed")

        # Continue to breakpoint — target re-hits immediately
        rsp.sock.sendall(RSP.frame(b"c"))
        if rsp._byte() != b"+":
            raise AssertionError("stopped-tests continue ack failed")
        stop = rsp.recv_reply()
        rsp.sock.sendall(b"+")
        if not stop.startswith("T05"):
            raise AssertionError(f"stopped-tests BP stop was not SIGTRAP: {stop!r}")

        # bp_remove while suspended: BPs set while stopped get installed=0
        # (bp_all_suspended is 1), so removal skips insn_write.
        second_bp = addr + 8
        expect(rsp.send(f"Z0,{second_bp:x},4"), "OK", "set BP while stopped")
        expect(rsp.send(f"z0,{second_bp:x},4"), "OK", "remove suspended BP")

        # (a) Continue with explicit address — re-hits same BP
        rsp.sock.sendall(RSP.frame(f"c{addr:x}".encode()))
        if rsp._byte() != b"+":
            raise AssertionError("continue-with-addr ack failed")
        stop = rsp.recv_reply()
        rsp.sock.sendall(b"+")
        if not stop.startswith("T05"):
            raise AssertionError(f"continue-with-addr stop: {stop!r}")

        # (b) Continue to user-space address — rejected
        expect(rsp.send("c00000004"), "E01", "continue to user-space address")

        # (c) Step to unaligned address — rejected
        expect(rsp.send("s80000001"), "E01", "step to unaligned address")

        # (d) vCont;S uppercase step
        rsp.sock.sendall(RSP.frame(b"vCont;S"))
        if rsp._byte() != b"+":
            raise AssertionError("vCont;S ack failed")
        stop = rsp.recv_reply()
        rsp.sock.sendall(b"+")
        if not stop.startswith("T05"):
            raise AssertionError(f"vCont;S step stop: {stop!r}")

        # (e) vCont;C uppercase continue — re-hits BP
        rsp.sock.sendall(RSP.frame(b"vCont;C"))
        if rsp._byte() != b"+":
            raise AssertionError("vCont;C ack failed")
        stop = rsp.recv_reply()
        rsp.sock.sendall(b"+")
        if not stop.startswith("T05"):
            raise AssertionError(f"vCont;C stop: {stop!r}")

        # (f) Stray byte during wait — skipped under QEMU.
        # Verifies stub ignores non-frame bytes while running, then Ctrl-C
        # interrupts.  Unreliable here because selftest loop re-hits the BP
        # before the stray byte arrives, so the byte lands during rsp_send's
        # ack wait instead, corrupting the retry handshake.  Covered by the
        # live-integration test on real hardware.

        # (g) Step with explicit address — set EPC to BP addr, step one insn
        rsp.sock.sendall(RSP.frame(f"s{addr:x}".encode()))
        if rsp._byte() != b"+":
            raise AssertionError("step-with-addr ack failed")
        stop = rsp.recv_reply()
        rsp.sock.sendall(b"+")
        if not stop.startswith("T05"):
            raise AssertionError(f"step-with-addr stop: {stop!r}")
        new_pc_hex = rsp.send(f"p{37:x}")
        new_pc = int.from_bytes(bytes.fromhex(new_pc_hex), byteorder=endian)
        if new_pc == addr:
            raise AssertionError(f"step-with-addr PC did not advance: {new_pc:#x}")

        if rsp.send(f"z0,{addr:x},4") != "OK":
            raise AssertionError("stopped-tests breakpoint removal failed")
        if rsp.send("D") != "OK":
            raise AssertionError("stopped-tests detach failed")
    finally:
        rsp.close()
    print("RSP stopped-target protocol edge cases: PASS")


def run_rsp_stepi_branches(host: str, port: int, addrs: dict[str, int], endian: ByteOrder) -> None:
    """Stepi through each branch/control-step target to exercise compute_next_pc
    and emulate_control_step."""
    targets = ["bltz", "bgez", "beq", "bne", "blez", "bgtz", "j", "jal", "jr_nop", "jalr_nop"]
    tested = 0
    for name in targets:
        addr = addrs.get(name)
        if not addr:
            continue
        rsp = None
        for _attempt in range(5):
            rsp = RSP(host, port, timeout=10.0)
            if "PacketSize=fff" not in rsp.send("qSupported"):
                rsp.close()
                raise AssertionError(f"stepi-{name}: negotiation failed")
            stop = rsp.send("?")
            if stop.startswith("T"):
                break
            rsp.close()
            rsp = None
            time.sleep(0.5)
        if rsp is None:
            raise AssertionError(f"stepi-{name}: attach failed after 5 attempts (last: {stop!r})")
        try:
            if rsp.send(f"Z0,{addr:x},4") != "OK":
                raise AssertionError(f"stepi-{name}: breakpoint set failed")
            rsp.sock.sendall(RSP.frame(b"c"))
            if rsp._byte() != b"+":
                raise AssertionError(f"stepi-{name}: continue ack failed")
            stop = rsp.recv_reply()
            rsp.sock.sendall(b"+")
            if not stop.startswith("T05"):
                raise AssertionError(f"stepi-{name}: BP stop was {stop!r}")
            pc_hex = rsp.send("p25")
            pc = int.from_bytes(bytes.fromhex(pc_hex), byteorder=endian)
            if pc != addr:
                raise AssertionError(f"stepi-{name}: stopped at {pc:#x}, expected {addr:#x}")
            rsp.sock.sendall(RSP.frame(b"s"))
            if rsp._byte() != b"+":
                raise AssertionError(f"stepi-{name}: step ack failed")
            stop = rsp.recv_reply()
            rsp.sock.sendall(b"+")
            if not stop.startswith("T05"):
                raise AssertionError(f"stepi-{name}: step stop was {stop!r}")
            pc2_hex = rsp.send("p25")
            pc2 = int.from_bytes(bytes.fromhex(pc2_hex), byteorder=endian)
            if pc2 == addr:
                raise AssertionError(f"stepi-{name}: PC did not advance from {addr:#x}")
            if rsp.send(f"z0,{addr:x},4") != "OK":
                raise AssertionError(f"stepi-{name}: breakpoint remove failed")
            if rsp.send("D") != "OK":
                raise AssertionError(f"stepi-{name}: detach failed")
            tested += 1
        finally:
            rsp.close()
    if not tested:
        raise AssertionError("no branch test targets found in guest log")
    print(f"RSP stepi branch decoder: PASS ({tested} targets)")


def run_mcp(
    python: str,
    executable: str,
    gdb: str,
    host: str,
    port: int,
    point: str,
    watch: str,
    memory: str,
    endian: ByteOrder,
    timeout: float,
    *,
    skip_watchpoints: bool = True,
    symbols_json: str | None = None,
    symbols_elf: str | None = None,
) -> None:
    script = Path(__file__).with_name("pygdbmi_mcp_smoke.py")
    command = [
        python,
        os.fspath(script),
        "--host",
        host,
        "--port",
        str(port),
        "--point",
        point,
        "--watch",
        watch,
        "--memory",
        memory,
        "--endian",
        endian,
        "--mcp-executable",
        executable,
        "--gdb",
        gdb,
    ]
    if skip_watchpoints:
        command.append("--skip-watchpoints")
    if symbols_json and symbols_elf:
        command.extend(["--symbols-json", symbols_json, "--symbols-elf", symbols_elf])
    result = subprocess.run(
        command,
        text=True,
        capture_output=True,
        timeout=timeout,
        check=False,
    )
    transcript = result.stdout + result.stderr
    if result.returncode or "pygdbmi-mcp stdio smoke: PASS" not in transcript:
        raise RuntimeError(f"pygdbmi-mcp regression failed ({result.returncode})\n{transcript}")
    print(transcript)


def run_round(args: argparse.Namespace, qemu: str, gdb: str, round_number: int) -> None:
    directory = args.directory.resolve()
    kernel = directory / "vmlinux"
    port = free_port()
    with tempfile.TemporaryDirectory(prefix="kgdbstub-qemu-") as temporary:
        log = Path(temporary) / "console.log"
        with log.open("wb") as console:
            process = subprocess.Popen(
                [
                    qemu,
                    # MIPS MT shares Count across VPEs.  Virtual time keeps
                    # old kernels from starving RCU and one logical CPU.
                    "-icount",
                    "auto",
                    "-M",
                    "malta",
                    "-cpu",
                    args.cpu,
                    "-smp",
                    str(args.smp),
                    "-m",
                    "256",
                    "-kernel",
                    str(kernel),
                    "-append",
                    (
                        "console=ttyS0 rdinit=/init "
                        "ip=10.0.2.15::10.0.2.2:255.255.255.0:"
                        "qemu:eth0:off panic=1 "
                        f"kgdbstub.trace_test={args.trace_test or 'none'}"
                    ),
                    "-netdev",
                    f"user,id=net0,hostfwd=tcp:127.0.0.1:{port}-:4447",
                    "-device",
                    "pcnet,netdev=net0",
                    "-nographic",
                    "-no-reboot",
                ],
                stdin=subprocess.DEVNULL,
                stdout=console,
                stderr=subprocess.STDOUT,
                env={**os.environ, "QEMU_AUDIO_DRV": "none"},
            )
            try:
                if args.expect_load_error:
                    wait_for_load_error(log, process, args.expect_load_error, args.boot_timeout)
                    return
                point, watch, memory = wait_for_guest(log, process, args.boot_timeout)
                assert_guest_log(log, [])
                if args.trace_test == "nohit":
                    data = wait_for_log_marker(
                        log,
                        process,
                        b"QEMU_KGDBSTUB_TRACE_END",
                        args.gdb_timeout,
                    )
                    fields = parse_trace_report(data)
                    required = {
                        "state": "armed",
                        "hit_count": "0",
                        "record_valid": "0",
                        "current_error": "0",
                        "current_insn": "0x0005000d",
                    }
                    for key, expected in required.items():
                        if fields.get(key) != expected:
                            raise AssertionError(
                                f"unhit trace report {key}={fields.get(key)!r}, "
                                f"expected {expected!r}"
                            )
                    wait_for_log_marker(
                        log,
                        process,
                        b"QEMU_KGDBSTUB_TRACE_UNLOAD_BEFORE_HIT",
                        args.gdb_timeout,
                    )
                    assert_guest_log_settled(log, args.expect_log)
                    print("QEMU trace unload before hit: PASS")
                    return
                wait_for_port(port, 10)
                if args.trace_test == "timeout":
                    assert_guest_log(log, [])
                    run_unresponsive_timeout("127.0.0.1", port, int(point, 0), args.endian)
                    assert_guest_log(log, [])
                    data = wait_for_log_marker(
                        log,
                        process,
                        b"QEMU_KGDBSTUB_TIMEOUT_END",
                        args.gdb_timeout,
                    )
                    fields = parse_timeout_report(data)
                    required = {
                        "enabled": "1",
                        "timeout_ms": "300",
                        "timeout_count": "1",
                        "record_valid": "1",
                        "stop_addr": point,
                        "epc": point,
                        "cleanup_error": "0",
                    }
                    for key, expected in required.items():
                        if fields.get(key) != expected:
                            raise AssertionError(
                                f"timeout report {key}={fields.get(key)!r}, expected {expected!r}"
                            )
                    stop_kind = fields.get("stop_kind", "")
                    if stop_kind not in ("software_breakpoint", "interrupt"):
                        raise AssertionError(
                            f"timeout report stop_kind={stop_kind!r}, "
                            f"expected 'software_breakpoint' or 'interrupt'"
                        )
                    cpu = int(fields.get("cpu", "-1"), 0)
                    if cpu < 0 or cpu >= args.smp:
                        raise AssertionError(f"timeout report has invalid CPU {cpu}")
                    wait_for_log_marker(
                        log,
                        process,
                        b"QEMU_KGDBSTUB_TIMEOUT_UNLOAD",
                        args.boot_timeout,
                    )
                    assert_guest_log_settled(log, args.expect_log)
                    print("QEMU ordinary-stop timeout: PASS")
                    return
                if args.trace_test in ("ordinary", "branch"):
                    trace_cpus, trace_epoch, trace_ready = trace_selftest_addresses(log)
                    trace_address = trace_armed_address(log)
                    assert_guest_log(log, [])
                    trigger_trace_collision(
                        "127.0.0.1",
                        port,
                        trace_cpus,
                        trace_epoch,
                        trace_ready,
                        trace_address,
                        (1 << args.smp) - 1,
                        int(time.monotonic_ns() & 0x7FFFFFFF) or 1,
                        args.endian,
                    )
                    data = wait_for_log_marker(
                        log,
                        process,
                        b"QEMU_KGDBSTUB_TRACE_END",
                        args.gdb_timeout,
                    )
                    fields = parse_trace_report(data)
                    validate_trace_report(fields, max(args.smp - 1, 0))
                    wait_for_log_marker(
                        log,
                        process,
                        b"QEMU_KGDBSTUB_TRACE_UNLOAD_AFTER_HIT",
                        args.gdb_timeout,
                    )
                    assert_guest_log_settled(log, args.expect_log)
                    print(
                        f"QEMU one-shot {args.trace_test} trace: PASS "
                        f"collisions={fields['collision_count']}"
                    )
                    return
                if args.trace_test == "multishot":
                    trace_cpus, trace_epoch, trace_ready = trace_selftest_addresses(log)
                    trace_address = trace_armed_address(log)
                    assert_guest_log(log, [])
                    trigger_trace_collision(
                        "127.0.0.1",
                        port,
                        trace_cpus,
                        trace_epoch,
                        trace_ready,
                        trace_address,
                        (1 << args.smp) - 1,
                        int(time.monotonic_ns() & 0x7FFFFFFF) or 1,
                        args.endian,
                    )
                    data = wait_for_log_marker(
                        log,
                        process,
                        b"QEMU_KGDBSTUB_TRACE_END",
                        args.gdb_timeout,
                    )
                    fields = parse_trace_report(data)
                    required = {
                        "state": "complete",
                        "trace_count": "4",
                        "capture_limit": "4",
                        "hit_count": "4",
                        "record_count": "4",
                        "record_valid": "1",
                        "restore_error": "0",
                        "deref_size": "4",
                        "deref_captured": "4",
                        "deref_error": "0",
                    }
                    for key, expected in required.items():
                        if fields.get(key) != expected:
                            raise AssertionError(
                                f"multishot trace report {key}="
                                f"{fields.get(key)!r}, expected {expected!r}"
                            )
                    if len(re.findall(rb"^record: ", data, re.MULTILINE)) != 4:
                        raise AssertionError("multishot trace report omitted a record")
                    wait_for_log_marker(
                        log,
                        process,
                        b"QEMU_KGDBSTUB_TRACE_UNLOAD_AFTER_HIT",
                        args.gdb_timeout,
                    )
                    assert_guest_log_settled(log, args.expect_log)
                    print("QEMU four-hit trace and dereference capture: PASS")
                    return
                if args.smp > 1:
                    (break_cpus, break_epoch, break_ready, watch_cpus, watch_epoch, watch_ready) = (
                        smp_selftest_addresses(log)
                    )
                    run_smp_break_collision(
                        "127.0.0.1",
                        port,
                        int(point, 0),
                        break_cpus,
                        break_epoch,
                        break_ready,
                        (1 << args.smp) - 1,
                        int(time.monotonic_ns() & 0x7FFFFFFF) or 1,
                        args.endian,
                    )
                    assert_guest_log(log, [])
                    if not args.expect_watchpoint_skip:
                        run_smp_watch_collisions(
                            "127.0.0.1",
                            port,
                            int(watch, 0),
                            watch_cpus,
                            watch_epoch,
                            watch_ready,
                            (1 << args.smp) - 1,
                            int(time.monotonic_ns() & 0x7FFFFFFF) or 1,
                            args.endian,
                        )
                        assert_guest_log(log, [])
                    else:
                        print("SMP watchpoint collisions: SKIP (no hardware watchpoints)")
                        assert_guest_log(log, [])
                smoke_cmd = [
                    os.fspath(Path(__file__).with_name("rsp_smoke.py")),
                    "--host",
                    "127.0.0.1",
                    "--port",
                    str(port),
                    "--break-base",
                    memory,
                    "--skip-unmapped-probe",
                ]
                smoke = subprocess.run(
                    smoke_cmd,
                    capture_output=True,
                    text=True,
                    timeout=30,
                )
                if smoke.stdout:
                    print(smoke.stdout, end="")
                if smoke.returncode != 0:
                    print(smoke.stderr, end="", file=sys.stderr)
                    raise subprocess.CalledProcessError(
                        smoke.returncode, smoke.args, smoke.stdout, smoke.stderr
                    )
                assert_guest_log(log, [])
                run_gdb(gdb, "127.0.0.1", port, point, memory, args.endian, args.gdb_timeout)
                assert_guest_log(log, [])
                wp_ok = run_gdb_watchpoint(
                    gdb, "127.0.0.1", port, watch, args.endian, args.gdb_timeout
                )
                if not wp_ok and not args.expect_watchpoint_skip:
                    raise RuntimeError(
                        "hardware watchpoint insertion failed unexpectedly; "
                        "pass --expect-watchpoint-skip if this QEMU model lacks IRW bits"
                    )
                assert_guest_log(log, [])
                run_rsp_interrupt("127.0.0.1", port)
                assert_guest_log(log, [])
                run_rsp_stopped_tests("127.0.0.1", port, point, args.endian)
                assert_guest_log(log, [])
                branch_addrs = branch_test_addresses(log)
                if branch_addrs:
                    run_rsp_stepi_branches("127.0.0.1", port, branch_addrs, args.endian)
                    assert_guest_log(log, [])
                if args.mcp_python:
                    run_mcp(
                        args.mcp_python,
                        args.mcp_executable,
                        gdb,
                        "127.0.0.1",
                        port,
                        point,
                        watch,
                        memory,
                        args.endian,
                        args.mcp_timeout,
                        skip_watchpoints=True,
                    )
                assert_guest_log_settled(log, args.expect_log)
                print(
                    f"QEMU integration round {round_number}: PASS "
                    f"point={point} watch={watch} memory={memory}"
                )
            except Exception:
                print(log.read_text(errors="replace")[-12000:])
                raise
            finally:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=5)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--directory", type=Path, default=Path("output/qemu"))
    parser.add_argument("--qemu")
    parser.add_argument("--gdb", default="gdb-multiarch")
    parser.add_argument("--cpu", default="34Kf")
    parser.add_argument("--smp", type=int, default=1)
    parser.add_argument("--endian", choices=("little", "big"), default="little")
    parser.add_argument("--boot-timeout", type=float, default=90)
    parser.add_argument("--gdb-timeout", type=float, default=45)
    parser.add_argument("--mcp-timeout", type=float, default=90)
    parser.add_argument("--rounds", type=int, default=1)
    parser.add_argument(
        "--trace-test",
        choices=(
            "ordinary",
            "branch",
            "multishot",
            "nohit",
            "timeout",
            "bad_selftest",
            "bad_count",
            "bad_delay",
            "bad_conflict",
            "bad_deref",
            "bad_align",
        ),
        help="run one deterministic tracepoint, timeout, or parameter validation scenario",
    )
    parser.add_argument(
        "--mcp-python",
        help="Python interpreter with the mcp package; enables the MCP regression",
    )
    parser.add_argument("--mcp-executable", default="pygdbmi-mcp")
    parser.add_argument(
        "--expect-log",
        action="append",
        default=[],
        help="required guest-console substring; may be repeated",
    )
    parser.add_argument(
        "--expect-load-error",
        help="expect module insertion to fail and require this console substring",
    )
    parser.add_argument(
        "--expect-watchpoint-skip",
        action="store_true",
        help="expect hardware watchpoint insertion to fail (QEMU model lacks IRW bits)",
    )
    args = parser.parse_args()

    qemu_name = args.qemu or ("qemu-system-mips" if args.endian == "big" else "qemu-system-mipsel")
    qemu = shutil.which(qemu_name)
    gdb = shutil.which(args.gdb)
    if not qemu or not gdb:
        parser.error(f"{qemu_name} and gdb-multiarch are required")
    kernel = args.directory.resolve() / "vmlinux"
    if not kernel.is_file():
        parser.error(f"missing emulation kernel: {kernel}")
    if args.rounds < 1:
        parser.error("--rounds must be positive")
    if args.smp < 1:
        parser.error("--smp must be positive")
    if args.trace_test == "multishot" and args.smp < 4:
        parser.error("multishot trace requires at least four QEMU CPUs")
    if args.mcp_python:
        mcp_python = shutil.which(args.mcp_python)
        if not mcp_python:
            parser.error(f"missing MCP Python interpreter: {args.mcp_python}")
        args.mcp_python = mcp_python
    if args.expect_load_error and args.mcp_python:
        parser.error("--expect-load-error cannot be combined with MCP testing")

    for round_number in range(1, args.rounds + 1):
        run_round(args, qemu, gdb, round_number)
    print(f"QEMU integration: PASS ({args.rounds} cold boot round(s))")


if __name__ == "__main__":
    main()
