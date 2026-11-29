/* MIPS Break/Watch vector hooks and software single-step machinery. */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/hardirq.h>
#include <linux/uaccess.h>
#include <linux/smp.h>
#include <linux/jiffies.h>
#include <linux/delay.h>
#include <linux/version.h>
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

static int allow_atomic;
module_param(allow_atomic, int, 0644);
MODULE_PARM_DESC(allow_atomic,
	"allow breakpoint stops in atomic context (0=auto-continue, 1=park)");

#if KGDBSTUB_TARGET_SMP
static atomic_t trap_owner = ATOMIC_INIT(-1);

static int trap_try_claim(void)
{
	return atomic_cmpxchg(&trap_owner, -1, smp_processor_id()) == -1;
}

static void trap_release(void)
{
	smp_wmb();
	atomic_set(&trap_owner, -1);
}

static int wait_for_suspended_breakpoint(unsigned long addr)
{
	while (bp_is_ours(addr) && atomic_read(&trap_owner) != -1)
		cpu_relax();
	return !bp_is_ours(addr);
}

static int wait_for_finished_step(unsigned long addr)
{
	while (READ_ONCE(kgdb.step_active) &&
	       READ_ONCE(kgdb.step_addr) == addr &&
	       atomic_read(&trap_owner) != -1)
		cpu_relax();
	smp_rmb();
	return !READ_ONCE(kgdb.step_active) ||
	       READ_ONCE(kgdb.step_addr) != addr;
}
#else
static int trap_try_claim(void)
{
	return 1;
}

static void trap_release(void)
{
}
#endif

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

/* Called by trap_entry.S after the kernel's standard STI transition. */
asmlinkage int kgdbstub_trace_exception(struct pt_regs *regs,
					int exception_code)
{
	unsigned long addr;

	if (exception_code != 9)
		return 0;
	addr = break_address(regs);
	selftest_record_trace(addr);
	return trace_handle_break(regs, addr);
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
	case 0x11: /* COP1 */
	case 0x12: /* COP2 */
		if (rs == 0x08)
			return 0;
		break;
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
	if (trace_is_registered(next))
		return -EBUSY;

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
	smp_wmb();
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
	unsigned long timeout;
	int cleanup_error = 0, report = 1, signal = 5, timed_out = 0, ret;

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
		selftest_record_break(addr);
#if KGDBSTUB_TARGET_SMP
		if (!trap_try_claim()) {
			if (kgdb.step_active && addr == kgdb.step_addr &&
			    wait_for_finished_step(addr))
				return 1;
			if (bp_is_registered(addr)) {
				wait_for_suspended_breakpoint(addr);
				return 1;
			}
			if (kgdb.step_active && addr == kgdb.step_addr)
				return 1;
			if (kgdbstub_claim_interrupt(addr)) {
				regs->cp0_epc = addr + 4;
				regs->cp0_cause &= ~CAUSEF_BD;
				return 1;
			}
			return 0;
		}
#else
		trap_try_claim();
#endif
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
		} else if (kgdb.step_active && addr == kgdb.step_addr)
			report = finish_temp_break(addr);
		else if (bp_is_ours(addr)) {
			if (bp_suspend(addr)) {
				trap_release();
				return 0;
			}
			kgdb.stop_kind = KGDB_STOP_SWBP;
			kgdb.stop_addr = addr;
		} else if (bp_is_registered(addr)) {
			/* Another CPU has restored this instruction; retry it. */
			trap_release();
			return 1;
		} else if (kgdbstub_claim_interrupt(addr)) {
			regs->cp0_epc = addr + 4;
			regs->cp0_cause &= ~CAUSEF_BD;
			kgdb.stop_kind = KGDB_STOP_INTERRUPT;
			kgdb.stop_addr = addr;
			signal = 2;
		} else {
			trap_release();
			return 0;
		}
	} else if (exception_code == 23) {
		if (!hwwp_any_active())
			return 0;
		addr = hwwp_hit_addr();
		selftest_record_watch(addr);
		if (!trap_try_claim()) {
#if KGDBSTUB_HW_WATCHPOINTS
			if (read_c0_cause() & CAUSEF_WP)
				write_c0_cause(read_c0_cause() ^ CAUSEF_WP);
			write_c0_watchlo0(0);
			write_c0_watchlo1(0);
			write_c0_watchlo2(0);
			write_c0_watchlo3(0);
#endif
			return 1;
		}
		kgdb.watch_type = hwwp_hit_type();
		if (read_c0_cause() & CAUSEF_WP)
			write_c0_cause(read_c0_cause() ^ CAUSEF_WP);
		hwwp_disable_all();
		kgdb.stop_kind = KGDB_STOP_WATCH;
		kgdb.stop_addr = addr;
	} else {
		return 0;
	}

	if (!report) {
		trap_release();
		return 1;
	}

	/* Keep all other tasks away from debugger-owned BREAK instructions. */
	bp_suspend_all();

	/* A kernel thread must be able to run the TCP stack while this task sleeps. */
	if (in_atomic() && !allow_atomic) {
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
			kgdb.stop_kind = KGDB_STOP_NONE;
		if (!kgdb.step_active)
			bp_resume_all();
		trap_release();
		return 1;
	}

	/* Watch registers are CPU-global; never arm them while a task is parked. */
	hwwp_disable_all();
	save_regs(regs);
	kgdb.signal = signal;
