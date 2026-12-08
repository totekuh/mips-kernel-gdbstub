#!/usr/bin/env python3
"""Small destructive-ish RSP parser regression test for a live kgdbstub."""

from __future__ import annotations

import argparse
import contextlib
import socket
import time


class RSP:
    def __init__(self, host: str, port: int, timeout: float = 5.0) -> None:
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.settimeout(timeout)
        self._timeout = timeout

    def close(self) -> None:
        self.sock.close()

    def _byte(self) -> bytes:
        try:
            data = self.sock.recv(1)
        except socket.timeout:
            raise TimeoutError(
                f"recv timed out after {self._timeout}s waiting for 1 byte"
            ) from None
        if not data:
            raise ConnectionError("stub closed the connection")
        return data

    @staticmethod
    def frame(payload: bytes, checksum: int | None = None) -> bytes:
        value = sum(payload) & 0xFF if checksum is None else checksum
        return b"$" + payload + f"#{value:02x}".encode()

    def send(self, payload: str) -> str:
        self.sock.sendall(self.frame(payload.encode()))
        ack = self._byte()
        if ack != b"+":
            raise AssertionError(f"packet {payload!r}: bad ack {ack!r}")
        reply = self.recv_reply()
        self.sock.sendall(b"+")
        return reply

    def recv_reply(self) -> str:
        if self._byte() != b"$":
            raise AssertionError("reply did not start with '$'")
        payload = bytearray()
        while True:
            byte = self._byte()
            if byte == b"#":
                break
            payload.extend(byte)
            if len(payload) > 8192:
                raise AssertionError("reply exceeded 8192 bytes without '#' terminator")
        raw_sum = self._byte() + self._byte()
        try:
            wire_sum = int(raw_sum.decode(), 16)
        except ValueError:
            raise AssertionError(f"reply checksum contains non-hex bytes: {raw_sum!r}") from None
        actual = sum(payload) & 0xFF
        if wire_sum != actual:
            raise AssertionError(f"reply checksum {wire_sum:02x} != {actual:02x}")
        return payload.decode("ascii")


