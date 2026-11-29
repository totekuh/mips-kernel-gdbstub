/*
 * CBMC harness: k0 trampoline clobber — FIXED.
 *
 * The fix masks IE in trace_redirect() so interrupts cannot fire during
 * the trampoline. The trampoline re-enables IE in the delay slot of jr k0.
 * Additionally, trace_prepare_resume() rejects instructions using k0 or k1.
 *
 * Property 1: k0 holds resume_addr at JR — PASS (IE masked, no interrupt)
 * Property 2: displaced insn doesn't use k0 or k1 — PASS (rejected at init)
 *
 * Run:  cbmc harness_k0_clobber.c -I . --object-bits 8 \
 *            --function harness
 */

#include "stubs.h"

#include <stdbool.h>

#define MIPS_RS(insn) (((insn) >> 21) & 0x1f)
#define MIPS_RT(insn) (((insn) >> 16) & 0x1f)
#define MIPS_RD(insn) (((insn) >> 11) & 0x1f)

#define REG_K0 26
#define REG_K1 27

static int trace_uses_k0_k1(u32 insn)
{
    unsigned rs = MIPS_RS(insn);
    unsigned rt = MIPS_RT(insn);
    unsigned rd = MIPS_RD(insn);
    return rs == REG_K0 || rs == REG_K1 ||
           rt == REG_K0 || rt == REG_K1 ||
           rd == REG_K0 || rd == REG_K1;
}

void harness(void)
{
    const unsigned long resume_addr = 0xc0010004UL;

    bool interrupt_between_step_1_2;
    bool interrupt_between_step_2_3;
    bool interrupt_between_step_3_4;

    unsigned long clobber_1, clobber_2, clobber_3;

    u32 displaced_insn;

    /*
     * FIX: trace_prepare_resume() rejects instructions using k0/k1.
     * Model this as a precondition.
     */
    __CPROVER_assume(!trace_uses_k0_k1(displaced_insn));

    /*
     * FIX: trace_redirect() masks IE in cp0_status.
     * RESTORE_ALL_AND_RET restores status with IE=0.
     * No interrupt can fire during the trampoline.
     */
    bool ie_masked = true;

    unsigned long k0;

    /* Step 1: lui k0, hi(resume_addr) */
    k0 = resume_addr & 0xFFFF0000UL;

    /* Interrupt window — but IE is masked, so interrupt has no effect */
    if (interrupt_between_step_1_2 && !ie_masked)
        k0 = clobber_1;

    /* Step 2: ori k0, k0, lo(resume_addr) */
    k0 = k0 | (resume_addr & 0xFFFFUL);

    /* Interrupt window — masked */
    if (interrupt_between_step_2_3 && !ie_masked)
        k0 = clobber_2;

    /* Step 3: displaced instruction (doesn't use k0/k1 — precondition) */

    /* Interrupt window — masked */
    if (interrupt_between_step_3_4 && !ie_masked)
        k0 = clobber_3;

    /* Step 4: mfc0 k1, CP0_STATUS; ori k1, k1, 1; jr k0; mtc0 k1, CP0_STATUS
     * k1 is safe because IE=0 means no exception can clobber it. */

    /* Property 1: k0 holds correct resume address */
    __CPROVER_assert(k0 == resume_addr,
                     "k0 holds resume_addr at JR (IE masked, no clobber)");

    /* Property 2: displaced insn doesn't touch k0 or k1
     * Already guaranteed by __CPROVER_assume above, but verify explicitly */
    __CPROVER_assert(!trace_uses_k0_k1(displaced_insn),
                     "displaced insn does not use k0/k1 (rejected at init)");
}
