/* Optional, inert-by-default breakpoint/watchpoint target for device tests. */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kthread.h>
#include <linux/sched.h>
#include <linux/bitops.h>
#include <linux/cpu.h>
#include <linux/smp.h>

#include "kgdbstub.h"

static int selftest;
module_param(selftest, int, 0444);
MODULE_PARM_DESC(selftest, "run the on-device debugger test thread");

#if KGDBSTUB_TARGET_SMP
static struct task_struct *selftest_threads[NR_CPUS];
#else
static struct task_struct *selftest_thread;
#endif
static struct task_struct *interrupt_thread;
static DECLARE_COMPLETION(interrupt_request);
static atomic_t interrupt_pending = ATOMIC_INIT(0);
static unsigned long selftest_cpu_mask;
static volatile unsigned long selftest_break_trap_epoch;
static volatile unsigned long selftest_break_launch_cpus;
static volatile unsigned long selftest_trace_trap_epoch;
static volatile unsigned long selftest_trace_launch_cpus;
/* Keep synchronization state outside the CPU's eight-byte watch granule. */
static volatile unsigned long selftest_watch_trap_epoch
	__attribute__((aligned(8)));
static volatile unsigned long selftest_watch_launch_cpus;
/* Reserve the complete granule so no control variable can alias the watch. */
volatile unsigned long kgdbstub_selftest_value[2]
	__attribute__((aligned(8)));
volatile unsigned long kgdbstub_selftest_memory = 0x12345678UL;
volatile unsigned long kgdbstub_selftest_break_cpus;
volatile unsigned long kgdbstub_selftest_watch_cpus;
volatile unsigned long kgdbstub_selftest_break_epoch;
volatile unsigned long kgdbstub_selftest_break_ready;
volatile unsigned long kgdbstub_selftest_break_release;
volatile unsigned long kgdbstub_selftest_trace_cpus;
volatile unsigned long kgdbstub_selftest_trace_epoch;
volatile unsigned long kgdbstub_selftest_trace_ready;
volatile unsigned long kgdbstub_selftest_trace_release;
volatile unsigned long kgdbstub_selftest_watch_epoch;
volatile unsigned long kgdbstub_selftest_watch_ready;
volatile unsigned long kgdbstub_selftest_watch_release;
extern char kgdbstub_interrupt_insn;
noinline unsigned long kgdbstub_selftest_point(unsigned long value);

/* Branch decoder / control-step coverage targets in trap_entry.S */
extern int kgdbstub_test_bltz(long value);
extern int kgdbstub_test_bgez(long value);
extern int kgdbstub_test_beq(long value);
extern int kgdbstub_test_bne(long value);
extern int kgdbstub_test_blez(long value);
extern int kgdbstub_test_bgtz(long value);
extern int kgdbstub_test_j(void);
extern int kgdbstub_test_jal(void);
extern int kgdbstub_test_jr_nop(void);
extern int kgdbstub_test_jalr_nop(void);

#if KGDBSTUB_TARGET_SMP
static void selftest_wait_for_cpu_mask(volatile unsigned long *hit_cpus)
{
	unsigned long spins;

	/* Selftest-only trap rendezvous: bounded so a missing CPU cannot wedge it. */
	for (spins = 0; spins < 10000000UL; spins++) {
		if ((READ_ONCE(*hit_cpus) & selftest_cpu_mask) ==
		    selftest_cpu_mask)
			return;
		cpu_relax();
	}
}

static void selftest_wait_for_launch_mask(volatile unsigned long *ready_cpus)
{
	unsigned long deadline = jiffies + 2 * HZ;

	/* This is process context: yield so old cooperative SMP emulators run. */
	while ((READ_ONCE(*ready_cpus) & selftest_cpu_mask) !=
	       selftest_cpu_mask && !kthread_should_stop() &&
	       time_before(jiffies, deadline)) {
		set_current_state(TASK_INTERRUPTIBLE);
		schedule_timeout(1);
		__set_current_state(TASK_RUNNING);
	}
	/* Give every now-runnable worker the same scheduling boundary. */
	set_current_state(TASK_INTERRUPTIBLE);
	schedule_timeout(1);
	__set_current_state(TASK_RUNNING);
}
#endif

void selftest_record_break(unsigned long addr)
{
	unsigned long epoch;

	if (selftest && addr == (unsigned long)kgdbstub_selftest_point) {
		set_bit(smp_processor_id(),
			(unsigned long *)&kgdbstub_selftest_break_cpus);
		epoch = READ_ONCE(selftest_break_trap_epoch);
#if KGDBSTUB_TARGET_SMP
		if (epoch) {
			selftest_wait_for_cpu_mask(&kgdbstub_selftest_break_cpus);
			WRITE_ONCE(selftest_break_trap_epoch, 0);
		}
#else
		(void)epoch;
#endif
	}
}

