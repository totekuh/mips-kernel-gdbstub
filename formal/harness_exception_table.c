/*
 * CBMC harness for plausible_exception_table() — fixed version.
 *
 * Verifies that the tightened validator requires ALL 32 entries to be
 * aligned kernel-text pointers (>= 0x80000000, 4-byte aligned).
 * A table with valid entries only at indices 9 and 23 but garbage
 * elsewhere is correctly rejected.
 *
 * Run:  cbmc harness_exception_table.c -I . --object-bits 10 \
 *            --unwind 33 --unwinding-assertions --function harness
 */

#include "stubs.h"
#include <string.h>

/* Model: plausible_exception_table reads 32 entries from a candidate address
 * and checks every entry. We inline a simplified version that matches
 * the fixed code (loop over all 32 entries). */

static unsigned long mock_table[32];

static int probe_kernel_read_mock(void *dst, const void *src, unsigned long size)
{
    if (src == (const void *)mock_table && size == sizeof(mock_table)) {
        memcpy(dst, mock_table, size);
        return 0;
    }
    return -1;
}

static int plausible_exception_table(unsigned long candidate)
{
    unsigned long entries[32];
    int i;

    if (candidate < 0x80000000UL || (candidate & 3))
        return 0;
    if (probe_kernel_read_mock(entries, (void *)candidate, sizeof(entries)))
        return 0;
    for (i = 0; i < 32; i++) {
        if (entries[i] < 0x80000000UL || (entries[i] & 3))
            return 0;
    }
    return 1;
}

void harness(void)
{
    /* --- Test 1: Valid table (all 32 entries are aligned kernel pointers) --- */
    for (int i = 0; i < 32; i++)
        mock_table[i] = 0x80010000UL + i * 4;

    int result_valid = plausible_exception_table((unsigned long)mock_table);
    __CPROVER_assert(result_valid == 1, "valid table accepted");

    /* --- Test 2: Table with entry 5 in user range --- */
    mock_table[5] = 0x00400000UL;
    int result_bad_entry = plausible_exception_table((unsigned long)mock_table);
    __CPROVER_assert(result_bad_entry == 0, "table with user-range entry rejected");
    mock_table[5] = 0x80010014UL;  /* restore */

    /* --- Test 3: Table with misaligned entry 17 --- */
    mock_table[17] = 0x80010003UL;
    int result_misaligned = plausible_exception_table((unsigned long)mock_table);
    __CPROVER_assert(result_misaligned == 0, "table with misaligned entry rejected");
    mock_table[17] = 0x80010044UL;  /* restore */

    /* --- Test 4: Symbolic entry at arbitrary position --- */
    unsigned long bad_val;
    int bad_idx;
    __CPROVER_assume(bad_idx >= 0 && bad_idx < 32);
    __CPROVER_assume(bad_val < 0x80000000UL || (bad_val & 3) != 0);

    /* Set all entries valid first */
    for (int i = 0; i < 32; i++)
        mock_table[i] = 0x80010000UL + i * 4;
    /* Inject one bad entry at symbolic position */
    mock_table[bad_idx] = bad_val;

    int result_symbolic = plausible_exception_table((unsigned long)mock_table);
    __CPROVER_assert(result_symbolic == 0,
                     "any single bad entry at any position rejects the table");

    /* --- Test 5: Candidate address in user range --- */
    int result_user = plausible_exception_table(0x00100000UL);
    __CPROVER_assert(result_user == 0, "user-range candidate rejected");

    /* --- Test 6: Misaligned candidate --- */
    int result_unaligned = plausible_exception_table(0x80010001UL);
    __CPROVER_assert(result_unaligned == 0, "misaligned candidate rejected");
}
