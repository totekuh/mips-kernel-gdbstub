/*
 * Minimal kernel type/macro stubs for CBMC harnesses.
 * These replace <linux/*.h> headers so CBMC can analyze
 * individual C functions from the kernel module.
 */
#ifndef FORMAL_STUBS_H
#define FORMAL_STUBS_H

#include <stdint.h>
#include <string.h>

typedef uint32_t u32;
typedef int32_t  s32;
typedef int16_t  s16;
typedef uint16_t u16;

#ifndef NULL
#define NULL ((void *)0)
#endif

/* errno constants (matching kernel values) */
#define ERANGE   34
#define EINVAL   22
#define ENOSPC   28
#define ENOENT    2
#define EBUSY    16
#define EFAULT   14
#define EOPNOTSUPP 95

/* Module constants */
#define MIPS_BREAK_INSN  0x0005000dU
#define MAX_BREAKPOINTS  64
#define CAUSEF_BD        (1 << 31)

/* Atomic operations — sequential stubs for CBMC */
typedef struct { int counter; } atomic_t;

#define ATOMIC_INIT(val) { .counter = (val) }

static inline int atomic_read(const atomic_t *v) { return v->counter; }
static inline void atomic_set(atomic_t *v, int i) { v->counter = i; }
static inline void atomic_inc(atomic_t *v) { v->counter++; }

static inline int atomic_cmpxchg(atomic_t *v, int old, int new_val) {
    int prev = v->counter;
    if (prev == old)
        v->counter = new_val;
    return prev;
}

/* Memory barriers — no-ops for sequential CBMC analysis */
#define smp_wmb()  do {} while(0)
#define smp_rmb()  do {} while(0)
#define barrier()  do {} while(0)

/* Volatile access macros */
#define READ_ONCE(x)        (x)
#define WRITE_ONCE(x, val)  ((x) = (val))

/* Spinlocks — no-ops for sequential analysis */
typedef int spinlock_t;
#define DEFINE_SPINLOCK(name)  spinlock_t name = 0
#define spin_lock_irqsave(l, f)      do { (void)(f); } while(0)
#define spin_unlock_irqrestore(l, f) do { (void)(f); } while(0)

/* Kernel address validation stub */
static inline int kernel_addr_ok(unsigned long addr, unsigned long size) {
    return addr >= 0x80000000UL;
}

/* printk stub */
#define KERN_ERR ""
#define printk(...) do {} while(0)
#define printk_ratelimit() 0

/* SMP stubs */
#define smp_processor_id() 0
#define cpu_relax() do {} while(0)

/* Memory read/write stubs for CBMC — these are overridden per harness */

/* Simulated kernel text: a small array representing instruction memory */
#ifndef FORMAL_TEXT_SIZE
#define FORMAL_TEXT_SIZE 256
#endif

extern u32 formal_text[FORMAL_TEXT_SIZE];

#ifndef FORMAL_CUSTOM_INSN_RW
static inline int insn_read(unsigned long addr, u32 *out) {
    unsigned int idx = (addr & 0xFFFF) >> 2;
    if (idx >= FORMAL_TEXT_SIZE)
        return -EFAULT;
    *out = formal_text[idx];
    return 0;
}

static inline int insn_write(unsigned long addr, u32 val) {
    unsigned int idx = (addr & 0xFFFF) >> 2;
    if (idx >= FORMAL_TEXT_SIZE)
        return -EFAULT;
    formal_text[idx] = val;
    return 0;
}
#endif

/* flush stubs */
#define flush_insn(addr)         do {} while(0)
#define flush_deferred_insns()   do {} while(0)

/* Trace registration stub */
static inline int trace_is_registered(unsigned long addr) { return 0; }

/* pt_regs — MIPS register frame */
struct pt_regs {
    unsigned long regs[32];
    unsigned long cp0_status;
    unsigned long cp0_cause;
    unsigned long cp0_epc;
};

/* Register indices */
#define REG_EPC 37

#endif /* FORMAL_STUBS_H */