#if LINUX_VERSION_CODE >= KERNEL_VERSION(3, 13, 0)
	reinit_completion(&kgdb.resume_event);
#else
	INIT_COMPLETION(kgdb.resume_event);
#endif
	kgdb.resume_step = 0;
	kgdb.resume_step_report = 0;
	kgdb.resume_step_rearm_watch = 0;
	kgdb.resume_rearm_bp = 0;
	kgdb.resume_rearm_watch = 0;
	kgdb.stop_epoch++;
	if (!kgdb.stop_epoch)
		kgdb.stop_epoch++;
	atomic_set(&kgdb.resume_owner, KGDB_RESUME_WAITING);
	smp_wmb();
	WRITE_ONCE(kgdb.stopped, 1);
	complete(&kgdb.stop_event);
	for (;;) {
		/* Watchpoint fan-out needs explicit cleanup; keep its old policy. */
		timeout = kgdb.stop_kind == KGDB_STOP_WATCH ? 0 :
			stop_timeout_ticks();
		if (in_atomic()) {
			/*
			 * Bug #6 fix: allow_atomic=1 lets traps reach
			 * the park path from atomic context.  schedule()
			 * would BUG here, so bounded spin-wait instead.
			 */
			unsigned long spin_deadline = jiffies +
				(timeout ? timeout : HZ);
			while (!try_wait_for_completion(&kgdb.resume_event)) {
				if (time_after(jiffies, spin_deadline)) {
					ret = atomic_cmpxchg(
						&kgdb.resume_owner,
						KGDB_RESUME_WAITING,
						KGDB_RESUME_TIMEOUT);
					if (ret == KGDB_RESUME_WAITING) {
						timed_out = 1;
						break;
					}
					if (ret == KGDB_RESUME_GDB) {
						spin_deadline = jiffies + HZ;
						continue;
					}
				}
				cpu_relax();
			}
		} else if (!timeout) {
			wait_for_completion(&kgdb.resume_event);
		} else if (!wait_for_completion_timeout(&kgdb.resume_event,
							 timeout)) {
			ret = atomic_cmpxchg(&kgdb.resume_owner,
					      KGDB_RESUME_WAITING,
					      KGDB_RESUME_TIMEOUT);
			if (ret == KGDB_RESUME_WAITING)
				timed_out = 1;
			else if (ret == KGDB_RESUME_GDB)
				/* GDB claimed the epoch just before the timer edge. */
				wait_for_completion(&kgdb.resume_event);
		}
		/*
		 * Install a temporary step breakpoint from the exception owner.
		 * The server task must never expose one while this owner is parked.
		 */
		local_irq_save(flags);
		if (timed_out) {
			kgdb.resume_step = 0;
			kgdb.resume_step_report = 0;
			kgdb.resume_step_rearm_watch = 0;
			kgdb.resume_rearm_bp = 0;
			kgdb.resume_rearm_watch = 0;
			if (kgdb.stop_kind == KGDB_STOP_SWBP) {
				ret = bp_remove(kgdb.stop_addr);
				if (ret && ret != -ENOENT) {
					cleanup_error = ret;
					bp_remove_all();
				}
			}
			bp_resume_all();
			if (hwwp_any_active())
				hwwp_rearm_all();
			stop_timeout_record(kgdb.stop_epoch, cleanup_error);
			kgdb.stop_kind = KGDB_STOP_NONE;
			break;
		}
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
				atomic_set(&kgdb.resume_owner,
					   KGDB_RESUME_WAITING);
				smp_wmb();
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
	WRITE_ONCE(kgdb.stopped, 0);
	smp_wmb();
	atomic_set(&kgdb.resume_owner, KGDB_RESUME_IDLE);
	local_irq_restore(flags);
	trap_release();
	complete(&kgdb.resumed_event);
	flush_deferred_insns();
	/* Release deterministic workers only after every CPU sees rearmed code. */
	selftest_release_break_workers();
	return 1;
}

