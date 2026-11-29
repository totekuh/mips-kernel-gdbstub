/* Software breakpoints and MIPS CP0 hardware data watchpoints. */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/uaccess.h>
#include <linux/spinlock.h>
#include <linux/irqflags.h>
#include <linux/smp.h>
#include <asm/mipsregs.h>
#include <asm/hazards.h>

#include "kgdbstub.h"

#if KGDBSTUB_GLOBAL_ICACHE_FLUSH
#include <asm/cacheflush.h>
#endif

struct sw_breakpoint {
	unsigned long addr;
	u32 saved_insn;
	int active;
	int installed;
	int pending_removal;
};

struct hw_watchpoint {
	unsigned long addr;
	int type;
	int active;
};

static struct sw_breakpoint bp_table[MAX_BREAKPOINTS];
#if KGDBSTUB_HW_WATCHPOINTS
static struct hw_watchpoint hwwp_table[4];
#endif
static DEFINE_SPINLOCK(bp_lock);
static int bp_all_suspended;
#if KGDBSTUB_GLOBAL_ICACHE_FLUSH
static DEFINE_SPINLOCK(flush_lock);
static unsigned long deferred_flush_start;
static unsigned long deferred_flush_end;

static void defer_insn_flush(unsigned long addr)
{
	unsigned long flags;

	spin_lock_irqsave(&flush_lock, flags);
	if (!deferred_flush_start || addr < deferred_flush_start)
		deferred_flush_start = addr;
	if (addr + sizeof(u32) > deferred_flush_end)
		deferred_flush_end = addr + sizeof(u32);
	spin_unlock_irqrestore(&flush_lock, flags);
}

void flush_deferred_insns(void)
{
	unsigned long flags, start, end;

	if (irqs_disabled() || in_atomic())
		return;
	for (;;) {
		spin_lock_irqsave(&flush_lock, flags);
		start = deferred_flush_start;
		end = deferred_flush_end;
		deferred_flush_start = 0;
		deferred_flush_end = 0;
		spin_unlock_irqrestore(&flush_lock, flags);
		if (!start)
			return;
		flush_icache_range(start, end);
	}
}
#else
void flush_deferred_insns(void)
{
}
#endif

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

/* Never fan out to another CPU; safe in a trap even when in_atomic() lies. */
static void flush_insn_local(unsigned long addr)
{
#if KGDBSTUB_GLOBAL_ICACHE_FLUSH
	local_flush_icache_range(addr, addr + sizeof(u32));
	defer_insn_flush(addr);
#else
	__asm__ __volatile__(
		".set push\n"
		".set mips32\n"
		"cache 0x15, 0(%0)\n"
		"sync\n"
		"cache 0x10, 0(%0)\n"
		"sync\n"
		".set pop\n"
		: : "r" (addr) : "memory");
#endif
}

/* Hit writeback/invalidate D, then invalidate I, for the containing line. */
void flush_insn(unsigned long addr)
{
#if KGDBSTUB_GLOBAL_ICACHE_FLUSH
	if (irqs_disabled() || in_atomic()) {
		flush_insn_local(addr);
		return;
	}
	flush_icache_range(addr, addr + sizeof(u32));
	flush_deferred_insns();
#else
	flush_insn_local(addr);
#endif
}

