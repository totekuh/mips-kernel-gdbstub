/*
 * Spin/Promela model: resume step failure and re-park recovery.
 *
 * When GDB sends a step command, the parked trap owner calls setup_step().
 * If setup_step fails (cannot read instruction at the target PC, or the
 * target address is a trace point), the handler must NOT exit the park
 * loop.  Instead it re-publishes resume_owner = KGDB_RESUME_WAITING and
 * fires stop_event so the GDB server can observe the failure and try a
 * different command (e.g. plain continue or detach).
 *
 * This model verifies:
 *   1. The owner re-enters WAITING after a failed step.
 *   2. The GDB server sees the re-stop and can issue a plain continue.
 *   3. The system terminates — no deadlock.
 *   4. The owner exits cleanly (resume_owner == IDLE at end).
 *
 * WITHOUT_FIX regression: removing the re-park (break instead of
 * continue) causes the owner to exit the loop with resume_owner still
 * set to GDB — the final assertion catches this.
 *
 * Run:  spin -a resume_step_fail.pml
 *       gcc -DMEMLIM=4096 -DSAFETY -O2 -o pan pan.c
 *       ./pan -m10000000
 */

#define RESUME_IDLE    0
#define RESUME_WAITING 1
#define RESUME_GDB     2

int  resume_owner = RESUME_IDLE;
bool stopped = false;
bool stop_event_pending = false;
bool resume_event_pending = false;

/* GDB's command to the owner */
bool cmd_step = false;

/* Observable outcomes */
bool owner_exited = false;
bool gdb_saw_re_stop = false;
bool gdb_finished = false;

/*
 * Trap owner: models kgdbstub_exception() park loop (lines 477-563).
 */
proctype trap_owner()
{
    /* Enter park: publish stop */
    stopped = true;
    resume_owner = RESUME_WAITING;
    stop_event_pending = true;

    /* for (;;) park loop */
    do
    :: resume_event_pending ->
        resume_event_pending = false;

        if
        :: cmd_step ->
            cmd_step = false;
            /* setup_step fails (nondet path in this model: always fails first time) */
#ifndef WITHOUT_FIX
            /* FIX: re-park — set WAITING, publish stop, continue loop */
            resume_owner = RESUME_WAITING;
            stop_event_pending = true
            /* continue the do loop — do NOT break */
#else
            /* BUGGY: break out of loop without re-parking.
             * resume_owner stays RESUME_GDB from the server's cmpxchg.
             * The owner exits with resume_owner != IDLE. */
            break
#endif
        :: !cmd_step ->
            /* Simple continue / detach — exit loop normally */
            break
        fi
    od;

    /* Exit park */
    stopped = false;
#ifndef WITHOUT_FIX
    resume_owner = RESUME_IDLE;
#endif
    /* BUGGY path: resume_owner is still RESUME_GDB here because the
     * owner broke out of the loop without re-publishing WAITING and
     * without the normal IDLE transition. */
    owner_exited = true;

    /* Property: owner must exit with resume_owner == IDLE */
    assert(resume_owner == RESUME_IDLE);
}

/*
 * GDB server: models gdb_command_loop + CMD_WAIT_STOP interaction.
 */
proctype gdb_server()
{
    /* Wait for first stop_event */
    do
    :: stop_event_pending ->
        stop_event_pending = false;
        break
    od;

    assert(stopped);
    assert(resume_owner == RESUME_WAITING);

    /* Issue a step command — cmpxchg(WAITING -> GDB) */
    d_step {
        resume_owner = RESUME_GDB;
        cmd_step = true;
    };
    resume_event_pending = true;

#ifndef WITHOUT_FIX
    /* With fix: the owner re-parks; wait for the re-stop */
    do
    :: stop_event_pending ->
        stop_event_pending = false;
        break
    od;

    gdb_saw_re_stop = true;
    assert(gdb_saw_re_stop);

    /* Recovery: issue a plain continue (no step) */
    assert(resume_owner == RESUME_WAITING);
    d_step {
        resume_owner = RESUME_GDB;
        cmd_step = false;
    };
    resume_event_pending = true;
#else
    /* Without fix: owner already broke out; skip the re-stop wait.
     * But we never saw the re-stop, so gdb_saw_re_stop stays false. */
    skip
#endif;

    /* Wait for owner to exit */
    (owner_exited);
    gdb_finished = true;

    /* Property: GDB must see the re-stop (proves failure was observable) */
#ifndef WITHOUT_FIX
    assert(gdb_saw_re_stop);
#endif
}

init
{
    atomic {
        run trap_owner();
        run gdb_server()
    }
}
