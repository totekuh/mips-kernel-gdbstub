/*
 * CBMC harness: trap_irqs_masked must use saved regs->cp0_status,
 * not the current CP0 status register.
 *
 * The bug: trace_capture() called read_c0_status() which returns the
 * live CP0 value (IE re-enabled by STI, EXL cleared).  The fix uses
 * regs->cp0_status — the value saved at trap entry.
 *
 * This harness models the fixed trace_capture status extraction and
 * proves the trap_status field equals regs->cp0_status regardless of
 * what the "current" CP0 status happens to be.
 *
 * Run:  cbmc harness_trap_irqs.c -I . --object-bits 8 \
 *            --unwind 4 --unwinding-assertions --function harness
 */

#include "stubs.h"

#define ST0_IE  0x00000001
#define ST0_EXL 0x00000004

/*
 * Simulated "current" CP0 status — represents what read_c0_status()
 * would return at the time trace_capture runs (after STI).
 */
static unsigned long current_c0_status;

/*
 * Models the FIXED trace_capture status extraction.
 * Before the fix this read current_c0_status (read_c0_status()).
 * After the fix it reads regs->cp0_status.
 */
static unsigned long extract_trap_status(struct pt_regs *regs)
{
#ifdef BUGGY
    /* Bug: uses live CP0 status (read_c0_status), not saved regs */
    (void)regs;
    return current_c0_status;
#else
    return regs->cp0_status;
#endif
}

/*
 * Models the irqs_masked derivation from /proc output (trace.c line 277-278):
 *   !!((trap_status & ST0_EXL) || !(trap_status & ST0_IE))
 */
static int irqs_masked(unsigned long trap_status)
{
    return !!((trap_status & ST0_EXL) || !(trap_status & ST0_IE));
}

void harness(void)
{
    struct pt_regs regs;
    unsigned long trap_status;
    int masked;

    /* Symbolic: saved status at trap time and current status diverge */
    regs.cp0_status = nondet_ulong();
    current_c0_status = nondet_ulong();

    /* Force them to differ so the test is meaningful */
    __CPROVER_assume(regs.cp0_status != current_c0_status);

    trap_status = extract_trap_status(&regs);

    /* Core property: trap_status comes from saved regs, not current */
    __CPROVER_assert(trap_status == regs.cp0_status,
                     "trap_status equals saved regs->cp0_status");
    __CPROVER_assert(trap_status != current_c0_status,
                     "trap_status is not the current CP0 status");

    /* Verify irqs_masked derivation uses the right source */
    masked = irqs_masked(trap_status);

    /* When saved status has EXL set, irqs are masked */
    if (regs.cp0_status & ST0_EXL)
        __CPROVER_assert(masked == 1,
                         "EXL in saved status means irqs masked");

    /* When saved status has IE clear and no EXL, irqs are masked */
    if (!(regs.cp0_status & ST0_EXL) && !(regs.cp0_status & ST0_IE))
        __CPROVER_assert(masked == 1,
                         "IE clear in saved status means irqs masked");

    /* When saved status has IE set and no EXL, irqs are NOT masked */
    if (!(regs.cp0_status & ST0_EXL) && (regs.cp0_status & ST0_IE))
        __CPROVER_assert(masked == 0,
                         "IE set and no EXL means irqs not masked");
}
