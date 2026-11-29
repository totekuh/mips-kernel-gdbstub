/*
 * CBMC harness: k0 clobber in trace trampoline.
 *
 * Bug: trace.c:156 builds a displaced-instruction trampoline in
 * kgdbstub_trace_resume (trap_entry.S:142-148):
 *
 *      lui  k0, hi(resume_addr)       ; step 1
 *      ori  k0, k0, lo(resume_addr)   ; step 2
 *      <displaced instruction>        ; step 3
 *      jr   k0                        ; step 4
 *      nop
 *
 * Register $k0 (r26) is reserved for exception handlers.  If an
 * interrupt fires between any of steps 1-4, the kernel exception
 * entry clobbers k0 as scratch.  jr k0 then jumps to garbage.
 *
 * This harness models the 4-step trampoline with nondeterministic
 * interrupt injection between each pair.  The final assertion that
 * k0 == resume_addr is expected to FAIL, proving the bug.
 *
 * A second property checks whether the displaced instruction itself
 * uses k0 (register 26) as rs, rt, or rd — another clobber vector.
 *
 * Run:  cbmc harness_k0_clobber.c -I . --object-bits 8 \
 *            --function harness
 */

#include "stubs.h"

#include <stdbool.h>

/* MIPS R-type field extraction (bits 25:21, 20:16, 15:11) */
#define MIPS_RS(insn) (((insn) >> 21) & 0x1f)
#define MIPS_RT(insn) (((insn) >> 16) & 0x1f)
#define MIPS_RD(insn) (((insn) >> 11) & 0x1f)

/* k0 is register 26 */
#define REG_K0 26

void harness(void)
{
    /* ---- Inputs ---- */

    /* Fixed resume address (kseg0, matches trace.c's "next" value) */
    const unsigned long resume_addr = 0xc0010004UL;

    /*
     * Nondeterministic interrupt injection between each step pair.
     * CBMC explores all 2^3 = 8 combinations.
     */
    bool interrupt_between_step_1_2;
    bool interrupt_between_step_2_3;
    bool interrupt_between_step_3_4;

    /*
     * Value k0 is set to if an interrupt fires.  Fully
     * nondeterministic — the exception handler can leave any
     * residue in k0.
     */
    unsigned long clobber_1, clobber_2, clobber_3;

    /*
     * Displaced instruction — nondeterministic 32-bit word.
     * Represents whatever instruction was originally at the
     * trace address, copied into the trampoline slot.
     */
    u32 displaced_insn;

    /* ---- Trampoline execution model ---- */

    unsigned long k0;

    /*
     * Step 1: lui k0, hi(resume_addr)
     * Loads bits 31:16 into k0, zeroes bits 15:0.
     * Encodes as 0x3c1a0000 | (hi16 << 0) — see trace.c:156.
     */
    k0 = resume_addr & 0xFFFF0000UL;

    /* Interrupt window between LUI and ORI */
    if (interrupt_between_step_1_2)
        k0 = clobber_1;

    /*
     * Step 2: ori k0, k0, lo(resume_addr)
     * OR-in bits 15:0.  If k0 was clobbered, the OR mixes garbage
     * high bits with the correct low bits.
     */
    k0 = k0 | (resume_addr & 0xFFFFUL);

    /* Interrupt window between ORI and displaced instruction */
    if (interrupt_between_step_2_3)
        k0 = clobber_2;

    /*
     * Step 3: displaced instruction executes.
     * In the nominal case the displaced instruction does not
     * write k0.  But if it does, that is a separate bug —
     * checked by Property 2 below.  For the interrupt-clobber
     * model, assume it does not modify k0.
     */

    /* Interrupt window between displaced instruction and JR */
    if (interrupt_between_step_3_4)
        k0 = clobber_3;

    /*
     * Step 4: jr k0
     * Jumps to whatever k0 holds.
     */

    /* ---- Property 1: interrupt-induced k0 clobber ----
     *
     * Expected: FAIL.  Any of the three interrupt windows can
     * clobber k0, causing jr to jump to the wrong address.
     */
    __CPROVER_assert(k0 == resume_addr,
                     "k0 holds resume_addr at JR (interrupt clobber)");

    /* ---- Property 2: displaced instruction uses k0 ----
     *
     * If the original instruction at the trace point encodes
     * register 26 ($k0) in its rs, rt, or rd field, then
     * executing it inside the trampoline will read or write k0,
     * which is simultaneously holding the resume address.
     *
     * This is a separate bug vector from the interrupt clobber:
     * even without any interrupt, the displaced instruction
     * itself corrupts the resume address.
     *
     * We check all three register-field positions.  The property
     * is expected to FAIL for instructions that touch k0.
     */
    bool insn_reads_k0 = (MIPS_RS(displaced_insn) == REG_K0) ||
                         (MIPS_RT(displaced_insn) == REG_K0);
    bool insn_writes_k0 = (MIPS_RD(displaced_insn) == REG_K0);

    __CPROVER_assert(!insn_reads_k0 && !insn_writes_k0,
                     "displaced insn does not use k0 (reg 26)");
}
