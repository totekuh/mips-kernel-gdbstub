#!/usr/bin/env python3
"""Run formal verification suite: Spin + CBMC checks with expected outcomes."""

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from typing import Any

Check = dict[str, Any]

SPIN_CHECKS: list[Check] = [
    {
        "name": "trap_ownership",
        "desc": "trap ownership protocol (SMP, 4 CPUs)",
        "model": "trap_ownership.pml",
        "expect": "pass",
    },
    {
        "name": "trace_fsm",
        "desc": "trace state machine (SMP, 4 CPUs)",
        "model": "trace_fsm.pml",
        "expect": "pass",
    },
    {
        "name": "trace_fsm_up",
        "desc": "trace DISARMING on UP",
        "model": "trace_fsm_up.pml",
        "expect": "pass",
    },
    {
        "name": "watch_livelock",
        "desc": "watch auto-continue livelock",
        "model": "watch_livelock.pml",
        "expect": "pass",
    },
    {
        "name": "atomic_deadlock",
        "desc": "allow_atomic deadlock",
        "model": "atomic_deadlock.pml",
        "expect": "pass",
    },
    {
        "name": "hwwp_smp",
        "desc": "hwwp SMP disable/rearm",
        "model": "hwwp_smp.pml",
        "expect": "pass",
    },
    {
        "name": "break_at_unload",
        "desc": "BREAK at unload",
        "model": "break_at_unload.pml",
        "expect": "pass",
    },
    {
        "name": "seqcount_with_barrier",
        "desc": "seqcount WITH smp_wmb",
        "model": "seqcount_torn.pml",
        "defines": ["BARRIER_AFTER_ZERO=1"],
        "expect": "pass",
    },
    {
        "name": "seqcount_without_barrier",
        "desc": "seqcount WITHOUT smp_wmb (regression)",
        "model": "seqcount_torn.pml",
        "defines": ["BARRIER_AFTER_ZERO=0"],
        "expect": "fail",
    },
    {
        "name": "nonowner_smp",
        "desc": "non-owner SMP registered BP",
        "model": "nonowner_smp.pml",
        "expect": "pass",
    },
    {
        "name": "selftest_masks",
        "desc": "selftest CPU masks cleared between epochs",
        "model": "selftest_masks.pml",
        "expect": "pass",
    },
    {
        "name": "cleanup_vectors",
        "desc": "cleanup vectors waits for handlers",
        "model": "cleanup_vectors.pml",
        "expect": "pass",
    },
    {
        "name": "rendezvous_timeout",
        "desc": "rendezvous timeout detection",
        "model": "rendezvous_timeout.pml",
        "expect": "pass",
    },
    {
        "name": "rendezvous_timeout_buggy",
        "desc": "rendezvous timeout WITHOUT fix (regression)",
        "model": "rendezvous_timeout.pml",
        "defines": ["WITHOUT_FIX=1"],
        "expect": "fail",
    },
    {
        "name": "selftest_stop",
        "desc": "selftest_stop parked worker deadlock",
        "model": "selftest_stop.pml",
        "expect": "pass",
    },
    {
        "name": "smp_nonowner_step",
        "desc": "SMP non-owner step/interrupt/BP decision tree",
        "model": "smp_nonowner_step.pml",
        "expect": "pass",
    },
    {
        "name": "smp_nonowner_step_buggy",
        "desc": "SMP non-owner WITHOUT wait_for_finished_step (regression)",
        "model": "smp_nonowner_step.pml",
        "defines": ["WITHOUT_FIX=1"],
        "expect": "fail",
    },
    {
        "name": "allow_atomic_paths",
        "desc": "allow_atomic auto-continue and spin-wait park",
        "model": "allow_atomic_paths.pml",
        "expect": "pass",
    },
    {
        "name": "allow_atomic_paths_buggy",
        "desc": "allow_atomic WITHOUT auto-continue guard (regression)",
        "model": "allow_atomic_paths.pml",
        "defines": ["WITHOUT_FIX=1"],
        "expect": "fail",
    },
    {
        "name": "shutdown_step",
        "desc": "shutdown with pending emulated step",
        "model": "shutdown_step.pml",
        "expect": "pass",
    },
    {
        "name": "shutdown_step_buggy",
        "desc": "shutdown WITHOUT shutting_down guard (regression)",
        "model": "shutdown_step.pml",
        "defines": ["WITHOUT_FIX=1"],
        "expect": "fail",
    },
    {
        "name": "resume_step_fail",
        "desc": "resume step failure re-park recovery",
        "model": "resume_step_fail.pml",
        "expect": "pass",
    },
    {
        "name": "resume_step_fail_buggy",
        "desc": "resume step failure WITHOUT re-park (regression)",
        "model": "resume_step_fail.pml",
        "defines": ["WITHOUT_FIX=1"],
        "expect": "fail",
    },
]

