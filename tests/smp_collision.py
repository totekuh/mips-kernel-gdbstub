"""Deterministic RSP tests for simultaneous per-CPU debug exceptions."""

from __future__ import annotations

import socket
import time

from rsp_smoke import RSP


def read_word(rsp: RSP, address: int, endian: str = "little") -> int:
    payload = rsp.send(f"m{address:x},4")
    if len(payload) != 8:
        raise AssertionError(f"short word read at {address:#x}: {payload!r}")
    return int.from_bytes(bytes.fromhex(payload), endian)


def write_word(
    rsp: RSP, address: int, value: int, endian: str = "little"
) -> None:
    payload = int(value & 0xFFFFFFFF).to_bytes(4, endian).hex()
    if rsp.send(f"M{address:x},4:{payload}") != "OK":
        raise AssertionError(f"word write failed at {address:#x}")


def wait_word_mask(
    rsp: RSP, address: int, expected: int, timeout: float = 8.0,
    endian: str = "little",
) -> int:
    deadline = time.monotonic() + timeout
    observed = 0
    while time.monotonic() < deadline:
        observed = read_word(rsp, address, endian)
        if observed & expected == expected:
            return observed
        time.sleep(0.05)
    raise AssertionError(
        f"CPU rendezvous timed out at {address:#x}: "
        f"observed={observed:#x}, expected={expected:#x}"
    )


def continue_to_stop(rsp: RSP, timeout: float = 15.0) -> str:
    saved = rsp.sock.gettimeout()
    rsp.sock.settimeout(timeout)
    rsp._timeout = timeout
    try:
        rsp.sock.sendall(RSP.frame(b"c"))
        if rsp._byte() != b"+":
            raise AssertionError("continue packet was not acknowledged")
        stop = rsp.recv_reply()
        rsp.sock.sendall(b"+")
        return stop
    except socket.timeout:
        raise TimeoutError(
            f"target did not stop within {timeout}s after continue"
        ) from None
    finally:
        rsp.sock.settimeout(saved)
        rsp._timeout = saved


def attach_rsp(host: str, port: int, *, stop: bool = True) -> RSP:
    rsp = RSP(host, port, timeout=10.0)
    if "PacketSize=fff" not in rsp.send("qSupported"):
        rsp.close()
        raise AssertionError("SMP collision session negotiation failed")
    if stop:
        reason = rsp.send("?")
        if not reason.startswith("T02"):
            rsp.close()
            raise AssertionError(
                f"SMP collision attach was not SIGINT: {reason!r}"
            )
    return rsp


def run_smp_break_collision(
    host: str,
    port: int,
    point: int,
    hit_cpus: int,
    epoch_address: int,
    ready_address: int,
    expected_cpus: int,
    epoch: int,
    endian: str = "little",
) -> None:
    rsp = attach_rsp(host, port, stop=False)
    try:
        write_word(rsp, hit_cpus, 0, endian)
        write_word(rsp, ready_address, 0, endian)
        write_word(rsp, epoch_address, epoch, endian)
        wait_word_mask(rsp, ready_address, expected_cpus, endian=endian)
        if rsp.send(f"Z0,{point:x},4") != "OK":
            raise AssertionError("SMP breakpoint insertion failed")
        stop = continue_to_stop(rsp)
        if not stop.startswith("T05"):
            raise AssertionError(f"SMP breakpoint stop was malformed: {stop!r}")
        pc_reply = rsp.send(f"p{37:x}")
        pc = int.from_bytes(bytes.fromhex(pc_reply), byteorder=endian)
        if pc != point:
            raise AssertionError(
                f"SMP breakpoint stopped at wrong PC: {pc:#x}, expected {point:#x}"
            )
        observed = wait_word_mask(
            rsp, hit_cpus, expected_cpus, timeout=2.0, endian=endian
        )
        if rsp.send(f"z0,{point:x},4") != "OK":
            raise AssertionError("SMP breakpoint removal failed")
        if rsp.send("D") != "OK":
            raise AssertionError("SMP breakpoint detach failed")
    finally:
        rsp.close()
    print(
        f"SMP simultaneous software breakpoint: PASS "
        f"hit_cpus={observed:#x}"
    )


def run_smp_watch_collisions(
    host: str,
    port: int,
    watch: int,
    hit_cpus: int,
    epoch_address: int,
    ready_address: int,
    expected_cpus: int,
    epoch: int,
    endian: str = "little",
) -> None:
    for offset, (rsp_type, stop_kind) in enumerate(
        ((2, "watch:"), (3, "rwatch:"), (4, "awatch:"))
    ):
        rsp = attach_rsp(host, port, stop=False)
        try:
            write_word(rsp, hit_cpus, 0, endian)
            write_word(rsp, ready_address, 0, endian)
            write_word(rsp, epoch_address, epoch + offset, endian)
            wait_word_mask(rsp, ready_address, expected_cpus, endian=endian)
            if rsp.send(f"Z{rsp_type},{watch:x},4") != "OK":
                raise AssertionError(f"Z{rsp_type} watchpoint insertion failed")
            stop = continue_to_stop(rsp)
            if not stop.startswith("T05") or stop_kind not in stop:
                raise AssertionError(
                    f"Z{rsp_type} watchpoint stop was malformed: {stop!r}"
                )
            observed = wait_word_mask(
                rsp, hit_cpus, expected_cpus, timeout=2.0, endian=endian
            )
            if rsp.send(f"z{rsp_type},{watch:x},4") != "OK":
                raise AssertionError(f"z{rsp_type} watchpoint removal failed")
            if rsp.send("D") != "OK":
                raise AssertionError(f"Z{rsp_type} watchpoint detach failed")
        finally:
            rsp.close()
        print(
            f"SMP simultaneous Z{rsp_type} watchpoint: PASS "
            f"hit_cpus={observed:#x}"
        )
