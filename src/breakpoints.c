/* Software breakpoints and MIPS CP0 hardware data watchpoints. */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/uaccess.h>
#include <linux/spinlock.h>
#include <asm/mipsregs.h>
#include <asm/hazards.h>

#include "kgdbstub.h"

struct sw_breakpoint {
	unsigned long addr;
	u32 saved_insn;
	int active;
	int installed;
};

struct hw_watchpoint {
	unsigned long addr;
	int type;
	int active;
};

static struct sw_breakpoint bp_table[MAX_BREAKPOINTS];
static struct hw_watchpoint hwwp_table[4];
static DEFINE_SPINLOCK(bp_lock);
static int bp_all_suspended;

static int kernel_addr_ok(unsigned long addr, size_t len)
{
	if (addr < 0x80000000UL || !len)
		return 0;
	return addr + len >= addr;
}

int insn_read(unsigned long addr, u32 *insn)
{
	if ((addr & 3) || !kernel_addr_ok(addr, sizeof(*insn)))
		return -EINVAL;
	return probe_kernel_read(insn, (void *)addr, sizeof(*insn));
}

int insn_write(unsigned long addr, u32 insn)
{
	int ret;

	if ((addr & 3) || !kernel_addr_ok(addr, sizeof(insn)))
		return -EINVAL;
	ret = probe_kernel_write((void *)addr, &insn, sizeof(insn));
	if (!ret)
		flush_insn(addr);
	return ret;
}

/* Hit writeback/invalidate D, then invalidate I, for the containing line. */
void flush_insn(unsigned long addr)
{
	__asm__ __volatile__(
		".set push\n"
		".set mips32\n"
		"cache 0x15, 0(%0)\n"
		"sync\n"
		"cache 0x10, 0(%0)\n"
		"sync\n"
		".set pop\n"
		: : "r" (addr) : "memory");
}

int bp_init(void)
{
	memset(bp_table, 0, sizeof(bp_table));
	memset(hwwp_table, 0, sizeof(hwwp_table));
	bp_all_suspended = 0;
	return 0;
}

void bp_cleanup(void)
{
	hwwp_clear_all();
	bp_remove_all();
}

int bp_set(unsigned long addr)
{
	unsigned long flags;
	u32 old;
	int i, free_slot = -1, ret;

	if ((addr & 3) || !kernel_addr_ok(addr, 4))
		return -EINVAL;

	spin_lock_irqsave(&bp_lock, flags);
	for (i = 0; i < MAX_BREAKPOINTS; i++) {
		if (bp_table[i].active && bp_table[i].addr == addr) {
			spin_unlock_irqrestore(&bp_lock, flags);
			return 0;
		}
		if (!bp_table[i].active && free_slot < 0)
			free_slot = i;
	}
	if (free_slot < 0) {
		spin_unlock_irqrestore(&bp_lock, flags);
		return -ENOSPC;
	}

	ret = insn_read(addr, &old);
	if (!ret && !bp_all_suspended)
		ret = insn_write(addr, MIPS_BREAK_INSN);
	if (!ret) {
		bp_table[free_slot].addr = addr;
		bp_table[free_slot].saved_insn = old;
		bp_table[free_slot].active = 1;
		bp_table[free_slot].installed = !bp_all_suspended;
	}
	spin_unlock_irqrestore(&bp_lock, flags);
	return ret;
}

int bp_remove(unsigned long addr)
{
	unsigned long flags;
	int i, ret = -ENOENT;

	spin_lock_irqsave(&bp_lock, flags);
	for (i = 0; i < MAX_BREAKPOINTS; i++) {
		if (!bp_table[i].active || bp_table[i].addr != addr)
			continue;
		ret = 0;
		if (bp_table[i].installed)
			ret = insn_write(addr, bp_table[i].saved_insn);
		if (!ret)
			memset(&bp_table[i], 0, sizeof(bp_table[i]));
		break;
	}
	spin_unlock_irqrestore(&bp_lock, flags);
	return ret;
}

int bp_suspend(unsigned long addr)
{
	unsigned long flags;
	int i, ret = -ENOENT;

	spin_lock_irqsave(&bp_lock, flags);
	for (i = 0; i < MAX_BREAKPOINTS; i++) {
		if (!bp_table[i].active || bp_table[i].addr != addr)
			continue;
		if (!bp_table[i].installed)
			ret = 0;
		else {
			ret = insn_write(addr, bp_table[i].saved_insn);
			if (!ret)
				bp_table[i].installed = 0;
		}
		break;
	}
	spin_unlock_irqrestore(&bp_lock, flags);
	return ret;
}