int bp_init(void)
{
	memset(bp_table, 0, sizeof(bp_table));
#if KGDBSTUB_HW_WATCHPOINTS
	memset(hwwp_table, 0, sizeof(hwwp_table));
#endif
	bp_all_suspended = 0;
#if KGDBSTUB_GLOBAL_ICACHE_FLUSH
	deferred_flush_start = 0;
	deferred_flush_end = 0;
#endif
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
	int i, free_slot = -1, ret, wrote = 0;

	if ((addr & 3) || !kernel_addr_ok(addr, 4))
		return -EINVAL;
	if (trace_is_registered(addr))
		return -EBUSY;

	spin_lock_irqsave(&bp_lock, flags);
	for (i = 0; i < MAX_BREAKPOINTS; i++) {
		if (bp_table[i].active && bp_table[i].addr == addr &&
		    !bp_table[i].pending_removal) {
			spin_unlock_irqrestore(&bp_lock, flags);
			return 0;
		}
		if ((!bp_table[i].active || bp_table[i].pending_removal) &&
		    free_slot < 0)
			free_slot = i;
	}
	if (free_slot < 0) {
		spin_unlock_irqrestore(&bp_lock, flags);
		return -ENOSPC;
	}

	ret = insn_read(addr, &old);
	if (!ret && !bp_all_suspended) {
		ret = insn_write(addr, MIPS_BREAK_INSN);
		wrote = !ret;
	}
	if (!ret) {
		bp_table[free_slot].addr = addr;
		bp_table[free_slot].saved_insn = old;
		bp_table[free_slot].active = 1;
		bp_table[free_slot].installed = !bp_all_suspended;
		bp_table[free_slot].pending_removal = 0;
	}
	spin_unlock_irqrestore(&bp_lock, flags);
#if KGDBSTUB_GLOBAL_ICACHE_FLUSH
	/* The first flush ran atomically and may have been local-only. */
	if (wrote)
		flush_insn(addr);
#else
	(void)wrote;
#endif
	return ret;
}

int bp_remove(unsigned long addr)
{
	unsigned long flags;
	int i, ret = -ENOENT, wrote = 0, remove_slot = -1;

	spin_lock_irqsave(&bp_lock, flags);
	for (i = 0; i < MAX_BREAKPOINTS; i++) {
		if (!bp_table[i].active || bp_table[i].addr != addr)
			continue;
		ret = 0;
		if (bp_table[i].installed) {
			ret = insn_write(addr, bp_table[i].saved_insn);
			wrote = !ret;
		}
		if (!ret) {
#if KGDBSTUB_GLOBAL_ICACHE_FLUSH
			if (wrote) {
				bp_table[i].pending_removal = 1;
				remove_slot = i;
			} else
				memset(&bp_table[i], 0, sizeof(bp_table[i]));
#else
			memset(&bp_table[i], 0, sizeof(bp_table[i]));
#endif
		}
		break;
	}
	spin_unlock_irqrestore(&bp_lock, flags);
#if KGDBSTUB_GLOBAL_ICACHE_FLUSH
	if (wrote) {
		flush_insn(addr);
		spin_lock_irqsave(&bp_lock, flags);
		if (remove_slot >= 0 && bp_table[remove_slot].active &&
		    bp_table[remove_slot].addr == addr &&
		    bp_table[remove_slot].pending_removal)
			memset(&bp_table[remove_slot], 0,
			       sizeof(bp_table[remove_slot]));
		spin_unlock_irqrestore(&bp_lock, flags);
	}
#else
	(void)wrote;
	(void)remove_slot;
#endif
	return ret;
}

int bp_suspend(unsigned long addr)
{
	unsigned long flags;
	int i, ret = -ENOENT, wrote = 0, suspend_slot = -1;

	spin_lock_irqsave(&bp_lock, flags);
	for (i = 0; i < MAX_BREAKPOINTS; i++) {
		if (!bp_table[i].active || bp_table[i].addr != addr)
			continue;
		if (!bp_table[i].installed)
			ret = 0;
		else {
			ret = insn_write(addr, bp_table[i].saved_insn);
			if (!ret) {
				wrote = 1;
#if KGDBSTUB_GLOBAL_ICACHE_FLUSH
				suspend_slot = i;
#else
				bp_table[i].installed = 0;
#endif
			}
		}
		break;
	}
	spin_unlock_irqrestore(&bp_lock, flags);
#if KGDBSTUB_GLOBAL_ICACHE_FLUSH
	if (wrote) {
		flush_insn(addr);
		spin_lock_irqsave(&bp_lock, flags);
		if (suspend_slot >= 0 && bp_table[suspend_slot].active &&
		    bp_table[suspend_slot].addr == addr)
			bp_table[suspend_slot].installed = 0;
		spin_unlock_irqrestore(&bp_lock, flags);
	}
#else
	(void)wrote;
	(void)suspend_slot;
#endif
	return ret;
}

