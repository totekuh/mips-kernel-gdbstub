from __future__ import annotations

import unittest

from qemu_integration import (
    BRANCH_TEST_RE,
    KERNEL_FAILURE_RE,
    SELFTEST_RE,
    SMP_SELFTEST_RE,
    TRACE_ARM_RE,
    TRACE_SELFTEST_RE,
    _diagnose_load_failure,
    branch_test_addresses,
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


    # -- _diagnose_load_failure edge cases --

    def test_diagnose_no_markers(self) -> None:
        result = _diagnose_load_failure(b"some random boot log")
        self.assertIn("last passed: none", result)

    def test_diagnose_stops_at_target_validate(self) -> None:
        result = _diagnose_load_failure(b"kgdbstub: target=TP-Link")
        self.assertIn("last passed: target_validate", result)
        self.assertIn("trap_hook_init", result)

    def test_diagnose_stops_at_vectors_hooked(self) -> None:
        data = b"kgdbstub: target=X\nkgdbstub: vectors hooked"
        result = _diagnose_load_failure(data)
        self.assertIn("last passed: trap_hook_init", result)
        self.assertIn("trace_init", result)

    def test_diagnose_stops_at_trace_armed(self) -> None:
        data = (
            b"kgdbstub: target=X\nkgdbstub: vectors hooked\n"
            b"kgdbstub: trace armed addr=c001"
        )
        result = _diagnose_load_failure(data)
        self.assertIn("last passed: trace_init", result)

    def test_diagnose_all_stages_passed(self) -> None:
        data = (
            b"kgdbstub: target=X\nkgdbstub: vectors hooked\n"
            b"kgdbstub: trace armed addr=c001\n"
            b"kgdbstub: selftest point=c0010000 watch=c0020000 memory=c0030000\n"
            b"kgdbstub: listening on TCP/4447\n"
        )
        result = _diagnose_load_failure(data)
        self.assertIn("last passed: gdb_server_start", result)

    # -- parse_trace_report edge cases --

    def test_trace_report_missing_end_marker_raises(self) -> None:
        with self.assertRaises(AssertionError) as ctx:
            parse_trace_report(b"QEMU_KGDBSTUB_TRACE_BEGIN\nstate: armed\n")
        self.assertIn("lacks a complete trace report", str(ctx.exception))

    def test_trace_report_empty_body(self) -> None:
        fields = parse_trace_report(
            b"QEMU_KGDBSTUB_TRACE_BEGIN\n"
            b"QEMU_KGDBSTUB_TRACE_END"
        )
        self.assertEqual(fields, {})

    def test_trace_report_cr_lf_lines(self) -> None:
        fields = parse_trace_report(
            b"QEMU_KGDBSTUB_TRACE_BEGIN\r\n"
            b"state: armed\r\nhit_count: 0\r\n"
            b"QEMU_KGDBSTUB_TRACE_END"
        )
        self.assertEqual(fields["state"], "armed")
        self.assertEqual(fields["hit_count"], "0")

    def test_trace_report_hex_value(self) -> None:
        fields = parse_trace_report(
            b"QEMU_KGDBSTUB_TRACE_BEGIN\n"
            b"saved_insn: 0x24820001\n"
            b"QEMU_KGDBSTUB_TRACE_END"
        )
        self.assertEqual(fields["saved_insn"], "0x24820001")

    # -- validate_trace_report failure paths --

    def _make_valid_fields(self) -> dict[str, str]:
        return {
            "state": "complete",
            "hit_count": "1",
            "record_valid": "1",
            "restore_error": "0",
            "current_error": "0",
            "trap_irqs_masked": "0",
            "saved_insn": "0x24820001",
            "current_insn": "0x24820001",
            "trace_addr": "0xc0010000",
            "break_addr": "0xc0010000",
            "epc": "0xc0010000",
            "cpu": "1",
            "cause": "0x24",
            "status": "0x1",
            "trap_status": "0x1",
            "a0": "0x0",
            "a1": "0x0",
            "a2": "0x0",
            "a3": "0x0",
            "sp": "0xc1000000",
            "ra": "0xc0011000",
            "collision_count": "1",
        }

    def test_validate_trace_bad_state(self) -> None:
        fields = self._make_valid_fields()
        fields["state"] = "armed"
        with self.assertRaises(AssertionError) as ctx:
            validate_trace_report(fields, 0)
        self.assertIn("state", str(ctx.exception))

    def test_validate_trace_bad_hit_count(self) -> None:
        fields = self._make_valid_fields()
        fields["hit_count"] = "0"
        with self.assertRaises(AssertionError) as ctx:
            validate_trace_report(fields, 0)
        self.assertIn("hit_count", str(ctx.exception))

    def test_validate_trace_mismatched_insn(self) -> None:
        fields = self._make_valid_fields()
        fields["current_insn"] = "0x0005000d"
        with self.assertRaises(AssertionError) as ctx:
            validate_trace_report(fields, 0)
        self.assertIn("not restored", str(ctx.exception))

    def test_validate_trace_break_addr_mismatch(self) -> None:
        fields = self._make_valid_fields()
        fields["break_addr"] = "0xc0020000"
        with self.assertRaises(AssertionError) as ctx:
            validate_trace_report(fields, 0)
        self.assertIn("differs from trace address", str(ctx.exception))

    def test_validate_trace_epc_mismatch(self) -> None:
        fields = self._make_valid_fields()
        fields["epc"] = "0xc0020000"
        with self.assertRaises(AssertionError) as ctx:
            validate_trace_report(fields, 0)
        self.assertIn("original instruction EPC", str(ctx.exception))

    def test_validate_trace_missing_register_field(self) -> None:
        fields = self._make_valid_fields()
        del fields["sp"]
        with self.assertRaises(AssertionError) as ctx:
            validate_trace_report(fields, 0)
        self.assertIn("sp", str(ctx.exception))

    def test_validate_trace_collision_count_too_low(self) -> None:
        fields = self._make_valid_fields()
        fields["collision_count"] = "0"
        with self.assertRaises(AssertionError) as ctx:
            validate_trace_report(fields, 3)
        self.assertIn("collision count", str(ctx.exception))

    def test_validate_trace_zero_collisions_ok(self) -> None:
        fields = self._make_valid_fields()
        fields["collision_count"] = "0"
        validate_trace_report(fields, 0)

    # -- parse_timeout_report edge cases --

    def test_timeout_report_missing_end_raises(self) -> None:
        with self.assertRaises(AssertionError) as ctx:
            parse_timeout_report(b"QEMU_KGDBSTUB_TIMEOUT_BEGIN\nenabled: 1\n")
        self.assertIn("lacks a complete timeout report", str(ctx.exception))

    def test_timeout_report_empty_body(self) -> None:
        fields = parse_timeout_report(
            b"QEMU_KGDBSTUB_TIMEOUT_BEGIN\n"
            b"QEMU_KGDBSTUB_TIMEOUT_END"
        )
        self.assertEqual(fields, {})

    def test_timeout_report_whitespace_stripped(self) -> None:
        fields = parse_timeout_report(
            b"QEMU_KGDBSTUB_TIMEOUT_BEGIN\n"
            b"enabled:   1  \ntimeout_ms:  300  \n"
            b"QEMU_KGDBSTUB_TIMEOUT_END"
        )
        self.assertEqual(fields["enabled"], "1")
        self.assertEqual(fields["timeout_ms"], "300")

    # -- kernel failure regex edge cases --

    def test_kernel_failure_matches_module_insertion_error(self) -> None:
        self.assertIsNotNone(
            KERNEL_FAILURE_RE.search(b"kgdbstub: module insertion error")
        )

    def test_kernel_failure_matches_hard_lockup(self) -> None:
        self.assertIsNotNone(KERNEL_FAILURE_RE.search(b"hard LOCKUP on CPU#0"))

    def test_kernel_failure_matches_end_trace(self) -> None:
        self.assertIsNotNone(
            KERNEL_FAILURE_RE.search(b"---[ end trace 0000000000000000 ]---")
        )

    def test_kernel_failure_does_not_match_hung_task_config(self) -> None:
        self.assertIsNone(
            KERNEL_FAILURE_RE.search(b"hung_task_timeout_secs = 120")
        )

    def test_branch_test_addresses_parsed(self) -> None:
        from pathlib import Path
        import tempfile

        log_data = (
            b"kgdbstub: branch_tests "
            b"bltz=c0010000 bgez=c0010020 beq=c0010040 bne=c0010060 "
            b"blez=c0010080 bgtz=c00100a0 j=c00100c0 jal=c00100e0 "
            b"jr_nop=c0010100 jalr_nop=c0010120\n"
        )
        with tempfile.NamedTemporaryFile(delete=False) as tmp:
            tmp.write(log_data)
            tmp_path = Path(tmp.name)
        try:
            addrs = branch_test_addresses(tmp_path)
            self.assertIsNotNone(addrs)
            self.assertEqual(addrs["bltz"], 0xC0010000)
            self.assertEqual(addrs["jalr_nop"], 0xC0010120)
            self.assertEqual(len(addrs), 10)
        finally:
            tmp_path.unlink()

    def test_branch_test_addresses_missing(self) -> None:
        from pathlib import Path
        import tempfile

        with tempfile.NamedTemporaryFile(delete=False) as tmp:
            tmp.write(b"kgdbstub: selftest point=c0010000\n")
            tmp_path = Path(tmp.name)
        try:
            self.assertIsNone(branch_test_addresses(tmp_path))
        finally:
            tmp_path.unlink()

    def test_branch_test_regex_matches_hex_addresses(self) -> None:
        match = BRANCH_TEST_RE.search(
            b"kgdbstub: branch_tests "
            b"bltz=DEADBEEF bgez=12345678 beq=aabbccdd bne=11223344 "
            b"blez=55667788 bgtz=99aabbcc j=ddeeff00 jal=00112233 "
            b"jr_nop=44556677 jalr_nop=8899aabb"
        )
        self.assertIsNotNone(match)
        self.assertEqual(match.group(1), b"DEADBEEF")
        self.assertEqual(match.group(10), b"8899aabb")


if __name__ == "__main__":
    unittest.main()
