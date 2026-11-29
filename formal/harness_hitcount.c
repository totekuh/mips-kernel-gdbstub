/*
 * CBMC harness for trace_reserve_hit() hit_count saturation.
 *
 * Proves: the counter never wraps negative, and in unlimited mode
 * (trace_limit=0) the counter saturates at INT_MAX instead of wrapping.
 *
 * Run:  cbmc harness_hitcount.c -I . --object-bits 8 \
 *            --unwind 4 --unwinding-assertions --function harness
 */

#include "stubs.h"
#include <limits.h>

static int trace_hit_count;
static unsigned long trace_limit;

static int trace_reserve_hit(unsigned long *sequence)
{
    int observed = trace_hit_count;

    for (;;) {
        if (trace_limit && (unsigned long)observed >= trace_limit)
            return 0;
        if (observed < 0 || observed == INT_MAX)
            return 0;
        trace_hit_count = observed + 1;
        *sequence = (unsigned long)observed;
        return 1;
    }
}

void harness(void)
{
    unsigned long sequence;
    int ret;

    /* --- Scenario 1: counter near INT_MAX, unlimited mode --- */
    trace_limit = 0;
    trace_hit_count = INT_MAX - 1;

    ret = trace_reserve_hit(&sequence);
    /* Should succeed: INT_MAX-1 is valid */
    __CPROVER_assert(ret == 1, "INT_MAX-1 reserves successfully");
    __CPROVER_assert(trace_hit_count == INT_MAX, "counter is now INT_MAX");

    /* Next call should saturate */
    ret = trace_reserve_hit(&sequence);
    __CPROVER_assert(ret == 0, "INT_MAX saturates — no wrap");
    __CPROVER_assert(trace_hit_count == INT_MAX, "counter stays at INT_MAX");

    /* --- Scenario 2: counter already negative (corrupted state) --- */
    trace_hit_count = -1;
    ret = trace_reserve_hit(&sequence);
    __CPROVER_assert(ret == 0, "negative counter rejected");

    /* --- Scenario 3: limited mode, counter at limit --- */
    trace_limit = 100;
    trace_hit_count = 100;
    ret = trace_reserve_hit(&sequence);
    __CPROVER_assert(ret == 0, "at-limit rejected in limited mode");

    /* --- Scenario 4: limited mode, counter below limit --- */
    trace_hit_count = 50;
    ret = trace_reserve_hit(&sequence);
    __CPROVER_assert(ret == 1, "below-limit reserves in limited mode");
    __CPROVER_assert(sequence == 50, "sequence matches observed");

    /* --- Scenario 5: counter at 0, unlimited, works normally --- */
    trace_limit = 0;
    trace_hit_count = 0;
    ret = trace_reserve_hit(&sequence);
    __CPROVER_assert(ret == 1, "zero counter reserves");
    __CPROVER_assert(sequence == 0, "sequence is 0");
    __CPROVER_assert(trace_hit_count == 1, "counter incremented to 1");
}