void bp_remove_all(void)
{
	unsigned long flags;
	int i;

	spin_lock_irqsave(&bp_lock, flags);
	for (i = 0; i < MAX_BREAKPOINTS; i++) {
		if (!bp_table[i].active)
			continue;
		if (bp_table[i].installed)
			insn_write(bp_table[i].addr, bp_table[i].saved_insn);
		memset(&bp_table[i], 0, sizeof(bp_table[i]));
	}
	bp_all_suspended = 0;
	spin_unlock_irqrestore(&bp_lock, flags);
}

/*
 * Stop-the-debuggee is not stop-the-machine: the TCP kthread and the rest of
 * the kernel continue to run.  Remove every user breakpoint while a task is
 * parked so an unrelated task cannot enter a second debugger exception and
 * corrupt the single saved register frame.
 */
void bp_suspend_all(void)
{
	unsigned long flags;
	int i;

	spin_lock_irqsave(&bp_lock, flags);
	if (!bp_all_suspended) {
		for (i = 0; i < MAX_BREAKPOINTS; i++) {
			if (!bp_table[i].active || !bp_table[i].installed)
				continue;
			if (insn_write(bp_table[i].addr,
				       bp_table[i].saved_insn)) {
				printk(KERN_ERR
				       "kgdbstub: failed to suspend BP at %08lx\n",
				       bp_table[i].addr);
				continue;
			}
			bp_table[i].installed = 0;
		}
		bp_all_suspended = 1;
	}
	spin_unlock_irqrestore(&bp_lock, flags);
}

void bp_resume_all(void)
{
	unsigned long flags;
	int i;

	spin_lock_irqsave(&bp_lock, flags);
	if (bp_all_suspended) {
		for (i = 0; i < MAX_BREAKPOINTS; i++) {
			if (!bp_table[i].active || bp_table[i].installed)
				continue;
			if (insn_write(bp_table[i].addr, MIPS_BREAK_INSN)) {
				printk(KERN_ERR
				       "kgdbstub: failed to resume BP at %08lx\n",
				       bp_table[i].addr);
				continue;
			}
			bp_table[i].installed = 1;
		}
		bp_all_suspended = 0;
	}
	spin_unlock_irqrestore(&bp_lock, flags);
}

int bp_is_ours(unsigned long addr)
{
	unsigned long flags;
	int i, found = 0;

	spin_lock_irqsave(&bp_lock, flags);
	for (i = 0; i < MAX_BREAKPOINTS; i++) {
		if (bp_table[i].active && bp_table[i].installed &&
		    bp_table[i].addr == addr) {
			found = 1;
			break;
		}
	}
	spin_unlock_irqrestore(&bp_lock, flags);
	return found;
}

static void write_watchlo(int slot, unsigned long val)
{
	switch (slot) {
	case 0: write_c0_watchlo0(val); break;
	case 1: write_c0_watchlo1(val); break;
	case 2: write_c0_watchlo2(val); break;
	case 3: write_c0_watchlo3(val); break;
	}
	back_to_back_c0_hazard();
}

static unsigned long read_watchlo(int slot)
{
	switch (slot) {
	case 0: return read_c0_watchlo0();
	case 1: return read_c0_watchlo1();
	case 2: return read_c0_watchlo2();
	case 3: return read_c0_watchlo3();
	}
	return 0;
}

static void write_watchhi(int slot, unsigned long val)
{
	switch (slot) {
	case 0: write_c0_watchhi0(val); break;
	case 1: write_c0_watchhi1(val); break;
	case 2: write_c0_watchhi2(val); break;
	case 3: write_c0_watchhi3(val); break;
	}
	back_to_back_c0_hazard();
}

static unsigned long read_watchhi(int slot)
{
	switch (slot) {
	case 0: return read_c0_watchhi0();
	case 1: return read_c0_watchhi1();
	case 2: return read_c0_watchhi2();
	case 3: return read_c0_watchhi3();
	}
	return 0;
}

int hwwp_set(int slot, unsigned long addr, int type)
{
	unsigned long flags, actual_lo, actual_hi;

	if (slot < 0 || slot >= 4 || type < 1 || type > 3 ||
	    !kernel_addr_ok(addr, 1))
		return -EINVAL;

	spin_lock_irqsave(&bp_lock, flags);
	/* Writing ones clears stale I/R/W hit bits; G makes the match global. */
	write_watchlo(slot, 0);
	write_watchhi(slot, 0x40000007);
	write_watchlo(slot, (addr & ~7UL) | (type & 3));
	actual_lo = read_watchlo(slot);
	actual_hi = read_watchhi(slot);
	if ((actual_lo & type) != type) {
		write_watchlo(slot, 0);
		write_watchhi(slot, 0x40000007);
		spin_unlock_irqrestore(&bp_lock, flags);
		printk(KERN_WARNING
		       "kgdbstub: watch%d lacks requested IRW bits (lo=%08lx)\n",
		       slot, actual_lo);
		return -EOPNOTSUPP;
	}
	hwwp_table[slot].addr = addr;
	hwwp_table[slot].type = type;
	hwwp_table[slot].active = 1;
	/* Other kernel tasks keep running while GDB owns a stopped frame. */
	if (kgdb.stopped)
		write_watchlo(slot, 0);
	spin_unlock_irqrestore(&bp_lock, flags);
	printk(KERN_INFO
	       "kgdbstub: watch%d addr=%08lx type=%d lo=%08lx hi=%08lx\n",
	       slot, addr, type, actual_lo, actual_hi);
	return 0;
}