CBMC_CHECKS: list[Check] = [
    {
        "name": "parse_hex",
        "desc": "parse_hex overflow",
        "file": "harness_parse_hex.c",
        "unwind": 11,
        "object_bits": 8,
        "expect": "pass",
    },
    {
        "name": "next_pc",
        "desc": "compute_next_pc COP1/COP2",
        "file": "harness_next_pc.c",
        "unwind": 4,
        "object_bits": 8,
        "expect": "pass",
    },
    {
        "name": "bp_table",
        "desc": "bp_set/bp_remove + pending-removal race",
        "file": "harness_bp_table.c",
        "unwind": 6,
        "object_bits": 10,
        "expect": "pass",
    },
    {
        "name": "k0_clobber",
        "desc": "k0 trampoline clobber",
        "file": "harness_k0_clobber.c",
        "unwind": 4,
        "object_bits": 8,
        "expect": "pass",
    },
    {
        "name": "link_clobber",
        "desc": "emulate_control_step link clobber",
        "file": "harness_link_clobber.c",
        "unwind": 40,
        "object_bits": 10,
        "expect": "pass",
    },
    {
        "name": "hitcount",
        "desc": "hit_count saturation",
        "file": "harness_hitcount.c",
        "unwind": 4,
        "object_bits": 8,
        "expect": "pass",
    },
    {
        "name": "bd_bit",
        "desc": "delay-slot trace rejection",
        "file": "harness_bd_bit.c",
        "unwind": 4,
        "object_bits": 8,
        "expect": "pass",
    },
    {
        "name": "exception_table",
        "desc": "exception table decoder",
        "file": "harness_exception_table.c",
        "unwind": 33,
        "object_bits": 10,
        "expect": "pass",
    },
    {
        "name": "claim_interrupt",
        "desc": "claim_interrupt guard",
        "file": "harness_claim_interrupt.c",
        "unwind": 4,
        "object_bits": 8,
        "expect": "pass",
    },
    {
        "name": "trap_irqs",
        "desc": "trap_irqs_masked uses saved status",
        "file": "harness_trap_irqs.c",
        "unwind": 4,
        "object_bits": 8,
        "expect": "pass",
    },
    {
        "name": "trap_irqs_buggy",
        "desc": "trap_irqs_masked WITHOUT fix (regression)",
        "file": "harness_trap_irqs.c",
        "unwind": 4,
        "object_bits": 8,
        "defines": ["BUGGY"],
        "expect": "fail",
    },
    {
        "name": "vector_write",
        "desc": "vector_write D-cache writeback",
        "file": "harness_vector_write.c",
        "unwind": 4,
        "object_bits": 8,
        "expect": "pass",
    },
    {
        "name": "vector_write_buggy",
        "desc": "vector_write WITHOUT fix (regression)",
        "file": "harness_vector_write.c",
        "unwind": 4,
        "object_bits": 8,
        "defines": ["BUGGY"],
        "expect": "fail",
    },
    {
        "name": "usermode_break",
        "desc": "user-mode BREAK chains to original vector",
        "file": "harness_usermode_break.c",
        "unwind": 4,
        "object_bits": 8,
        "expect": "pass",
    },
    {
        "name": "usermode_break_buggy",
        "desc": "user-mode BREAK WITHOUT fix (regression)",
        "file": "harness_usermode_break.c",
        "unwind": 4,
        "object_bits": 8,
        "defines": ["BUGGY"],
        "expect": "fail",
    },
    {
        "name": "unflushed_insn",
        "desc": "unflushed insn after FAILED retry",
        "file": "harness_unflushed_insn.c",
        "unwind": 4,
        "object_bits": 8,
        "expect": "pass",
    },
    {
        "name": "unflushed_insn_buggy",
        "desc": "unflushed insn WITHOUT fix (regression)",
        "file": "harness_unflushed_insn.c",
        "unwind": 4,
        "object_bits": 8,
        "defines": ["BUGGY"],
        "expect": "fail",
    },
    {
        "name": "epc_validation",
        "desc": "EPC register write validation",
        "file": "harness_epc_validation.c",
        "unwind": 4,
        "object_bits": 8,
        "expect": "pass",
    },
    {
        "name": "epc_validation_buggy",
        "desc": "EPC validation WITHOUT fix (regression)",
        "file": "harness_epc_validation.c",
        "unwind": 4,
        "object_bits": 8,
        "defines": ["BUGGY"],
        "expect": "fail",
    },
    {
        "name": "branch_decoder",
        "desc": "compute_next_pc branch decoder completeness",
        "file": "harness_branch_decoder.c",
        "unwind": 4,
        "object_bits": 8,
        "expect": "pass",
    },
    {
        "name": "branch_decoder_buggy",
        "desc": "branch decoder WITHOUT BLEZL/BGTZL (regression)",
        "file": "harness_branch_decoder.c",
        "unwind": 4,
        "object_bits": 8,
        "defines": ["BUGGY"],
        "expect": "fail",
    },
    {
        "name": "trace_init",
        "desc": "trace_init addr validation (misaligned, delay-slot, BREAK)",
        "file": "harness_trace_init.c",
        "unwind": 4,
        "object_bits": 8,
        "expect": "pass",
    },
    {
        "name": "trace_init_buggy",
        "desc": "trace_init WITHOUT delay-slot check (regression)",
        "file": "harness_trace_init.c",
        "unwind": 4,
        "object_bits": 8,
        "defines": ["BUGGY"],
        "expect": "fail",
    },
    {
        "name": "emulate_control",
        "desc": "emulate_control_step edge cases (delay bail, !report, rearm)",
        "file": "harness_emulate_control.c",
        "unwind": 40,
        "object_bits": 10,
        "expect": "pass",
    },
    {
        "name": "emulate_control_buggy",
        "desc": "emulate_control_step WITHOUT rearm fix (regression)",
        "file": "harness_emulate_control.c",
        "unwind": 40,
        "object_bits": 10,
        "defines": ["BUGGY"],
        "expect": "fail",
    },
]


