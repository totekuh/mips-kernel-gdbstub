/*
 * Spin/Promela model: allow_atomic deadlock in trap_hook.c
 *
 * Bug #6: When allow_atomic=1 and a breakpoint fires in atomic context
 * (softirq, hardirq, under a spinlock), the trap handler's safety guard
 * at line 425 of trap_hook.c:
 *
 *     if (in_atomic() && !allow_atomic) { ... auto-continue ... }
 *
 * evaluates to FALSE because allow_atomic is 1. The handler falls through
 * to the park path at line 472:
 *
 *     wait_for_completion(&kgdb.resume_event);
 *
 * wait_for_completion() calls schedule(). Calling schedule() while
 * in_atomic() is true (preempt_count != 0) triggers:
 *
 *     BUG: scheduling while atomic
 *
 * On a non-preemptible kernel this is a hard hang — the CPU spins in
 * __schedule() with preemption disabled and IRQs masked by the trap.
 * On a preemptible kernel the BUG fires, the task may oops, and the
 * debugger state machine is left in a claimed-but-never-resumed state.
 *
 * Either way: deadlock.
 *
 * This model proves the path is reachable by asserting that the
 * combination (sleeping && in_atomic) never occurs — the assert FAILS.
 */

/* --- Module parameters --- */
bool allow_atomic = true;   /* allow_atomic=1: permit traps in atomic ctx */

/* --- CPU / scheduler state --- */
bool in_atomic = true;      /* softirq / hardirq / under spinlock */

/* --- Trap handler state machine --- */
bool trap_claimed = false;
bool report = false;
bool sleeping = false;
bool deadlock = false;

/*
 * trap_handler: models the path from trap entry through the
 * in_atomic guard to wait_for_completion.
 *
 * Corresponds to trap_hook.c kgdb_trap_handler(), lines ~370-472.
 */
proctype trap_handler()
{
    /* Step 1: trap fires, trap_try_claim() succeeds */
    atomic {
        assert(!trap_claimed);
        trap_claimed = true
    };

    /* Step 2: classify breakpoint — it's a user BP, so report=1 */
    report = true;

    /* Step 3: !report guard (line 416): report is true, skip */
    if
    :: !report ->
        /* Silent trap — release and return */
        trap_claimed = false;
        goto done
    :: report ->
        skip
    fi;

    /* Step 4: bp_suspend_all() — keep other tasks off BREAK insns */
    /* (modeled as a no-op for this property) */

    /*
     * Step 5: THE BUG
     *
     * trap_hook.c line 425:
     *     if (in_atomic() && !allow_atomic) { ... auto-continue ... }
     *
     * With allow_atomic=1 and in_atomic()=true:
     *     in_atomic() && !allow_atomic  →  true && false  →  FALSE
     *
     * The auto-continue path is NOT taken.
     */
    if
    :: (in_atomic && !allow_atomic) ->
        /*
         * Safe auto-continue path: set up single-step, release trap,
         * return to interrupted context. No sleep.
         */
        trap_claimed = false;
        goto done
    :: !(in_atomic && !allow_atomic) ->
        /*
         * Falls through to park path. This is correct when
         * in_atomic is false (process context can sleep).
         * But when in_atomic is true and allow_atomic overrode
         * the guard, we're about to sleep in atomic context.
         */
        skip
    fi;

    /*
     * Step 6: Park path — prepare to sleep.
     *
     * trap_hook.c lines 447-472:
     *     hwwp_disable_all();
     *     save_regs(regs);
     *     ...
     *     wait_for_completion(&kgdb.resume_event);
     *
     * wait_for_completion calls schedule().
     */
    sleeping = true;

    /*
     * Step 7: Deadlock detection.
     *
     * sleeping=true while in_atomic=true means we just called
     * schedule() from atomic context. The kernel fires:
     *     BUG: scheduling while atomic
     *
     * On non-preemptible kernels (the common case for these
     * router targets), this is a hard hang.
     */
    if
    :: (sleeping && in_atomic) ->
        deadlock = true
    :: else ->
        skip
    fi;

    /*
     * PROPERTY: sleeping in atomic context must never happen.
     *
     * This assert WILL FAIL — proving the bug is reachable.
     */
    assert(!deadlock);

    /* Would normally wait for GDB 'c' here, but we're already dead */
    sleeping = false;
    trap_claimed = false;

done:
    skip
}

/*
 * gdb_client: models a GDB session connected over TCP.
 * It would send 'c' to complete the resume_event, but on a real
 * system the CPU is hung before the client can respond.
 *
 * Included for completeness — the deadlock fires before this
 * process gets a chance to act.
 */
proctype gdb_client()
{
    /* Wait for the stub to signal stop_event (trapped and parked) */
    (sleeping);

    /*
     * On a real system this never executes: the BUG fires in
     * wait_for_completion before the completion can be signaled.
     * But if it did, it would resume the trapped task.
     */
    sleeping = false
}

init
{
    /*
     * Scenario: CPU in atomic context (softirq), breakpoint fires,
     * allow_atomic=1 bypasses the safety guard, handler sleeps.
     *
     * allow_atomic = true  (set at declaration)
     * in_atomic    = true  (set at declaration)
     */
    run trap_handler();
    run gdb_client()
}

/*
 * Expected Spin output:
 *
 *   spin -a atomic_deadlock.pml
 *   cc -o pan pan.c
 *   ./pan
 *
 *   pan:1: assertion violated "!(deadlock)" (at depth ...)
 *   ...
 *   errors: 1
 *
 * The assertion failure confirms Bug #6: allow_atomic=1 lets the
 * trap handler reach wait_for_completion() while in_atomic() is true,
 * causing a "scheduling while atomic" kernel BUG / hard deadlock.
 *
 * Fix: the guard should check in_atomic() unconditionally when parking,
 * or allow_atomic should use a non-sleeping wait (polling loop with
 * cpu_relax, or the trace-mode displaced-instruction path).
 */
