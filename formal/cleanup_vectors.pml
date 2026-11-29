/*
 * Spin/Promela model: cleanup restores vectors while CPUs in handlers.
 *
 * Models the fix: trap_hook_cleanup() waits for trap_owner == -1,
 * then synchronize_sched() ensures no CPU is mid-handler.
 *
 * The synchronize_sched() grace period is modeled by an atomic handler
 * entry count: a CPU increments on entry and decrements on exit.
 * cleanup waits for the count to reach 0 after trap_owner == -1.
 * This models the RCU guarantee that after synchronize_sched returns,
 * every CPU has passed through a quiescent state.
 *
 * Must PASS: no CPU is in the handler when vectors are restored.
 */

#define N_CPUS 4

int trap_owner = -1;
int handler_count = 0;
bool vectors_restored = false;
bool shutting_down = false;

/*
 * CPU: enters handler (increments count), tries to claim, works, releases.
 * The handler_count increment is atomic with the shutting_down check to
 * model that RCU-sched sees a consistent snapshot.
 */
proctype cpu_handler(int id)
{
    bool entered = false;

    /* Atomic: check shutting_down and enter handler together.
     * This models the fact that synchronize_sched() waits for CPUs
     * to complete their current non-preemptible section. */
    atomic {
        if
        :: !shutting_down ->
            handler_count = handler_count + 1;
            entered = true
        :: shutting_down ->
            skip
        fi
    };

    if
    :: entered ->
        /* Try to claim trap */
        d_step {
            if
            :: trap_owner == -1 ->
                trap_owner = id
            :: else -> skip
            fi
        };

        if
        :: trap_owner == id ->
            /* Owner: do work */
            skip;
            /* Release */
            trap_owner = -1
        :: else ->
            /* Non-owner: waited, done */
            skip
        fi;

        /* Exit handler */
        handler_count = handler_count - 1
    :: !entered ->
        skip
    fi
}

/*
 * Cleanup: sets shutting_down, waits for trap_owner == -1, then
 * waits for handler_count == 0 (synchronize_sched), then restores.
 */
proctype cleanup()
{
    shutting_down = true;

    /* Wait for trap owner to release */
    (trap_owner == -1);

    /* synchronize_sched(): wait for all CPUs to leave the handler */
    (handler_count == 0);

    /* Safe to restore vectors */
    vectors_restored = true;

    /* PROPERTY: no CPU is in the handler */
    assert(handler_count == 0)
}

init
{
    int i;

    /* Start CPUs */
    i = 0;
    do
    :: i < N_CPUS ->
        run cpu_handler(i);
        i++
    :: i >= N_CPUS -> break
    od;

    /* Start cleanup */
    run cleanup();

    /* Wait for all to finish */
    timeout;

    /* Final: vectors restored, nobody in handler */
    assert(vectors_restored);
    assert(handler_count == 0)
}