void selftest_record_watch(unsigned long addr)
{
	unsigned long epoch;

	if (selftest && addr ==
	    (unsigned long)&kgdbstub_selftest_value[0]) {
		set_bit(smp_processor_id(),
			(unsigned long *)&kgdbstub_selftest_watch_cpus);
		epoch = READ_ONCE(selftest_watch_trap_epoch);
#if KGDBSTUB_TARGET_SMP
		if (epoch) {
			selftest_wait_for_cpu_mask(&kgdbstub_selftest_watch_cpus);
			WRITE_ONCE(selftest_watch_trap_epoch, 0);
		}
#else
		(void)epoch;
#endif
	}
}

void selftest_record_trace(unsigned long addr)
{
	unsigned long epoch;

	if (selftest &&
	    (addr == (unsigned long)kgdbstub_trace_test_ordinary ||
	     addr == (unsigned long)kgdbstub_trace_test_branch)) {
		set_bit(smp_processor_id(),
			(unsigned long *)&kgdbstub_selftest_trace_cpus);
		epoch = READ_ONCE(selftest_trace_trap_epoch);
#if KGDBSTUB_TARGET_SMP
		if (epoch) {
			selftest_wait_for_cpu_mask(&kgdbstub_selftest_trace_cpus);
			WRITE_ONCE(selftest_trace_trap_epoch, 0);
		}
#else
		(void)epoch;
#endif
	}
}

void selftest_release_break_workers(void)
{
	unsigned long epoch = READ_ONCE(kgdbstub_selftest_break_epoch);

	if (epoch && READ_ONCE(kgdbstub_selftest_break_release) != epoch) {
		WRITE_ONCE(selftest_break_launch_cpus, 0);
		WRITE_ONCE(kgdbstub_selftest_break_cpus, 0);
		WRITE_ONCE(selftest_break_trap_epoch, epoch);
		smp_wmb();
		WRITE_ONCE(kgdbstub_selftest_break_release, epoch);
	}
}

void selftest_release_watch_workers(void)
{
	unsigned long epoch = READ_ONCE(kgdbstub_selftest_watch_epoch);

	if (epoch && READ_ONCE(kgdbstub_selftest_watch_release) != epoch) {
		WRITE_ONCE(selftest_watch_launch_cpus, 0);
		WRITE_ONCE(kgdbstub_selftest_watch_cpus, 0);
		WRITE_ONCE(selftest_watch_trap_epoch, epoch);
		smp_wmb();
		WRITE_ONCE(kgdbstub_selftest_watch_release, epoch);
	}
}

void selftest_release_trace_workers(void)
{
	unsigned long epoch = READ_ONCE(kgdbstub_selftest_trace_epoch);

	if (epoch && READ_ONCE(kgdbstub_selftest_trace_release) != epoch) {
		WRITE_ONCE(selftest_trace_launch_cpus, 0);
		WRITE_ONCE(kgdbstub_selftest_trace_cpus, 0);
		WRITE_ONCE(selftest_trace_trap_epoch, epoch);
		smp_wmb();
		WRITE_ONCE(kgdbstub_selftest_trace_release, epoch);
	}
}

/* Leave deterministic, private instructions after the watched store. */
static noinline void kgdbstub_selftest_store(unsigned long value)
{
	__asm__ __volatile__(
		"sw %0, 0(%1)\n"
		"sll $0, $0, 0\n"
		"sll $0, $0, 0\n"
		"sll $0, $0, 0\n"
		: : "r" (value), "r" (&kgdbstub_selftest_value[0]) : "memory");
}

