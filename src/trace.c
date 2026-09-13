/* One-shot, trap-local software tracepoint with durable /proc reporting. */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/kthread.h>
#include <linux/delay.h>
#include <linux/smp.h>
#include <asm/mipsregs.h>
#include <asm/ptrace.h>

#include "kgdbstub.h"

enum trace_state {
	TRACE_DISABLED = 0,
	TRACE_INSTALLING,
	TRACE_ARMED,
	TRACE_CLAIMED,
	TRACE_RESTORING,
	TRACE_COMPLETE,
	TRACE_DISARMING,
	TRACE_FAILED,
};

struct trace_record {
	unsigned long hit_count;
	unsigned long cpu;
	unsigned long break_addr;
	unsigned long epc;
	unsigned long cause;
	unsigned long status;
	unsigned long trap_status;
	unsigned long a0;
	unsigned long a1;
	unsigned long a2;
	unsigned long a3;
	unsigned long sp;
	unsigned long ra;
	int restore_error;
	int valid;
};

static unsigned long trace_addr;
module_param(trace_addr, ulong, 0400);
MODULE_PARM_DESC(trace_addr, "one-shot kernel instruction trace address");

static int trace_once;
module_param(trace_once, int, 0400);
MODULE_PARM_DESC(trace_once, "require one-shot trace policy for trace_addr");

static int trace_selftest;
module_param(trace_selftest, int, 0400);
MODULE_PARM_DESC(trace_selftest,
	"selftest trace target: 1=ordinary instruction, 2=branch instruction");

static unsigned long trace_restore_delay_ms = 100;
module_param(trace_restore_delay_ms, ulong, 0400);
MODULE_PARM_DESC(trace_restore_delay_ms,
	"delay before deferred one-shot instruction restore (maximum 60000 ms)");

static atomic_t trace_state = ATOMIC_INIT(TRACE_DISABLED);
static atomic_t trace_collisions = ATOMIC_INIT(0);
static unsigned long trace_saved_insn;
static struct trace_record trace_record;
static struct task_struct *trace_restore_thread;
static int trace_branch;
static struct proc_dir_entry *trace_proc;

static const char *trace_state_name(int state)
{
	switch (state) {
	case TRACE_DISABLED: return "disabled";
	case TRACE_INSTALLING: return "installing";
	case TRACE_ARMED: return "armed";
	case TRACE_CLAIMED: return "claimed";
	case TRACE_RESTORING: return "restoring";
	case TRACE_COMPLETE: return "complete";
	case TRACE_DISARMING: return "disarming";
	case TRACE_FAILED: return "failed";
	default: return "unknown";
	}
}

static int trace_is_supported_branch(u32 insn)
{
	u32 op = insn >> 26;

	return (op >= 0x04 && op <= 0x07) ||
	       (op >= 0x14 && op <= 0x17);
}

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

static int trace_prepare_resume(u32 insn)
{
	unsigned long resume = (unsigned long)kgdbstub_trace_resume;
	unsigned long next = trace_addr + sizeof(u32);
	u32 delay, words[3];
	int i, ret;

	trace_branch = trace_is_supported_branch(insn);
	if (trace_branch) {
		ret = insn_read(trace_addr + sizeof(u32), &delay);
		if (ret)
			return ret;
		return delay ? -EOPNOTSUPP : 0;
	}
	if (trace_is_control(insn))
		return -EOPNOTSUPP;

	words[0] = 0x3c1a0000U | ((next >> 16) & 0xffff); /* lui k0, hi */
	words[1] = 0x375a0000U | (next & 0xffff);         /* ori k0, k0, lo */
	words[2] = insn;
	for (i = 0; i < 3; i++) {
		ret = insn_write(resume + i * sizeof(u32), words[i]);
		if (ret)
			return ret;
	}
	return 0;
}

static unsigned long trace_branch_next(struct pt_regs *regs)
{
	u32 op = trace_saved_insn >> 26;
	u32 rs = (trace_saved_insn >> 21) & 0x1f;
	u32 rt = (trace_saved_insn >> 16) & 0x1f;
	long offset = (long)(s16)(trace_saved_insn & 0xffff) * 4;
	int taken = 0;

	switch (op) {
	case 0x04: case 0x14: taken = regs->regs[rs] == regs->regs[rt]; break;
	case 0x05: case 0x15: taken = regs->regs[rs] != regs->regs[rt]; break;
	case 0x06: case 0x16: taken = (s32)regs->regs[rs] <= 0; break;
	case 0x07: case 0x17: taken = (s32)regs->regs[rs] > 0; break;
	}
	return taken ? trace_addr + 4 + offset : trace_addr + 8;
}

static void trace_redirect(struct pt_regs *regs)
{
	regs->cp0_epc = trace_branch ? trace_branch_next(regs) :
		(unsigned long)kgdbstub_trace_resume;
	regs->cp0_cause &= ~CAUSEF_BD;
}

