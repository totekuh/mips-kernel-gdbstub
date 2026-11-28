# Design

## Exception vector hooking

The module cannot use `set_except_vector()` because it lives in `__init`
storage on these vendor kernels and may be dead by module-load time. Instead,
`trap_hook.c` reads the live EBase+0x180 general exception dispatcher, decodes
the LUI/ADDIU/ORI/LW instruction pattern that materializes the
`exception_handlers[]` table base, and patches entries 9 (Break) and 23
(Watch) directly. Original vectors are saved and restored at unload.

## Software breakpoints

`BREAK 5` (`0x0005000d`) — distinguishable from the kernel's own `BREAK 0`.
Up to 64 persistent breakpoints. The instruction cache is maintained after
every patch: local MIPS cache ops on UP targets, deferred global
`flush_icache_range()` on SMP targets (with local-only fallback when in
atomic or IRQ context).

Breakpoint bookkeeping is retained when instruction restoration fails,
preventing an untracked BREAK from being abandoned in kernel text.

## Software single-step

Branch-aware: `compute_next_pc()` decodes SPECIAL JR/JALR, REGIMM
BLTZ/BGEZ variants, J/JAL, BEQ/BNE/BLEZ/BGTZ and their "likely" forms.
Control transfers with a NOP delay slot are emulated by editing the saved
PC/link register — no global temporary BREAK planted at a hot target.

## SMP collision containment

One CPU owns the debugger frame via `atomic_cmpxchg`. Colliding traps on
other CPUs spin-wait for breakpoint restoration or step completion rather
than corrupting the single saved register frame. All user breakpoints are
suspended while the owner is parked. This is not `stop_machine` — the rest
of the kernel continues to run.

## Hardware watchpoints

MIPS CP0 WatchLo/WatchHi with four slots. Each slot's IRW (instruction/
read/write) capability is probed, not assumed. On SMP, the resume path
snapshots the logical watch table, programs every online CPU with
`on_each_cpu()`, and clears all CPUs at stop, removal, disconnect, or
unload. Watch registers are always disabled while a task is parked and
rearmed by the exception owner on resume.

Eight-byte minimum address granule (MIPS architecture constraint).

## Target validation

`target.c` checks the running kernel's `utsname()->release` against the
compiled `KGDBSTUB_EXPECTED_RELEASE` and verifies that an SMP-compiled
module is running on an SMP kernel with at least two online CPUs. Mismatch
aborts module load before any exception vector is modified.
