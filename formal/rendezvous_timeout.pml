/*
 * Spin/Promela model: rendezvous timeout detection.
 *
 * Models the fix: selftest_wait_for_cpu_mask() returns success/failure,
 * and callers only clear the epoch on success. A missing CPU causes
 * a timeout, and the epoch remains set so the test harness can detect it.
 *
 * The bounded spin in real code (10M iterations) is long enough that any
 * present CPU will have set its bit.  We model this as: present CPUs
 * arrive non-deterministically before the coordinator checks, then the
 * coordinator evaluates the mask.  If the mask matches, success; if not
 * (some CPU was missing), the coordinator times out.
 *
 * Without WITHOUT_FIX: PASS — epoch cleared iff all CPUs arrived.
 * With -DWITHOUT_FIX=1: FAIL — epoch cleared even when CPU missing.
 */

#define N_CPUS 4

byte hit_cpus = 0;
byte cpu_mask = 0;
byte epoch = 1;
bool epoch_cleared = false;
bool any_missing = false;

/* Each CPU is either present (arrives at rendezvous) or missing. */
bool cpu_present[N_CPUS];

/*
 * Worker: a present CPU sets its bit in hit_cpus.
 * A missing CPU does nothing (never reaches the trap).
 */
proctype cpu_worker(byte id)
{
    if
    :: cpu_present[id] ->
        d_step { hit_cpus = hit_cpus | (1 << id) }
    :: !cpu_present[id] ->
        skip
    fi
}

/*
 * The rendezvous coordinator: checks whether all bits in
 * cpu_mask are present in hit_cpus.  Uses Spin's timeout to model
 * the bounded wait: if no progress can be made (missing CPU will
 * never arrive), the system deadlocks and timeout fires.
 *
 * With WITHOUT_FIX: old broken code clears epoch unconditionally.
 * Without: fixed code only clears on success.
 */
proctype coordinator()
{
    /* Block until either all CPUs arrive or Spin detects no progress. */
    if
    :: (hit_cpus & cpu_mask) == cpu_mask ->
        /* All arrived — success */
        epoch_cleared = true;
        epoch = 0
    :: timeout ->
#ifdef WITHOUT_FIX
        /* BUG: old code cleared epoch even on timeout */
        epoch_cleared = true;
        epoch = 0
#else
        /* FIXED: timeout detected, do NOT clear epoch */
        skip
#endif
    fi
}

init
{
    byte i;

    /* Build cpu_mask for all N_CPUS */
    d_step {
        i = 0;
        do
        :: i < N_CPUS ->
            cpu_mask = cpu_mask | (1 << i);
            i++
        :: i >= N_CPUS -> break
        od
    };

    /* Non-deterministically choose which CPUs are present.
     * Cover: all present, exactly one missing (4 patterns),
     * and two missing (2 patterns).  At least one CPU present. */
    if
    :: cpu_present[0] = true;  cpu_present[1] = true;
       cpu_present[2] = true;  cpu_present[3] = true
    :: cpu_present[0] = true;  cpu_present[1] = true;
       cpu_present[2] = true;  cpu_present[3] = false
    :: cpu_present[0] = true;  cpu_present[1] = true;
       cpu_present[2] = false; cpu_present[3] = true
    :: cpu_present[0] = true;  cpu_present[1] = false;
       cpu_present[2] = true;  cpu_present[3] = true
    :: cpu_present[0] = false; cpu_present[1] = true;
       cpu_present[2] = true;  cpu_present[3] = true
    :: cpu_present[0] = true;  cpu_present[1] = false;
       cpu_present[2] = false; cpu_present[3] = true
    :: cpu_present[0] = false; cpu_present[1] = true;
       cpu_present[2] = true;  cpu_present[3] = false
    fi;

    /* Determine if any CPU is missing */
    d_step {
        i = 0;
        do
        :: i < N_CPUS ->
            if
            :: !cpu_present[i] -> any_missing = true
            :: cpu_present[i] -> skip
            fi;
            i++
        :: i >= N_CPUS -> break
        od
    };

    /* Start workers */
    i = 0;
    do
    :: i < N_CPUS ->
        run cpu_worker(i);
        i++
    :: i >= N_CPUS -> break
    od;

    /* Start coordinator */
    run coordinator();

    /* Wait for all processes to finish */
    timeout;

    /* PROPERTY 1: If all CPUs present, epoch must be cleared */
    assert(any_missing || epoch_cleared);

    /* PROPERTY 2: If any CPU missing, epoch must NOT be cleared */
    assert(!any_missing || !epoch_cleared)
}