static int trace_restore_worker(void *unused)
{
	int ret, state;

	(void)unused;
	for (;;) {
		state = atomic_read(&trace_state);
		if (state == TRACE_CLAIMED &&
		    atomic_cmpxchg(&trace_state, TRACE_CLAIMED,
				   TRACE_RESTORING) == TRACE_CLAIMED) {
			/* Let the interrupted hot path leave its driver lock domain. */
			if (trace_restore_delay_ms)
				msleep(trace_restore_delay_ms);
			ret = insn_write(trace_addr, (u32)trace_saved_insn);
			trace_record.restore_error = ret;
			smp_wmb();
			atomic_set(&trace_state,
				   ret ? TRACE_FAILED : TRACE_COMPLETE);
			continue;
		}
		if (kthread_should_stop())
			break;
		msleep(1);
	}
	return 0;
}

static int trace_proc_show(struct seq_file *file, void *unused)
{
	u32 current_insn = 0;
	int current_error = 0;
	int state = atomic_read(&trace_state);
	int valid = READ_ONCE(trace_record.valid);

	(void)unused;
	if (valid)
		smp_rmb();
	if (trace_addr)
		current_error = insn_read(trace_addr, &current_insn);
	seq_printf(file,
		   "enabled: %u\n"
		   "policy: %s\n"
		   "state: %s\n"
		   "restore_delay_ms: %lu\n"
		   "trace_addr: 0x%08lx\n"
		   "saved_insn: 0x%08lx\n"
		   "current_insn: 0x%08x\n"
		   "current_error: %d\n"
		   "hit_count: %lu\n"
		   "collision_count: %d\n"
		   "record_valid: %u\n",
		   trace_addr != 0, trace_once ? "once" : "none",
		   trace_state_name(state), trace_restore_delay_ms,
		   trace_addr, trace_saved_insn,
		   current_insn, current_error,
		   valid ? trace_record.hit_count : 0,
		   atomic_read(&trace_collisions), valid);
	if (valid) {
		seq_printf(file,
			   "cpu: %lu\n"
			   "break_addr: 0x%08lx\n"
			   "epc: 0x%08lx\n"
			   "cause: 0x%08lx\n"
			   "status: 0x%08lx\n"
			   "trap_status: 0x%08lx\n"
			   "trap_irqs_masked: %u\n"
			   "a0: 0x%08lx\n"
			   "a1: 0x%08lx\n"
			   "a2: 0x%08lx\n"
			   "a3: 0x%08lx\n"
			   "sp: 0x%08lx\n"
			   "ra: 0x%08lx\n"
			   "restore_error: %d\n",
			   trace_record.cpu, trace_record.break_addr,
			   trace_record.epc, trace_record.cause,
			   trace_record.status, trace_record.trap_status,
			   !!((trace_record.trap_status & ST0_EXL) ||
			      !(trace_record.trap_status & ST0_IE)),
			   trace_record.a0,
			   trace_record.a1, trace_record.a2,
			   trace_record.a3, trace_record.sp,
			   trace_record.ra, trace_record.restore_error);
	}
	return 0;
}

static int trace_proc_open(struct inode *inode, struct file *file)
{
	(void)inode;
	return single_open(file, trace_proc_show, NULL);
}

static const struct file_operations trace_proc_fops = {
	.owner = THIS_MODULE,
	.open = trace_proc_open,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = single_release,
};

int trace_is_registered(unsigned long addr)
{
	return trace_addr && addr == trace_addr &&
	       atomic_read(&trace_state) != TRACE_DISABLED;
}

static void trace_capture(struct pt_regs *regs, unsigned long addr)
{
	trace_record.hit_count = 1;
	trace_record.cpu = smp_processor_id();
	trace_record.break_addr = addr;
	trace_record.epc = regs->cp0_epc;
	trace_record.cause = regs->cp0_cause;
	trace_record.status = regs->cp0_status;
	trace_record.trap_status = read_c0_status();
	trace_record.a0 = regs->regs[4];
	trace_record.a1 = regs->regs[5];
	trace_record.a2 = regs->regs[6];
	trace_record.a3 = regs->regs[7];
	trace_record.sp = regs->regs[29];
	trace_record.ra = regs->regs[31];
	trace_record.restore_error = 0;
	smp_wmb();
	WRITE_ONCE(trace_record.valid, 1);
}

/*
 * Return true when this BREAK belongs to the tracepoint.  Trap context only
 * captures state and redirects through the displaced-instruction trampoline.
 * The polling restore thread performs text patching and global cache work from
 * process context.  Ownership remains published until unload, so a stale
 * BREAK on any VPE follows the same safe redirect instead of falling through.
 */
