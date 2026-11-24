/*
 * SPDX-License-Identifier: BSD-3-Clause
 * Reading the interrupt vectors pending on an ia64 processor from the
 * register dump, for the qtests that deliver SHub interrupts.
 */

#ifndef SGI_SHUB_TEST_UTIL_H
#define SGI_SHUB_TEST_UTIL_H

#include "libqtest.h"

/* One IRR word of processor N, from the all-processor register dump. */
static inline uint64_t irr_of(QTestState *qts, unsigned cpu, unsigned word)
{
    g_autofree char *regs = qtest_hmp(qts, "info registers -a");
    g_autofree char *tag = g_strdup_printf("CPU#%u", cpu);
    const char *line = strstr(regs, tag);

    g_assert_nonnull(line);
    line = strstr(line, "SAPIC IRR: ");
    g_assert_nonnull(line);
    return g_ascii_strtoull(line + strlen("SAPIC IRR: ") + word * 17, NULL, 16);
}

/* Delivery runs on the processor's own thread: wait for word 0 to fill. */
static inline void wait_irr(QTestState *qts, unsigned cpu)
{
    for (unsigned i = 0; i < 500 && irr_of(qts, cpu, 0) == 0; i++) {
        g_usleep(10000);
    }
}

/* Whether @vector is pending on processor @cpu. */
static inline bool irr_has(QTestState *qts, unsigned cpu, unsigned vector)
{
    return irr_of(qts, cpu, vector / 64) >> (vector % 64) & 1;
}

/* Wait for @vector to be pending on processor @cpu; fail if it never is. */
static inline void wait_vector(QTestState *qts, unsigned cpu, unsigned vector)
{
    for (unsigned i = 0; i < 500 && !irr_has(qts, cpu, vector); i++) {
        g_usleep(10000);
    }
    g_assert_true(irr_has(qts, cpu, vector));
}

#endif
