/*
 * CBMC harness: compute_next_pc branch decoder completeness.
 * Verifies every MIPS branch/jump opcode returns the correct next PC
 * by comparing against an independent reference computation.
 *
 * Run:  cbmc harness_branch_decoder.c -I . --object-bits 8 \
 *            --unwind 4 --unwinding-assertions --function harness
 *
 * Regression guard: -DBUGGY removes BLEZL/BGTZL (opcodes 0x16/0x17)
 * from compute_next_pc, causing the harness to fail.
 */

#define FORMAL_CUSTOM_INSN_RW
#include "stubs.h"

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
#ifndef BUGGY
	case 0x16: /* BLEZL */
#endif
		return (s32)regs[rs] <= 0 ? target : addr + 8;
	case 0x07: /* BGTZ */
#ifndef BUGGY
	case 0x17: /* BGTZL */
#endif
		return (s32)regs[rs] > 0 ? target : addr + 8;
	case 0x11: /* COP1 */
	case 0x12: /* COP2 */
		if (rs == 0x08)
			return 0;
		break;
	}

	return addr + 4;
}

void harness(void)
{
	unsigned long addr = 0xc0010000UL;
	unsigned long regs[38];
	unsigned long result;
	u32 op, rs, rt, funct;
	long offset;
	unsigned long branch_target;

	result = compute_next_pc(addr, regs);

	op = symbolic_insn >> 26;
	rs = (symbolic_insn >> 21) & 0x1f;
	rt = (symbolic_insn >> 16) & 0x1f;
	funct = symbolic_insn & 0x3f;
	offset = signext16(symbolic_insn) * 4;
	branch_target = addr + 4 + offset;

	/* SPECIAL: JR/JALR return regs[rs] */
	if (op == 0 && (funct == 0x08 || funct == 0x09))
		__CPROVER_assert(result == regs[rs],
			"JR/JALR returns regs[rs]");

	/* SPECIAL: non-JR/JALR returns addr+4 */
	if (op == 0 && funct != 0x08 && funct != 0x09)
		__CPROVER_assert(result == addr + 4,
			"SPECIAL non-jump returns pc+4");

	/* J/JAL: region-masked jump target */
	if (op == 0x02 || op == 0x03) {
		unsigned long expected = ((addr + 4) & 0xf0000000UL) |
			((symbolic_insn & 0x03ffffff) << 2);
		__CPROVER_assert(result == expected,
			"J/JAL target correct");
	}

	/* BEQ/BEQL */
	if (op == 0x04 || op == 0x14) {
		if (regs[rs] == regs[rt])
			__CPROVER_assert(result == branch_target, "BEQ/BEQL taken");
		else
			__CPROVER_assert(result == addr + 8, "BEQ/BEQL not taken");
	}

	/* BNE/BNEL */
	if (op == 0x05 || op == 0x15) {
		if (regs[rs] != regs[rt])
			__CPROVER_assert(result == branch_target, "BNE/BNEL taken");
		else
			__CPROVER_assert(result == addr + 8, "BNE/BNEL not taken");
	}

	/* BLEZ/BLEZL */
	if (op == 0x06 || op == 0x16) {
		if ((s32)regs[rs] <= 0)
			__CPROVER_assert(result == branch_target, "BLEZ/BLEZL taken");
		else
			__CPROVER_assert(result == addr + 8, "BLEZ/BLEZL not taken");
	}

	/* BGTZ/BGTZL */
	if (op == 0x07 || op == 0x17) {
		if ((s32)regs[rs] > 0)
			__CPROVER_assert(result == branch_target, "BGTZ/BGTZL taken");
		else
			__CPROVER_assert(result == addr + 8, "BGTZ/BGTZL not taken");
	}

	/* REGIMM BLTZ variants */
	if (op == 0x01 && (rt == 0x00 || rt == 0x02 || rt == 0x10 || rt == 0x12)) {
		if ((s32)regs[rs] < 0)
			__CPROVER_assert(result == branch_target, "BLTZ taken");
		else
			__CPROVER_assert(result == addr + 8, "BLTZ not taken");
	}

	/* REGIMM BGEZ variants */
	if (op == 0x01 && (rt == 0x01 || rt == 0x03 || rt == 0x11 || rt == 0x13)) {
		if ((s32)regs[rs] >= 0)
			__CPROVER_assert(result == branch_target, "BGEZ taken");
		else
			__CPROVER_assert(result == addr + 8, "BGEZ not taken");
	}

	/* REGIMM: unrecognized rt falls through to addr+4 */
	if (op == 0x01 &&
	    rt != 0x00 && rt != 0x01 && rt != 0x02 && rt != 0x03 &&
	    rt != 0x10 && rt != 0x11 && rt != 0x12 && rt != 0x13)
		__CPROVER_assert(result == addr + 4,
			"REGIMM unknown rt returns pc+4");

	/* COP1/COP2 with rs==8: returns 0 (unsupported branch) */
	if ((op == 0x11 || op == 0x12) && rs == 0x08)
		__CPROVER_assert(result == 0,
			"COP1/COP2 branch returns 0");

	/* COP1/COP2 with rs!=8: falls through to addr+4 */
	if ((op == 0x11 || op == 0x12) && rs != 0x08)
		__CPROVER_assert(result == addr + 4,
			"COP1/COP2 non-branch returns pc+4");

	/* Non-branch opcodes return addr+4 */
	if (op != 0x00 && op != 0x01 && op != 0x02 && op != 0x03 &&
	    op != 0x04 && op != 0x05 && op != 0x06 && op != 0x07 &&
	    op != 0x11 && op != 0x12 && op != 0x14 && op != 0x15 &&
	    op != 0x16 && op != 0x17)
		__CPROVER_assert(result == addr + 4,
			"non-branch opcode returns pc+4");

	/* Concrete checks: force BLEZL and BGTZL coverage.
	 * BLEZL (op=0x16) with rs=4, positive value: not taken -> addr+8.
	 * BGTZL (op=0x17) with rs=4, positive value: taken -> branch_target. */
	{
		unsigned long concrete_regs[38];
		unsigned long r;
		memset(concrete_regs, 0, sizeof(concrete_regs));
		concrete_regs[4] = 1;

		/* BLEZL: op=0x16, rs=4, offset=+4 -> 0x58800001 */
		symbolic_insn = (0x16u << 26) | (4u << 21) | 1u;
		r = compute_next_pc(addr, concrete_regs);
		__CPROVER_assert(r == addr + 8,
			"BLEZL not taken with positive rs");

		/* BGTZL: op=0x17, rs=4, offset=+4 -> 0x5C800001 */
		symbolic_insn = (0x17u << 26) | (4u << 21) | 1u;
		r = compute_next_pc(addr, concrete_regs);
		__CPROVER_assert(r == addr + 4 + 4,
			"BGTZL taken with positive rs");
	}
}
