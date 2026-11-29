/*
 * Spin/Promela model: SMP non-owner Break exception during active step.
 *
 * Models the non-owner decision tree from trap_hook.c lines 354-371.
 * Owner CPU holds the trap and is stepping. Non-owner CPU hits a Break
 * at the temp step breakpoint address and must handle it safely.
 *
 * With wait_for_finished_step: non-owner spins until step clears, then
 * returns 1 (re-execute the restored instruction). OR if the owner
 * finishes first, the non-owner safely chains (instruction restored).
 *
 * Without wait_for_finished_step: non-owner may chain while the BREAK
 * instruction is still live in memory — the kernel's default Break
 * handler receives our debugger BREAK and panics.
 *
 * Safety property: if non-owner chains, the temp BREAK is not live.
 *
 * Run:  spin -a smp_nonowner_step.pml
 *       gcc -DMEMLIM=4096 -DSAFETY -O2 -w -o pan pan.c
 *       ./pan -m10000000
 */

#define ADDR_STEP  1
#define ADDR_NONE  0

/* Shared state */
int  trap_owner = 0;        /* CPU 0 owns from the start */
bool step_active = true;
int  step_addr = ADDR_STEP;
bool step_insn_live = true; /* temp BREAK instruction is in memory */
bool stopped = true;
bool resumed = false;

/* Verification flags */
bool nonowner_handled = false;
bool nonowner_chained = false;

inline wait_for_finished_step(addr, result)
{
    do
    :: step_active && step_addr == addr && trap_owner != -1 ->
        skip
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

/*
 * Owner CPU: already holds trap with step active.
 * Waits for GDB resume, finishes step, releases.
 */
proctype owner_cpu()
{
    (resumed);
    resumed = false;

    /* finish_temp_break: restore instruction, clear step */
    step_insn_live = false;
    d_step {
        step_active = false;
        step_addr = ADDR_NONE
    };

    stopped = false;
    d_step { trap_owner = -1 }
}

proctype gdb_thread()
{
    (stopped);
    resumed = true
}

/*
 * Non-owner CPU: hits Break at ADDR_STEP.
 * trap_try_claim fails because owner holds the trap.
 * Models the !claimed branch of trap_hook.c lines 354-371.
 *
 * The non-owner runs concurrently with the owner — it may see
 * step_active=true (owner still stepping) or step_active=false
 * (owner already finished). Both are valid interleavings.
 */
proctype nonowner_cpu()
{
    int wait_result;

#ifndef WITHOUT_FIX
    /* Check 1: step_active && addr == step_addr */
    if
    :: step_active && step_addr == ADDR_STEP ->
        wait_for_finished_step(ADDR_STEP, wait_result);
        if
        :: wait_result ->
            nonowner_handled = true;
            goto done
        :: !wait_result ->
            skip
        fi
    :: else ->
        skip
    fi;
#endif

    /* Check 2: bp_is_registered — temp step BP is NOT registered */

    /* Check 3: re-check step after potential wait */
#ifndef WITHOUT_FIX
    if
    :: step_active && step_addr == ADDR_STEP ->
        nonowner_handled = true;
        goto done
    :: else ->
        skip
    fi;
#endif

    /* Check 4: claim_interrupt — not at interrupt addr */

    /* Check 5: fall through — chain to original vector */
    nonowner_chained = true;

    /* Safety check inline: if we chain, BREAK must not be live */
    assert(!step_insn_live);
done:
    skip
}

init
{
    atomic {
        run owner_cpu();
        run gdb_thread();
        run nonowner_cpu()
    };

    timeout;

    /* Both processes must have terminated */
    assert(nonowner_handled || nonowner_chained);
    assert(!nonowner_handled || !nonowner_chained);

    /*
     * Safety: if non-owner chains, the BREAK must be restored.
     * With the fix: non-owner either waits (handled) or only chains
     * after the owner restored the instruction (step_insn_live=false).
     * Without the fix: non-owner can chain while BREAK is still live.
     */
    assert(!nonowner_chained || !step_insn_live)
}
