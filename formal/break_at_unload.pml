/*
 * Spin/Promela model: BREAK-at-unload fix verification.
 *
 * Fixed: trace_cleanup() now returns int. When the manual restore
 * fails (insn_write returns error on the retry), cleanup returns
 * nonzero. module_exit checks the return value and refuses to
 * unload — rmmod fails, module stays loaded, BREAK is still
 * claimed by the module's exception handler.
 *
 * Property: assert(!(break_in_text && !module_loaded))
 *   "No BREAK instruction may remain in kernel text after the module
 *    is gone." This assertion now PASSES because the module refuses
 *    to unload when text is still patched.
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
 * FIXED: returns int. 0 = safe to unload, nonzero = BREAK stuck.
 *
 * Models trace.c:trace_cleanup() — now returns -EIO when the
 * manual restore fails, so the caller can refuse module exit.
 */
int cleanup_ret;

inline trace_cleanup()
{
    int state;
    cleanup_ret = 0;

    /* Spin loop — wait for terminal state */
    do
    :: true ->
        state = trace_state;
        if
        :: state == ARMED || state == CLAIMED ||
           state == RESTORING || state == INSTALLING ||
           state == DISARMING ->
            skip
        :: else ->
            break
        fi
    od;

    /* If COMPLETE, flush caches (no-op for model) */
    if
    :: trace_state == COMPLETE -> skip
    :: else -> skip
    fi;

    /* If FAILED, try manual restore */
    if
    :: trace_state == FAILED ->
        if
        :: !insn_write_fails ->
            break_in_text = false;
            trace_state = COMPLETE
        :: insn_write_fails ->
            /* FIXED: return error instead of silently continuing */
            cleanup_ret = 1
        fi
    :: else -> skip
    fi
}

/*
 * module_unload: models the rmmod path.
 *
 * FIXED: checks trace_cleanup return value. If cleanup failed
 * (BREAK still in text), module_exit returns -EIO and the module
 * stays loaded — rmmod fails but the system is safe.
 */
proctype module_unload()
{
    trace_cleanup();

    if
    :: cleanup_ret != 0 ->
        /* FIXED: refuse unload — module stays loaded, BREAK is claimed */
        skip
    :: cleanup_ret == 0 ->
        /* Safe to unload — BREAK was restored */
        module_loaded = false
    fi;

    /* THE PROPERTY: BREAK never outlives the module */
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
