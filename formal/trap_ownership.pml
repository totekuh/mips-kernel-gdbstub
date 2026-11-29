/*
 * Spin/Promela model of the SMP trap ownership protocol.
 * Models kgdbstub_exception() decision tree from trap_hook.c.
 *
 * Run:  spin -a trap_ownership.pml
 *       gcc -DMEMLIM=4096 -O2 -o pan pan.c
 *       ./pan -a -m10000000
 */

#define N_CPUS      4
#define ADDR_BP     1
#define ADDR_STEP   2
#define ADDR_NONE   0

/* Shared state */
int trap_owner = -1;

/* Breakpoint table state */
bool bp_registered = true;
bool bp_installed = true;

/* Step state (setup_step / finish_temp_break) */
bool step_active = false;
int  step_addr = ADDR_NONE;
bool step_fields_valid = false;

/* Owner parked state */
bool stopped = false;
bool resume_requested = false;

/* Counters for verification */
int falls_through_count = 0;

/* Result tracking per CPU */
bool cpu_handled[N_CPUS];
bool cpu_fell_through[N_CPUS];

/* trap_try_claim: atomic_cmpxchg(&trap_owner, -1, cpu_id) */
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

/* trap_release: smp_wmb(); atomic_set(&trap_owner, -1) */
inline trap_release()
{
    d_step {
        trap_owner = -1
    }
}

/* Model of wait_for_suspended_breakpoint */
inline wait_for_suspended_bp(result)
{
    do
    :: bp_installed && trap_owner != -1 ->
        skip  /* cpu_relax */
    :: !bp_installed ->
        result = 1;
        break
    :: trap_owner == -1 ->
        if
        :: !bp_installed -> result = 1
        :: bp_installed  -> result = 0
        fi;
        break
    od
}

/* Model of wait_for_finished_step */
inline wait_for_finished_step(addr, result)
{
    do
    :: step_active && step_addr == addr && trap_owner != -1 ->
        skip  /* cpu_relax + smp_rmb modeled by Spin's interleaving */
    :: !step_active || step_addr != addr ->
        result = 1;
        break
    :: trap_owner == -1 ->
        if
        :: !step_active || step_addr != addr -> result = 1
        :: else -> result = 0
        fi;
        break
    od
}

/* setup_step: publish step metadata then step_active=1 */
inline setup_step(addr)
{
    d_step {
        step_addr = addr;
        step_fields_valid = true
    };
    /* smp_wmb() is modeled by the interleaving between d_step blocks */
    step_active = true
}

/* finish_temp_break: restore instruction, unpublish step */
inline finish_temp_break()
{
    d_step {
        step_active = false;
        step_fields_valid = false;
        step_addr = ADDR_NONE
    }
}

/* bp_suspend: temporarily remove BREAK from text */
inline bp_suspend()
{
    bp_installed = false
}

/* bp_resume_all: reinstall all BREAKs */
inline bp_resume_all()
{
    bp_installed = true
}

/*
 * CPU process: models a CPU hitting a BREAK at ADDR_BP.
 * This is the main kgdbstub_exception() decision tree.
 */
proctype cpu(int id)
{
    int claimed;
    int wait_result;

    /* Try to claim trap ownership */
    trap_try_claim(id, claimed);

    if
    :: !claimed ->
        /* NON-OWNER PATH */

        /* Check step collision */
        if
        :: step_active && step_addr == ADDR_BP ->
            wait_for_finished_step(ADDR_BP, wait_result);
            if
            :: wait_result -> cpu_handled[id] = true  /* return 1 */
            :: !wait_result -> goto check_bp_collision
            fi
        :: else -> goto check_bp_collision
        fi;
        goto done;

check_bp_collision:
        /* Check registered BP collision */
        if
        :: bp_registered ->
            wait_for_suspended_bp(wait_result);
            if
            :: wait_result -> cpu_handled[id] = true  /* return 1 */
            :: !wait_result ->
                /* BUG #4: falls through to kernel! */
                cpu_fell_through[id] = true;
                falls_through_count++;
            fi
        :: !bp_registered ->
            /* Not a registered BP, fall through */
            cpu_fell_through[id] = true;
            falls_through_count++
        fi

    :: claimed ->
        /* OWNER PATH */

        /* Classify: it's a user breakpoint */
        if
        :: bp_registered && bp_installed ->
            bp_suspend();

            /* Park: wait for GDB */
            stopped = true;

            /* Wait for resume */
            do
            :: resume_requested ->
                resume_requested = false;
                break
            :: !resume_requested -> skip
            od;

            /* Resume: optionally setup step */
            if
            :: true ->
                setup_step(ADDR_STEP);
                stopped = false;
                trap_release();
                cpu_handled[id] = true;

                /* Simulate step completion on re-entry */
                finish_temp_break();
                bp_resume_all()
            :: true ->
                /* Direct resume, no step */
                bp_resume_all();
                stopped = false;
                trap_release();
                cpu_handled[id] = true
            fi
        :: else ->
            /* Not our BP */
            trap_release();
            cpu_fell_through[id] = true;
            falls_through_count++
        fi
    fi;

done:
    skip
}

/* GDB thread: signals resume when owner is parked */
proctype gdb_thread()
{
    do
    :: stopped && !resume_requested ->
        resume_requested = true
    :: !stopped -> skip
    :: timeout -> break
    od
}

/* Main init */
init
{
    int i;
    atomic {
        i = 0;
        do
        :: i < N_CPUS ->
            cpu_handled[i] = false;
            cpu_fell_through[i] = false;
            i++
        :: i >= N_CPUS -> break
        od
    };

    run gdb_thread();
    i = 0;
    do
    :: i < N_CPUS ->
        run cpu(i);
        i++
    :: i >= N_CPUS -> break
    od;

    /* Wait for all CPUs to finish */
    timeout;

    /* PROPERTY: no CPU fell through on a registered BP */
    assert(falls_through_count == 0)
}

/*
 * LTL properties (check with: ./pan -a)
 *
 * Property 1: No falls-through when BP is registered
 *   Checked via the assert above.
 *
 * Property 2: Mutual exclusion on trap_owner
 *   Implicit: atomic_cmpxchg guarantees only one CPU wins.
 *
 * Property 3: No deadlock (all CPUs eventually terminate)
 *   Checked by Spin's default deadlock detection.
 */
