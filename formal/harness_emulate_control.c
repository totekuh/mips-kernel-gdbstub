/*
 * CBMC harness for emulate_control_step() edge cases.
 *
 * Verifies:
 *  1. Non-NOP delay slot → function returns 0 (bail)
 *  2. !report path: EPC set to target, resume_rearm_bp set if stopped,
 *     step_emulated stays 0
 *  3. report path: EPC set to trampoline, step_emulated = 1
 *  4. rearm_watch && !report → hwwp_rearm_all called
 *  5. report → hwwp_rearm_all NOT called
 *  6. JALR link write: regs[rd] = pc + 8
 *  7. JR: no link write
 *  8. JAL: regs[31] = pc + 8
 *  9. J: regs[31] unchanged
 *
 * Run:  cbmc harness_emulate_control.c -I . --object-bits 8 \
 *            --unwind 4 --unwinding-assertions --function harness
 */

#define FORMAL_CUSTOM_INSN_RW
#include "stubs.h"

/* ---- kgdb_state for the function under test ---- */

#define NUM_REGS       38
#define REG_EPC_IDX    37
#define REG_CAUSE_IDX  36
#define CAUSEF_BD_     (1U << 31)
#define KGDB_STOP_NONE  0
#define KGDB_STOP_SWBP  1
#define KGDB_STOP_WATCH 3

struct kgdb_state {
	unsigned long regs[NUM_REGS];
	int           stopped;
	int           resume_rearm_bp;
	int           stop_kind;
	unsigned long stop_addr;
	unsigned long step_addr;
	int           step_emulated;
};

static struct kgdb_state kgdb;

/* ---- Observable side effects ---- */

static int bp_resumed;
static int hwwp_rearmed;

static void bp_resume_all(void) { bp_resumed = 1; }

#ifdef BUGGY
static void hwwp_rearm_all(void) { /* removed — the bug */ }
#else
static void hwwp_rearm_all(void) { hwwp_rearmed = 1; }
#endif

static const unsigned long kgdbstub_step_trampoline = 0x80100000UL;

/* ---- Instruction memory ---- */

static u32 insn_at_pc;
static u32 insn_at_delay;

static int insn_read(unsigned long addr, u32 *out)
{
	if (addr == 0x80010000UL) { *out = insn_at_pc; return 0; }
	if (addr == 0x80010004UL) { *out = insn_at_delay; return 0; }
	return -1;
}

/* ---- Function under test (from trap_hook.c lines 198-244) ---- */

static int emulate_control_step(unsigned long pc, int report, int rearm_watch)
{
	u32 insn, delay, op, funct, rs, rd;
	unsigned long target;

	if (insn_read(pc, &insn) || insn_read(pc + 4, &delay) || delay)
		return 0;
	op = insn >> 26;
	rs = (insn >> 21) & 0x1f;
	funct = insn & 0x3f;
	if (op == 0 && (funct == 0x08 || funct == 0x09)) {
		target = kgdb.regs[rs];
		if (!target || (target & 3))
			return 0;
		if (funct == 0x09) {
			rd = (insn >> 11) & 0x1f;
			if (rd)
				kgdb.regs[rd] = pc + 8;
		}
	} else if (op == 0x02 || op == 0x03) {
		target = ((pc + 4) & 0xf0000000UL) |
			 ((insn & 0x03ffffff) << 2);
		if (!target || (target & 3))
			return 0;
		if (op == 0x03)
			kgdb.regs[31] = pc + 8;
	} else {
		return 0;
	}

	if (!report) {
		if (kgdb.stopped)
			kgdb.resume_rearm_bp = 1;
		else
			bp_resume_all();
	}
#ifdef BUGGY
	/* Bug: missing hwwp_rearm_all when rearm_watch && !report */
#else
	if (rearm_watch && !report)
		hwwp_rearm_all();
#endif
	kgdb.regs[REG_EPC_IDX] = report ?
		(unsigned long)kgdbstub_step_trampoline : target;
	kgdb.regs[REG_CAUSE_IDX] &= ~CAUSEF_BD_;
	kgdb.stop_addr = target;
	kgdb.stop_kind = KGDB_STOP_NONE;
	kgdb.step_addr = target;
	kgdb.step_emulated = report;
	return 1;
}

/* ---- Harness ---- */

unsigned long nondet_ulong(void);
int nondet_int(void);

