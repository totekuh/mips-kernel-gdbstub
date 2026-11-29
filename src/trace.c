/* Trap-local software tracepoint with durable /proc reporting. */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/jiffies.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/kthread.h>
#include <linux/delay.h>
#include <linux/smp.h>
#include <linux/uaccess.h>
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

#define TRACE_RING_CAPACITY 64
#define TRACE_DEREF_MAX 256

struct trace_record {
	unsigned long sequence;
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
	unsigned long timestamp;
	unsigned long deref_addr;
	unsigned long deref_size;
	unsigned long deref_captured;
	int deref_error;
	unsigned char deref_data[TRACE_DEREF_MAX];
};

static unsigned long trace_addr;
module_param(trace_addr, ulong, 0400);
MODULE_PARM_DESC(trace_addr, "kernel instruction trace address");

static int trace_once;
module_param(trace_once, int, 0400);
MODULE_PARM_DESC(trace_once, "require one-shot trace policy for trace_addr");

static int trace_count = -1;
module_param(trace_count, int, 0400);
MODULE_PARM_DESC(trace_count,
	"trace hits to capture (-1=use trace_once, 0=unlimited, maximum 64)");

static int trace_deref_reg = -1;
module_param(trace_deref_reg, int, 0400);
MODULE_PARM_DESC(trace_deref_reg,
	"register number used as the memory-capture base (-1=disabled)");

static int trace_deref_offset;
module_param(trace_deref_offset, int, 0400);
MODULE_PARM_DESC(trace_deref_offset, "signed offset added to the capture base");

static unsigned long trace_deref_size;
module_param(trace_deref_size, ulong, 0400);
MODULE_PARM_DESC(trace_deref_size,
	"bytes to capture from the dereference base (maximum 256)");

static int trace_selftest;
module_param(trace_selftest, int, 0400);
MODULE_PARM_DESC(trace_selftest,
	"selftest trace target: 1=ordinary instruction, 2=branch instruction");

static unsigned long trace_restore_delay_ms = 100;
module_param(trace_restore_delay_ms, ulong, 0400);
MODULE_PARM_DESC(trace_restore_delay_ms,
	"delay before deferred instruction restore (maximum 60000 ms)");

static atomic_t trace_state = ATOMIC_INIT(TRACE_DISABLED);
static atomic_t trace_collisions = ATOMIC_INIT(0);
static atomic_t trace_hit_count = ATOMIC_INIT(0);
static unsigned long trace_saved_insn;
static struct trace_record trace_ring[TRACE_RING_CAPACITY];
static DEFINE_SPINLOCK(trace_ring_lock);
static struct task_struct *trace_restore_thread;
static int trace_branch;
static struct proc_dir_entry *trace_proc;
static unsigned long trace_limit;
static int trace_restore_error;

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

static int trace_uses_k0_k1(u32 insn)
{
	unsigned rs = (insn >> 21) & 0x1f;
	unsigned rt = (insn >> 16) & 0x1f;
	unsigned rd = (insn >> 11) & 0x1f;
	return rs == 26 || rs == 27 || rt == 26 || rt == 27 ||
	       rd == 26 || rd == 27;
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
	if (trace_uses_k0_k1(insn))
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
	if (!trace_branch)
		regs->cp0_status &= ~ST0_IE;
}

