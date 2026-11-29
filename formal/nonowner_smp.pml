/*
 * Spin model: non-owner SMP trap on a registered breakpoint.
 *
 * Verifies that a non-owner CPU hitting a registered BP always returns 1
 * (re-execute), never falls through to the kernel handler (return 0).
 *
 * The fix: unconditionally return 1 when bp_is_registered(addr), regardless
 * of wait_for_suspended_breakpoint() result.
 *
 * Run:  spin -a nonowner_smp.pml && gcc -DMEMLIM=4096 -DSAFETY -O2 -w -o pan pan.c && ./pan -m10000000
 */

int trap_owner = -1;
bool bp_registered = true;
bool bp_installed = true;
bool stopped = false;
bool resumed = false;
bool fell_through = false;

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
 * Owner CPU (id=0): claims trap, suspends BP, parks, resumes, releases.
 */
proctype owner_cpu()
{
    int claimed;
    trap_try_claim(0, claimed);
    if
    :: !claimed -> goto done
    :: claimed -> skip
    fi;

    bp_installed = false;
    stopped = true;

    /* Wait for GDB resume */
    (resumed);
    resumed = false;

    bp_installed = true;
    stopped = false;
    trap_release();
done:
    skip
}

/*
 * GDB thread: signals resume when owner is parked.
 */
proctype gdb_thread()
{
    if
    :: stopped -> resumed = true
    :: timeout -> skip
    fi
}

/*
 * Non-owner CPU (id=1): hits BREAK at same BP address.
 * Fixed code: always return 1 for registered BPs.
 */
proctype nonowner_cpu()
{
    int claimed;
    trap_try_claim(1, claimed);

    if
    :: !claimed ->
        if
        :: bp_registered ->
            /* FIXED: always return 1 for registered BPs */
            do
            :: bp_installed && trap_owner != -1 -> skip
            :: !bp_installed -> break
            :: trap_owner == -1 -> break
            od
        :: else ->
            fell_through = true
        fi
    :: claimed ->
        /* Won the claim — this CPU is now the owner, not the non-owner case */
        trap_release()
    fi
}

init
{
    atomic {
        run owner_cpu();
        run gdb_thread();
        run nonowner_cpu()
    };

    timeout;

    assert(!fell_through)
}
