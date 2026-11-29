/*
 * Spin/Promela model: selftest_stop parked worker deadlock.
 *
 * Models selftest_workers_stop() calling selftest_release_break_workers()
 * then kthread_stop() on each worker, while workers may be in any phase
 * of their epoch cycle: idle, waiting for release, launched, or running.
 *
 * The worker wait loop checks kthread_should_stop() on every iteration.
 * selftest_workers_stop() first attempts release (sets release=epoch if
 * a pending epoch exists), then sets should_stop. The question is whether
 * a worker parked in the wait loop always exits in bounded time.
 *
 * Property: all workers terminate and cleanup completes (no deadlock).
 * Must PASS.
 */

#define N_WORKERS 2

/* Shared epoch protocol state */
int break_epoch = 0;
int break_release = 0;
int break_ready = 0;

/* Per-worker should_stop flag (set by kthread_stop) */
bool should_stop[N_WORKERS];
bool worker_exited[N_WORKERS];

/* Cleanup completion flag */
bool cleanup_done = false;

/*
 * Worker: models kgdbstub_selftest_thread() break-epoch path.
 *
 * Non-deterministically enters the epoch wait loop or stays idle.
 * In the wait loop, checks both release==epoch and should_stop.
 */
proctype worker(int id)
{
    int my_epoch;
    bool in_wait;

    do
    :: should_stop[id] ->
        break
    :: !should_stop[id] ->
        /* Non-deterministically decide to participate in an epoch */
        if
        :: break_epoch > 0 && break_epoch != 0 ->
            my_epoch = break_epoch;

            /* Set ready bit (like set_bit in C code) */
            d_step { break_ready = break_ready | (1 << id) };

            /* Wait loop: check release match OR should_stop */
            in_wait = true;
            do
            :: in_wait ->
                if
                :: break_release == my_epoch ->
                    in_wait = false
                :: should_stop[id] ->
                    in_wait = false
                :: else ->
                    /* schedule_timeout(1) — yield */
                    skip
                fi
            :: !in_wait ->
                break
            od;

            if
            :: should_stop[id] ->
                break
            :: else ->
                /* Worker launched and runs the selftest point */
                skip
            fi
        :: true ->
            /* Idle iteration — just call selftest_point */
            skip
        fi
    od;

    worker_exited[id] = true
}

/*
 * Cleanup: models selftest_workers_stop().
 *
 * 1. selftest_release_break_workers: if epoch pending, set release=epoch
 * 2. kthread_stop each worker: set should_stop, wait for exit
 */
proctype cleanup()
{
    int i;

    /* Step 1: selftest_release_break_workers() */
    /* "if epoch && release != epoch" then publish release */
    if
    :: break_epoch > 0 && break_release != break_epoch ->
        break_release = break_epoch
    :: else ->
        skip
    fi;

    /* Step 2: kthread_stop() for each worker */
    i = 0;
    do
    :: i < N_WORKERS ->
        should_stop[i] = true;
        /* kthread_stop waits for thread to exit */
        (worker_exited[i] == true);
        i++
    :: i >= N_WORKERS ->
        break
    od;

    cleanup_done = true;
    assert(worker_exited[0] && worker_exited[1])
}

init
{
    int i;

    /* Initialize */
    i = 0;
    do
    :: i < N_WORKERS ->
        should_stop[i] = false;
        worker_exited[i] = false;
        i++
    :: i >= N_WORKERS ->
        break
    od;

    /*
     * Non-deterministic epoch state: cleanup can happen at any point
     * in the epoch lifecycle:
     *   0 = no epoch active (workers idle)
     *   1 = epoch started, release not yet published
     *   2 = epoch started AND already released (workers may have proceeded)
     */
    if
    :: break_epoch = 0; break_release = 0
    :: break_epoch = 1; break_release = 0
    :: break_epoch = 1; break_release = 1
    fi;

    /* Start workers */
    i = 0;
    do
    :: i < N_WORKERS ->
        run worker(i);
        i++
    :: i >= N_WORKERS ->
        break
    od;

    /* Let workers run non-deterministically before cleanup starts */
    skip;

    /* Start cleanup */
    run cleanup();

    /* Wait for everything to finish — timeout detects deadlock */
    (cleanup_done == true);
    assert(cleanup_done);
    assert(worker_exited[0]);
    assert(worker_exited[1])
}
