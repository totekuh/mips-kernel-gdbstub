/*
 * Spin/Promela model: shutdown paths with pending emulated step.
 *
 * Models kgdbstub_exception(shutting_down) + gdb_server_stop().
 *
 * Temporal constraint: when step_emulated is true at shutdown time,
 * the trampoline BREAK is installed in kernel text.  The CPU will
 * execute it after gdb_server_stop sets shutting_down=1.  The model
 * enforces this by having trap_handler wait for shutting_down before
 * firing — this matches reality because:
 *   1. gdb_server_stop() sets shutting_down=1
 *   2. gdb_server_stop() calls claim_cleanup_resume -> complete(resume_event)
 *   3. The parked trap handler wakes, resumes the target
 *   4. The target hits the trampoline BREAK
 *   5. kgdbstub_exception runs with shutting_down already true
 *
 * Fixed: shutting_down guard clears step_emulated on trampoline hit.
 * Buggy (WITHOUT_FIX): handler skips the guard, step_emulated stays.
 *
 * Without WITHOUT_FIX: PASS
 * With -DWITHOUT_FIX=1: FAIL — assertion violated
 */

#define ADDR_TRAMPOLINE 1

bool shutting_down = false;
bool step_emulated = false;

bool trampoline_redirected = false;
bool server_done = false;

/*
 * kgdbstub_exception: fires AFTER shutting_down is set.
 * The (shutting_down) guard models the temporal ordering above.
 */
proctype trap_handler(int break_addr)
{
    /* Wait for shutdown — models the fact that the target resumes
     * and hits the trampoline only after gdb_server_stop wakes it. */
    (shutting_down);

#ifdef WITHOUT_FIX
    /* BUG: handler enters normal path, never clears step_emulated.
     * In reality it would try to park (wait_for_completion) while
     * the server is tearing down, deadlocking.  Model: skip. */
    skip
#else
    /* FIXED code: shutting_down early return (trap_hook.c:338-349) */
    if
    :: step_emulated && break_addr == ADDR_TRAMPOLINE ->
        d_step {
            trampoline_redirected = true;
            step_emulated = false
        }
    :: !(step_emulated && break_addr == ADDR_TRAMPOLINE) ->
        /* Chain to original vector */
        skip
    fi
#endif
}

/*
 * gdb_server_stop: sets shutting_down, then polls step_emulated.
 */
proctype server_stop()
{
    int spins = 0;

    shutting_down = true;

    /* while (kgdb.step_emulated) msleep(1);
     * Bounded: trap handler fires within a few scheduling quanta.
     * 16 iterations is generous — in reality the handler fires on
     * the next instruction after resume. */
    do
    :: step_emulated && spins < 16 ->
        spins++;
        skip
    :: !step_emulated -> break
    od;

    assert(!step_emulated);
    server_done = true
}

init
{
    step_emulated = true;

    atomic {
        run server_stop();
        run trap_handler(ADDR_TRAMPOLINE)
    };

    (_nr_pr == 1);

    assert(server_done);
    assert(!step_emulated)
}
