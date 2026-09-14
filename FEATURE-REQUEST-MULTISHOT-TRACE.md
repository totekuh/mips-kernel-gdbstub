# Feature Request: Multi-shot trace with memory capture

## Context

Fritz!Box 7590 WiFi exploit development. WiFi RX handlers run in softirq —
breakpoints deadlock the kernel (confirmed). Trace mode is the only safe
instrumentation. Current trace is one-shot: captures one hit, then disarms.
Module reload required for each new capture.

## Feature 1: Multi-shot trace (`trace_count=N`)

Current behavior: `trace_once=1` captures one hit, stores in
`/proc/kgdbstub_trace`, restores original instruction.

Requested: `trace_count=N` captures up to N hits. Each hit appends to a
ring buffer readable from `/proc/kgdbstub_trace`. After N hits, disarms.
`trace_count=0` means unlimited (runs until module unload or manual stop).

```
insmod kgdbstub.ko port=4447 trace_addr=0x9597f19c trace_count=16
```

Each record: CPU, EPC, Cause, Status, a0-a3, sp, ra, timestamp (jiffies).

### Why

Auditing WiFi action frame dispatch. Sending a sequence of crafted 802.11
frames (probe, action, FT, RRM, WNM) and need to see which handlers fire
and with what arguments — without reloading the module 16 times.

### Implementation sketch

- Replace single `trace_record` struct with ring buffer of N entries
- `trace_hit_count` increments atomically per hit
- `/proc/kgdbstub_trace` shows all captured entries (seq_file iteration)
- Displaced-instruction trampoline stays armed until count exhausted
- SMP collision handling same as current (contain, don't corrupt)

### Sizing

Each record: ~48 bytes (12 x u32). 64 entries = 3KB. Static allocation at
module load is fine. No kmalloc in trap path.

## Feature 2: Memory capture at trace point (`trace_deref=REG,OFFSET,SIZE`)

Current trace captures registers only. For WiFi work, a0 holds
`ieee80211_node*` and a1 holds `wbuf/sk_buff*`. Need to see the actual
frame data reaching the handler.

Requested: capture N bytes from memory at `(register + offset)` alongside
the register snapshot.

```
insmod kgdbstub.ko port=4447 trace_addr=0x9597f19c trace_count=16 \
    trace_deref_reg=5 trace_deref_offset=0 trace_deref_size=128
```

Where `trace_deref_reg=5` means a1 (MIPS register $5), offset 0, capture
128 bytes. Stored alongside each trace record.

### Why

Difference between "ieee80211_recv_mgmt was called" and
"ieee80211_recv_mgmt was called with a probe request from AA:BB:CC:DD:EE:FF
containing SSID 'test' and these IEs." The frame content tells you which
code path will execute and whether your crafted payload reached the target
function intact.

### Implementation sketch

- `probe_kernel_read` from `(regs->regs[trace_deref_reg] + trace_deref_offset)`
  into per-record buffer at trace time
- Fixed max size (256 bytes) to keep ring buffer bounded
- Failed reads store partial data + error flag (page fault = useful info)
- `/proc/kgdbstub_trace` hex-dumps the captured memory per record

### Sizing

128 bytes per record x 64 records = 8KB additional. Total ring buffer ~11KB.
Still fine for static allocation.

## Priority

Feature 1 (multi-shot) is higher priority — usable immediately for handler
enumeration. Feature 2 (memory capture) becomes critical when sending crafted
frames and verifying payload integrity at the handler entry point.

## Test plan

1. Load with `trace_count=4` on `ieee80211_recv_mgmt`
2. Send 4 different frame types from monitor-mode adapter
3. Read `/proc/kgdbstub_trace` — should show 4 records with different a0-a3
4. Verify count exhaustion — 5th frame should NOT be captured
5. Unload cleanly, no oops

For memory capture:
6. Load with `trace_deref_reg=5 trace_deref_size=64`
7. Send probe request with known SSID
8. Read trace — hex dump should contain the SSID bytes
9. Verify partial capture on bad pointer (set deref_reg to a register holding 0)

## Files to modify

- `src/trace.c` — ring buffer, multi-shot logic, memory capture
- `src/kgdbstub.h` — ring buffer struct, new params
- `src/gdb_stub.c` — proc entry for ring buffer output
- `HANDOFF.md` — document new params
- `FRITZBOX-7590-USE.txt` — usage examples
- Tests: add QEMU multi-shot and deref regression coverage
