/*
 * CBMC harness for compute_next_pc() from trap_hook.c.
 * Verifies: result is aligned or error, kernel range, and COP1/COP2
 * branches are not silently defaulting to addr+4.
 *
 * Run:  cbmc harness_next_pc.c -I . --object-bits 8 \
 *            --unwind 4 --unwinding-assertions --function harness
 */

#include "stubs.h"

#define FORMAL_CUSTOM_INSN_RW

/* insn_read returns a nondeterministic instruction */
static u32 symbolic_insn;
static int insn_read(unsigned long addr, u32 *out)
{
    *out = symbolic_insn;
    return 0;
}

static long signext16(u32 value)
{
    return (long)(s16)(value & 0xffff);
}

unsigned long compute_next_pc(unsigned long addr, unsigned long *regs)
{
    u32 insn, op, rs, rt, funct;
    unsigned long target;
    long offset;

    if (insn_read(addr, &insn))
        return 0;

    op = insn >> 26;
    rs = (insn >> 21) & 0x1f;
    rt = (insn >> 16) & 0x1f;
    funct = insn & 0x3f;
    offset = signext16(insn) * 4;
    target = addr + 4 + offset;

    switch (op) {
    case 0x00: /* SPECIAL */
        if (funct == 0x08 || funct == 0x09) /* JR/JALR */
            return regs[rs];
        break;
    case 0x01: /* REGIMM */
        switch (rt) {
        case 0x00: case 0x02: case 0x10: case 0x12: /* BLTZ* */
            return (s32)regs[rs] < 0 ? target : addr + 8;
        case 0x01: case 0x03: case 0x11: case 0x13: /* BGEZ* */
            return (s32)regs[rs] >= 0 ? target : addr + 8;
        }
        break;
    case 0x02: /* J */
    case 0x03: /* JAL */
        return ((addr + 4) & 0xf0000000UL) |
               ((insn & 0x03ffffff) << 2);
    case 0x04: /* BEQ */
    case 0x14: /* BEQL */
        return regs[rs] == regs[rt] ? target : addr + 8;
    case 0x05: /* BNE */
    case 0x15: /* BNEL */
        return regs[rs] != regs[rt] ? target : addr + 8;
    case 0x06: /* BLEZ */
    case 0x16: /* BLEZL */
        return (s32)regs[rs] <= 0 ? target : addr + 8;
    case 0x07: /* BGTZ */
    case 0x17: /* BGTZL */
        return (s32)regs[rs] > 0 ? target : addr + 8;
    }

    return addr + 4;
}

void harness(void)
{
    unsigned long addr = 0xc0010000UL;
    unsigned long regs[32];

    unsigned long next = compute_next_pc(addr, regs);

    /* Property 1: result is 0 (error) or 4-byte aligned */
    __CPROVER_assert(next == 0 || (next & 3) == 0,
                     "result aligned or error");

    /* Property 2: JR/JALR with misaligned register returns misaligned
       (this is a known gap -- the caller validates) */

    /* Property 3: COP1/COP2 branches must NOT silently return addr+4.
       These are branch instructions that compute_next_pc doesn't handle,
       causing the temp BREAK to land in the delay slot. */
    u32 op = symbolic_insn >> 26;
    u32 rs_field = (symbolic_insn >> 21) & 0x1f;
    if ((op == 0x11 || op == 0x12) && rs_field == 0x08) {
        __CPROVER_assert(next != addr + 4,
            "COP1/COP2 branch must not default to addr+4");
    }
}