void hwwp_clear(int slot)
{
	unsigned long flags;

	if (slot < 0 || slot >= 4)
		return;
	spin_lock_irqsave(&bp_lock, flags);
	write_watchlo(slot, 0);
	write_watchhi(slot, 0x40000007);
	memset(&hwwp_table[slot], 0, sizeof(hwwp_table[slot]));
	spin_unlock_irqrestore(&bp_lock, flags);
}

int hwwp_add(unsigned long addr, int type)
{
	unsigned long flags;
	int i, free_slots = 0, ret = -ENOSPC;

	spin_lock_irqsave(&bp_lock, flags);
	for (i = 0; i < 4; i++) {
		if (hwwp_table[i].active && hwwp_table[i].addr == addr &&
		    hwwp_table[i].type == type) {
			spin_unlock_irqrestore(&bp_lock, flags);
			return 0;
		}
		if (!hwwp_table[i].active)
			free_slots |= 1 << i;
	}
	spin_unlock_irqrestore(&bp_lock, flags);
	for (i = 0; i < 4; i++) {
		if (!(free_slots & (1 << i)))
			continue;
		ret = hwwp_set(i, addr, type);
		if (!ret || ret != -EOPNOTSUPP)
			return ret;
	}
	return ret;
}

int hwwp_remove(unsigned long addr, int type)
{
	unsigned long flags;
	int i, found = -1;

	spin_lock_irqsave(&bp_lock, flags);
	for (i = 0; i < 4; i++) {
		if (hwwp_table[i].active && hwwp_table[i].addr == addr &&
		    hwwp_table[i].type == type) {
			found = i;
			break;
		}
	}
	spin_unlock_irqrestore(&bp_lock, flags);
	if (found < 0)
		return -ENOENT;
	hwwp_clear(found);
	return 0;
}

int hwwp_any_active(void)
{
	unsigned long flags;
	int i, active = 0;

	spin_lock_irqsave(&bp_lock, flags);
	for (i = 0; i < 4; i++)
		active |= hwwp_table[i].active;
	spin_unlock_irqrestore(&bp_lock, flags);
	return !!active;
}

unsigned long hwwp_hit_addr(void)
{
	unsigned long flags, fallback = 0, addr = 0;
	int i;

	spin_lock_irqsave(&bp_lock, flags);
	for (i = 0; i < 4; i++) {
		if (!hwwp_table[i].active)
			continue;
		if (!fallback)
			fallback = hwwp_table[i].addr;
		if (read_watchhi(i) & 7) {
			addr = hwwp_table[i].addr;
			break;
		}
	}
	spin_unlock_irqrestore(&bp_lock, flags);
	return addr ? addr : fallback;
}

int hwwp_hit_type(void)
{
	unsigned long flags;
	int i, fallback = 0, type = 0;

	spin_lock_irqsave(&bp_lock, flags);
	for (i = 0; i < 4; i++) {
		if (!hwwp_table[i].active)
			continue;
		if (!fallback)
			fallback = hwwp_table[i].type;
		if (read_watchhi(i) & 7) {
			type = hwwp_table[i].type;
			break;
		}
	}
	spin_unlock_irqrestore(&bp_lock, flags);
	return type ? type : fallback;
}

void hwwp_disable_all(void)
{
	unsigned long flags;
	int i;

	spin_lock_irqsave(&bp_lock, flags);
	for (i = 0; i < 4; i++)
		write_watchlo(i, 0);
	spin_unlock_irqrestore(&bp_lock, flags);
}

void hwwp_rearm_all(void)
{
	unsigned long flags;
	int i;

	spin_lock_irqsave(&bp_lock, flags);
	for (i = 0; i < 4; i++) {
		write_watchlo(i, 0);
		write_watchhi(i, 0x40000007);
		if (hwwp_table[i].active)
			write_watchlo(i, (hwwp_table[i].addr & ~7UL) |
					       (hwwp_table[i].type & 3));
	}
	spin_unlock_irqrestore(&bp_lock, flags);
}

void hwwp_clear_all(void)
{
	unsigned long flags;
	int i;

	spin_lock_irqsave(&bp_lock, flags);
	for (i = 0; i < 4; i++) {
		write_watchlo(i, 0);
		write_watchhi(i, 0x40000007);
	}
	memset(hwwp_table, 0, sizeof(hwwp_table));
	spin_unlock_irqrestore(&bp_lock, flags);
}