/*
 * Locate exception_handlers[] by decoding the live EBase+0x180 dispatcher.
 * The dispatcher materializes the table base with LUI k0 followed shortly by
 * LW k0,lo(k0). This avoids calling set_except_vector(), which is __init in
 * stock 2.6.36 and normally dead by the time a module loads.
 */
static int plausible_exception_table(unsigned long candidate)
{
	unsigned long entries[32];
	int i;

	if (candidate < 0x80000000UL || (candidate & 3))
		return 0;
	if (probe_kernel_read(entries, (void *)candidate, sizeof(entries)))
		return 0;
	for (i = 0; i < 32; i++) {
		if (entries[i] < 0x80000000UL || (entries[i] & 3))
			return 0;
	}
	return 1;
}

static int has_cause_index_addu(u32 *code, int start, int end, u32 base_reg)
{
	int k;
	u32 funct, rs, rt;

	for (k = start; k < end; k++) {
		if ((code[k] >> 26) != 0)
			continue;
		funct = code[k] & 0x3f;
		if (funct != 0x21 && funct != 0x20)
			continue;
		rs = (code[k] >> 21) & 0x1f;
		rt = (code[k] >> 16) & 0x1f;
		if (rs == base_reg || rt == base_reg)
			return 1;
	}
	return 0;
}

static unsigned long *find_exception_table(void)
{
	u32 code[64];
	unsigned long ebase, candidate, base;
	u32 insn, op, rs, rt, base_reg;
	int i, j;

	if (vector_table)
		return (unsigned long *)vector_table;

	ebase = read_c0_ebase() & ~0xfffUL;
	if (probe_kernel_read(code, (void *)(ebase + 0x180), sizeof(code)))
		return NULL;

	for (i = 0; i < 60; i++) {
		insn = code[i];
		if ((insn >> 26) != 0x0f) /* LUI base,imm */
			continue;
		base_reg = (insn >> 16) & 0x1f;
		base = (insn & 0xffff) << 16;
		for (j = i + 1; j <= i + 6 && j < 64; j++) {
			insn = code[j];
			op = insn >> 26;
			rs = (insn >> 21) & 0x1f;
			rt = (insn >> 16) & 0x1f;
			if ((op == 0x09 || op == 0x08) && rs == base_reg &&
			    rt == base_reg) {
				base += signext16(insn);
				continue;
			}
			if (op == 0x0d && rs == base_reg && rt == base_reg) {
				base |= insn & 0xffff;
				continue;
			}
			if (op != 0x23 || rt != 26 || rs != base_reg)
				continue;
			if (!has_cause_index_addu(code, i + 1, j, base_reg))
				continue;
			candidate = base + signext16(insn);
			if (plausible_exception_table(candidate))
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
	if (!ret)
		flush_insn((unsigned long)&exception_table[index]);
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
	if (!plausible_exception_table((unsigned long)exception_table))
		return -EINVAL;

	kgdbstub_orig_bp_vector = entries[9];
	kgdbstub_orig_watch_vector = entries[23];
	ret = vector_write(9, (unsigned long)kgdbstub_bp_entry);
	if (ret)
		return ret;
#if KGDBSTUB_HW_WATCHPOINTS
	ret = vector_write(23, (unsigned long)kgdbstub_watch_entry);
	if (ret) {
		vector_write(9, kgdbstub_orig_bp_vector);
		return ret;
	}
#endif

#if KGDBSTUB_HW_WATCHPOINTS
	printk(KERN_INFO
	       "kgdbstub: vectors hooked table=%p bp=%08lx watch=%08lx\n",
	       exception_table, kgdbstub_orig_bp_vector,
	       kgdbstub_orig_watch_vector);
#else
	printk(KERN_INFO
	       "kgdbstub: break vector hooked table=%p bp=%08lx; watchpoints disabled\n",
	       exception_table, kgdbstub_orig_bp_vector);
#endif
	return 0;
}

void trap_hook_cleanup(void)
{
	unsigned long handler;

	if (!exception_table)
		return;
#if KGDBSTUB_TARGET_SMP
	while (atomic_read(&trap_owner) != -1)
		msleep(1);
#endif
	synchronize_sched();
	if (!probe_kernel_read(&handler, &exception_table[9], sizeof(handler)) &&
	    handler == (unsigned long)kgdbstub_bp_entry)
		vector_write(9, kgdbstub_orig_bp_vector);
#if KGDBSTUB_HW_WATCHPOINTS
	if (!probe_kernel_read(&handler, &exception_table[23], sizeof(handler)) &&
	    handler == (unsigned long)kgdbstub_watch_entry)
		vector_write(23, kgdbstub_orig_watch_vector);
#endif
	exception_table = NULL;
	printk(KERN_INFO "kgdbstub: original exception vectors restored\n");
}
