/* MIPS Break/Watch vector hooks and software single-step machinery. */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/hardirq.h>
#include <linux/uaccess.h>
#include <asm/ptrace.h>
#include <asm/mipsregs.h>

#include "kgdbstub.h"

#ifndef CAUSEF_WP
#define CAUSEF_WP (1UL << 22)
#endif

extern void kgdbstub_bp_entry(void);
extern void kgdbstub_watch_entry(void);
extern void kgdbstub_step_trampoline(void);

/* Referenced by trap_entry.S when an exception is not ours. */
unsigned long kgdbstub_orig_bp_vector;
unsigned long kgdbstub_orig_watch_vector;

static unsigned long *exception_table;
static unsigned long vector_table;
module_param(vector_table, ulong, 0400);
MODULE_PARM_DESC(vector_table,
	"exception_handlers[] address (zero: derive from EBase vector code)");

static void save_regs(struct pt_regs *regs)
{
	int i;

	for (i = 0; i < NUM_GPR; i++)
		kgdb.regs[i] = regs->regs[i];
	/* k0/k1 were consumed by the general exception dispatcher. */
	kgdb.regs[26] = 0;
	kgdb.regs[27] = 0;
	kgdb.regs[REG_HI] = regs->hi;
	kgdb.regs[REG_LO] = regs->lo;
	kgdb.regs[REG_SR] = regs->cp0_status;
	kgdb.regs[REG_BADVADDR] = regs->cp0_badvaddr;
	kgdb.regs[REG_CAUSE] = regs->cp0_cause;
	kgdb.regs[REG_EPC] = regs->cp0_epc;
}

static void restore_regs(struct pt_regs *regs)
{
	int i;

	for (i = 1; i < NUM_GPR; i++) {
		if (i != 26 && i != 27)
			regs->regs[i] = kgdb.regs[i];
	}
	regs->regs[0] = 0;
	regs->hi = kgdb.regs[REG_HI];
	regs->lo = kgdb.regs[REG_LO];
	regs->cp0_status = kgdb.regs[REG_SR];
	regs->cp0_badvaddr = kgdb.regs[REG_BADVADDR];
	regs->cp0_cause = kgdb.regs[REG_CAUSE];
	regs->cp0_epc = kgdb.regs[REG_EPC];
}

static unsigned long break_address(struct pt_regs *regs)
{
	return regs->cp0_epc + ((regs->cp0_cause & CAUSEF_BD) ? 4 : 0);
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

/*
 * A control transfer with a NOP delay slot can be stepped exactly by editing
 * the saved PC/link register.  This avoids planting a global temporary BREAK
 * at a commonly called kernel function while the rest of the kernel runs.
 */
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
		if (funct == 0x09) {
			rd = (insn >> 11) & 0x1f;
			if (rd)
				kgdb.regs[rd] = pc + 8;
		}
	} else if (op == 0x02 || op == 0x03) {
		target = ((pc + 4) & 0xf0000000UL) |
			 ((insn & 0x03ffffff) << 2);
		if (op == 0x03)
			kgdb.regs[31] = pc + 8;
	} else {
		return 0;
	}
	if (!target || (target & 3))
		return 0;

	if (!report) {
		if (kgdb.stopped)
			kgdb.resume_rearm_bp = 1;
		else
			bp_resume_all();
	}
	if (rearm_watch && !report)
		hwwp_rearm_all();
	kgdb.regs[REG_EPC] = report ?
		(unsigned long)kgdbstub_step_trampoline : target;
	kgdb.regs[REG_CAUSE] &= ~CAUSEF_BD;
	kgdb.stop_addr = target;
	kgdb.stop_kind = KGDB_STOP_NONE;
	kgdb.step_addr = target;
	kgdb.step_emulated = report;
	return 1;
}

int setup_step(int report, int rearm_watch)
{
	unsigned long pc = kgdb.regs[REG_EPC];
	unsigned long next;
	u32 saved;
	int uses_bp;

	if (emulate_control_step(pc, report, rearm_watch))
		return 0;
	next = compute_next_pc(pc, kgdb.regs);
	if (!next || (next & 3) || next == pc)
		return -EOPNOTSUPP;

	uses_bp = bp_is_ours(next);
	if (!uses_bp) {
		if (insn_read(next, &saved))
			return -EFAULT;
		if (insn_write(next, MIPS_BREAK_INSN))
			return -EFAULT;
		kgdb.step_saved_insn = saved;
	}

	kgdb.step_addr = next;
	kgdb.step_uses_bp = uses_bp;
	kgdb.step_report = report;
	kgdb.step_rearm_watch = rearm_watch;
	kgdb.step_from_addr = kgdb.stop_kind == KGDB_STOP_SWBP ?
		kgdb.stop_addr : 0;
	kgdb.step_active = 1;
	return 0;
}