int trace_handle_break(struct pt_regs *regs, unsigned long addr)
{
	int state;

	if (!trace_addr || addr != trace_addr)
		return 0;

	for (;;) {
		state = atomic_read(&trace_state);
		switch (state) {
		case TRACE_ARMED:
			if (atomic_cmpxchg(&trace_state, TRACE_ARMED,
					   TRACE_CLAIMED) != TRACE_ARMED)
				continue;
			trace_capture(regs, addr);
			trace_redirect(regs);
			return 1;

		case TRACE_INSTALLING:
		case TRACE_DISARMING:
			/* The owner is changing the instruction word on another CPU. */
			cpu_relax();
			continue;

		case TRACE_CLAIMED:
		case TRACE_RESTORING:
		case TRACE_COMPLETE:
			atomic_inc(&trace_collisions);
			smp_rmb();
			trace_redirect(regs);
			return 1;

		case TRACE_FAILED:
		case TRACE_DISABLED:
		default:
			return 0;
		}
	}
}

int trace_init(void)
{
	u32 saved;
	int ret;

	memset(&trace_record, 0, sizeof(trace_record));
	trace_saved_insn = 0;
	trace_branch = 0;
	trace_restore_thread = NULL;
	atomic_set(&trace_collisions, 0);
	atomic_set(&trace_state, TRACE_DISABLED);

	trace_proc = proc_create("kgdbstub_trace", 0444, NULL,
				 &trace_proc_fops);
	if (!trace_proc && (trace_addr || trace_selftest))
		return -ENOMEM;
	if (trace_selftest) {
		if (trace_addr || trace_selftest < 1 || trace_selftest > 2) {
			ret = -EINVAL;
			goto out_proc;
		}
		trace_addr = trace_selftest == 1 ?
			(unsigned long)kgdbstub_trace_test_ordinary :
			(unsigned long)kgdbstub_trace_test_branch;
	}

	if (!trace_addr && !trace_once)
		return 0;
	if (!trace_addr || trace_once != 1) {
		ret = -EINVAL;
		goto out_proc;
	}
	if (trace_restore_delay_ms > 60000) {
		ret = -EINVAL;
		goto out_proc;
	}
	if (trace_addr & 3) {
		ret = -EINVAL;
		goto out_proc;
	}
	ret = insn_read(trace_addr, &saved);
	if (ret)
		goto out_proc;
	if (saved == MIPS_BREAK_INSN) {
		ret = -EBUSY;
		goto out_proc;
	}

	trace_saved_insn = saved;
	ret = trace_prepare_resume(saved);
	if (ret)
		goto out_proc;
	trace_restore_thread = kthread_run(trace_restore_worker, NULL,
					   "kgdbstub-trace");
	if (IS_ERR(trace_restore_thread)) {
		ret = PTR_ERR(trace_restore_thread);
		trace_restore_thread = NULL;
		goto out_proc;
	}
	atomic_set(&trace_state, TRACE_INSTALLING);
	ret = insn_write(trace_addr, MIPS_BREAK_INSN);
	if (ret) {
		atomic_set(&trace_state, TRACE_DISABLED);
		goto out_thread;
	}
	smp_wmb();
	atomic_set(&trace_state, TRACE_ARMED);
	printk(KERN_INFO
	       "kgdbstub: one-shot trace armed addr=%08lx insn=%08x\n",
	       trace_addr, saved);
	return 0;

out_thread:
	kthread_stop(trace_restore_thread);
	trace_restore_thread = NULL;
out_proc:
	if (trace_proc) {
		remove_proc_entry("kgdbstub_trace", NULL);
		trace_proc = NULL;
	}
	return ret;
}

void trace_cleanup(void)
{
	int ret, state;

	if (trace_proc) {
		remove_proc_entry("kgdbstub_trace", NULL);
		trace_proc = NULL;
	}
	if (!trace_addr)
		return;

	for (;;) {
		state = atomic_read(&trace_state);
		if (state == TRACE_ARMED) {
			if (atomic_cmpxchg(&trace_state, TRACE_ARMED,
					   TRACE_DISARMING) != TRACE_ARMED)
				continue;
			ret = insn_write(trace_addr, (u32)trace_saved_insn);
			if (ret) {
				trace_record.restore_error = ret;
				atomic_set(&trace_state, TRACE_FAILED);
			} else {
				smp_wmb();
				atomic_set(&trace_state, TRACE_COMPLETE);
			}
			break;
		}
		if (state == TRACE_CLAIMED || state == TRACE_RESTORING ||
		    state == TRACE_INSTALLING ||
		    state == TRACE_DISARMING) {
			msleep(1);
			continue;
		}
		break;
	}

	if (atomic_read(&trace_state) == TRACE_COMPLETE) {
		/* No stale BREAK may survive after the vector is removed. */
		flush_insn(trace_addr);
		flush_deferred_insns();
	}
	flush_deferred_insns();
	if (atomic_read(&trace_state) == TRACE_FAILED) {
		ret = insn_write(trace_addr, (u32)trace_saved_insn);
		if (!ret)
			atomic_set(&trace_state, TRACE_COMPLETE);
	}
	if (trace_restore_thread) {
		kthread_stop(trace_restore_thread);
		trace_restore_thread = NULL;
	}
}
