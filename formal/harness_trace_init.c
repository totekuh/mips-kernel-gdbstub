/*
 * CBMC harness: trace_init address validation rejects misaligned,
 * delay-slot, and existing-BREAK targets.
 *
 * Models the three late-stage validation checks in trace_init():
 *   1. trace_addr & 3 → -EINVAL (misaligned)
 *   2. preceding instruction is control → -EOPNOTSUPP (delay slot)
 *   3. insn at trace_addr == MIPS_BREAK_INSN → -EBUSY
 */
#include "stubs.h"

#define FORMAL_CUSTOM_INSN_RW
#include <assert.h>

/* Modeled instruction memory: [0] = insn at trace_addr-4, [1] = insn at trace_addr */
static u32 prev_insn;
static u32 target_insn;

static int insn_read(unsigned long addr, u32 *out)
{
    if (addr == 0x80010000UL) {
        *out = target_insn;
        return 0;
    }
    if (addr == 0x80010000UL - sizeof(u32)) {
        *out = prev_insn;
        return 0;
    }
    return -EFAULT;
}

/* trace_is_control from trace.c */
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
 * Model of trace_init's late validation (after param checks pass).
 * Returns 0 on success, negative errno on rejection.
 */
static int trace_addr_validate(unsigned long trace_addr)
{
    u32 prev, saved;

    if (trace_addr & 3)
        return -EINVAL;

#ifndef BUGGY
    if (!insn_read(trace_addr - sizeof(u32), &prev) &&
        trace_is_control(prev))
        return -EOPNOTSUPP;
#endif

    if (insn_read(trace_addr, &saved))
        return -EFAULT;

    if (saved == MIPS_BREAK_INSN)
        return -EBUSY;

    return 0;
}

void harness(void)
{
    unsigned long addr;
    int ret;

    /* --- Test 1: misaligned address → EINVAL --- */
    addr = 0x80010001UL;
    ret = trace_addr_validate(addr);
    __CPROVER_assert(ret == -EINVAL, "misaligned addr rejected");

    addr = 0x80010002UL;
    ret = trace_addr_validate(addr);
    __CPROVER_assert(ret == -EINVAL, "misaligned addr 2 rejected");

    addr = 0x80010003UL;
    ret = trace_addr_validate(addr);
    __CPROVER_assert(ret == -EINVAL, "misaligned addr 3 rejected");

    /* Aligned address passes alignment check */
    addr = 0x80010000UL;
    target_insn = 0x00000000U; /* NOP */
    prev_insn = 0x00000000U;   /* NOP */
    ret = trace_addr_validate(addr);
    __CPROVER_assert(ret == 0, "aligned NOP addr accepted");

    /* --- Test 2: delay-slot target (preceding insn is control) → EOPNOTSUPP --- */

    /* JR ra = SPECIAL, funct=0x08 */
    prev_insn = 0x03e00008U;
    target_insn = 0x00000000U;
    ret = trace_addr_validate(0x80010000UL);
    __CPROVER_assert(ret == -EOPNOTSUPP, "delay slot after JR rejected");

    /* BEQ $0,$0,offset = op=0x04 */
    prev_insn = 0x10000000U;
    target_insn = 0x00000000U;
    ret = trace_addr_validate(0x80010000UL);
    __CPROVER_assert(ret == -EOPNOTSUPP, "delay slot after BEQ rejected");

    /* J target = op=0x02 */
    prev_insn = 0x08000000U;
    target_insn = 0x00000000U;
    ret = trace_addr_validate(0x80010000UL);
    __CPROVER_assert(ret == -EOPNOTSUPP, "delay slot after J rejected");

    /* JAL target = op=0x03 */
    prev_insn = 0x0c000000U;
    target_insn = 0x00000000U;
    ret = trace_addr_validate(0x80010000UL);
    __CPROVER_assert(ret == -EOPNOTSUPP, "delay slot after JAL rejected");

    /* JALR = SPECIAL, funct=0x09 */
    prev_insn = 0x01000009U;
    target_insn = 0x00000000U;
    ret = trace_addr_validate(0x80010000UL);
    __CPROVER_assert(ret == -EOPNOTSUPP, "delay slot after JALR rejected");

    /* BLTZ = REGIMM, op=0x01 */
    prev_insn = 0x04000000U;
    target_insn = 0x00000000U;
    ret = trace_addr_validate(0x80010000UL);
    __CPROVER_assert(ret == -EOPNOTSUPP, "delay slot after BLTZ rejected");

    /* Non-control preceding insn → accepted */
    prev_insn = 0x24020001U; /* addiu v0, zero, 1 */
    target_insn = 0x00000000U;
    ret = trace_addr_validate(0x80010000UL);
    __CPROVER_assert(ret == 0, "non-control preceding insn accepted");

    /* --- Test 3: existing BREAK at trace_addr → EBUSY --- */
    prev_insn = 0x00000000U;
    target_insn = MIPS_BREAK_INSN;
    ret = trace_addr_validate(0x80010000UL);
    __CPROVER_assert(ret == -EBUSY, "existing BREAK rejected");

    /* Different BREAK encoding (BREAK 0 = 0x0000000d) is NOT our BREAK */
    target_insn = 0x0000000dU;
    ret = trace_addr_validate(0x80010000UL);
    __CPROVER_assert(ret == 0, "BREAK 0 is not our BREAK insn");
}