static int trace_restore_worker(void *unused)
{
	int ret, state;

	(void)unused;
	for (;;) {
		state = atomic_read(&trace_state);
		if (state == TRACE_DISARMING &&
		    atomic_cmpxchg(&trace_state, TRACE_DISARMING,
				   TRACE_RESTORING) == TRACE_DISARMING) {
			/* Let the interrupted hot path leave its driver lock domain. */
			if (trace_restore_delay_ms)
				msleep(trace_restore_delay_ms);
			ret = insn_write(trace_addr, (u32)trace_saved_insn);
			trace_restore_error = ret;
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

static int trace_snapshot(unsigned long sequence,
			  struct trace_record *snapshot)
{
	struct trace_record *record;
	unsigned long marker;

	record = &trace_ring[sequence % TRACE_RING_CAPACITY];
	marker = READ_ONCE(record->sequence);
	if (marker != sequence + 1)
		return 0;
	smp_rmb();
	memcpy(snapshot, record, sizeof(*snapshot));
	smp_rmb();
	return READ_ONCE(record->sequence) == marker;
}

static void trace_print_record(struct seq_file *file,
			       struct trace_record *record)
{
	unsigned long i;

	seq_printf(file,
		   "record: %lu\n"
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
		   "timestamp: %lu\n"
		   "deref_addr: 0x%08lx\n"
		   "deref_size: %lu\n"
		   "deref_captured: %lu\n"
		   "deref_error: %d\n"
		   "restore_error: %d\n"
		   "deref_data: ",
		   record->sequence - 1, record->cpu, record->break_addr,
		   record->epc, record->cause, record->status,
		   record->trap_status,
		   !!((record->trap_status & ST0_EXL) ||
		      !(record->trap_status & ST0_IE)),
		   record->a0, record->a1, record->a2, record->a3,
		   record->sp, record->ra, record->timestamp,
		   record->deref_addr, record->deref_size,
		   record->deref_captured, record->deref_error,
		   trace_restore_error);
	if (!record->deref_captured) {
		seq_printf(file, "-\n");
		return;
	}
	for (i = 0; i < record->deref_captured; i++)
		seq_printf(file, "%02x", record->deref_data[i]);
	seq_printf(file, "\n");
}

static int trace_proc_show(struct seq_file *file, void *unused)
{
	u32 current_insn = 0;
	int current_error = 0;
	int state = atomic_read(&trace_state);
	int total = atomic_read(&trace_hit_count);
	unsigned long first;
	unsigned long sequence;
	struct trace_record snapshot;

	(void)unused;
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
		   "trace_count: %d\n"
		   "capture_limit: %lu\n"
		   "hit_count: %d\n"
		   "record_count: %lu\n"
		   "collision_count: %d\n"
		   "record_valid: %u\n",
		   trace_addr != 0,
		   trace_limit == 1 ? "once" :
		   (trace_addr ? "multi" : "none"),
		   trace_state_name(state), trace_restore_delay_ms,
		   trace_addr, trace_saved_insn,
		   current_insn, current_error,
		   trace_count, trace_limit, total,
		   (unsigned long)(total > TRACE_RING_CAPACITY ?
			TRACE_RING_CAPACITY : total),
		   atomic_read(&trace_collisions), total > 0);
	seq_printf(file,
		   "trace_deref_reg: %d\n"
		   "trace_deref_offset: %d\n"
		   "trace_deref_size: %lu\n"
		   "restore_error: %d\n",
		   trace_deref_reg, trace_deref_offset, trace_deref_size,
		   trace_restore_error);
	if (total <= 0)
		return 0;
	first = total > TRACE_RING_CAPACITY ?
		(unsigned long)total - TRACE_RING_CAPACITY : 0;
	for (sequence = first; sequence < (unsigned long)total; sequence++)
		if (trace_snapshot(sequence, &snapshot))
			trace_print_record(file, &snapshot);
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

static int trace_reserve_hit(unsigned long *sequence)
{
	int observed = atomic_read(&trace_hit_count);

	for (;;) {
		if (trace_limit && (unsigned long)observed >= trace_limit)
			return 0;
		if (observed < 0 || observed == INT_MAX)
			return 0;
		if (atomic_cmpxchg(&trace_hit_count, observed, observed + 1) ==
		    observed) {
			*sequence = (unsigned long)observed;
			return 1;
		}
		observed = atomic_read(&trace_hit_count);
	}
}

static void trace_capture_deref(struct trace_record *record,
				struct pt_regs *regs)
{
	unsigned long address;
	unsigned long offset;
	unsigned long i;
	unsigned char byte;
	int ret;

	if (!trace_deref_size)
		return;
	address = regs->regs[trace_deref_reg];
	offset = trace_deref_offset;
	record->deref_addr = address + offset;
	record->deref_size = trace_deref_size;
	memset(record->deref_data, 0, trace_deref_size);
	for (i = 0; i < trace_deref_size; i++) {
		ret = probe_kernel_read(&byte,
					(void *)(record->deref_addr + i), 1);
		if (ret) {
			record->deref_error = ret;
			break;
		}
		record->deref_data[i] = byte;
		record->deref_captured++;
	}
}

static int trace_capture(struct pt_regs *regs, unsigned long addr,
			 unsigned long sequence)
{
	struct trace_record *record;
	unsigned long flags;
	unsigned long trap_status = regs->cp0_status;

	record = &trace_ring[sequence % TRACE_RING_CAPACITY];
	spin_lock_irqsave(&trace_ring_lock, flags);
	WRITE_ONCE(record->sequence, 0);
	smp_wmb();
	record->cpu = smp_processor_id();
	record->break_addr = addr;
	record->epc = regs->cp0_epc;
	record->cause = regs->cp0_cause;
	record->status = regs->cp0_status;
	record->trap_status = trap_status;
	record->a0 = regs->regs[4];
	record->a1 = regs->regs[5];
	record->a2 = regs->regs[6];
	record->a3 = regs->regs[7];
	record->sp = regs->regs[29];
	record->ra = regs->regs[31];
	record->timestamp = jiffies;
	record->deref_addr = 0;
	record->deref_size = 0;
	record->deref_captured = 0;
	record->deref_error = 0;
	trace_capture_deref(record, regs);
	smp_wmb();
	WRITE_ONCE(record->sequence, sequence + 1);
	spin_unlock_irqrestore(&trace_ring_lock, flags);
	return 1;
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
	int state, captured;
	unsigned long sequence;

	if (!trace_addr || addr != trace_addr)
		return 0;

	for (;;) {
		state = atomic_read(&trace_state);
		switch (state) {
		case TRACE_ARMED:
			if (trace_limit != 1) {
				captured = trace_reserve_hit(&sequence);
				if (captured)
					trace_capture(regs, addr, sequence);
				if (trace_limit &&
				    (unsigned long)atomic_read(&trace_hit_count) >=
				    trace_limit)
					atomic_cmpxchg(&trace_state, TRACE_ARMED,
						       TRACE_DISARMING);
				trace_redirect(regs);
				return 1;
			}
			if (atomic_cmpxchg(&trace_state, TRACE_ARMED,
					   TRACE_CLAIMED) != TRACE_ARMED)
				continue;
			captured = trace_reserve_hit(&sequence);
			if (captured)
				trace_capture(regs, addr, sequence);
			trace_redirect(regs);
			if (trace_limit &&
			    (unsigned long)atomic_read(&trace_hit_count) >= trace_limit)
				atomic_set(&trace_state, TRACE_DISARMING);
			else
				atomic_set(&trace_state, TRACE_ARMED);
			return 1;

		case TRACE_INSTALLING:
		case TRACE_DISARMING:
			atomic_inc(&trace_collisions);
			smp_rmb();
			trace_redirect(regs);
			return 1;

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
			return 1;
		}
	}
}

int trace_init(void)
{
	u32 saved;
	int ret;

	memset(trace_ring, 0, sizeof(trace_ring));
	trace_saved_insn = 0;
	trace_branch = 0;
	trace_restore_thread = NULL;
	trace_limit = 0;
	trace_restore_error = 0;
	atomic_set(&trace_collisions, 0);
	atomic_set(&trace_hit_count, 0);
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

	if (trace_count < -1 || trace_count > TRACE_RING_CAPACITY) {
		ret = -EINVAL;
		goto out_proc;
	}
	if (trace_count >= 0 && trace_once) {
		ret = -EINVAL;
		goto out_proc;
	}
	if (!trace_addr && !trace_once && trace_count < 0)
		return 0;
	if (!trace_addr || (trace_count < 0 && trace_once != 1)) {
		ret = -EINVAL;
		goto out_proc;
	}
	trace_limit = trace_count >= 0 ? (unsigned long)trace_count : 1;
	if (trace_deref_reg < -1 || trace_deref_reg >= NUM_GPR ||
	    trace_deref_size > TRACE_DEREF_MAX ||
	    (trace_deref_size && trace_deref_reg < 0)) {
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
	{
		u32 prev_insn;
		if (!insn_read(trace_addr - sizeof(u32), &prev_insn) &&
		    trace_is_control(prev_insn)) {
			ret = -EOPNOTSUPP;
			goto out_proc;
		}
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
	       "kgdbstub: trace armed addr=%08lx insn=%08x count=%lu\n",
	       trace_addr, saved, trace_limit);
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

int trace_cleanup(void)
{
	int ret, state;

	if (trace_proc) {
		remove_proc_entry("kgdbstub_trace", NULL);
		trace_proc = NULL;
	}
	if (!trace_addr)
		return 0;

	for (;;) {
		state = atomic_read(&trace_state);
		if (state == TRACE_ARMED) {
			if (atomic_cmpxchg(&trace_state, TRACE_ARMED,
					   TRACE_DISARMING) != TRACE_ARMED)
				continue;
			continue;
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
		flush_insn(trace_addr);
		flush_deferred_insns();
	}
	flush_deferred_insns();
	if (atomic_read(&trace_state) == TRACE_FAILED) {
		ret = insn_write(trace_addr, (u32)trace_saved_insn);
		if (!ret) {
			flush_insn(trace_addr);
			atomic_set(&trace_state, TRACE_COMPLETE);
		}
	}
	if (trace_restore_thread) {
		kthread_stop(trace_restore_thread);
		trace_restore_thread = NULL;
	}
	if (atomic_read(&trace_state) == TRACE_FAILED)
		return -EIO;
	return 0;
}
