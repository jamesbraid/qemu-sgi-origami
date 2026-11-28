/* SPDX-License-Identifier: BSD-3-Clause */
/* Poll-sleep (hardware/bedrock.rst): one thread touches each record. */

#ifndef HW_MIPS_SGI_SN_POLL_SLEEP_H
#define HW_MIPS_SGI_SN_POLL_SLEEP_H

#include "exec/hwaddr.h"
#include "hw/core/cpu.h"

/* Processors from which poll-sleep is on unless the machine sets it. */
#define SGI_POLL_SLEEP_DEFAULT_ON_CPUS 128

#define SGI_POLL_SLEEP_PLACES 4

typedef struct SGIPollSleepPlace {
    hwaddr addr;
    uint64_t value;
    int64_t first_ns;   /* host time the run of unchanged reads began */
    int64_t last_busy;  /* host time not slept at the run's latest read */
    int64_t slice_ns;   /* what the next sleep takes */
    bool used;
} SGIPollSleepPlace;

typedef struct SGIPollSleep {
    SGIPollSleepPlace place[SGI_POLL_SLEEP_PLACES];
    int64_t slept_ns;   /* every sleep so far, so it never counts as busy */
    unsigned int last;  /* the place the latest read used */
} SGIPollSleep;

/*
 * The read at @addr returned @value at host time @now. Returns how long to
 * sleep, or 0. @allowed is asked once per millisecond-long run.
 */
int64_t sgi_poll_sleep_observe(SGIPollSleep *ps, int64_t now, hwaddr addr,
                               uint64_t value, bool counter,
                               bool (*allowed)(void *opaque), void *opaque);

/* The sleep was cut short: start the latest run again. */
void sgi_poll_sleep_restart(SGIPollSleep *ps, int64_t now);

/* An uncached store by this processor ends every run. */
void sgi_poll_sleep_break(SGIPollSleep *ps);

/*
 * Sleep up to @ns in slices of at most 100 us. An exit request, a queued
 * non-line interrupt or @line_pending ends it. Returns the time slept.
 */
int64_t sgi_poll_sleep_wait(SGIPollSleep *ps, CPUState *cs,
                            bool (*line_pending)(CPUState *cs), int64_t ns);

/* Called by the register being read, on the reading thread. */
void sgi_poll_sleep_note_counter(void);
bool sgi_poll_sleep_take_counter(void);

#endif
