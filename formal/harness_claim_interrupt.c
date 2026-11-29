/*
 * CBMC harness: claim_interrupt must not skip step/BP-owned instructions.
 *
 * The fix: in kgdbstub_exception(), claim_interrupt is checked AFTER
 * step_active and bp_is_ours/bp_is_registered. If the addr is owned by
 * a step or breakpoint, claim_interrupt is never reached.
 *
 * This harness models the owner-path decision chain and asserts that
 * claim_interrupt is only called when no step or BP owns the address.
 *
 * Run:  cbmc harness_claim_interrupt.c -I . --object-bits 8 \
 *            --unwind 4 --unwinding-assertions --function harness
 */

#include "stubs.h"
#include <stdbool.h>

static bool step_active;
static unsigned long step_addr;
static bool addr_is_bp;
static bool addr_is_registered;
static bool claim_interrupt_result;
static bool claim_interrupt_called;

/*
 * Models the FIXED owner-path decision chain from kgdbstub_exception().
 * Returns what action is taken for a Break at addr.
 *
 * Order (after fix):
 *   1. step_emulated trampoline (not modeled — different addr)
 *   2. step_active && addr == step_addr → finish_temp_break
 *   3. bp_is_ours(addr) → suspend + SWBP
 *   4. bp_is_registered(addr) → retry
 *   5. claim_interrupt(addr) → advance EPC (only if 2-4 didn't match)
 *   6. else → fall through
 */
#define ACTION_STEP      1
#define ACTION_BP        2
#define ACTION_REGISTERED 3
#define ACTION_INTERRUPT  4
#define ACTION_FALLTHROUGH 5

int classify_break_fixed(unsigned long addr)
{
    claim_interrupt_called = false;

    if (step_active && step_addr == addr)
        return ACTION_STEP;

    if (addr_is_bp)
        return ACTION_BP;

    if (addr_is_registered)
        return ACTION_REGISTERED;

    claim_interrupt_called = true;
    if (claim_interrupt_result)
        return ACTION_INTERRUPT;

    return ACTION_FALLTHROUGH;
}

void harness(void)
{
    unsigned long addr = 0xc0010000UL;

    /* Scenario 1: addr is an active step target */
    step_active = true;
    step_addr = addr;
    addr_is_bp = false;
    addr_is_registered = false;
    claim_interrupt_result = true;

    int action1 = classify_break_fixed(addr);
    __CPROVER_assert(action1 == ACTION_STEP,
                     "step addr handled by step path, not claim_interrupt");
    __CPROVER_assert(!claim_interrupt_called,
                     "claim_interrupt not called when step owns addr");

    /* Scenario 2: addr is a user breakpoint */
    step_active = false;
    addr_is_bp = true;
    addr_is_registered = true;
    claim_interrupt_result = true;

    int action2 = classify_break_fixed(addr);
    __CPROVER_assert(action2 == ACTION_BP,
                     "BP addr handled by BP path, not claim_interrupt");
    __CPROVER_assert(!claim_interrupt_called,
                     "claim_interrupt not called when BP owns addr");

    /* Scenario 3: addr is registered (another CPU restored it) */
    step_active = false;
    addr_is_bp = false;
    addr_is_registered = true;
    claim_interrupt_result = true;

    int action3 = classify_break_fixed(addr);
    __CPROVER_assert(action3 == ACTION_REGISTERED,
                     "registered addr retried, not claim_interrupt");
    __CPROVER_assert(!claim_interrupt_called,
                     "claim_interrupt not called for registered addr");

    /* Scenario 4: addr is NOT step/BP/registered — claim_interrupt is OK */
    step_active = false;
    addr_is_bp = false;
    addr_is_registered = false;
    claim_interrupt_result = true;

    int action4 = classify_break_fixed(addr);
    __CPROVER_assert(action4 == ACTION_INTERRUPT,
                     "unowned addr handled by claim_interrupt");
    __CPROVER_assert(claim_interrupt_called,
                     "claim_interrupt called for unowned addr");
}
