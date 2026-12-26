/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#include "qemu/osdep.h"
#include "hw/mips/sgi/sgi-clock.h"
#include "qemu/main-loop.h"
#include "qemu/timer.h"

/* Virtual time at the last sample, and the stall time left out so far. */
static int64_t last_ns;
static int64_t stalled_ns;
/* Until this count, a gap between samples longer than the cap is a stall. */
static int64_t hold_until_ns;
/* Stall time that may still be left out before the next edge. */
static int64_t stall_budget_ns = SGI_CLOCK_STALL_MAX_NS;
/* The guest read the timer since the last edge; it times its pulses by it. */
static bool polled;
static bool timer_guest;

static int64_t sgi_clock_sample(bool timer)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    int64_t gap = now - last_ns;

    assert(bql_locked());
    if (gap < 0) {
        /* A snapshot load set the clock back: nothing here applies to it. */
        stalled_ns = 0;
        hold_until_ns = 0;
        stall_budget_ns = SGI_CLOCK_STALL_MAX_NS;
        gap = 0;
        last_ns = now;
    }
    /* A guest that never reads the timer has no samples to tell a stall by. */
    if (last_ns - stalled_ns < hold_until_ns && gap > SGI_CLOCK_GAP_NS &&
        (timer || timer_guest)) {
        int64_t stall = MIN(gap - SGI_CLOCK_GAP_NS, stall_budget_ns);

        stalled_ns += stall;
        stall_budget_ns -= stall;
    }
    if (timer) {
        polled = true;
        timer_guest = true;
    }
    last_ns = now;
    return now - stalled_ns;
}

int64_t sgi_clock_read_timer(void)
{
    return sgi_clock_sample(true);
}

int64_t sgi_clock_now(void)
{
    return sgi_clock_sample(false);
}

int64_t sgi_clock_left_out(void)
{
    return SGI_CLOCK_STALL_MAX_NS - stall_budget_ns;
}

void sgi_clock_line_edge(bool released)
{
    if (released) {
        timer_guest = polled;
    }
    polled = false;
    stall_budget_ns = SGI_CLOCK_STALL_MAX_NS;
    hold_until_ns = last_ns - stalled_ns +
                    (released ? SGI_CLOCK_HOLD_HIGH_NS : SGI_CLOCK_HOLD_LOW_NS);
}
