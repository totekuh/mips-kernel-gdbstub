from __future__ import annotations

import unittest

from qemu_integration import KERNEL_FAILURE_RE, SELFTEST_RE, SMP_SELFTEST_RE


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
            b"break_ready=c0040008 watch_cpus=c004000c "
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


if __name__ == "__main__":
    unittest.main()
