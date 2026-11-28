/* SPDX-License-Identifier: BSD-3-Clause */
/* Poll-sleep: see the header for the contract. */

#include "qemu/osdep.h"
#include "qemu/main-loop.h"
#include "qemu/timer.h"
#include "exec/cpu-interrupt.h"
#include "hw/mips/sgi/sn-poll-sleep.h"

#define POLL_SLEEP_RUN_NS   (1 * SCALE_MS)
#define POLL_SLEEP_GAP_NS   (100 * SCALE_US)
#define POLL_SLEEP_COUNTER_GAP_NS (10 * SCALE_US)
#define POLL_SLEEP_FIRST_NS (50 * SCALE_US)
#define POLL_SLEEP_CAP_NS   (1 * SCALE_MS)
#define POLL_SLEEP_CHUNK_NS (100 * SCALE_US)

static __thread bool counter_read;

void sgi_poll_sleep_note_counter(void)
{
    counter_read = true;
}

bool sgi_poll_sleep_take_counter(void)
{
    bool was = counter_read;

    counter_read = false;
    return was;
}

void sgi_poll_sleep_break(SGIPollSleep *ps)
{
    for (unsigned int i = 0; i < SGI_POLL_SLEEP_PLACES; i++) {
        ps->place[i].used = false;
    }
}

int64_t sgi_poll_sleep_observe(SGIPollSleep *ps, int64_t now, hwaddr addr,
                               uint64_t value, bool counter,
                               bool (*allowed)(void *opaque), void *opaque)
{
    int64_t busy = now - ps->slept_ns;
    SGIPollSleepPlace *p = NULL;
    int64_t ns;

    for (unsigned int i = 0; i < SGI_POLL_SLEEP_PLACES; i++) {
        SGIPollSleepPlace *q = &ps->place[i];

        if (q->used && q->addr == addr) {
            p = q;
            break;
        }
        if (!p || !q->used || (p->used && q->last_busy < p->last_busy)) {
            p = q;
        }
    }
    ps->last = p - ps->place;
    if (!p->used || p->addr != addr ||
        busy - p->last_busy > (counter ? POLL_SLEEP_COUNTER_GAP_NS :
                                         POLL_SLEEP_GAP_NS) ||
        (!counter && value != p->value)) {
        p->used = true;
        p->addr = addr;
        p->value = value;
        p->first_ns = now;
        p->last_busy = busy;
        p->slice_ns = POLL_SLEEP_FIRST_NS;
        return 0;
    }
    p->last_busy = busy;
    if (now - p->first_ns < POLL_SLEEP_RUN_NS) {
        return 0;
    }
    if (!allowed(opaque)) {
        p->first_ns = now;
        return 0;
    }
    ns = p->slice_ns;
    p->slice_ns = MIN(ns * 2, POLL_SLEEP_CAP_NS);
    return ns;
}

void sgi_poll_sleep_restart(SGIPollSleep *ps, int64_t now)
{
    SGIPollSleepPlace *p = &ps->place[ps->last];

    p->first_ns = now;
    p->slice_ns = POLL_SLEEP_FIRST_NS;
}

int64_t sgi_poll_sleep_wait(SGIPollSleep *ps, CPUState *cs,
                            bool (*line_pending)(CPUState *cs), int64_t ns)
{
    int64_t start = qemu_clock_get_ns(QEMU_CLOCK_REALTIME);
    int64_t slept = 0;

    g_assert(!bql_locked());
    /* HARD is set for any pending line, enabled or not. */
    while (slept < ns && !qatomic_read(&cs->exit_request) &&
           !cpu_test_interrupt(cs, ~CPU_INTERRUPT_HARD) && !line_pending(cs)) {
        g_usleep(MIN(ns - slept, POLL_SLEEP_CHUNK_NS) / SCALE_US);
        slept = qemu_clock_get_ns(QEMU_CLOCK_REALTIME) - start;
    }
    ps->slept_ns += slept;
    return slept;
}
