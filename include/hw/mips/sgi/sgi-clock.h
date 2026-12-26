/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#ifndef HW_MIPS_SGI_SGI_CLOCK_H
#define HW_MIPS_SGI_SGI_CLOCK_H

/*
 * Virtual time for the O2's CRIME timer and one-wire identity line, less the
 * host stalls inside a pulse (mace.rst). Callers hold the BQL.
 */
int64_t sgi_clock_now(void);
/* The same, for a guest's read of the timer: it times its pulses by it. */
int64_t sgi_clock_read_timer(void);
/* The guest drove an edge at the last sgi_clock_now(). */
void sgi_clock_line_edge(bool released);
/* The time left out since the last edge. */
int64_t sgi_clock_left_out(void);

#define SGI_CLOCK_GAP_NS 10000
/* The longest low, a reset, and the end of the presence pulse after it. */
#define SGI_CLOCK_HOLD_LOW_NS 960000
#define SGI_CLOCK_HOLD_HIGH_NS 240000
/* Left out after one edge at most, so an idle guest loses no more. */
#define SGI_CLOCK_STALL_MAX_NS (2LL * NANOSECONDS_PER_SECOND)

#endif
