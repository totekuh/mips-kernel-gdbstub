# Feature Request: allow_atomic — FIX THE DEADLOCK

**Status: Implemented, deadlocks on WiFi RX, root cause identified, fix known**

## What happened

`allow_atomic=1` tested on Fritz!Box 7590 (2026-09-13). Breakpoint on
`ieee80211_recv_mgmt` (WiFi softirq context). Kernel froze — UART, shell,
GDB TCP all unresponsive. Only hardware-level ping survived. `stop_timeout_ms=5000`
did NOT recover. Required power cycle.

## Root cause

`trap_hook.c` calls `wait_for_completion(&kgdb.resume_event)` after the stop.
`wait_for_completion` calls `schedule()`. Calling `schedule()` from
softirq/atomic context is **illegal in the Linux kernel** — corrupts
scheduler state, kernel freezes. This isn't a lock cascade or a WiFi-specific
problem. ANY `allow_atomic=1` breakpoint on ANY atomic-context function will
deadlock because the stub tries to sleep where sleeping is forbidden.

## The fix

When `allow_atomic=1` and `in_atomic()`, spin-wait instead of sleep-wait.
The trapped CPU burns cycles polling (legal in atomic context). Other CPUs
run normally and the TCP server kthread on another CPU talks to GDB.

In `src/trap_hook.c`, the resume wait (~line 457 area):

```c
/* Current code — sleeps, illegal in atomic */
wait_for_completion(&kgdb.resume_event);

/* Fixed — spin when atomic, sleep otherwise */
if (in_atomic()) {
    while (!try_wait_for_completion(&kgdb.resume_event))
        cpu_relax();
} else {
    wait_for_completion(&kgdb.resume_event);
}
```

Same pattern for ANY other `wait_for_completion` or `schedule` call in the
stop path. Audit the full path from `kgdbstub_exception()` through resume
for sleeping calls:
- `wait_for_completion(&kgdb.resume_event)` — main one
- `complete(&kgdb.stop_event)` — safe (doesn't sleep)
- `mutex_lock` — if any in the stop path, replace with spin_trylock or remove
- `msleep` — if any in the stop path, replace with busy-wait

Also audit `stop_timeout.c` — the timeout recovery path may also call
sleeping functions. If `stop_timeout_ms` fires while parked in atomic
context, its recovery must also be atomic-safe.

## Behavior after fix

- One CPU spins in trap handler (burns cycles, but legal)
- 3 other CPUs run normally (scheduler, networking, console all work)
- TCP server kthread on another CPU sends stop notification to GDB
- GDB reads registers, inspects memory, sets watchpoints
- GDB sends continue → stub resumes the spinning CPU
- `stop_timeout_ms` still works as safety net if GDB disconnects

## SMP requirement

This only works on SMP. On UP, spinning in atomic context while waiting for
a kthread on the same CPU = deadlock (kthread can never run). Add a guard:

```c
if (in_atomic() && num_online_cpus() < 2) {
    /* UP or single-CPU: can't spin-wait, auto-continue as before */
}
```

Fritz!Box 7590 has 4 CPUs — fine.

## Test plan

1. Load with `allow_atomic=1 stop_timeout_ms=10000`
2. Set breakpoint on `ieee80211_recv_mgmt` (address from kallsyms)
3. Send probe request from monitor-mode adapter
4. **GDB should receive stop notification** — this is the first gate
5. Read registers — a0-a3 should show node/skbuff/subtype/rs pointers
6. Read memory at a1 (skbuff) — should see probe request frame data
7. Continue — router should resume, WiFi should work again
8. Ctrl-C should re-interrupt (via kgdbstub interrupt thread)
9. Detach — router fully functional
10. Unload cleanly
11. Repeat across multiple probe/continue cycles
12. Test stop_timeout_ms expiry — connect GDB, hit breakpoint, do NOT continue, wait for timeout recovery

## Files to modify

- `src/trap_hook.c` — spin-wait in atomic stop path, UP guard
- `src/stop_timeout.c` — audit for sleeping calls in recovery path
- `src/gdb_stub.c` — audit for sleeping calls reachable from stop context
- Tests: QEMU atomic-context breakpoint test (force softirq context)