void bp_remove_all(void)
{
	unsigned long flags;
	int i;
#if KGDBSTUB_GLOBAL_ICACHE_FLUSH
	unsigned long changed[MAX_BREAKPOINTS];
	int changed_slot[MAX_BREAKPOINTS];
	int changed_count = 0;
#endif

	spin_lock_irqsave(&bp_lock, flags);
	for (i = 0; i < MAX_BREAKPOINTS; i++) {
		if (!bp_table[i].active)
			continue;
		if (bp_table[i].installed) {
			if (insn_write(bp_table[i].addr,
				       bp_table[i].saved_insn)) {
				printk(KERN_ERR
				       "kgdbstub: failed to remove BP at %08lx\n",
				       bp_table[i].addr);
				/* Keep ownership of a BREAK still present in memory. */
				continue;
			}
#if KGDBSTUB_GLOBAL_ICACHE_FLUSH
			changed[changed_count] = bp_table[i].addr;
			changed_slot[changed_count++] = i;
			continue;
#endif
		}
		memset(&bp_table[i], 0, sizeof(bp_table[i]));
	}
	bp_all_suspended = 0;
	spin_unlock_irqrestore(&bp_lock, flags);
#if KGDBSTUB_GLOBAL_ICACHE_FLUSH
	for (i = 0; i < changed_count; i++)
		flush_insn(changed[i]);
	spin_lock_irqsave(&bp_lock, flags);
	for (i = 0; i < changed_count; i++) {
		int slot = changed_slot[i];

		if (bp_table[slot].active && bp_table[slot].installed &&
		    bp_table[slot].addr == changed[i])
			memset(&bp_table[slot], 0, sizeof(bp_table[slot]));
	}
	spin_unlock_irqrestore(&bp_lock, flags);
#endif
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
#if KGDBSTUB_GLOBAL_ICACHE_FLUSH
	unsigned long changed[MAX_BREAKPOINTS];
	int changed_slot[MAX_BREAKPOINTS];
	int changed_count = 0;
#endif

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
#if KGDBSTUB_GLOBAL_ICACHE_FLUSH
			changed[changed_count] = bp_table[i].addr;
			changed_slot[changed_count++] = i;
#else
			bp_table[i].installed = 0;
#endif
		}
#if !KGDBSTUB_GLOBAL_ICACHE_FLUSH
		bp_all_suspended = 1;
#endif
	}
	spin_unlock_irqrestore(&bp_lock, flags);
#if KGDBSTUB_GLOBAL_ICACHE_FLUSH
	for (i = 0; i < changed_count; i++)
		flush_insn(changed[i]);
	spin_lock_irqsave(&bp_lock, flags);
	for (i = 0; i < changed_count; i++) {
		int slot = changed_slot[i];

		if (bp_table[slot].active && bp_table[slot].installed &&
		    bp_table[slot].addr == changed[i])
			bp_table[slot].installed = 0;
	}
	bp_all_suspended = 1;
	spin_unlock_irqrestore(&bp_lock, flags);
#endif
}

