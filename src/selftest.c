/* Optional, inert-by-default breakpoint/watchpoint target for device tests. */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kthread.h>
#include <linux/sched.h>

#include "kgdbstub.h"

static int selftest;
module_param(selftest, int, 0444);
MODULE_PARM_DESC(selftest, "run the on-device debugger test thread");

static struct task_struct *selftest_thread;
static struct task_struct *interrupt_thread;
static DECLARE_COMPLETION(interrupt_request);
static atomic_t interrupt_pending = ATOMIC_INIT(0);
volatile unsigned long kgdbstub_selftest_value;
volatile unsigned long kgdbstub_selftest_memory = 0x12345678UL;
extern char kgdbstub_interrupt_insn;

/* Leave deterministic, private instructions after the watched store. */
static noinline void kgdbstub_selftest_store(unsigned long value)
{
	__asm__ __volatile__(
		"sw %0, 0(%1)\n"
		"sll $0, $0, 0\n"
		"sll $0, $0, 0\n"
		"sll $0, $0, 0\n"
		: : "r" (value), "r" (&kgdbstub_selftest_value) : "memory");
}

static noinline unsigned long kgdbstub_selftest_load(void)
{
	unsigned long value;

	__asm__ __volatile__(
		"lw %0, 0(%1)\n"
		"sll $0, $0, 0\n"
		"sll $0, $0, 0\n"
		"sll $0, $0, 0\n"
		: "=r" (value) : "r" (&kgdbstub_selftest_value) : "memory");
	return value;
}

noinline unsigned long kgdbstub_selftest_point(unsigned long value)
{
	/* Keep a real callable symbol and a few ordinary instructions for stepi. */
	barrier();
	value ^= 0x4b474442UL;
	value += 0x1021UL;
	barrier();
	return value;
}

static int kgdbstub_selftest_thread(void *unused)
{
	unsigned long value = 0x13579bdfUL;

	while (!kthread_should_stop()) {
		set_current_state(TASK_INTERRUPTIBLE);
		schedule_timeout(HZ / 4 ?: 1);
		__set_current_state(TASK_RUNNING);
		if (kthread_should_stop())
			break;
		value = kgdbstub_selftest_point(value);
		kgdbstub_selftest_store(value);
		/* Exercise CP0 read/access watchpoints as well as write watches. */
		value = kgdbstub_selftest_load();
	}
	return 0;
}

static int kgdbstub_interrupt_thread(void *unused)
{
	while (!kthread_should_stop()) {
		wait_for_completion(&interrupt_request);
		if (kthread_should_stop())
			break;
		if (kgdb.stopped || kgdb.shutting_down) {
			atomic_set(&interrupt_pending, 0);
			continue;
		}
		__asm__ __volatile__(
			".set push\n"
			".set noreorder\n"
			".globl kgdbstub_interrupt_insn\n"
			"kgdbstub_interrupt_insn:\n"
			".word 0x0005000d\n"
			".set pop\n"
			: : : "memory");
		atomic_set(&interrupt_pending, 0);
	}
	return 0;
}

int kgdbstub_request_interrupt(void)
{
	if (!interrupt_thread || kgdb.stopped || kgdb.shutting_down)
		return -EBUSY;
	/* Coalesce attaches/Ctrl-C packets until the worker consumes this one. */
	if (atomic_cmpxchg(&interrupt_pending, 0, 1))
		return -EBUSY;
	complete(&interrupt_request);
	return 0;
}

int kgdbstub_claim_interrupt(unsigned long addr)
{
	if (addr != (unsigned long)&kgdbstub_interrupt_insn ||
	    !atomic_read(&interrupt_pending))
		return 0;
	atomic_set(&interrupt_pending, 0);
	return 1;
}

int selftest_start(void)
{
	interrupt_thread = kthread_run(kgdbstub_interrupt_thread, NULL,
				       "kgdbstub-int");
	if (IS_ERR(interrupt_thread)) {
		int ret = PTR_ERR(interrupt_thread);

		interrupt_thread = NULL;
		return ret;
	}
	if (!selftest)
		return 0;
	selftest_thread = kthread_run(kgdbstub_selftest_thread, NULL,
				      "kgdbstub-test");
	if (IS_ERR(selftest_thread)) {
		int ret = PTR_ERR(selftest_thread);

		selftest_thread = NULL;
		complete(&interrupt_request);
		kthread_stop(interrupt_thread);
		interrupt_thread = NULL;
		return ret;
	}
	printk(KERN_INFO
	       "kgdbstub: selftest point=%p watch=%p memory=%p "
	       "(test thread active)\n",
	       kgdbstub_selftest_point, &kgdbstub_selftest_value,
	       &kgdbstub_selftest_memory);
	return 0;
}

void selftest_stop(void)
{
	if (selftest_thread) {
		kthread_stop(selftest_thread);
		selftest_thread = NULL;
	}
	if (interrupt_thread) {
		atomic_set(&interrupt_pending, 0);
		complete(&interrupt_request);
		kthread_stop(interrupt_thread);
		interrupt_thread = NULL;
	}
}
