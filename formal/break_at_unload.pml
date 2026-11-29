/*
 * Spin/Promela model: stale BREAK survives module unload.
 *
 * Bug: trace_cleanup() (trace.c:602) is void. When trace_state reaches
 * TRACE_FAILED — meaning the restore kthread's insn_write() failed — the
 * cleanup path at line 636-640 attempts a manual restore. If that also
 * fails, ret is nonzero, the TRACE_COMPLETE transition is skipped, and
 * the function returns void. Module unload proceeds. The BREAK instruction
 * remains in kernel text with no module to claim the resulting exception.
 * Any CPU hitting that address after rmmod crashes.
 *
 * Property: assert(!(break_in_text && !module_loaded))
 *   "No BREAK instruction may remain in kernel text after the module
 *    is gone." This assertion FAILS, proving the bug is reachable.
 *
 * Run:
 *   spin -a break_at_unload.pml
 *   cc -o pan pan.c
 *   ./pan -a
 */

/* Trace FSM states — same enum as trace_fsm.pml / trace.c */
#define DISABLED     0
#define INSTALLING   1
#define ARMED        2
#define CLAIMED      3
#define RESTORING    4
#define COMPLETE     5
#define DISARMING    6
#define FAILED       7

int trace_state = DISABLED;
bool break_in_text = false;
bool module_loaded = true;

/*
 * Nondeterministic I/O failure flag. Models the case where the
 * physical write to kernel text (insn_write) fails — e.g., due to
 * page protection, bus error, or cache incoherence on the target
 * platform. When true, ALL insn_write attempts in this run fail.
 */
bool insn_write_fails = false;

/*
 * trace_init: module loads, installs BREAK at trace address.
 *
 * Models trace.c:trace_init() — writes BREAK into kernel text
 * via insn_write(), transitions DISABLED -> INSTALLING -> ARMED.
 */
proctype trace_init()
{
    assert(trace_state == DISABLED);

    trace_state = INSTALLING;
    break_in_text = true;
    trace_state = ARMED
}

/*
 * cpu_trap: a CPU hits the BREAK instruction.
 *
 * Models the trap handler path in trap_hook.c for trace mode:
 * ARMED -> CLAIMED -> capture -> DISARMING. The trap redirects
 * through the displaced-instruction trampoline and returns.
 * The BREAK instruction remains in text until the restore kthread
 * overwrites it.
 */
proctype cpu_trap()
{
    /* Wait for ARMED — BREAK is live */
    (trace_state == ARMED);

    atomic {
        if
        :: trace_state == ARMED ->
            trace_state = CLAIMED
        :: else -> assert(false)
        fi
    };

    /* Capture registers, set up trampoline redirect */
    trace_state = DISARMING
}

/*
 * restore_kthread: background thread that restores the original
 * instruction over the BREAK.
 *
 * Models trace.c restore_kthread_fn(): polls for DISARMING,
 * transitions to RESTORING, calls insn_write() to restore the
 * original instruction. On write failure, goes to FAILED.
 *
 * The nondeterministic insn_write_fails flag controls whether the
 * restore succeeds or fails.
 */
proctype restore_kthread()
{
    /* Wait for DISARMING — restore is requested */
    (trace_state == DISARMING);

    trace_state = RESTORING;

    if
    :: !insn_write_fails ->
        /* insn_write succeeds — instruction restored */
        break_in_text = false;
        trace_state = COMPLETE
    :: insn_write_fails ->
        /*
         * insn_write fails. BREAK remains in text.
         * trace.c sets state = TRACE_FAILED and logs a warning.
         */
        trace_state = FAILED
    fi
}

/*
 * trace_cleanup: called from module_exit (gdb_stub.c).
 *
 * Models trace.c:trace_cleanup() lines 613-645:
 *
 *   - Spins until state is not ARMED/CLAIMED/RESTORING/DISARMING/INSTALLING
 *   - If COMPLETE: flushes caches (instruction already restored)
 *   - If FAILED: tries insn_write() one more time (line 637)
 *     - If that succeeds: sets COMPLETE
 *     - If that ALSO fails: does nothing — function is void
 *   - Stops the restore kthread
 *   - Returns void — no error propagation to rmmod
 *
 * This is the core of the bug: on double write failure, cleanup
 * silently succeeds while BREAK persists.
 */
inline trace_cleanup()
{
    int state;

    /* Spin loop from trace.c:613-628 — wait for terminal state */
    do
    :: true ->
        state = trace_state;
        if
        :: state == ARMED || state == CLAIMED ||
           state == RESTORING || state == INSTALLING ||
           state == DISARMING ->
            /* msleep(1) — keep waiting */
            skip
        :: else ->
            /* State is DISABLED, COMPLETE, or FAILED — exit loop */
            break
        fi
    od;

    /* trace.c:630-633 — if COMPLETE, flush caches */
    if
    :: trace_state == COMPLETE ->
        /* flush_insn + flush_deferred_insns — no-op for model,
         * instruction was already restored by kthread */
        skip
    :: else -> skip
    fi;

    /* trace.c:636-640 — if FAILED, try manual restore */
    if
    :: trace_state == FAILED ->
        if
        :: !insn_write_fails ->
            /* Manual insn_write succeeds — restore done */
            break_in_text = false;
            trace_state = COMPLETE
        :: insn_write_fails ->
            /*
             * BUG: insn_write fails AGAIN.
             * ret is nonzero, the if(!ret) at line 638 is false.
             * trace_state stays FAILED. break_in_text stays true.
             * Function continues to kthread_stop and returns void.
             * No error is propagated. rmmod succeeds.
             */
            skip
        fi
    :: else -> skip
    fi;

    /* trace.c:641-644 — kthread_stop, then implicit return void */
    /* Function returns. Module exit continues. */
}

/*
 * module_unload: models the rmmod path after trace_cleanup returns.
 *
 * trace_cleanup is void — the caller has no way to know the BREAK
 * is still live. Module reference count hits zero, kernel frees
 * the module's text/data/handlers.
 */
proctype module_unload()
{
    /* trace_cleanup is called inline from module_exit */
    trace_cleanup();

    /*
     * Module is gone. If break_in_text is still true, any CPU
     * executing that address will take a BREAK exception with
     * no handler registered — instant kernel crash.
     */
    module_loaded = false;

    /* THE PROPERTY: this must never happen */
    assert(!(break_in_text && !module_loaded))
}

init
{
    /* Choose nondeterministically whether insn_write will fail.
     * Spin explores both paths; the FAILED path triggers the bug. */
    if
    :: insn_write_fails = true
    :: insn_write_fails = false
    fi;

    module_loaded = true;

    run trace_init();
    /* Wait for init to complete before proceeding */
    (trace_state == ARMED);

    /* CPU hits the tracepoint */
    run cpu_trap();

    /* Restore kthread tries to fix up */
    run restore_kthread();

    /* Wait for restore kthread to reach a terminal state */
    (trace_state == COMPLETE || trace_state == FAILED);

    /* Module unload — calls trace_cleanup internally */
    run module_unload()
}
