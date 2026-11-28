# Module Parameters

```sh
insmod kgdbstub.ko [param=value ...]
```

## Core

| Parameter | Default | Description |
|-----------|---------|-------------|
| `port` | 4447 | TCP listen port for GDB |
| `selftest` | 0 | Run on-device deterministic test workers |
| `vector_table` | 0 | Override `exception_handlers[]` address (0 = auto-derive from EBase) |

## Breakpoint behavior

| Parameter | Default | Description |
|-----------|---------|-------------|
| `allow_atomic` | 0 | Park trapped CPU in atomic/interrupt context instead of auto-continuing. Use only when the debugger TCP path is independent of the stopped code (e.g., wired Ethernet debugging WiFi RX). Combine with `stop_timeout_ms`. |
| `stop_timeout_ms` | 0 | Auto-release a stopped task after this many ms if GDB does not resume it. Zero disables. Maximum 600000. Applies to software breakpoints, steps, and async interrupts; hardware watchpoints retain unlimited wait. |

## Trace mode

Non-blocking tracepoint for hot paths that cannot safely park in GDB.

| Parameter | Default | Description |
|-----------|---------|-------------|
| `trace_addr` | 0 | Kernel instruction address to trace |
| `trace_once` | 0 | Set to 1 for one-shot capture (mutually exclusive with `trace_count`) |
| `trace_count` | -1 | Hits to capture. -1 = use `trace_once`. 0 = unlimited. 1-64 = fixed count. |
| `trace_deref_reg` | -1 | Register number for memory capture base (-1 = disabled) |
| `trace_deref_offset` | 0 | Signed offset added to the capture base |
| `trace_deref_size` | 0 | Bytes to capture from `regs[reg] + offset` (maximum 256) |
| `trace_restore_delay_ms` | 100 | Delay before restoring the original instruction (maximum 60000) |
| `trace_selftest` | 0 | Internal: selects deterministic assembly targets for QEMU regression |

## Proc interfaces

| Path | Content |
|------|---------|
| `/proc/kgdbstub_trace` | Trace records: CPU, EPC, Cause, Status, a0-a3, sp, ra, timestamp, dereference data |
| `/proc/kgdbstub_timeout` | Timeout events: count, epoch, CPU, stop kind, register context, cleanup status |