def run_spin(check, formal_dir, verbose):
    """Run one Spin check. Returns (passed_expectation, output)."""
    workdir = tempfile.mkdtemp(prefix="spin_")
    model = os.path.join(formal_dir, check["model"])
    pan_bin = os.path.join(workdir, "pan")

    try:
        spin_cmd = ["spin", "-a"]
        for d in check.get("defines", []):
            spin_cmd += [f"-D{d}"]
        spin_cmd.append(model)

        result = subprocess.run(spin_cmd, cwd=workdir, capture_output=True, text=True, timeout=60)
        if result.returncode != 0:
            return False, f"spin -a failed:\n{result.stdout}\n{result.stderr}"

        pan_c = os.path.join(workdir, "pan.c")
        if not os.path.exists(pan_c):
            return False, "spin -a produced no pan.c"

        result = subprocess.run(
            ["gcc", "-DMEMLIM=4096", "-DSAFETY", "-O2", "-w", "-o", pan_bin, pan_c],
            cwd=workdir,
            capture_output=True,
            text=True,
            timeout=60,
        )
        if result.returncode != 0:
            return False, f"gcc failed:\n{result.stdout}\n{result.stderr}"

        result = subprocess.run(
            [pan_bin, "-m10000000"],
            cwd=workdir,
            capture_output=True,
            text=True,
            timeout=300,
        )
        output = result.stdout + result.stderr

        has_errors = False
        for line in output.splitlines():
            m = re.search(r"errors:\s*(\d+)", line)
            if m and int(m.group(1)) > 0:
                has_errors = True
            if "assertion violated" in line:
                has_errors = True

        if check["expect"] == "pass":
            return not has_errors, output
        else:
            return has_errors, output

    except subprocess.TimeoutExpired:
        return False, "TIMEOUT"
    finally:
        shutil.rmtree(workdir, ignore_errors=True)


