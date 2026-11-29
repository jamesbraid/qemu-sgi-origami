/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Lock-free update of the CP0 Cause word, split out so a host test can run it.
 */

#ifndef MIPS_CP0_CAUSE_H
#define MIPS_CP0_CAUSE_H

#include "qemu/atomic.h"

/*
 * Replace the named bits of *@cause: clear @clear, then set @set. Returns the
 * value replaced. Devices, the timer and the CPU write different fields with
 * no common lock, so touch only the bits named, never a stale whole word.
 */
static inline uint32_t cp0_cause_word_update(int32_t *cause, uint32_t clear,
                                             uint32_t set)
{
    uint32_t old = qatomic_read(cause);

    for (;;) {
        uint32_t val = (old & ~clear) | set;
        uint32_t seen;

        if (val == old) {
            return old;
        }
        seen = qatomic_cmpxchg(cause, (int32_t)old, (int32_t)val);
        if (seen == old) {
            return old;
        }
        old = seen;
    }
}

#endif
