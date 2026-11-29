/*
 * CBMC harness: EPC register writes must be validated.
 *
 * The fix: set_gdb_reg_value() rejects EPC (regno 37) writes when the
 * value is outside kernel space (< 0x80000000) or unaligned (value & 3).
 *
 * This harness proves:
 *   1. User-space addresses are rejected
 *   2. Unaligned kernel addresses are rejected
 *   3. Valid kernel-aligned addresses are accepted
 *   4. Boundary values behave correctly
 *   5. Non-EPC registers are unaffected by the new check
 *
 * Run:  cbmc harness_epc_validation.c -I . --object-bits 8 \
 *            --unwind 4 --unwinding-assertions --function harness
 */

#include "stubs.h"

#define NUM_GDB_REGS 72
#define NUM_REGS     38
#define REG_SR       34
#define REG_LO       33
#define REG_HI       32
#define REG_BADVADDR 35
#define REG_CAUSE    36
#undef  REG_EPC
#define REG_EPC      37

static unsigned long regs[NUM_REGS];

static int set_gdb_reg_value(int regno, u32 value)
{
    if (regno < 0 || regno >= NUM_GDB_REGS)
        return -EINVAL;
    if (regno >= NUM_REGS)
        return 0;
    if (regno < 32) {
        if (regno)
            regs[regno] = value;
        return 0;
    }
    switch (regno) {
    case 32: regs[REG_SR] = value; break;
    case 33: regs[REG_LO] = value; break;
    case 34: regs[REG_HI] = value; break;
    case 35: regs[REG_BADVADDR] = value; break;
    case 36: regs[REG_CAUSE] = value; break;
    case 37:
#ifndef BUGGY
        if (value < 0x80000000UL || (value & 3))
            return -EINVAL;
#endif
        regs[REG_EPC] = value;
        break;
    }
    return 0;
}

void harness(void)
{
    int ret;

    /* --- Boundary: 0x7FFFFFFF — user space, must reject --- */
    regs[REG_EPC] = 0xDEADBEEFUL;
    ret = set_gdb_reg_value(37, 0x7FFFFFFFU);
    __CPROVER_assert(ret == -EINVAL,
                     "EPC write of 0x7FFFFFFF rejected (user space)");
    __CPROVER_assert(regs[REG_EPC] == 0xDEADBEEFUL,
                     "EPC unchanged after rejected user-space write");

    /* --- Boundary: 0x80000000 — kernel, aligned, must accept --- */
    ret = set_gdb_reg_value(37, 0x80000000UL);
    __CPROVER_assert(ret == 0,
                     "EPC write of 0x80000000 accepted");
    __CPROVER_assert(regs[REG_EPC] == 0x80000000UL,
                     "EPC set to 0x80000000");

    /* --- Boundary: 0x80000001 — kernel but unaligned, must reject --- */
    regs[REG_EPC] = 0x80000000UL;
    ret = set_gdb_reg_value(37, 0x80000001UL);
    __CPROVER_assert(ret == -EINVAL,
                     "EPC write of 0x80000001 rejected (unaligned)");
    __CPROVER_assert(regs[REG_EPC] == 0x80000000UL,
                     "EPC unchanged after rejected unaligned write");

    /* --- Kernel aligned: 0x80010004, must accept --- */
    ret = set_gdb_reg_value(37, 0x80010004UL);
    __CPROVER_assert(ret == 0,
                     "EPC write of 0x80010004 accepted");
    __CPROVER_assert(regs[REG_EPC] == 0x80010004UL,
                     "EPC set to 0x80010004");

    /* --- User space zero: must reject --- */
    regs[REG_EPC] = 0x80010004UL;
    ret = set_gdb_reg_value(37, 0x00000000UL);
    __CPROVER_assert(ret == -EINVAL,
                     "EPC write of 0x00000000 rejected");
    __CPROVER_assert(regs[REG_EPC] == 0x80010004UL,
                     "EPC unchanged after rejected zero write");

    /* --- Kernel unaligned: 0xC0000002, must reject --- */
    ret = set_gdb_reg_value(37, 0xC0000002UL);
    __CPROVER_assert(ret == -EINVAL,
                     "EPC write of 0xC0000002 rejected (unaligned)");

    /* --- SR (regno 32) has no such restriction --- */
    ret = set_gdb_reg_value(32, 0x00000001UL);
    __CPROVER_assert(ret == 0,
                     "SR write of arbitrary value accepted");
    __CPROVER_assert(regs[REG_SR] == 0x00000001UL,
                     "SR set correctly");

    /* --- Out-of-range regno still rejected --- */
    ret = set_gdb_reg_value(-1, 0x80000000UL);
    __CPROVER_assert(ret == -EINVAL, "negative regno rejected");
    ret = set_gdb_reg_value(72, 0x80000000UL);
    __CPROVER_assert(ret == -EINVAL, "too-large regno rejected");

    /* --- Symbolic: any value with nonzero low 2 bits in kernel space --- */
    u32 sym_value;
    __CPROVER_assume(sym_value >= 0x80000000UL);
    __CPROVER_assume((sym_value & 3) != 0);
    regs[REG_EPC] = 0x80000000UL;
    ret = set_gdb_reg_value(37, sym_value);
    __CPROVER_assert(ret == -EINVAL,
                     "any unaligned kernel EPC rejected");
    __CPROVER_assert(regs[REG_EPC] == 0x80000000UL,
                     "EPC unchanged for any unaligned kernel write");

    /* --- Symbolic: any aligned kernel value succeeds --- */
    u32 sym_valid;
    __CPROVER_assume(sym_valid >= 0x80000000UL);
    __CPROVER_assume((sym_valid & 3) == 0);
    ret = set_gdb_reg_value(37, sym_valid);
    __CPROVER_assert(ret == 0,
                     "any aligned kernel EPC accepted");
    __CPROVER_assert(regs[REG_EPC] == sym_valid,
                     "EPC stores any valid aligned kernel value");
}
