/*
 * Spin/Promela model: allow_atomic auto-continue and spin-wait park paths.
 *
 * Models the kgdbstub_exception decision tree from trap_hook.c lines 435-563
 * for all four combinations of (allow_atomic, in_atomic):
 *
 *   allow_atomic=0, in_atomic=1 → auto-continue, never park
 *   allow_atomic=1, in_atomic=1 → spin-wait park, never schedule()
 *   allow_atomic=0, in_atomic=0 → normal park, schedule() is safe
 *   allow_atomic=1, in_atomic=0 → normal park, schedule() is safe
 *
 * Safety properties (asserts):
 *   P1: schedule() is never called from atomic context
 *   P2: auto-continue path never reaches parked state
 *   P3: the trap handler always terminates (no deadlock — pan verifies)
 *
 * Run:  spin -a allow_atomic_paths.pml
 *       gcc -DMEMLIM=4096 -DSAFETY -O2 -o pan pan.c
 *       ./pan -m10000000
 */

bool allow_atomic;
bool in_atomic;

bool stopped = false;
bool schedule_called = false;
bool spinning = false;
bool auto_continued = false;
bool trap_returned = false;

bool resume_event = false;
bool timeout_fired = false;

proctype trap_handler()
{
    /*
     * trap_hook.c line 435:
     *   if (in_atomic() && !allow_atomic) { auto-continue }
     */
#ifndef WITHOUT_FIX
    if
    :: (in_atomic && !allow_atomic) ->
        auto_continued = true;
        /* P2: auto-continue path must never have set stopped */
        assert(!stopped);
        trap_returned = true;
        goto done
    :: else ->
        skip
    fi;
#endif

    /*
     * Park path: prepare to wait for GDB resume.
     * trap_hook.c lines 458-476: set stopped=1, complete(stop_event).
     */
    stopped = true;

    /*
     * trap_hook.c lines 477-518: choose wait strategy.
     * FIX: in_atomic → bounded spin-wait, else → schedule-based wait.
     * BUGGY: both guards removed — always call schedule-based wait.
     */
#ifndef WITHOUT_FIX
    if
    :: in_atomic ->
        spinning = true;
        do
        :: resume_event ->
            spinning = false;
            break
        :: timeout_fired ->
            spinning = false;
            break
        :: else ->
            skip
        od
    :: !in_atomic ->
        schedule_called = true;
        do
        :: resume_event -> break
        :: timeout_fired -> break
        od
    fi;
#else
    /* BUGGY: no spin-wait guard — always call schedule-based wait */
    schedule_called = true;
    do
    :: resume_event -> break
    :: timeout_fired -> break
    od;
#endif

    /*
     * P1: schedule() must never happen from atomic context.
     * With the fix this is unreachable: in_atomic takes the spin path.
     * WITHOUT_FIX: in_atomic falls through to schedule → assert fires.
     */
    assert(!(in_atomic && schedule_called));

    stopped = false;
    trap_returned = true;

done:
    skip
}

/*
 * GDB server or timeout: nondeterministically signals resume or timeout.
 * Models handle_resume(c/s) completing resume_event, or stop_timeout
 * firing after the deadline.
 */
proctype gdb_or_timeout()
{
    /* Wait until the handler is actually waiting or has auto-continued */
    (stopped || auto_continued);
    if
    :: !auto_continued ->
        if
        :: true -> resume_event = true
        :: true -> timeout_fired = true
        fi
    :: else ->
        skip
    fi
}

init
{
    /*
     * Nondeterministic choice: explore all four (allow_atomic, in_atomic)
     * combinations in a single verification run.
     */
    if
    :: allow_atomic = false; in_atomic = true
    :: allow_atomic = true;  in_atomic = true
    :: allow_atomic = false; in_atomic = false
    :: allow_atomic = true;  in_atomic = false
    fi;

    run trap_handler();
    run gdb_or_timeout()
}