static int finish_temp_break(unsigned long addr)
{
	int report = kgdb.step_report;
	int uses_bp = kgdb.step_uses_bp;

	if (!uses_bp && insn_write(addr, (u32)kgdb.step_saved_insn))
		printk(KERN_ERR "kgdbstub: failed to restore temp BP at %08lx\n",
		       addr);
	if (kgdb.step_rearm_watch && !report)
		hwwp_rearm_all();

	kgdb.step_active = 0;
	kgdb.step_report = 0;
	kgdb.step_uses_bp = 0;
	kgdb.step_rearm_watch = 0;
	kgdb.step_from_addr = 0;

	/* Landing on a user breakpoint is always visible to GDB. */
	if (uses_bp) {
		bp_suspend(addr);
		kgdb.stop_kind = KGDB_STOP_SWBP;
		kgdb.stop_addr = addr;
		return 1;
	}

	kgdb.stop_kind = KGDB_STOP_STEP;
	kgdb.stop_addr = addr;
	if (!report) {
		kgdb.stop_kind = KGDB_STOP_NONE;
		bp_resume_all();
	}
	return report;
}

void cancel_step(void)
{
	if (!kgdb.step_active)
		return;
	if (!kgdb.step_uses_bp &&
	    insn_write(kgdb.step_addr, (u32)kgdb.step_saved_insn))
		printk(KERN_ERR "kgdbstub: failed to remove temp BP at %08lx\n",
		       kgdb.step_addr);
	kgdb.step_active = 0;
	kgdb.step_report = 0;
	kgdb.step_uses_bp = 0;
	kgdb.step_rearm_watch = 0;
	kgdb.step_from_addr = 0;
}

/* Called from trap_entry.S. Return zero to chain to the original vector. */
asmlinkage int kgdbstub_exception(struct pt_regs *regs, int exception_code)
{
	unsigned long addr;
	unsigned long flags;
	int report = 1, signal = 5, ret;

	if (kgdb.shutting_down) {
		if (exception_code == 9 && kgdb.step_emulated) {
			addr = break_address(regs);
			if (addr == (unsigned long)kgdbstub_step_trampoline) {
				regs->cp0_epc = kgdb.step_addr;
				regs->cp0_cause &= ~CAUSEF_BD;
				kgdb.step_emulated = 0;
				return 1;
			}
		}
		return 0;
	}

	if (exception_code == 9) {
		addr = break_address(regs);
		if (kgdb.step_emulated &&
		    addr == (unsigned long)kgdbstub_step_trampoline) {
			printk(KERN_DEBUG
			       "kgdbstub: control-step trampoline target=%08lx\n",
			       kgdb.step_addr);
			regs->cp0_epc = kgdb.step_addr;
			regs->cp0_cause &= ~CAUSEF_BD;
			kgdb.step_emulated = 0;
			kgdb.stop_kind = KGDB_STOP_STEP;
			kgdb.stop_addr = kgdb.step_addr;
			addr = kgdb.step_addr;
		} else if (kgdbstub_claim_interrupt(addr)) {
			regs->cp0_epc = addr + 4;
			regs->cp0_cause &= ~CAUSEF_BD;
			kgdb.stop_kind = KGDB_STOP_INTERRUPT;
			kgdb.stop_addr = addr;
			signal = 2;
		} else if (kgdb.step_active && addr == kgdb.step_addr)
			report = finish_temp_break(addr);
		else if (bp_is_ours(addr)) {
			if (bp_suspend(addr))
				return 0;
			kgdb.stop_kind = KGDB_STOP_SWBP;
			kgdb.stop_addr = addr;
		} else {
			return 0;
		}
	} else if (exception_code == 23) {
		if (!hwwp_any_active())
			return 0;
		addr = hwwp_hit_addr();
		kgdb.watch_type = hwwp_hit_type();
		if (read_c0_cause() & CAUSEF_WP)
			write_c0_cause(read_c0_cause() ^ CAUSEF_WP);
		hwwp_disable_all();
		kgdb.stop_kind = KGDB_STOP_WATCH;
		kgdb.stop_addr = addr;
	} else {
		return 0;
	}

	if (!report)
		return 1;

	/* Keep all other tasks away from debugger-owned BREAK instructions. */
	bp_suspend_all();

	/* A kernel thread must be able to run the TCP stack while this task sleeps. */
	if (in_atomic()) {
		if (printk_ratelimit())
			printk(KERN_ERR
			       "kgdbstub: trap at %08lx in atomic context; auto-continuing\n",
			       addr);
		save_regs(regs);
		if (setup_step(0, kgdb.stop_kind == KGDB_STOP_WATCH)) {
			if (kgdb.stop_kind == KGDB_STOP_SWBP)
				bp_remove(kgdb.stop_addr);
			if (kgdb.stop_kind == KGDB_STOP_WATCH)
				hwwp_rearm_all();
			kgdb.stop_kind = KGDB_STOP_NONE;
		}
		if (kgdb.stop_kind == KGDB_STOP_WATCH && !kgdb.step_active)
			hwwp_rearm_all();
		if (!kgdb.step_active)
			bp_resume_all();
		return 1;
	}

	/* Watch registers are CPU-global; never arm them while a task is parked. */
	hwwp_disable_all();
	save_regs(regs);
	kgdb.signal = signal;
	INIT_COMPLETION(kgdb.resume_event);
	kgdb.stopped = 1;
	complete(&kgdb.stop_event);
	for (;;) {
		wait_for_completion(&kgdb.resume_event);
		/*
		 * Install a temporary step breakpoint from the exception owner.
		 * The server task must never expose one while this owner is parked.
		 */
		local_irq_save(flags);
		if (kgdb.resume_step) {
			ret = setup_step(kgdb.resume_step_report,
					 kgdb.resume_step_rearm_watch);
			kgdb.resume_step = 0;
			kgdb.resume_step_report = 0;
			kgdb.resume_step_rearm_watch = 0;
			if (ret < 0) {
				local_irq_restore(flags);
				printk(KERN_ERR
				       "kgdbstub: cannot prepare step at %08lx: %d\n",
				       kgdb.regs[REG_EPC], ret);
				complete(&kgdb.stop_event);
				continue;
			}
		}
		break;
	}
	restore_regs(regs);
	/* Publish the resumed state atomically with deferred debug activation. */
	if (kgdb.resume_rearm_bp) {
		kgdb.resume_rearm_bp = 0;
		bp_resume_all();
	}
	if (kgdb.resume_rearm_watch) {
		kgdb.resume_rearm_watch = 0;
		hwwp_rearm_all();
	}
	kgdb.stopped = 0;
	local_irq_restore(flags);
	return 1;
}