static noinline unsigned long kgdbstub_selftest_load(void)
{
	unsigned long value;

	__asm__ __volatile__(
		"lw %0, 0(%1)\n"
		"sll $0, $0, 0\n"
		"sll $0, $0, 0\n"
		"sll $0, $0, 0\n"
		: "=r" (value) : "r" (&kgdbstub_selftest_value[0]) : "memory");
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
	unsigned long cpu = (unsigned long)unused;
	unsigned long value = 0x13579bdfUL ^ cpu;
	unsigned long break_epoch, seen_break = 0;
	unsigned long trace_epoch, seen_trace = 0;
	unsigned long watch_epoch, seen_watch = 0;
	unsigned long worker_cpu;
#if KGDBSTUB_TARGET_SMP
	cpumask_t affinity;
#endif
	int point_done;

#if KGDBSTUB_TARGET_SMP
	/* Some old MIPS MT schedulers ignore the creator-side kthread_bind(). */
	cpumask_clear(&affinity);
	cpumask_set_cpu(cpu, &affinity);
	if (set_cpus_allowed_ptr(current, &affinity)) {
		printk(KERN_ERR "kgdbstub: cannot bind selftest worker to CPU%lu\n",
		       cpu);
		return -EINVAL;
	}
#endif

	while (!kthread_should_stop()) {
		set_current_state(TASK_INTERRUPTIBLE);
		schedule_timeout(HZ / 4 ?: 1);
		__set_current_state(TASK_RUNNING);
		if (kthread_should_stop())
			break;
		point_done = 0;
		worker_cpu = smp_processor_id();
		break_epoch = READ_ONCE(kgdbstub_selftest_break_epoch);
		if (break_epoch && break_epoch != seen_break) {
			set_bit(worker_cpu,
				(unsigned long *)&kgdbstub_selftest_break_ready);
			while (READ_ONCE(kgdbstub_selftest_break_release) !=
			       break_epoch && !kthread_should_stop()) {
				set_current_state(TASK_INTERRUPTIBLE);
				schedule_timeout(1);
				__set_current_state(TASK_RUNNING);
			}
			if (kthread_should_stop())
				break;
#if KGDBSTUB_TARGET_SMP
			smp_rmb();
			worker_cpu = smp_processor_id();
			set_bit(worker_cpu,
				(unsigned long *)&selftest_break_launch_cpus);
			selftest_wait_for_launch_mask(&selftest_break_launch_cpus);
#endif
			value = kgdbstub_selftest_point(value);
			seen_break = break_epoch;
			point_done = 1;
		}
		if (!point_done)
			value = kgdbstub_selftest_point(value);

		kgdbstub_test_bltz((long)value);
		kgdbstub_test_bgez((long)value);
		kgdbstub_test_beq((long)value);
		kgdbstub_test_bne((long)value);
		kgdbstub_test_blez((long)value);
		kgdbstub_test_bgtz((long)value);
		kgdbstub_test_j();
		kgdbstub_test_jal();
		kgdbstub_test_jr_nop();
		kgdbstub_test_jalr_nop();

		trace_epoch = READ_ONCE(kgdbstub_selftest_trace_epoch);
		if (trace_epoch && trace_epoch != seen_trace) {
			worker_cpu = smp_processor_id();
			set_bit(worker_cpu,
				(unsigned long *)&kgdbstub_selftest_trace_ready);
			while (READ_ONCE(kgdbstub_selftest_trace_release) !=
			       trace_epoch && !kthread_should_stop()) {
				set_current_state(TASK_INTERRUPTIBLE);
				schedule_timeout(1);
				__set_current_state(TASK_RUNNING);
			}
			if (kthread_should_stop())
				break;
#if KGDBSTUB_TARGET_SMP
			smp_rmb();
			worker_cpu = smp_processor_id();
			set_bit(worker_cpu,
				(unsigned long *)&selftest_trace_launch_cpus);
			selftest_wait_for_launch_mask(&selftest_trace_launch_cpus);
#endif
			value = kgdbstub_trace_test_ordinary(value);
			value = kgdbstub_trace_test_branch(value);
			seen_trace = trace_epoch;
		}

		watch_epoch = READ_ONCE(kgdbstub_selftest_watch_epoch);
		if (watch_epoch && watch_epoch != seen_watch) {
			worker_cpu = smp_processor_id();
			set_bit(worker_cpu,
				(unsigned long *)&kgdbstub_selftest_watch_ready);
			while (READ_ONCE(kgdbstub_selftest_watch_release) !=
			       watch_epoch && !kthread_should_stop()) {
				set_current_state(TASK_INTERRUPTIBLE);
				schedule_timeout(1);
				__set_current_state(TASK_RUNNING);
			}
			if (kthread_should_stop())
				break;
#if KGDBSTUB_TARGET_SMP
			smp_rmb();
			worker_cpu = smp_processor_id();
			set_bit(worker_cpu,
				(unsigned long *)&selftest_watch_launch_cpus);
			selftest_wait_for_launch_mask(&selftest_watch_launch_cpus);
#endif
			seen_watch = watch_epoch;
		}
		kgdbstub_selftest_store(value);
		/* Exercise CP0 read/access watchpoints as well as write watches. */
		value = kgdbstub_selftest_load();
	}
	return 0;
}

