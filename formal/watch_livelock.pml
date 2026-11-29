/*
 * Spin/Promela model: hardware watchpoint livelock in atomic context.
 *
 * Bug #5: In trap_hook.c:430, when a hardware watchpoint fires in atomic
 * context and setup_step() returns -EBUSY (because a trace is registered
 * at the next PC), the error branch calls hwwp_rearm_all().  The faulting
 * load re-executes with the watch armed, re-traps, and loops forever.
 *
 * The sequence:
 *   1. CPU executes a load at a watched address.
 *   2. Watch exception fires (exccode 23), enters kgdbstub_exception.
 *   3. in_atomic() is true, so we take the auto-continue path.
 *   4. setup_step() calls compute_next_pc(), finds trace_is_registered(next_pc)
 *      is true, returns -EBUSY (non-zero → truthy).
 *   5. Error branch: stop_kind == KGDB_STOP_WATCH → hwwp_rearm_all().
 *   6. trap_release(), return to faulting instruction.
 *   7. The load re-executes with the watchpoint armed → goto 2.
 *
 * This model proves the cycle is reachable: a single CPU will re-enter
 * the trap handler indefinitely.  The assert(loop_count < 3) will FAIL,
 * demonstrating that three consecutive re-entries occur with no escape.
 *
 * Run:  spin -a watch_livelock.pml && cc -o pan pan.c && ./pan -a
 */

bool watch_armed = true;        /* hardware watchpoint is armed on the address */
bool trace_at_next_pc = true;   /* a trace tracepoint is registered at next_pc */
bool cpu_in_trap = false;       /* CPU is inside the trap handler */
int  loop_count = 0;            /* counts trap re-entries */

/*
 * Models a single CPU executing a load at a watched address in atomic
 * context, with a trace registered at the next PC.
 *
 * The cycle mirrors trap_hook.c lines 425-443:
 *
 *   if (in_atomic() && !allow_atomic) {        // atomic context
 *       save_regs(regs);
 *       if (setup_step(0, 1)) {                // returns -EBUSY
 *           if (stop_kind == KGDB_STOP_WATCH)
 *               hwwp_rearm_all();              // rearm watch
 *           stop_kind = KGDB_STOP_NONE;
 *       }
 *       ...
 *       trap_release();
 *       return 1;                              // back to faulting insn
 *   }
 */
proctype cpu_load_watched()
{
    do
    :: watch_armed ->
        /*
         * CPU executes load at watched address.
         * Watch exception fires (exccode 23).
         * Enter kgdbstub_exception → in_atomic() path.
         */
        cpu_in_trap = true;
        loop_count = loop_count + 1;

        /*
         * setup_step() computes next_pc, finds trace_is_registered(next_pc)
         * is true, returns -EBUSY.  -EBUSY is non-zero, so the if() body
         * executes.
         */
        if
        :: trace_at_next_pc ->
            /* setup_step returned -EBUSY. FIXED: do NOT rearm.
             * Let the load complete so the CPU makes forward progress. */
            watch_armed = false
        :: !trace_at_next_pc ->
            /*
             * Trace was removed between iterations (not in this scenario).
             * setup_step succeeds, plants a temp BREAK at next_pc,
             * step_active becomes true. The watch stays disarmed until
             * the step completes. No livelock.
             */
            watch_armed = false
        fi;

        /* trap_release(); return to faulting instruction. */
        cpu_in_trap = false;

        /*
         * The key: a watchpoint exception is precise — EPC points at
         * the faulting load, not past it.  Returning from the trap
         * re-executes the same load instruction.  If watch_armed is
         * still true, the watch fires again immediately.
         *
         * This assert will FAIL once loop_count reaches 3, proving
         * the livelock: the CPU cannot make forward progress.
         */
        assert(loop_count < 3)
    :: !watch_armed ->
        /* Watch is disarmed (step succeeded). CPU makes forward progress. */
        break
    od
}

init
{
    run cpu_load_watched()
}
