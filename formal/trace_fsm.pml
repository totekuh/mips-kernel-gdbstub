/*
 * Spin/Promela model of the trace state machine.
 * Models trace.c state transitions with N CPUs + restore kthread.
 *
 * Run:  spin -a trace_fsm.pml
 *       gcc -DMEMLIM=4096 -O2 -o pan pan.c
 *       ./pan -a -m10000000
 *
 * For UP deadlock proof: change N_CPUS to 1 and UP to 1.
 */

#define N_CPUS       4
#define UP           0
#define TRACE_LIMIT  2

/* Trace states (matching enum trace_state in trace.c) */
#define DISABLED     0
#define INSTALLING   1
#define ARMED        2
#define CLAIMED      3
#define RESTORING    4
#define COMPLETE     5
#define DISARMING    6
#define FAILED       7

/* Shared state */
int trace_state = DISABLED;
int hit_count = 0;
bool break_in_text = false;
bool restore_thread_running = false;
bool cleanup_requested = false;

/* Collision tracking */
int collisions = 0;

/* Per-CPU tracking */
bool cpu_spinning[N_CPUS];
bool cpu_redirected[N_CPUS];

/*
 * trace_init: DISABLED -> INSTALLING -> ARMED
 * Models trace.c lines 501-585
 */
proctype trace_init_thread()
{
    /* Only arm if disabled */
    (trace_state == DISABLED);

    atomic {
        trace_state = INSTALLING;
        hit_count = 0;
        collisions = 0
    };

    /* insn_write: plant BREAK in text */
    break_in_text = true;

    /* smp_wmb + publish */
    trace_state = ARMED
}

/*
 * trace_restore_worker: polls for DISARMING, transitions to RESTORING,
 * then COMPLETE or FAILED.
 * Models trace.c lines 191-216
 */
proctype restore_kthread()
{
    int old_state;
    bool insn_write_ok;

    restore_thread_running = true;

    do
    :: trace_state == DISARMING ->
        /* CAS: DISARMING -> RESTORING */
        atomic {
            if
            :: trace_state == DISARMING ->
                trace_state = RESTORING
            :: else -> skip; goto poll
            fi
        };

        /* Simulate configurable restore delay (100ms default) */
        skip;

        /* insn_write: restore original instruction */
        if
        :: true ->
            /* Success */
            break_in_text = false;
            insn_write_ok = true
        :: true ->
            /* Failure (rare) */
            insn_write_ok = false
        fi;

        /* Publish result */
        if
        :: insn_write_ok  -> trace_state = COMPLETE
        :: !insn_write_ok -> trace_state = FAILED
        fi

poll:
        skip

    :: cleanup_requested && trace_state != DISARMING &&
       trace_state != RESTORING ->
        break

    :: else ->
        /* msleep(1) poll */
        skip
    od;

    restore_thread_running = false
}

/*
 * trace_handle_break: CPU hits BREAK at trace_addr.
 * Models trace.c lines 441-499
 */
proctype cpu_trap(int id)
{
    int state;
    int observed;

    cpu_spinning[id] = false;
    cpu_redirected[id] = false;

    /* for(;;) switch on trace_state */
    do
    :: true ->
        state = trace_state;

        if
        :: state == ARMED ->
            /* Multi-hit path (trace_limit > 1) */
            /* trace_reserve_hit: CAS increment */
            atomic {
                observed = hit_count;
                if
                :: observed < TRACE_LIMIT || TRACE_LIMIT == 0 ->
                    hit_count = observed + 1
                :: else ->
                    /* Limit already reached, another CPU got it */
                    goto redirect_collision
                fi
            };

            /* Check if we reached the limit */
            if
            :: TRACE_LIMIT > 0 && hit_count >= TRACE_LIMIT ->
                /* CAS: ARMED -> DISARMING */
                atomic {
                    if
                    :: trace_state == ARMED ->
                        trace_state = DISARMING
                    :: else -> skip
                    fi
                }
            :: else -> skip
            fi;

            /* Redirect through trampoline */
            cpu_redirected[id] = true;
            break

        :: state == INSTALLING || state == DISARMING ->
            /* SPIN: cpu_relax(); continue */
            cpu_spinning[id] = true;
#if UP
            /* On UP, this is a deadlock:
             * the restore kthread cannot run while we spin here
             * with IRQs masked in the trap handler */
            assert(state != DISARMING);
#endif
            skip;
            cpu_spinning[id] = false

        :: state == CLAIMED || state == RESTORING || state == COMPLETE ->
redirect_collision:
            /* Collision: increment counter, redirect */
            collisions++;
            cpu_redirected[id] = true;
            break

        :: state == FAILED || state == DISABLED ->
            /* Return 1 but no redirect */
            break

        fi
    od
}

/*
 * trace_cleanup: drain state machine to terminal state.
 * Models trace.c lines 602-645
 */
proctype trace_cleanup_thread()
{
    int state;

    cleanup_requested = true;

    do
    :: true ->
        state = trace_state;

        if
        :: state == ARMED ->
            /* CAS: ARMED -> DISARMING */
            atomic {
                if
                :: trace_state == ARMED ->
                    trace_state = DISARMING
                :: else -> skip
                fi
            }

        :: state == CLAIMED || state == RESTORING ||
           state == INSTALLING || state == DISARMING ->
            /* Spin-wait with msleep(1) */
            skip

        :: state == DISABLED || state == COMPLETE || state == FAILED ->
            /* Terminal state reached */
            break
        fi
    od;

    /* Post-cleanup verification */
    if
    :: trace_state == FAILED ->
        /* Last-resort manual restore */
        break_in_text = false;
        trace_state = COMPLETE
    :: else -> skip
    fi;

    /* PROPERTY: no BREAK left in text after cleanup */
    assert(!break_in_text || trace_state == FAILED)
}

init
{
    int i;

    /* Initialize CPU tracking */
    atomic {
        i = 0;
        do
        :: i < N_CPUS ->
            cpu_spinning[i] = false;
            cpu_redirected[i] = false;
            i++
        :: i >= N_CPUS -> break
        od
    };

    /* Start init thread */
    run trace_init_thread();

    /* Wait for ARMED */
    (trace_state == ARMED);

    /* Start restore kthread */
    run restore_kthread();

    /* Start CPU trap handlers */
    i = 0;
    do
    :: i < N_CPUS ->
        run cpu_trap(i);
        i++
    :: i >= N_CPUS -> break
    od;

    /* Let the system run, then cleanup */
    timeout;
    run trace_cleanup_thread();

    /* Wait for everything to settle */
    timeout;

    /* PROPERTY: terminal state reached */
    assert(trace_state == COMPLETE || trace_state == DISABLED);

    /* PROPERTY: no BREAK in text */
    assert(!break_in_text)
}