static void selftest_workers_stop(void)
{
#if KGDBSTUB_TARGET_SMP
	int cpu;
#endif

	selftest_release_break_workers();
	selftest_release_trace_workers();
	selftest_release_watch_workers();
#if KGDBSTUB_TARGET_SMP
	for (cpu = 0; cpu < NR_CPUS; cpu++) {
		if (!selftest_threads[cpu])
			continue;
		kthread_stop(selftest_threads[cpu]);
		selftest_threads[cpu] = NULL;
	}
#else
	if (selftest_thread) {
		kthread_stop(selftest_thread);
		selftest_thread = NULL;
	}
#endif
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
	int ret;
#if KGDBSTUB_TARGET_SMP
	int cpu;
#endif

	interrupt_thread = kthread_run(kgdbstub_interrupt_thread, NULL,
				       "kgdbstub-int");
	if (IS_ERR(interrupt_thread)) {
		ret = PTR_ERR(interrupt_thread);

		interrupt_thread = NULL;
		return ret;
	}
	if (!selftest)
		return 0;
	kgdbstub_selftest_break_cpus = 0;
	kgdbstub_selftest_watch_cpus = 0;
	kgdbstub_selftest_break_epoch = 0;
	kgdbstub_selftest_break_ready = 0;
	kgdbstub_selftest_break_release = 0;
	kgdbstub_selftest_trace_cpus = 0;
	kgdbstub_selftest_trace_epoch = 0;
	kgdbstub_selftest_trace_ready = 0;
	kgdbstub_selftest_trace_release = 0;
	kgdbstub_selftest_watch_epoch = 0;
	kgdbstub_selftest_watch_ready = 0;
	kgdbstub_selftest_watch_release = 0;
	selftest_cpu_mask = 0;
	selftest_break_trap_epoch = 0;
	selftest_trace_trap_epoch = 0;
	selftest_watch_trap_epoch = 0;
	selftest_break_launch_cpus = 0;
	selftest_trace_launch_cpus = 0;
	selftest_watch_launch_cpus = 0;
#if KGDBSTUB_TARGET_SMP
	for (cpu = 0; cpu < NR_CPUS; cpu++) {
		if (!cpu_online(cpu))
			continue;
		selftest_threads[cpu] = kthread_create(
			kgdbstub_selftest_thread, (void *)(unsigned long)cpu,
			"kgdbstub-test/%d", cpu);
		if (IS_ERR(selftest_threads[cpu])) {
			ret = PTR_ERR(selftest_threads[cpu]);
			selftest_threads[cpu] = NULL;
			goto out_workers;
		}
		kthread_bind(selftest_threads[cpu], cpu);
		set_bit(cpu, &selftest_cpu_mask);
		wake_up_process(selftest_threads[cpu]);
	}
#else
	selftest_cpu_mask = 1;
	selftest_thread = kthread_run(kgdbstub_selftest_thread, NULL,
				      "kgdbstub-test");
	if (IS_ERR(selftest_thread)) {
		ret = PTR_ERR(selftest_thread);
		selftest_thread = NULL;
		goto out_workers;
	}
#endif
	printk(KERN_INFO
	       "kgdbstub: selftest point=%p watch=%p memory=%p "
	       "break_cpus=%p break_epoch=%p break_ready=%p "
	       "trace_cpus=%p trace_epoch=%p trace_ready=%p "
	       "watch_cpus=%p watch_epoch=%p watch_ready=%p "
	       "(per-CPU workers active)\n",
	       kgdbstub_selftest_point, &kgdbstub_selftest_value[0],
	       &kgdbstub_selftest_memory, &kgdbstub_selftest_break_cpus,
	       &kgdbstub_selftest_break_epoch, &kgdbstub_selftest_break_ready,
	       &kgdbstub_selftest_trace_cpus, &kgdbstub_selftest_trace_epoch,
	       &kgdbstub_selftest_trace_ready,
	       &kgdbstub_selftest_watch_cpus, &kgdbstub_selftest_watch_epoch,
	       &kgdbstub_selftest_watch_ready);
	printk(KERN_INFO
	       "kgdbstub: branch_tests "
	       "bltz=%p bgez=%p beq=%p bne=%p "
	       "blez=%p bgtz=%p j=%p jal=%p "
	       "jr_nop=%p jalr_nop=%p\n",
	       kgdbstub_test_bltz, kgdbstub_test_bgez,
	       kgdbstub_test_beq, kgdbstub_test_bne,
	       kgdbstub_test_blez, kgdbstub_test_bgtz,
	       kgdbstub_test_j, kgdbstub_test_jal,
	       kgdbstub_test_jr_nop, kgdbstub_test_jalr_nop);
	return 0;

out_workers:
	selftest_workers_stop();
	complete(&interrupt_request);
	kthread_stop(interrupt_thread);
	interrupt_thread = NULL;
	return ret;
}

void selftest_stop(void)
{
	selftest_workers_stop();
	if (interrupt_thread) {
		atomic_set(&interrupt_pending, 0);
		complete(&interrupt_request);
		kthread_stop(interrupt_thread);
		interrupt_thread = NULL;
	}
}