void harness(void)
{
	unsigned long pc = 0x80010000UL;
	unsigned long saved_regs[NUM_REGS];
	int report, rearm_watch, ret;

	/* Symbolic inputs */
	for (int i = 0; i < NUM_REGS; i++) {
		kgdb.regs[i] = nondet_ulong();
		saved_regs[i] = kgdb.regs[i];
	}
	report = nondet_int() ? 1 : 0;
	rearm_watch = nondet_int() ? 1 : 0;
	kgdb.stopped = nondet_int() ? 1 : 0;
	kgdb.resume_rearm_bp = 0;
	kgdb.step_emulated = 0;
	kgdb.stop_kind = KGDB_STOP_NONE;
	bp_resumed = 0;
	hwwp_rearmed = 0;

	insn_at_pc = nondet_ulong();
	insn_at_delay = nondet_ulong();

	ret = emulate_control_step(pc, report, rearm_watch);

	u32 op = insn_at_pc >> 26;
	u32 funct = insn_at_pc & 0x3f;
	u32 rs = (insn_at_pc >> 21) & 0x1f;
	u32 rd = (insn_at_pc >> 11) & 0x1f;

	/* --- Property 1: non-NOP delay slot → bail --- */
	if (insn_at_delay != 0)
		__CPROVER_assert(ret == 0, "non-NOP delay bails");

	if (ret == 1) {
		/* Reconstruct the target the function computed */
		unsigned long expected_target;
		u32 e_op = insn_at_pc >> 26;
		u32 e_funct = insn_at_pc & 0x3f;
		u32 e_rs = (insn_at_pc >> 21) & 0x1f;
		if (e_op == 0 && (e_funct == 0x08 || e_funct == 0x09))
			expected_target = saved_regs[e_rs];
		else
			expected_target = ((pc + 4) & 0xf0000000UL) |
				((insn_at_pc & 0x03ffffff) << 2);

		/* --- Property 2: !report → EPC equals computed target --- */
		if (!report)
			__CPROVER_assert(
				kgdb.regs[REG_EPC_IDX] == expected_target,
				"!report: EPC is computed target");

		/* --- Property 3: report → EPC IS trampoline --- */
		if (report)
			__CPROVER_assert(
				kgdb.regs[REG_EPC_IDX] == kgdbstub_step_trampoline,
				"report: EPC is trampoline");

		/* --- Property 4: !report → step_emulated stays 0 --- */
		if (!report)
			__CPROVER_assert(kgdb.step_emulated == 0,
				"!report: step_emulated unchanged");

		/* --- Property 5: report → step_emulated = 1 --- */
		if (report)
			__CPROVER_assert(kgdb.step_emulated == 1,
				"report: step_emulated set");

		/* --- Property 6: rearm_watch && !report → hwwp rearmed --- */
		if (rearm_watch && !report)
			__CPROVER_assert(hwwp_rearmed == 1,
				"rearm_watch+!report: hwwp rearmed");

		/* --- Property 7: report → hwwp NOT rearmed --- */
		if (report)
			__CPROVER_assert(hwwp_rearmed == 0,
				"report: hwwp not rearmed");

		/* --- Property 8: !report && stopped → resume_rearm_bp set --- */
		if (!report && kgdb.stopped)
			__CPROVER_assert(kgdb.resume_rearm_bp == 1,
				"!report+stopped: resume_rearm_bp set");

		/* --- Property 9: !report && !stopped → bp_resume_all called --- */
		if (!report && !kgdb.stopped)
			__CPROVER_assert(bp_resumed == 1,
				"!report+!stopped: bp_resume_all called");

		/* --- Property 10: JALR link write --- */
		if (op == 0 && funct == 0x09 && rd != 0)
			__CPROVER_assert(kgdb.regs[rd] == pc + 8,
				"JALR: link register written");

		/* --- Property 11: JR no link write --- */
		if (op == 0 && funct == 0x08)
			__CPROVER_assert(kgdb.regs[31] == saved_regs[31],
				"JR: ra unchanged");

		/* --- Property 12: JAL link write --- */
		if (op == 0x03)
			__CPROVER_assert(kgdb.regs[31] == pc + 8,
				"JAL: ra written");

		/* --- Property 13: J no link write --- */
		if (op == 0x02)
			__CPROVER_assert(kgdb.regs[31] == saved_regs[31],
				"J: ra unchanged");
	}
}