/*
 * Locate exception_handlers[] by decoding the live EBase+0x180 dispatcher.
 * The dispatcher materializes the table base with LUI k0 followed shortly by
 * LW k0,lo(k0). This avoids calling set_except_vector(), which is __init in
 * stock 2.6.36 and normally dead by the time a module loads.
 */
static unsigned long *find_exception_table(void)
{
	u32 code[64];
	unsigned long ebase, candidate;
	int i, j;

	if (vector_table)
		return (unsigned long *)vector_table;

	ebase = read_c0_ebase() & ~0xfffUL;
	if (probe_kernel_read(code, (void *)(ebase + 0x180), sizeof(code)))
		return NULL;

	for (i = 0; i < 60; i++) {
		if ((code[i] & 0xffff0000U) != 0x3c1a0000U) /* lui k0,imm */
			continue;
		for (j = i + 1; j <= i + 4; j++) {
			if ((code[j] & 0xffff0000U) != 0x8f5a0000U) /* lw k0,imm(k0) */
				continue;
			candidate = ((code[i] & 0xffff) << 16) +
				    signext16(code[j]);
			if (candidate >= 0x80000000UL && !(candidate & 3))
				return (unsigned long *)candidate;
		}
	}
	return NULL;
}

static int vector_write(int index, unsigned long value)
{
	unsigned long flags;
	int ret;

	local_irq_save(flags);
	ret = probe_kernel_write(&exception_table[index], &value, sizeof(value));
	__asm__ __volatile__("sync" : : : "memory");
	local_irq_restore(flags);
	return ret;
}

int trap_hook_init(void)
{
	unsigned long entries[32];
	int ret;

	exception_table = find_exception_table();
	if (!exception_table)
		return -ENOENT;
	if (probe_kernel_read(entries, exception_table, sizeof(entries)))
		return -EFAULT;
	if (entries[9] < 0x80000000UL || entries[23] < 0x80000000UL)
		return -EINVAL;

	kgdbstub_orig_bp_vector = entries[9];
	kgdbstub_orig_watch_vector = entries[23];
	ret = vector_write(9, (unsigned long)kgdbstub_bp_entry);
	if (ret)
		return ret;
	ret = vector_write(23, (unsigned long)kgdbstub_watch_entry);
	if (ret) {
		vector_write(9, kgdbstub_orig_bp_vector);
		return ret;
	}

	printk(KERN_INFO
	       "kgdbstub: vectors hooked table=%p bp=%08lx watch=%08lx\n",
	       exception_table, kgdbstub_orig_bp_vector,
	       kgdbstub_orig_watch_vector);
	return 0;
}

void trap_hook_cleanup(void)
{
	unsigned long handler;

	if (!exception_table)
		return;
	if (!probe_kernel_read(&handler, &exception_table[9], sizeof(handler)) &&
	    handler == (unsigned long)kgdbstub_bp_entry)
		vector_write(9, kgdbstub_orig_bp_vector);
	if (!probe_kernel_read(&handler, &exception_table[23], sizeof(handler)) &&
	    handler == (unsigned long)kgdbstub_watch_entry)
		vector_write(23, kgdbstub_orig_watch_vector);
	exception_table = NULL;
	printk(KERN_INFO "kgdbstub: original exception vectors restored\n");
}
