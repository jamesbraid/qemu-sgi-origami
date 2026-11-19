/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The per-thread re-entry guard SGI graphics heads share. See the header
 * for the contract.
 */
#include "qemu/osdep.h"
#include "qemu/atomic.h"
#include "qemu/timer.h"
#include "hw/display/sgi/head-guard.h"

/* Register accesses and slices this thread is inside, across all heads. */
static __thread unsigned int sgi_head_work_depth;
static bool sgi_head_busy_on;
static uint64_t sgi_head_busy_total;
/* When this thread's outermost access began, or 0 if it was not timed. */
static __thread int64_t sgi_head_began;

static void sgi_head_outermost_begin(void)
{
    sgi_head_began = qatomic_read(&sgi_head_busy_on) ? get_clock() : 0;
}

bool sgi_head_work_enter(void)
{
    if (sgi_head_work_depth) {
        return false;
    }
    sgi_head_work_depth++;
    sgi_head_outermost_begin();
    return true;
}

void sgi_head_work_enter_work(void)
{
    if (!sgi_head_work_depth++) {
        sgi_head_outermost_begin();
    }
}

void sgi_head_work_leave(void)
{
    g_assert(sgi_head_work_depth);
    if (!--sgi_head_work_depth && sgi_head_began) {
        qatomic_add(&sgi_head_busy_total, get_clock() - sgi_head_began);
        sgi_head_began = 0;
    }
}

void sgi_head_busy_enable(bool on)
{
    qatomic_set(&sgi_head_busy_on, on);
}

bool sgi_head_busy_enabled(void)
{
    return qatomic_read(&sgi_head_busy_on);
}

uint64_t sgi_head_busy_ns(void)
{
    return qatomic_read(&sgi_head_busy_total);
}
