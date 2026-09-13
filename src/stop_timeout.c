/* Optional fail-safe for a debugger stop whose client cannot resume it. */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/jiffies.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/smp.h>

#include "kgdbstub.h"

struct timeout_record {
	unsigned long count;
	unsigned long epoch;
	unsigned long cpu;
	unsigned long stop_kind;
	unsigned long stop_addr;
	unsigned long signal;
	unsigned long epc;
	unsigned long cause;
	unsigned long status;
	unsigned long a0;
	unsigned long a1;
	unsigned long a2;
	unsigned long a3;
	unsigned long sp;
	unsigned long ra;
	int cleanup_error;
	int valid;
};

static unsigned long stop_timeout_ms;
module_param(stop_timeout_ms, ulong, 0400);
MODULE_PARM_DESC(stop_timeout_ms,
	"automatic debugger-stop release timeout in ms (zero disables)");

static struct timeout_record timeout_record;
static struct proc_dir_entry *timeout_proc;

static const char *timeout_kind_name(unsigned long kind)
{
	switch (kind) {
	case KGDB_STOP_SWBP: return "software_breakpoint";
	case KGDB_STOP_STEP: return "step";
	case KGDB_STOP_WATCH: return "watchpoint";
	case KGDB_STOP_INTERRUPT: return "interrupt";
	default: return "none";
	}
}

unsigned long stop_timeout_ticks(void)
{
	unsigned long ticks;

	if (!stop_timeout_ms)
		return 0;
	/* The validated bound keeps this exact conversion inside 32-bit ulong. */
	ticks = (stop_timeout_ms * HZ + 999) / 1000;
	return ticks ? ticks : 1;
}

void stop_timeout_record(unsigned long epoch, int cleanup_error)
{
	unsigned long count = timeout_record.count + 1;

	timeout_record.valid = 0;
	smp_wmb();
	timeout_record.count = count;
	timeout_record.epoch = epoch;
	timeout_record.cpu = smp_processor_id();
	timeout_record.stop_kind = kgdb.stop_kind;
	timeout_record.stop_addr = kgdb.stop_addr;
	timeout_record.signal = kgdb.signal;
	timeout_record.epc = kgdb.regs[REG_EPC];
	timeout_record.cause = kgdb.regs[REG_CAUSE];
	timeout_record.status = kgdb.regs[REG_SR];
	timeout_record.a0 = kgdb.regs[4];
	timeout_record.a1 = kgdb.regs[5];
	timeout_record.a2 = kgdb.regs[6];
	timeout_record.a3 = kgdb.regs[7];
	timeout_record.sp = kgdb.regs[29];
	timeout_record.ra = kgdb.regs[31];
	timeout_record.cleanup_error = cleanup_error;
	smp_wmb();
	WRITE_ONCE(timeout_record.valid, 1);
}

static int timeout_proc_show(struct seq_file *file, void *unused)
{
	int valid = READ_ONCE(timeout_record.valid);

	(void)unused;
	if (valid)
		smp_rmb();
	seq_printf(file,
		   "enabled: %u\n"
		   "timeout_ms: %lu\n"
		   "timeout_count: %lu\n"
		   "record_valid: %u\n",
		   stop_timeout_ms != 0, stop_timeout_ms,
		   valid ? timeout_record.count : 0, valid);
	if (valid) {
		seq_printf(file,
			   "epoch: %lu\n"
			   "cpu: %lu\n"
			   "stop_kind: %s\n"
			   "stop_addr: 0x%08lx\n"
			   "signal: %lu\n"
			   "epc: 0x%08lx\n"
			   "cause: 0x%08lx\n"
			   "status: 0x%08lx\n"
			   "a0: 0x%08lx\n"
			   "a1: 0x%08lx\n"
			   "a2: 0x%08lx\n"
			   "a3: 0x%08lx\n"
			   "sp: 0x%08lx\n"
			   "ra: 0x%08lx\n"
			   "cleanup_error: %d\n",
			   timeout_record.epoch, timeout_record.cpu,
			   timeout_kind_name(timeout_record.stop_kind),
			   timeout_record.stop_addr, timeout_record.signal,
			   timeout_record.epc, timeout_record.cause,
			   timeout_record.status, timeout_record.a0,
			   timeout_record.a1, timeout_record.a2,
			   timeout_record.a3, timeout_record.sp,
			   timeout_record.ra, timeout_record.cleanup_error);
	}
	return 0;
}

static int timeout_proc_open(struct inode *inode, struct file *file)
{
	(void)inode;
	return single_open(file, timeout_proc_show, NULL);
}

static const struct file_operations timeout_proc_fops = {
	.owner = THIS_MODULE,
	.open = timeout_proc_open,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = single_release,
};

int stop_timeout_init(void)
{
	if (stop_timeout_ms > 600000)
		return -EINVAL;
	memset(&timeout_record, 0, sizeof(timeout_record));
	timeout_proc = proc_create("kgdbstub_timeout", 0444, NULL,
				   &timeout_proc_fops);
	return timeout_proc ? 0 : -ENOMEM;
}

void stop_timeout_cleanup(void)
{
	if (timeout_proc) {
		remove_proc_entry("kgdbstub_timeout", NULL);
		timeout_proc = NULL;
	}
}