def run_cbmc(check, formal_dir, verbose):
    """Run one CBMC check. Returns (passed_expectation, output)."""
    cmd = [
        "cbmc",
        check["file"],
        "-I",
        ".",
        "--object-bits",
        str(check["object_bits"]),
        "--unwind",
        str(check["unwind"]),
        "--unwinding-assertions",
        "--function",
        "harness",
    ]
    for d in check.get("defines", []):
        cmd.append(f"-D{d}")

    try:
        result = subprocess.run(
            cmd,
            cwd=formal_dir,
            capture_output=True,
            text=True,
            timeout=300,
        )
        output = result.stdout + result.stderr
        verified = "VERIFICATION SUCCESSFUL" in output
        failed = "VERIFICATION FAILED" in output

        if check["expect"] == "pass":
            return verified, output
        else:
            return failed, output

    except subprocess.TimeoutExpired:
        return False, "TIMEOUT"


def main():
    parser = argparse.ArgumentParser(description="Run formal verification suite")
    parser.add_argument(
        "-v", "--verbose", action="store_true", help="show tool output for each check"
    )
    parser.add_argument(
        "-f",
        "--filter",
        type=str,
        default=None,
        help="run only checks whose name contains this string",
    )
    parser.add_argument("--spin-only", action="store_true")
    parser.add_argument("--cbmc-only", action="store_true")
    args = parser.parse_args()

    formal_dir = os.path.dirname(os.path.abspath(__file__))
    results = []
    total = 0
    passed = 0
    failed = 0

    checks: list[tuple[str, Check]] = []
    if not args.cbmc_only:
        for c in SPIN_CHECKS:
            checks.append(("spin", c))
    if not args.spin_only:
        for c in CBMC_CHECKS:
            checks.append(("cbmc", c))

    if args.filter:
        checks = [(t, c) for t, c in checks if args.filter in c["name"]]

    for kind, check in checks:
        tag = "REGRESSION" if check["expect"] == "fail" else "CORRECTNESS"
        label = f"{kind.upper()} [{tag}] {check['name']}"
        sys.stdout.write(f"{label:<60} ")
        sys.stdout.flush()

        if kind == "spin":
            ok, output = run_spin(check, formal_dir, args.verbose)
        else:
            ok, output = run_cbmc(check, formal_dir, args.verbose)

        total += 1
        if ok:
            passed += 1
            if check["expect"] == "fail":
                sys.stdout.write("CONFIRMED\n")
            else:
                sys.stdout.write("PASS\n")
        else:
            failed += 1
            sys.stdout.write("UNEXPECTED\n")
            if not args.verbose:
                for line in output.splitlines()[-10:]:
                    sys.stderr.write(f"  {line}\n")

        if args.verbose and output:
            for line in output.splitlines():
                sys.stderr.write(f"  {line}\n")

        results.append((label, ok, check["expect"]))

    print()
    print("=" * 60)
    print(f"  {total} checks: {passed} ok, {failed} unexpected")
    print("=" * 60)

    if failed:
        print()
        print("FAILED:")
        for label, ok, expect in results:
            if not ok:
                print(f"  {label} (expected {expect})")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
