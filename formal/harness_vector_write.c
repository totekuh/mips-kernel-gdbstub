/*
 * CBMC harness: vector_write must flush I-cache after successful write.
 *
 * The fix: vector_write() calls flush_insn() on the written address
 * when probe_kernel_write succeeds, ensuring D-cache writeback and
 * I-cache invalidation for the exception_handlers[] entry.
 *
 * Run:  cbmc harness_vector_write.c -I . --object-bits 8 \
 *            --unwind 4 --unwinding-assertions --function harness
 */

#include "stubs.h"
#include <stdbool.h>

/* Override flush_insn to track calls */
#undef flush_insn
static bool flush_called;
static unsigned long flush_addr;

static void flush_insn(unsigned long addr)
{
    flush_called = true;
    flush_addr = addr;
}

/* Model exception_handlers[] table */
#define TABLE_SIZE 32
static unsigned long exception_table[TABLE_SIZE];

/* Model probe_kernel_write: success or nondet failure */
static int probe_write_result;

static int probe_kernel_write_model(void *dst, const void *src, unsigned long size)
{
    if (!probe_write_result) {
        unsigned long val;
        __CPROVER_assume(size == sizeof(unsigned long));
        val = *(const unsigned long *)src;
        *(unsigned long *)dst = val;
    }
    return probe_write_result;
}

/*
 * Fixed vector_write — matches src/trap_hook.c after the fix.
 * local_irq_save/restore elided (sequential analysis).
 */
static int vector_write(int index, unsigned long value)
{
    int ret;

    ret = probe_kernel_write_model(&exception_table[index], &value,
                                   sizeof(value));
    /* sync modeled as no-op for sequential CBMC */
#ifndef BUGGY
    if (!ret)
        flush_insn((unsigned long)&exception_table[index]);
#endif
    return ret;
}

void harness(void)
{
    int index;
    unsigned long value;

    /* Constrain index to valid range */
    __CPROVER_assume(index >= 0 && index < TABLE_SIZE);

    /* Scenario 1: probe_kernel_write succeeds */
    probe_write_result = 0;
    flush_called = false;
    flush_addr = 0;

    int ret1 = vector_write(index, value);

    __CPROVER_assert(ret1 == 0,
                     "vector_write returns 0 on success");
    __CPROVER_assert(flush_called,
                     "flush_insn called after successful write");
    __CPROVER_assert(flush_addr == (unsigned long)&exception_table[index],
                     "flush_insn called with correct address");

    /* Scenario 2: probe_kernel_write fails */
    probe_write_result = -EFAULT;
    flush_called = false;
    flush_addr = 0;

    int ret2 = vector_write(index, value);

    __CPROVER_assert(ret2 != 0,
                     "vector_write returns error on failure");
    __CPROVER_assert(!flush_called,
                     "flush_insn NOT called after failed write");
}