void bp_resume_all(void)
{
	unsigned long flags;
	int i;
#if KGDBSTUB_GLOBAL_ICACHE_FLUSH
	unsigned long changed[MAX_BREAKPOINTS];
	int changed_slot[MAX_BREAKPOINTS];
	int changed_count = 0;
#endif
	int failed = 0;

	spin_lock_irqsave(&bp_lock, flags);
	if (bp_all_suspended) {
		for (i = 0; i < MAX_BREAKPOINTS; i++) {
			if (!bp_table[i].active || bp_table[i].installed)
				continue;
			if (insn_write(bp_table[i].addr, MIPS_BREAK_INSN)) {
				printk(KERN_ERR
				       "kgdbstub: failed to resume BP at %08lx\n",
				       bp_table[i].addr);
				failed = 1;
				continue;
			}
#if KGDBSTUB_GLOBAL_ICACHE_FLUSH
			changed[changed_count] = bp_table[i].addr;
			changed_slot[changed_count++] = i;
#else
			bp_table[i].installed = 1;
#endif
		}
#if !KGDBSTUB_GLOBAL_ICACHE_FLUSH
		bp_all_suspended = failed;
#endif
	}
	spin_unlock_irqrestore(&bp_lock, flags);
#if KGDBSTUB_GLOBAL_ICACHE_FLUSH
	for (i = 0; i < changed_count; i++)
		flush_insn(changed[i]);
	spin_lock_irqsave(&bp_lock, flags);
	for (i = 0; i < changed_count; i++) {
		int slot = changed_slot[i];

		if (bp_table[slot].active && !bp_table[slot].installed &&
		    bp_table[slot].addr == changed[i])
			bp_table[slot].installed = 1;
	}
	bp_all_suspended = failed;
	spin_unlock_irqrestore(&bp_lock, flags);
#endif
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

int bp_is_registered(unsigned long addr)
{
	unsigned long flags;
	int i, found = 0;

	spin_lock_irqsave(&bp_lock, flags);
	for (i = 0; i < MAX_BREAKPOINTS; i++) {
		if (bp_table[i].active && bp_table[i].addr == addr) {
			found = 1;
			break;
		}
	}
	spin_unlock_irqrestore(&bp_lock, flags);
	return found;
}

#if KGDBSTUB_HW_WATCHPOINTS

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

struct hwwp_cpu_image {
	struct hw_watchpoint slots[4];
	int arm;
	int probe;
	unsigned long visited_cpus;
	unsigned long failed_cpus;
};

static void hwwp_apply_cpu(void *data)
{
	struct hwwp_cpu_image *image = data;
	unsigned long actual_lo;
	int cpu = smp_processor_id();
	int i;

	for (i = 0; i < 4; i++) {
		write_watchlo(i, 0);
		if (!image->slots[i].active || (!image->arm && !image->probe)) {
			write_watchhi(i, 0x40000007);
			continue;
		}
		write_watchlo(i, (image->slots[i].addr & ~7UL) |
				      (image->slots[i].type & 3));
		/* Match the architecture's install order, then clear stale IRW. */
		write_watchhi(i, 0x40000007);
		actual_lo = read_watchlo(i);
		if ((actual_lo & image->slots[i].type) !=
		    image->slots[i].type)
			set_bit(cpu, &image->failed_cpus);
		if (!image->arm)
			write_watchlo(i, 0);
	}
	set_bit(cpu, &image->visited_cpus);
}

static int hwwp_apply_cpus(int arm, int probe, unsigned long *visited)
{
	struct hwwp_cpu_image image;
	unsigned long flags;
	int ret = 0;

	memset(&image, 0, sizeof(image));
	image.arm = arm;
	image.probe = probe;
	spin_lock_irqsave(&bp_lock, flags);
	memcpy(image.slots, hwwp_table, sizeof(image.slots));
	spin_unlock_irqrestore(&bp_lock, flags);
#if KGDBSTUB_TARGET_SMP
	ret = on_each_cpu(hwwp_apply_cpu, &image, 1);
#else
	hwwp_apply_cpu(&image);
#endif
	if (visited)
		*visited = image.visited_cpus;
	if (ret || image.failed_cpus)
		return ret ? ret : -EOPNOTSUPP;
	return 0;
}

int hwwp_sync_cpus(void)
{
	return hwwp_apply_cpus(1, 1, NULL);
}

void hwwp_disable_cpus(void)
{
	hwwp_apply_cpus(0, 0, NULL);
}

int hwwp_set(int slot, unsigned long addr, int type)
{
	unsigned long flags, visited = 0;
	int ret;

	if (slot < 0 || slot >= 4 || type < 1 || type > 3 ||
	    !kernel_addr_ok(addr, 1))
		return -EINVAL;

	spin_lock_irqsave(&bp_lock, flags);
	hwwp_table[slot].addr = addr;
	hwwp_table[slot].type = type;
	hwwp_table[slot].active = 1;
	spin_unlock_irqrestore(&bp_lock, flags);

	/* Probe every online CPU, but leave all registers off while stopped. */
	ret = hwwp_apply_cpus(!READ_ONCE(kgdb.stopped), 1, &visited);
	if (ret) {
		spin_lock_irqsave(&bp_lock, flags);
		memset(&hwwp_table[slot], 0, sizeof(hwwp_table[slot]));
		spin_unlock_irqrestore(&bp_lock, flags);
		hwwp_disable_cpus();
		return ret;
	}
	printk(KERN_INFO
	       "kgdbstub: watch%d addr=%08lx type=%d cpus=%08lx\n",
	       slot, addr, type, visited);
	return 0;
}

void hwwp_clear(int slot)
{
	unsigned long flags;

	if (slot < 0 || slot >= 4)
		return;
	spin_lock_irqsave(&bp_lock, flags);
	memset(&hwwp_table[slot], 0, sizeof(hwwp_table[slot]));
	spin_unlock_irqrestore(&bp_lock, flags);
	hwwp_disable_cpus();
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

#if KGDBSTUB_TARGET_SMP
static void hwwp_disable_local(void *data)
{
	int i;
	for (i = 0; i < 4; i++)
		write_watchlo(i, 0);
}

static void hwwp_rearm_local(void *data)
{
	struct hw_watchpoint *slots = data;
	int i;

	for (i = 0; i < 4; i++) {
		write_watchlo(i, 0);
		if (slots[i].active) {
			write_watchlo(i, (slots[i].addr & ~7UL) |
					      (slots[i].type & 3));
			write_watchhi(i, 0x40000007);
		} else {
			write_watchhi(i, 0x40000007);
		}
	}
}
#endif

void hwwp_disable_all(void)
{
#if KGDBSTUB_TARGET_SMP
	on_each_cpu(hwwp_disable_local, NULL, 1);
#else
	int i;
	for (i = 0; i < 4; i++)
		write_watchlo(i, 0);
#endif
}

void hwwp_rearm_all(void)
{
#if KGDBSTUB_TARGET_SMP
	struct hw_watchpoint slots[4];
	unsigned long flags;

	spin_lock_irqsave(&bp_lock, flags);
	memcpy(slots, hwwp_table, sizeof(slots));
	spin_unlock_irqrestore(&bp_lock, flags);
	on_each_cpu(hwwp_rearm_local, slots, 1);
#else
	unsigned long flags;
	int i;

	spin_lock_irqsave(&bp_lock, flags);
	for (i = 0; i < 4; i++) {
		write_watchlo(i, 0);
		if (hwwp_table[i].active) {
			write_watchlo(i, (hwwp_table[i].addr & ~7UL) |
					       (hwwp_table[i].type & 3));
			write_watchhi(i, 0x40000007);
		} else {
			write_watchhi(i, 0x40000007);
		}
	}
	spin_unlock_irqrestore(&bp_lock, flags);
#endif
}

void hwwp_clear_all(void)
{
	unsigned long flags;

	spin_lock_irqsave(&bp_lock, flags);
	memset(hwwp_table, 0, sizeof(hwwp_table));
	spin_unlock_irqrestore(&bp_lock, flags);
	hwwp_disable_cpus();
}
#else
int hwwp_set(int slot, unsigned long addr, int type)
{
	(void)slot;
	(void)addr;
	(void)type;
	return -EOPNOTSUPP;
}

void hwwp_clear(int slot)
{
	(void)slot;
}

int hwwp_add(unsigned long addr, int type)
{
	(void)addr;
	(void)type;
	return -EOPNOTSUPP;
}

int hwwp_remove(unsigned long addr, int type)
{
	(void)addr;
	(void)type;
	return -ENOENT;
}

int hwwp_any_active(void)
{
	return 0;
}

unsigned long hwwp_hit_addr(void)
{
	return 0;
}

int hwwp_hit_type(void)
{
	return 0;
}

void hwwp_disable_all(void)
{
}

void hwwp_rearm_all(void)
{
}

void hwwp_clear_all(void)
{
}

int hwwp_sync_cpus(void)
{
	return -EOPNOTSUPP;
}

void hwwp_disable_cpus(void)
{
}

#endif
