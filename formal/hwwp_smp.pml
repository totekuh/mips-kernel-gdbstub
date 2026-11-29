/*
 * Spin/Promela model: SMP hardware watchpoint disable/rearm bug.
 *
 * Bug: hwwp_disable_all() writes CP0 WatchLo on the LOCAL CPU only.
 * On SMP, other CPUs keep watchpoints armed while the task is parked.
 * A watched load on a non-owner CPU fires, trap_try_claim fails,
 * handler falls through to kernel — Cause.WP never acked.
 *
 * Run:  spin -a hwwp_smp.pml
 *       gcc -DMEMLIM=4096 -DSAFETY -O2 -w -o pan_hwwp pan.c
 *       ./pan_hwwp -m10000000
 *
 * Expected: assertion FAILS — proves the bug.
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
 * Owner CPU: claims trap, disables watch (local only!), parks,
 * resumes, rearms (local only!), releases.
 */
proctype owner_cpu()
{
    int claimed;

    trap_try_claim(0, claimed);
    assert(claimed);

    /* BUG: only disables local CPU's watchpoint */
    watch_armed_0 = false;

    stopped = true;
    owner_parked = true;

    /* Wait for GDB resume */
    resume_requested;
    resume_requested = false;

    /* BUG: only rearms local CPU's watchpoint */
    watch_armed_0 = true;

    stopped = false;
    trap_release()
}

/*
 * Other CPU: waits for owner to park, then checks its watch.
 * watch_armed_1 is still true because hwwp_disable_all was local-only.
 */
proctype other_cpu()
{
    int claimed;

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
