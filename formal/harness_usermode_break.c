/*
 * CBMC harness: user-mode BREAK must chain to original vector.
 *
 * The KGDB_EXCEPTION_ENTRY macro in trap_entry.S checks CP0_STATUS.KSU
 * before saving registers. KSU (bits [4:3]) == 0 means kernel mode;
 * any other value means user mode and must chain to the original handler.
 *
 * This harness models that decision and proves:
 *   - KSU == 0  → handler proceeds (returns 1)
 *   - KSU != 0  → handler chains to original vector (returns 0)
 *
 * Run:  cbmc harness_usermode_break.c -I . --object-bits 8 \
 *            --unwind 4 --unwinding-assertions --function harness
 */

#include "stubs.h"
#include <stdbool.h>

#define ST0_KSU_MASK  0x18  /* bits [4:3] of CP0_STATUS */

/*
 * Models the assembly-level entry decision in KGDB_EXCEPTION_ENTRY:
 *   mfc0 k0, CP0_STATUS
 *   andi k0, k0, 0x18
 *   bnez k0, chain
 *
 * Returns 1 if our handler runs (kernel mode), 0 if we chain (user mode).
 */
static int entry_decision(u32 cp0_status)
{
#ifdef BUGGY
    /* Bug: no KSU check — always enters our handler */
    (void)cp0_status;
    return 1;
#else
    if (cp0_status & ST0_KSU_MASK)
        return 0;  /* user mode: chain to original vector */
    return 1;      /* kernel mode: run our handler */
#endif
}

void harness(void)
{
    u32 status;

    /* Scenario 1: kernel mode — KSU == 0 (bits [4:3] both zero) */
    status = 0x1000ff01U;  /* EXL set, IE set, KSU=00 */
    __CPROVER_assert((status & ST0_KSU_MASK) == 0,
                     "precondition: KSU field is 0 for kernel mode");
    __CPROVER_assert(entry_decision(status) == 1,
                     "kernel-mode BREAK enters our handler");

    /* Scenario 2: user mode — KSU == 2 (bits [4:3] = 10) */
    status = 0x00000010U;  /* KSU=10 (user mode) */
    __CPROVER_assert((status & ST0_KSU_MASK) != 0,
                     "precondition: KSU field is nonzero for user mode");
    __CPROVER_assert(entry_decision(status) == 0,
                     "user-mode BREAK chains to original vector");

    /* Scenario 3: supervisor mode — KSU == 1 (bits [4:3] = 01) */
    status = 0x00000008U;  /* KSU=01 (supervisor mode) */
    __CPROVER_assert((status & ST0_KSU_MASK) != 0,
                     "precondition: KSU field is nonzero for supervisor mode");
    __CPROVER_assert(entry_decision(status) == 0,
                     "supervisor-mode BREAK chains to original vector");

    /* Scenario 4: symbolic — exhaustive proof over all CP0_STATUS values */
    u32 symbolic_status;
    __CPROVER_assume(symbolic_status <= 0xFFFFFFFFU);
    int result = entry_decision(symbolic_status);
    if ((symbolic_status & ST0_KSU_MASK) == 0)
        __CPROVER_assert(result == 1,
                         "symbolic: KSU==0 always enters handler");
    else
        __CPROVER_assert(result == 0,
                         "symbolic: KSU!=0 always chains");
}
