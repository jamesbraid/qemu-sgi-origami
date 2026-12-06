/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#ifndef HW_MIPS_SGI_SGI_CLOCK_H
#define HW_MIPS_SGI_SGI_CLOCK_H

#include "qapi/error.h"
#include "qom/object.h"

typedef enum SGIClockSource {
    SGI_CLOCK_VIRTUAL,
    SGI_CLOCK_CPU_TIME,
} SGIClockSource;

/* Parses "virtual" or "cpu-time"; NULL means virtual. */
bool sgi_clock_parse(const char *name, SGIClockSource *source, Error **errp);
/* False on hosts that cannot read another thread's CPU time. */
bool sgi_clock_cpu_time_available(void);
/* The first vCPU thread's CPU time, read from any thread with the BQL held. */
int64_t sgi_clock_get_ns(SGIClockSource source);
/* For SGI_CLOCK_HOLD_NS of vCPU time, a longer run counts as the gap. */
void sgi_clock_hold_stalls(void);
/* Test fixtures only: set the vCPU CPU time, or -1 for the real clock. */
void sgi_clock_set_test_cpu_ns(int64_t ns);

#define SGI_CLOCK_GAP_NS 20000
#define SGI_CLOCK_HOLD_NS 2000000

#endif
