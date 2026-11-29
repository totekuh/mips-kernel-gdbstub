/*
 * CBMC harness for bp_set/bp_remove from breakpoints.c.
 * Verifies: set/remove roundtrip, double-set idempotency,
 * no stale BREAK after remove.
 *
 * Run:  cbmc harness_bp_table.c -I . --object-bits 10 \
 *            --unwind 65 --unwinding-assertions --function harness
 */

#include "stubs.h"

u32 formal_text[FORMAL_TEXT_SIZE];

static DEFINE_SPINLOCK(bp_lock);
static int bp_all_suspended = 0;

struct sw_breakpoint {
    unsigned long addr;
    u32 saved_insn;
    int active;
    int installed;
};

#undef MAX_BREAKPOINTS
#define MAX_BREAKPOINTS 4
static struct sw_breakpoint bp_table[MAX_BREAKPOINTS];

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
    if (!ret && !bp_all_suspended) {
        ret = insn_write(addr, MIPS_BREAK_INSN);
        wrote = !ret;
    }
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
    int i, ret = -ENOENT, wrote = 0;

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
            memset(&bp_table[i], 0, sizeof(bp_table[i]));
        }
        break;
    }
    spin_unlock_irqrestore(&bp_lock, flags);
    return ret;
}

void harness(void)
{
    unsigned long addr;
    __CPROVER_assume(addr >= 0x80000000UL && (addr & 3) == 0);
    __CPROVER_assume((addr & 0xFFFF) < (FORMAL_TEXT_SIZE * 4));

    /* Initialize text with a known non-BREAK instruction */
    unsigned int idx = (addr & 0xFFFF) >> 2;
    formal_text[idx] = 0x24020001;  /* li v0, 1 */

    /* Property 1: set succeeds on empty table */
    int r1 = bp_set(addr);
    __CPROVER_assert(r1 == 0, "first bp_set succeeds");

    /* Property 2: BREAK is now in text */
    u32 current;
    insn_read(addr, &current);
    __CPROVER_assert(current == MIPS_BREAK_INSN,
                     "BREAK planted after bp_set");

    /* Property 3: double-set is idempotent */
    int r2 = bp_set(addr);
    __CPROVER_assert(r2 == 0, "double bp_set succeeds (idempotent)");

    /* Property 4: remove succeeds after set */
    int r3 = bp_remove(addr);
    __CPROVER_assert(r3 == 0, "bp_remove after bp_set succeeds");

    /* Property 5: original instruction restored after remove */
    insn_read(addr, &current);
    __CPROVER_assert(current == 0x24020001,
                     "original instruction restored after bp_remove");

    /* Property 6: second remove returns ENOENT */
    int r4 = bp_remove(addr);
    __CPROVER_assert(r4 == -ENOENT, "double bp_remove returns ENOENT");

    /* Property 7: no active slots remain */
    int active_count = 0;
    for (int i = 0; i < MAX_BREAKPOINTS; i++) {
        if (bp_table[i].active)
            active_count++;
    }
    __CPROVER_assert(active_count == 0, "table clean after remove");
}
