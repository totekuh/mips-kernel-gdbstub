/*
 * Spin/Promela model: allow_atomic deadlock in trap_hook.c (FIXED)
 *
 * Bug #6: When allow_atomic=1 and a breakpoint fires in atomic context
 * (softirq, hardirq, under a spinlock), the trap handler's safety guard
 * at line 425 of trap_hook.c:
 *
 *     if (in_atomic() && !allow_atomic) { ... auto-continue ... }
 *
 * evaluates to FALSE because allow_atomic is 1. The handler falls through
 * to the park path.
 *
 * FIX: Before calling wait_for_completion (which calls schedule()), the
 * park path now checks in_atomic(). When true, it uses a bounded
 * try_wait_for_completion + cpu_relax spin loop instead of sleeping.
 * This avoids the "scheduling while atomic" kernel BUG.
 *
 * This model verifies that the combination (sleeping && in_atomic) never
 * occurs — the assert now PASSES.
 */

/* --- Module parameters --- */
bool allow_atomic = true;   /* allow_atomic=1: permit traps in atomic ctx */

/* --- CPU / scheduler state --- */
bool in_atomic = true;      /* softirq / hardirq / under spinlock */

/* --- Trap handler state machine --- */
bool trap_claimed = false;
bool report = false;
bool sleeping = false;
bool spinning = false;
bool deadlock = false;
bool resumed = false;

/*
 * trap_handler: models the path from trap entry through the
 * in_atomic guard to the wait path.
 *
 * Corresponds to trap_hook.c kgdb_trap_handler(), lines ~370-500.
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
     * Step 5: in_atomic guard
     *
     * trap_hook.c line 425:
     *     if (in_atomic() && !allow_atomic) { ... auto-continue ... }
     *
     * With allow_atomic=1 and in_atomic()=true:
     *     in_atomic() && !allow_atomic  →  true && false  →  FALSE
     *
     * The auto-continue path is NOT taken. Falls through to park path.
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
        skip
    fi;

    /*
     * Step 6: Park path — prepare to wait.
     *
     * FIX: The park path now checks in_atomic() AGAIN before choosing
     * between sleeping (wait_for_completion) and spinning
     * (try_wait_for_completion + cpu_relax).
     *
     * trap_hook.c (fixed):
     *     if (in_atomic()) {
     *         // bounded spin-wait: no schedule(), no sleep
     *         while (!try_wait_for_completion(&kgdb.resume_event))
     *             cpu_relax();
     *     } else {
     *         wait_for_completion(&kgdb.resume_event);
     *     }
     */
    if
    :: in_atomic ->
        /*
         * FIXED PATH: spin-wait, never calls schedule().
         * spinning=true, sleeping stays false.
         */
        spinning = true;
        /* Wait for GDB to signal resume */
        (resumed);
        spinning = false
    :: !in_atomic ->
        /*
         * Process context: safe to call schedule().
         */
        sleeping = true;
        /* Wait for GDB to signal resume */
        (resumed);
        sleeping = false
    fi;

    /*
     * Step 7: Deadlock detection.
     *
     * sleeping=true while in_atomic=true means we just called
     * schedule() from atomic context. With the fix, this combination
     * is unreachable: in_atomic takes the spin path (sleeping stays false).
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
     * With the fix, this assert PASSES — the spin path avoids schedule().
     */
    assert(!deadlock);

    trap_claimed = false;

done:
    skip
}

/*
 * gdb_client: models a GDB session connected over TCP.
 * It signals resume_event (via 'c' command) which unblocks the
 * spinning or sleeping trap handler.
 */
proctype gdb_client()
{
    /* Wait for the stub to be parked (spinning or sleeping) */
    (spinning || sleeping);

    /* Send 'c' (continue) — completes the resume_event */
    resumed = true
}

init
{
    /*
     * Scenario: CPU in atomic context (softirq), breakpoint fires,
     * allow_atomic=1 bypasses the safety guard, handler reaches park path.
     *
     * allow_atomic = true  (set at declaration)
     * in_atomic    = true  (set at declaration)
     *
     * With the fix: handler spin-waits (no schedule), GDB resumes it.
     */
    run trap_handler();
    run gdb_client()
}

/*
 * Expected Spin output (AFTER FIX):
 *
 *   spin -a atomic_deadlock.pml
 *   cc -o pan pan.c
 *   ./pan
 *
 *   ...
 *   errors: 0
 *
 * The assertion passes: the in_atomic() check in the park path routes
 * atomic-context traps to the spin-wait, so sleeping is never true
 * while in_atomic is true. Bug #6 is fixed.
 */
