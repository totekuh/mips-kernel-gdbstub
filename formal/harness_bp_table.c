/*
 * CBMC harness for bp_set/bp_remove from breakpoints.c.
 * Verifies: set/remove roundtrip, double-set idempotency,
 * no stale BREAK after remove, and pending-removal race safety.
 *
 * Run:  cbmc harness_bp_table.c -I . --object-bits 10 \
 *            --unwind 6 --unwinding-assertions --function harness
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
    int pending_removal;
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
    return ret;
}

/* bp_remove phase 1: mark pending_removal, restore instruction */
int bp_remove_phase1(unsigned long addr, int *out_slot)
{
    unsigned long flags;
    int i, ret = -ENOENT;

    *out_slot = -1;
    spin_lock_irqsave(&bp_lock, flags);
    for (i = 0; i < MAX_BREAKPOINTS; i++) {
        if (!bp_table[i].active || bp_table[i].addr != addr)
            continue;
        ret = 0;
        if (bp_table[i].installed) {
            ret = insn_write(addr, bp_table[i].saved_insn);
            if (!ret) {
                bp_table[i].pending_removal = 1;
                *out_slot = i;
            }
        } else {
            memset(&bp_table[i], 0, sizeof(bp_table[i]));
        }
        break;
    }
    spin_unlock_irqrestore(&bp_lock, flags);
    return ret;
}

/* bp_remove phase 2: after cache flush, zero the slot if still pending */
void bp_remove_phase2(unsigned long addr, int slot)
{
    unsigned long flags;

    if (slot < 0)
        return;
    /* flush_insn(addr) would happen here */
    spin_lock_irqsave(&bp_lock, flags);
    if (bp_table[slot].active && bp_table[slot].addr == addr &&
        bp_table[slot].pending_removal)
        memset(&bp_table[slot], 0, sizeof(bp_table[slot]));
    spin_unlock_irqrestore(&bp_lock, flags);
}

/* Full bp_remove (non-GLOBAL_ICACHE_FLUSH path, for basic tests) */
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

void harness(void)
{
    unsigned long addr;
    __CPROVER_assume(addr >= 0x80000000UL && (addr & 3) == 0);
    __CPROVER_assume((addr & 0xFFFF) < (FORMAL_TEXT_SIZE * 4));

    unsigned int idx = (addr & 0xFFFF) >> 2;
    formal_text[idx] = 0x24020001;  /* li v0, 1 */

    /* --- Basic properties (non-GLOBAL path) --- */

    int r1 = bp_set(addr);
    __CPROVER_assert(r1 == 0, "first bp_set succeeds");

    u32 current;
    insn_read(addr, &current);
    __CPROVER_assert(current == MIPS_BREAK_INSN,
                     "BREAK planted after bp_set");

    int r2 = bp_set(addr);
    __CPROVER_assert(r2 == 0, "double bp_set succeeds (idempotent)");

    int r3 = bp_remove(addr);
    __CPROVER_assert(r3 == 0, "bp_remove after bp_set succeeds");

    insn_read(addr, &current);
    __CPROVER_assert(current == 0x24020001,
                     "original instruction restored after bp_remove");

    int r4 = bp_remove(addr);
    __CPROVER_assert(r4 == -ENOENT, "double bp_remove returns ENOENT");

    /* --- Pending-removal race (GLOBAL_ICACHE_FLUSH path) --- */

    /* Reset text */
    formal_text[idx] = 0x24020001;

    /* Set a BP */
    int r5 = bp_set(addr);
    __CPROVER_assert(r5 == 0, "bp_set before race scenario succeeds");

    /* Phase 1 of remove: marks pending_removal, restores instruction */
    int remove_slot;
    int r6 = bp_remove_phase1(addr, &remove_slot);
    __CPROVER_assert(r6 == 0, "bp_remove phase 1 succeeds");
    __CPROVER_assert(remove_slot >= 0, "phase 1 identified a slot");

    /* Slot is now pending_removal — instruction restored but slot active */
    __CPROVER_assert(bp_table[remove_slot].pending_removal == 1,
                     "slot marked pending_removal after phase 1");

    /* RACE: bp_set at same address between phase 1 and phase 2.
     * With the fix, bp_set sees pending_removal, treats slot as free,
     * allocates it (or another free slot), plants BREAK. */
    formal_text[idx] = 0x24020001;  /* text was restored by phase 1 */
    int r7 = bp_set(addr);
    __CPROVER_assert(r7 == 0, "bp_set during pending_removal succeeds");

    /* BREAK must be in text */
    insn_read(addr, &current);
    __CPROVER_assert(current == MIPS_BREAK_INSN,
                     "BREAK planted despite pending_removal race");

    /* Phase 2 of remove: checks pending_removal before zeroing.
     * If bp_set reused the same slot, pending_removal is now 0 — phase 2
     * won't touch it. If bp_set used a different slot, the pending slot
     * gets zeroed (fine). */
    bp_remove_phase2(addr, remove_slot);

    /* THE KEY PROPERTY: BP must still be active after the full sequence.
     * Before the fix, phase 2 would zero the slot that bp_set just filled,
     * silently losing the BP. */
    int bp_active = 0;
    for (int i = 0; i < MAX_BREAKPOINTS; i++) {
        if (bp_table[i].active && bp_table[i].addr == addr &&
            !bp_table[i].pending_removal)
            bp_active = 1;
    }
    __CPROVER_assert(bp_active, "BP survives pending-removal race");

    /* BREAK must still be in text */
    insn_read(addr, &current);
    __CPROVER_assert(current == MIPS_BREAK_INSN,
                     "BREAK survives pending-removal race in text");
}
