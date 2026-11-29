/*
 * Spin/Promela model: trace DISARMING on UP (FIXED — expect PASS).
 *
 * Bug #2 was: on UP with IRQs masked in the trap handler, a second
 * BREAK hit finding state==DISARMING would spin forever because the
 * restore kthread cannot be scheduled.
 *
 * Fix: treat DISARMING the same as CLAIMED/RESTORING/COMPLETE — count
 * collision, redirect through trampoline, return. The trampoline remains
 * valid (the displaced instruction is written before INSTALLING transitions
 * to ARMED and stays valid through DISARMING).
 *
 * This model verifies the fix: a second trap hitting DISARMING redirects
 * instead of spinning, so no deadlock.
 */

#define DISABLED     0
#define INSTALLING   1
#define ARMED        2
#define CLAIMED      3
#define RESTORING    4
#define COMPLETE     5
#define DISARMING    6
#define FAILED       7

int trace_state = DISABLED;
int hit_count = 0;
bool break_in_text = false;
bool cpu_in_trap = false;

proctype trace_init_thread()
{
    (trace_state == DISABLED);
    trace_state = INSTALLING;
    hit_count = 0;
    break_in_text = true;
    trace_state = ARMED
}

/*
 * Restore kthread: polls for DISARMING. On UP, can only run when
 * cpu_in_trap is false (models cooperative scheduling on single CPU
 * with IRQs masked in trap context).
 */
proctype restore_kthread()
{
    do
    :: true ->
        /* Must wait for CPU to leave trap before we can run */
        (!cpu_in_trap);

        if
        :: trace_state == DISARMING ->
            atomic {
                if
                :: trace_state == DISARMING ->
                    trace_state = RESTORING
                :: else -> skip
                fi
            };
            break_in_text = false;
            trace_state = COMPLETE;
            break
        :: trace_state == COMPLETE || trace_state == DISABLED ->
            break
        :: else -> skip
        fi
    od
}

/*
 * Models what happens when the CPU executes the address where the BREAK
 * instruction is still planted. On UP:
 *
 * 1. First hit: ARMED state, captures, transitions to DISARMING, redirects
 *    through trampoline, returns to addr+4. Original BREAK still in text.
 *
 * 2. Second hit: if the code path loops back to trace_addr (common for hot
 *    paths like WiFi RX), the CPU re-executes the BREAK. Trap re-enters.
 *    State is DISARMING. The trap handler spins with cpu_relax().
 *    On UP with IRQs masked, this is a hard hang.
 */
proctype trace_scenario()
{
    int state;

    /* === First trap: ARMED -> capture -> DISARMING -> redirect === */
    cpu_in_trap = true;

    state = trace_state;
    assert(state == ARMED);

    hit_count = hit_count + 1;
    trace_state = DISARMING;

    /* Redirect through trampoline — returns from trap */
    cpu_in_trap = false;

    /*
     * Now we're between traps. The redirect sent us to the trampoline,
     * which executes the displaced instruction and jumps to addr+4.
     * The restore kthread MIGHT run here (brief window).
     * But if the hot path loops back to trace_addr quickly...
     */

    /* Non-deterministic: does the restore kthread get to run? */
    if
    :: break_in_text ->
        /*
         * BREAK still in text. Hot path looped back to trace_addr.
         * === Second trap: re-enters, finds DISARMING ===
         */
        cpu_in_trap = true;

        state = trace_state;

        if
        :: state == DISARMING ->
            /*
             * FIX: redirect through trampoline instead of spinning.
             * No deadlock — we return immediately.
             */
            skip
        :: state == RESTORING || state == COMPLETE ->
            /* Restore kthread managed to run in the window — lucky */
            skip
        :: else -> skip
        fi;

        cpu_in_trap = false
    :: !break_in_text ->
        /* Restore kthread ran, instruction restored, no re-trap */
        skip
    fi
}

init
{
    run trace_init_thread();
    (trace_state == ARMED);
    run restore_kthread();
    run trace_scenario()
}