def expect(actual: str, wanted: str, label: str) -> None:
    if actual != wanted:
        raise AssertionError(f"{label}: got {actual!r}, wanted {wanted!r}")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", required=True)
    parser.add_argument("--port", type=int, default=4447)
    parser.add_argument("--read-address", default="80000180")
    parser.add_argument(
        "--break-base",
        help="mapped aligned address for an optional 64-entry capacity test",
    )
    parser.add_argument(
        "--skip-unmapped-probe",
        action="store_true",
        help="skip E14 unmapped-address probe (QEMU does not bus-error on unmapped kseg1)",
    )
    args = parser.parse_args()

    rsp = RSP(args.host, args.port)
    try:
        rsp.sock.sendall(RSP.frame(b"qSupported", checksum=0))
        expect(rsp._byte().decode(), "-", "bad checksum rejection")

        supported = rsp.send("qSupported")
        for capability in (
            "PacketSize=fff",
            "swbreak+",
            "vContSupported+",
            "qXfer:features:read+",
        ):
            if capability not in supported:
                raise AssertionError(f"missing capability {capability!r}")
        expect(rsp.send("vCont?"), "vCont;c;C;s;S", "vCont actions")
        xml = rsp.send("qXfer:features:read:target.xml:0,100")
        if xml[:1] not in {"m", "l"} or "<?xml" not in xml:
            raise AssertionError("target XML first chunk is malformed")

        registers = rsp.send("g")
        if len(registers) != 72 * 8:
            raise AssertionError(f"register packet has {len(registers)} hex chars")
        expect(rsp.send(f"G{registers}"), "OK", "full register round-trip")
        expect(rsp.send("P0=01000000"), "OK", "zero-register write")
        expect(rsp.send("p0"), "00000000", "zero register remains immutable")
        if len(rsp.send("p25")) != 8:
            raise AssertionError("PC register is not 32 bits")
        if len(rsp.send(f"m{args.read_address},4")) != 8:
            raise AssertionError("valid kernel memory read failed")

        for packet in (
            "m0,4",
            "mfffffffc,10",
            "m80000000,1000",
            "Gdeadbeef",
            "P25=xyz",
            "M80000000,4:zzzzzzzz",
            "Z0,80000001,4",
            "qXfer:features:read:target.xml:nope",
        ):
            expect(rsp.send(packet), "E01", f"reject {packet}")
        expect(rsp.send("qDefinitelyNotAThing"), "", "unknown query")

        # --- Register read edge cases ---
        expect(rsp.send("p100"), "E01", "read reg out of range (0x100=256)")
        expect(rsp.send("p0garbage"), "E01", "read reg trailing garbage")
        fpu_reply = rsp.send("p26")
        if len(fpu_reply) != 8:
            raise AssertionError(f"FPU reg p26 (regno 38) reply is not 8 hex chars: {fpu_reply!r}")
        expect(fpu_reply, "00000000", "FPU reg p26 reads as zero")

        # --- Register write edge cases ---
        expect(rsp.send("P26=00000000"), "OK", "FPU write (soft-float no-op)")
        expect(rsp.send("P48=00000000"), "E01", "write reg out of range (0x48=72)")
        bad_g = "0" * (72 * 8 - 2) + "zz"
        expect(rsp.send(f"G{bad_g}"), "E01", "G payload bad hex")

        # --- Memory edge cases ---
        expect(rsp.send("m80000000"), "E01", "read mem missing comma")
        expect(rsp.send("M0,4:deadbeef"), "E01", "write mem user-space addr")
        expect(rsp.send("M80000000,4:dead"), "E01", "write mem length mismatch")

        # --- Probe failure on unmapped kernel address → E14 ---
        if not args.skip_unmapped_probe:
            expect(rsp.send("mb0000000,4"), "E14", "read unmapped kernel addr")
            expect(rsp.send("Mb0000000,4:deadbeef"), "E14", "write unmapped kernel addr")
        else:
            print("unmapped probe: SKIP (QEMU does not bus-error on unmapped kseg1)")

        # --- Bad checksum with non-hex bytes ---
        rsp.sock.sendall(b"$g#zz")
        nak = rsp._byte()
        if nak != b"-":
            raise AssertionError(f"non-hex checksum expected NAK '-', got {nak!r}")

        # --- 3 consecutive NAKs cause disconnect ---
        # rsp_send retries 3 times; if all get NAK the stub returns -EIO.
        # We cannot easily test from the client side since the disconnect
        # happens on the stub's outbound path, not on receive.  Skip.

        expect(rsp.send(f"Z0,{args.read_address},4"), "OK", "breakpoint set")
        expect(
            rsp.send(f"Z0,{args.read_address},4"),
            "OK",
            "duplicate breakpoint is no-op",
        )
        expect(rsp.send(f"z0,{args.read_address},4"), "OK", "breakpoint remove")
        expect(rsp.send("z0,80100000,4"), "OK", "remove unknown bp forgiven")
        expect(
            rsp.send(f"Z1,{args.read_address},4"),
            "OK",
            "Z1 hw breakpoint uses bp_set",
        )
        expect(
            rsp.send(f"z1,{args.read_address},4"),
            "OK",
            "z1 hw breakpoint cleanup",
        )
        expect(rsp.send("Z5,80000000,4"), "E01", "reject bad breakpoint type")
        expect(rsp.send("Z080000000"), "E01", "reject breakpoint no commas")
        expect(rsp.send("Z0,80000000"), "E01", "reject breakpoint missing kind")
        expect(
            rsp.send("z2,80100000,4"),
            "OK",
            "remove unknown watchpoint forgiven",
        )

        expect(
            rsp.send("qXfer:features:read:target.xml:10000,100"),
            "l",
            "feature offset past end",
        )

        expect(rsp.send("vFoo"), "", "unknown v-packet")
        expect(rsp.send("!"), "", "extended mode unsupported")
        expect(rsp.send("X"), "", "unknown command")

        if args.break_base:
            stop = rsp.send("?")
            if not stop.startswith("T02"):
                raise AssertionError(f"real attach stop was not SIGINT: {stop!r}")
            base = int(args.break_base, 0)
            addresses = [base + offset * 4 for offset in range(65)]
            for address in addresses[:64]:
                expect(rsp.send(f"Z0,{address:x},4"), "OK", "breakpoint capacity")
            expect(
                rsp.send(f"Z0,{addresses[64]:x},4"),
                "E1C",
                "breakpoint capacity limit (ENOSPC)",
            )
            for address in addresses[:64]:
                expect(rsp.send(f"z0,{address:x},4"), "OK", "breakpoint cleanup")

        rsp.sock.sendall(RSP.frame(b"qC"))
        expect(rsp._byte().decode(), "+", "qC ack")
        first = rsp.recv_reply()
        rsp.sock.sendall(b"-")
        second = rsp.recv_reply()
        expect(second, first, "negative-ack retransmit")
        rsp.sock.sendall(b"+")

        expect(rsp.send("D"), "OK", "detach")
    finally:
        rsp.close()

    try:
        oversized = RSP(args.host, args.port)
    except OSError as exc:
        raise AssertionError(f"oversized-packet test: connect failed: {exc}") from exc
    try:
        payload = b"q" * 4096
        checksum = sum(payload) & 0xFF
        oversized.sock.sendall(b"$" + payload + f"#{checksum:02x}".encode())
        expect(oversized._byte().decode(), "-", "oversized packet rejection")
    finally:
        oversized.close()

    time.sleep(0.1)
    try:
        recovered = RSP(args.host, args.port)
    except OSError as exc:
        raise AssertionError(f"post-overflow recovery: reconnect failed: {exc}") from exc
    try:
        if "PacketSize=fff" not in recovered.send("qSupported"):
            raise AssertionError("stub did not recover after oversized packet")
        expect(recovered.send("D"), "OK", "post-overflow detach")
    finally:
        recovered.close()

    try:
        kill_session = RSP(args.host, args.port)
    except OSError as exc:
        raise AssertionError(f"kill test: connect failed: {exc}") from exc
    try:
        if "PacketSize=fff" not in kill_session.send("qSupported"):
            raise AssertionError("kill session negotiation failed")
        kill_session.sock.sendall(RSP.frame(b"k"))
        with contextlib.suppress(ConnectionError, socket.timeout, OSError):
            kill_session.sock.recv(1)
    finally:
        kill_session.close()

    post_kill = None
    for attempt in range(10):
        time.sleep(0.3)
        try:
            post_kill = RSP(args.host, args.port)
            break
        except OSError:
            if attempt == 9:
                raise
    assert post_kill is not None, "post-kill recovery: reconnect failed after 10 attempts"
    try:
        if "PacketSize=fff" not in post_kill.send("qSupported"):
            raise AssertionError("stub did not recover after kill")
        expect(post_kill.send("D"), "OK", "post-kill detach")
    finally:
        post_kill.close()

    print("RSP smoke: PASS")


if __name__ == "__main__":
    main()
