from __future__ import annotations

import unittest

from qemu_integration import (
    KERNEL_FAILURE_RE,
    SELFTEST_RE,
    SMP_SELFTEST_RE,
    TRACE_ARM_RE,
    TRACE_SELFTEST_RE,
    parse_timeout_report,
    parse_trace_report,
    validate_trace_report,
)


class QemuIntegrationTests(unittest.TestCase):
    def test_kernel_failure_signatures_are_rejected(self) -> None:
        for signature in (
            b"Kernel panic - not syncing",
            b"BUG: sleeping function called",
            b"WARNING: CPU: 1 PID: 23",
            b"Oops[#1]",
            b"Unable to handle kernel paging request",
            b"------------[ cut here ]------------",
            b"INFO: rcu_sched self-detected stall on CPU",
            b"watchdog: BUG: soft lockup - CPU#0 stuck",
            b"task blocked for more than 120 seconds; hung task",
            b"kgdbstub: failed to restore temp BP",
            b"kgdbstub: target did not resume",
        ):
            with self.subTest(signature=signature):
                self.assertIsNotNone(KERNEL_FAILURE_RE.search(signature))

    def test_normal_stub_log_is_not_rejected(self) -> None:
        log = b"kgdbstub: target=ASUS RT-AX53U kernel=4.4.198 cpus=2\n"
        self.assertIsNone(KERNEL_FAILURE_RE.search(log))

    def test_selftest_addresses_are_distinctly_parsed(self) -> None:
        match = SELFTEST_RE.search(
            b"kgdbstub: selftest point=c0010000 watch=c0020000 "
            b"memory=c0030000 (test thread active)"
        )
        self.assertIsNotNone(match)
        self.assertEqual(match.groups(), (b"c0010000", b"c0020000", b"c0030000"))

    def test_smp_selftest_controls_are_distinctly_parsed(self) -> None:
        match = SMP_SELFTEST_RE.search(
            b"break_cpus=c0040000 break_epoch=c0040004 "
            b"break_ready=c0040008 trace_cpus=c0050000 "
            b"trace_epoch=c0050004 trace_ready=c0050008 watch_cpus=c004000c "
            b"watch_epoch=c0040010 watch_ready=c0040014"
        )
        self.assertIsNotNone(match)
        self.assertEqual(
            match.groups(),
            (
                b"c0040000",
                b"c0040004",
                b"c0040008",
                b"c004000c",
                b"c0040010",
                b"c0040014",
            ),
        )

    def test_trace_selftest_controls_are_parsed(self) -> None:
        match = TRACE_SELFTEST_RE.search(
            b"trace_cpus=c0050000 trace_epoch=c0050004 trace_ready=c0050008"
        )
        self.assertIsNotNone(match)
        self.assertEqual(match.groups(), (b"c0050000", b"c0050004", b"c0050008"))

    def test_trace_arm_log_is_parsed(self) -> None:
        match = TRACE_ARM_RE.search(
            b"kgdbstub: one-shot trace armed addr=c0012340 insn=24820001"
        )
        self.assertIsNotNone(match)
        self.assertEqual(match.groups(), (b"c0012340", b"24820001"))

        match = TRACE_ARM_RE.search(
            b"kgdbstub: trace armed addr=c0012340 insn=24820001 count=4"
        )
        self.assertIsNotNone(match)
        self.assertEqual(match.groups(), (b"c0012340", b"24820001"))

    def test_kernel_failure_does_not_match_loops(self) -> None:
        self.assertIsNone(KERNEL_FAILURE_RE.search(b"loops detected in scheduler"))

    def test_kernel_failure_does_not_match_rcu_config(self) -> None:
        self.assertIsNone(KERNEL_FAILURE_RE.search(
            b"RCU-based detection of stalled CPUs is disabled."
        ))

    def test_kernel_failure_matches_mips_signatures(self) -> None:
        for signature in (
            b"Kernel bug detected[#1]:",
            b"Call Trace:",
        ):
            with self.subTest(signature=signature):
                self.assertIsNotNone(KERNEL_FAILURE_RE.search(signature))

    def test_trace_report_requires_restored_instruction(self) -> None:
        fields = parse_trace_report(
            b"QEMU_KGDBSTUB_TRACE_BEGIN\n"
            b"state: complete\nhit_count: 1\nrecord_valid: 1\n"
            b"restore_error: 0\ncurrent_error: 0\n"
            b"saved_insn: 0x24820001\ncurrent_insn: 0x24820001\n"
            b"trace_addr: 0xc0010000\nbreak_addr: 0xc0010000\n"
            b"epc: 0xc0010000\ncpu: 1\ncause: 0x24\nstatus: 0x1\n"
            b"trap_status: 0x1\ntrap_irqs_masked: 0\n"
            b"a0: 0x0\na1: 0x0\na2: 0x0\na3: 0x0\n"
            b"sp: 0xc1000000\nra: 0xc0011000\n"
            b"collision_count: 1\n"
            b"QEMU_KGDBSTUB_TRACE_END\n"
        )
        validate_trace_report(fields, 1)

    def test_trace_report_ignores_interleaved_printk_suffix(self) -> None:
        fields = parse_trace_report(
            b"QEMU_KGDBSTUB_TRACE_BEGIN\n"
            b"state: complete\nrecord_valid: 1kgdbstub: GDB disconnected\n"
            b"QEMU_KGDBSTUB_TRACE_END\n"
        )
        self.assertEqual(fields["record_valid"], "1")

    def test_timeout_report_is_parsed(self) -> None:
        fields = parse_timeout_report(
            b"QEMU_KGDBSTUB_TIMEOUT_BEGIN\n"
            b"enabled: 1\ntimeout_count: 1\n"
            b"stop_kind: software_breakpoint\ncleanup_error: 0\n"
            b"QEMU_KGDBSTUB_TIMEOUT_END\n"
        )
        self.assertEqual(fields["stop_kind"], "software_breakpoint")
        self.assertEqual(fields["cleanup_error"], "0")


if __name__ == "__main__":
    unittest.main()
