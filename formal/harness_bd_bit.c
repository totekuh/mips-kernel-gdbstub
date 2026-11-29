/*
 * CBMC harness: delay-slot trace address rejection.
 *
 * trace_init() must reject trace_addr when the preceding instruction
 * is a branch/control — meaning trace_addr is a delay slot. Tracing a
 * delay slot would clear CAUSEF_BD in trace_redirect(), losing the
 * branch target.
 *
 * Property 1: preceding instruction is a branch → rejected (-EOPNOTSUPP)
 * Property 2: preceding instruction is NOT a branch → accepted (proceeds)
 *
 * Both must PASS.
 *
 * Run:  cbmc harness_bd_bit.c -I . --object-bits 8 --unwind 4 \
 *            --unwinding-assertions --function harness
 */

#include "stubs.h"

#include <stdbool.h>

/*
 * Copy of trace_is_control from trace.c — classifies branch/jump/syscall
 * instructions that have a delay slot.
 */
static int trace_is_control(u32 insn)
{
    u32 op = insn >> 26;
    u32 funct = insn & 0x3f;

    if (op == 0)
        return funct == 0x08 || funct == 0x09 ||
               funct == 0x0c || funct == 0x0d;
    return op == 0x01 || op == 0x02 || op == 0x03 ||
           (op >= 0x04 && op <= 0x07) ||
           (op >= 0x10 && op <= 0x13) ||
           (op >= 0x14 && op <= 0x17);
}

/*
 * Model of the delay-slot check added to trace_init().
 * Returns 0 if trace_addr is acceptable, -EOPNOTSUPP if it's a delay slot.
 */
static int check_delay_slot(unsigned long trace_addr, u32 prev_insn)
{
    if (trace_is_control(prev_insn))
        return -EOPNOTSUPP;
    return 0;
}

void harness(void)
{
    unsigned long trace_addr = 0xc0010004UL;

    /* --- Test 1: preceding insn is BEQ (op=0x04) → delay slot → reject --- */
    {
        /* BEQ $zero, $zero, +0: op=0x04, rs=0, rt=0, offset=0 */
        u32 beq_insn = 0x10000000U;
        int ret = check_delay_slot(trace_addr, beq_insn);
        __CPROVER_assert(ret == -EOPNOTSUPP,
                         "delay slot after BEQ rejected");
    }

    /* --- Test 2: preceding insn is J (op=0x02) → delay slot → reject --- */
    {
        u32 j_insn = 0x08000000U;
        int ret = check_delay_slot(trace_addr, j_insn);
        __CPROVER_assert(ret == -EOPNOTSUPP,
                         "delay slot after J rejected");
    }

    /* --- Test 3: preceding insn is JR (op=0, funct=0x08) → reject --- */
    {
        u32 jr_insn = 0x03e00008U;  /* jr $ra */
        int ret = check_delay_slot(trace_addr, jr_insn);
        __CPROVER_assert(ret == -EOPNOTSUPP,
                         "delay slot after JR rejected");
    }

    /* --- Test 4: preceding insn is ADDIU (op=0x09) → not a branch → accept --- */
    {
        u32 addiu_insn = 0x24020001U;  /* addiu $v0, $zero, 1 */
        int ret = check_delay_slot(trace_addr, addiu_insn);
        __CPROVER_assert(ret == 0,
                         "non-branch ADDIU accepted");
    }

    /* --- Test 5: preceding insn is LW (op=0x23) → not a branch → accept --- */
    {
        u32 lw_insn = 0x8c620000U;  /* lw $v0, 0($v1) */
        int ret = check_delay_slot(trace_addr, lw_insn);
        __CPROVER_assert(ret == 0,
                         "non-branch LW accepted");
    }

    /* --- Test 6: symbolic insn — control iff trace_is_control says so --- */
    {
        u32 sym_insn;
        int ret = check_delay_slot(trace_addr, sym_insn);
        if (trace_is_control(sym_insn)) {
            __CPROVER_assert(ret == -EOPNOTSUPP,
                             "symbolic control insn rejected");
        } else {
            __CPROVER_assert(ret == 0,
                             "symbolic non-control insn accepted");
        }
    }
}
