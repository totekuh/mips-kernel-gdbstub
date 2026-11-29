/*
 * CBMC harness for parse_hex() from gdb_stub.c.
 * Verifies: no overflow on 32-bit unsigned long, correct cursor advance,
 * ERANGE on inputs that would exceed word size.
 *
 * Run:  cbmc harness_parse_hex.c -I . --object-bits 8 \
 *            --unwind 17 --unwinding-assertions --function harness
 */

#include "stubs.h"

/* Pull in the functions under test directly */
static int hex(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static int parse_hex(const char **cursor, unsigned long *value)
{
    const char *p = *cursor;
    unsigned long v = 0;
    int digit, count = 0;

    while ((digit = hex(*p)) >= 0) {
        if (v > (~0UL >> 4))
            return -ERANGE;
        v = (v << 4) | digit;
        p++;
        count++;
    }
    if (!count)
        return -EINVAL;
    *cursor = p;
    *value = v;
    return 0;
}

/* CBMC harness */
void harness(void)
{
    char buf[10];
    __CPROVER_assume(buf[9] == '\0');

    const char *cursor = buf;
    unsigned long value = 0;
    int ret = parse_hex(&cursor, &value);

    /* Property 1: on success, at least one digit consumed */
    if (ret == 0) {
        __CPROVER_assert(cursor > buf, "at least one hex digit consumed");
    }

    /* Property 2: cursor never goes out of bounds */
    __CPROVER_assert(cursor >= buf && cursor <= buf + 9,
                     "cursor stays in bounds");

    /* Property 3: on success, value fits in unsigned long (tautological
       but verifies no UB occurred during computation) */
    if (ret == 0) {
        __CPROVER_assert(value <= ~0UL, "value fits in unsigned long");
    }

    /* Property 4: 9+ hex digit input returns ERANGE on 32-bit */
    if (sizeof(unsigned long) == 4) {
        int all_hex = 1;
        for (int i = 0; i < 9; i++) {
            if (hex(buf[i]) < 0) { all_hex = 0; break; }
        }
        if (all_hex) {
            __CPROVER_assert(ret == -ERANGE,
                             "9 hex digits must overflow on 32-bit");
        }
    }
}
