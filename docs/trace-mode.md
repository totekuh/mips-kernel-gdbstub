# Trace Mode

Non-blocking software tracepoint for hot paths that cannot safely park in GDB
(e.g., WiFi RX, interrupt handlers, paths holding driver locks).

## One-shot trace

```sh
insmod kgdbstub.ko trace_addr=0x813d34b8 trace_once=1
cat /proc/kgdbstub_trace
```

Arms a single BREAK at `trace_addr`. First hit captures CPU, EPC, Cause,
Status, a0-a3, sp, ra, and jiffies timestamp without touching the GDB stop
machinery. The trapped task redirects through a displaced-instruction
trampoline and resumes immediately. A background worker restores the original
instruction after `trace_restore_delay_ms` (default 100 ms).

## Multi-shot trace

```sh
insmod kgdbstub.ko trace_addr=0x813d34b8 trace_count=16
cat /proc/kgdbstub_trace
```

Captures up to N hits in a fixed 64-entry ring buffer. `trace_count=0` means
unlimited capture until unload. The ring retains the most recent 64 records.

## Memory capture

```sh
insmod kgdbstub.ko trace_addr=0x813d34b8 trace_count=16 \
    trace_deref_reg=5 trace_deref_offset=0 trace_deref_size=128
```

Reads up to 256 bytes from `regs[trace_deref_reg] + trace_deref_offset` in
trap context, one byte at a time via `probe_kernel_read`. Failed reads report
partial length and an error code.

## SMP behavior

On SMP, the owner CPU captures the first hit. Colliding CPUs hitting the same
BREAK take the same trampoline redirect — no corruption, no second capture.
Collision count is published in `/proc/kgdbstub_trace`.

## Supported instructions

Trace supports ordinary non-control instructions (displaced through the
trampoline) and conditional branches (BEQ/BNE/BLEZ/BGTZ forms) with a NOP
delay slot. Unsupported control transfers (JR, JAL, SYSCALL, etc.) are
rejected at module load.

## Interaction with GDB breakpoints

Trace ownership is independent of the RSP `Z0` breakpoint table. An RSP `Z0`
at the same address is rejected while a trace is armed. Trace mode is inert
unless `trace_addr` is paired with `trace_once=1` or `trace_count=N`.
