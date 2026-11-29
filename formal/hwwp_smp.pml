/*
 * Spin/Promela model: SMP hardware watchpoint disable/rearm (FIXED).
 *
 * Fixed: hwwp_disable_all() now fans out via on_each_cpu(), clearing
 * WatchLo on ALL CPUs — not just the local one.  hwwp_rearm_all()
 * likewise rearms all CPUs.  A non-owner CPU that checks its watch
 * state while the task is parked sees watch_armed == false and does
 * not fire a spurious trap.
 *
 * d_step blocks model on_each_cpu(..., 1): the synchronous IPI
 * completes on every CPU before the caller proceeds.
 *
 * Run:  spin -a hwwp_smp.pml
 *       gcc -DMEMLIM=4096 -DSAFETY -O2 -w -o pan_hwwp pan.c
 *       ./pan_hwwp -m10000000
 *
 * Expected: assertion PASSES — bug is fixed.
 */

int trap_owner = -1;

/* Per-CPU watch armed state — individual vars for Spin compat */
bool watch_armed_0;
bool watch_armed_1;

bool stopped = false;
bool resume_requested = false;
bool fell_through_with_watch = false;
bool owner_parked = false;

inline trap_try_claim(cpu_id, result)
{
    d_step {
        if
        :: trap_owner == -1 ->
            trap_owner = cpu_id;
            result = 1
        :: else ->
            result = 0
        fi
    }
}

inline trap_release()
{
    trap_owner = -1
}

/*
 * Owner CPU: claims trap, disables watch (all CPUs via on_each_cpu),
 * parks, resumes, rearms (all CPUs), releases.
 *
 * d_step blocks model on_each_cpu(..., 1) — the synchronous IPI
 * completes on every CPU before the caller proceeds.
 *
 * owner_parked is set when parking and cleared before rearming,
 * so the parked window is exactly the interval where watches must
 * be disabled on all CPUs.
 */
proctype owner_cpu()
{
    int claimed;

    trap_try_claim(0, claimed);
    assert(claimed);

    /* FIXED: on_each_cpu disables ALL CPUs' watchpoints (synchronous) */
    d_step {
        watch_armed_0 = false;
        watch_armed_1 = false;
    }

    stopped = true;
    owner_parked = true;

    /* Wait for GDB resume */
    resume_requested;
    resume_requested = false;

    /* Close the parked window before rearming */
    owner_parked = false;

    /* FIXED: on_each_cpu rearms ALL CPUs' watchpoints (synchronous) */
    d_step {
        watch_armed_0 = true;
        watch_armed_1 = true;
    }

    stopped = false;
    trap_release()
}

/*
 * Other CPU: a watch exception fires while the owner is parked.
 *
 * atomic{} with the owner_parked guard: the check runs only during
 * the parked window (owner_parked is cleared before rearm).
 *
 * With the fix, watch_armed_1 is false during this window and the
 * exception never fires.  Without the fix (local-only disable),
 * watch_armed_1 would still be true and the assertion would fail.
 *
 * endcheck: marks a valid end state — if the parked window closes
 * before the scheduler picks this process, it stays blocked here.
 */
proctype other_cpu()
{
    int claimed;

endcheck:
    atomic {
        owner_parked;

        if
        :: watch_armed_1 ->
            /* Watch fires on this CPU */
            trap_try_claim(1, claimed);

            if
            :: !claimed ->
                /* Non-owner watch trap: falls through to kernel */
                fell_through_with_watch = true;
                assert(!fell_through_with_watch)
            :: claimed ->
                skip
            fi
        :: !watch_armed_1 ->
            skip
        fi
    }
}

proctype gdb_thread()
{
    stopped && !resume_requested;
    resume_requested = true
}

init
{
    /* All CPUs start with watch armed (hwwp_set fans out via on_each_cpu) */
    watch_armed_0 = true;
    watch_armed_1 = true;

    run gdb_thread();
    run owner_cpu();
    run other_cpu()
}
