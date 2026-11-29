/*
 * CBMC harness: flush_insn must be called after a successful retry
 * insn_write in trace_cleanup's TRACE_FAILED recovery path.
 *
 * Without the flush, the I-cache may still hold the old BREAK instruction
 * even though D-cache / memory has the restored original.
 *
 * Run:  cbmc harness_unflushed_insn.c -I . --object-bits 8 \
 *            --unwind 4 --unwinding-assertions --function harness
 */

#include "stubs.h"
#include <stdbool.h>

/* Override the default flush_insn stub to track calls. */
static bool flush_called;
#undef flush_insn
#define flush_insn(addr) do { flush_called = true; } while (0)

/* Model trace_cleanup's FAILED recovery path (the fixed version). */
enum {
    TRACE_FAILED   = 7,
    TRACE_COMPLETE = 5,
};

static atomic_t trace_state = ATOMIC_INIT(TRACE_FAILED);
static unsigned long trace_addr = 0xc0010000UL;
static unsigned long trace_saved_insn = 0x24020001U; /* addiu v0, zero, 1 */

/*
 * Extracted from trace_cleanup: the TRACE_FAILED recovery block.
 * This must call flush_insn after a successful insn_write.
 */
static void trace_failed_recovery(void)
{
    int ret;

    if (atomic_read(&trace_state) == TRACE_FAILED) {
        ret = insn_write(trace_addr, (u32)trace_saved_insn);
        if (!ret) {
#ifndef BUGGY
            flush_insn(trace_addr);
#endif
            atomic_set(&trace_state, TRACE_COMPLETE);
        }
    }
}

void harness(void)
{
    flush_called = false;

    /* Pre-populate formal_text so insn_write succeeds. */
    unsigned int idx = (trace_addr & 0xFFFF) >> 2;
    formal_text[idx] = MIPS_BREAK_INSN;

    /* Scenario 1: FAILED state, insn_write succeeds —
     * flush_insn MUST be called before state becomes COMPLETE. */
    atomic_set(&trace_state, TRACE_FAILED);
    trace_failed_recovery();

    __CPROVER_assert(flush_called,
                     "flush_insn called after successful retry write");
    __CPROVER_assert(atomic_read(&trace_state) == TRACE_COMPLETE,
                     "state transitions to COMPLETE after flush");
    __CPROVER_assert(formal_text[idx] == (u32)trace_saved_insn,
                     "original instruction restored in memory");

    /* Scenario 2: non-FAILED state — no write, no flush needed. */
    flush_called = false;
    atomic_set(&trace_state, TRACE_COMPLETE);
    trace_failed_recovery();

    __CPROVER_assert(!flush_called,
                     "flush_insn not called when state is not FAILED");
}

u32 formal_text[FORMAL_TEXT_SIZE];
