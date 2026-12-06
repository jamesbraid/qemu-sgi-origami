/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#include "qemu/osdep.h"
#include "hw/mips/sgi/sgi-clock.h"
#include "hw/core/cpu.h"
#include "qemu/main-loop.h"
#include "qemu/timer.h"

#if defined(CONFIG_POSIX) && defined(CONFIG_PTHREAD_GETCPUCLOCKID) && \
    defined(CLOCK_THREAD_CPUTIME_ID)
#define SGI_CLOCK_HAVE_CPU_TIME 1
#endif

bool sgi_clock_cpu_time_available(void)
{
#ifdef SGI_CLOCK_HAVE_CPU_TIME
    return true;
#else
    return false;
#endif
}

bool sgi_clock_parse(const char *name, SGIClockSource *source, Error **errp)
{
    if (!name || !strcmp(name, "virtual")) {
        *source = SGI_CLOCK_VIRTUAL;
    } else if (!strcmp(name, "cpu-time")) {
        if (!sgi_clock_cpu_time_available()) {
            error_setg(errp, "the cpu-time clock needs a host that reads "
                       "another thread's CPU time");
            return false;
        }
        *source = SGI_CLOCK_CPU_TIME;
    } else {
        error_setg(errp, "clock must be virtual or cpu-time, not '%s'", name);
        return false;
    }
    return true;
}

/* Last raw vCPU CPU time sampled, the compressed count, the hold's end. */
static int64_t last_raw_ns = -1;
static int64_t total_ns;
static int64_t hold_until_ns;
static int64_t test_cpu_ns = -1;

void sgi_clock_hold_stalls(void)
{
    if (last_raw_ns >= 0) {
        hold_until_ns = last_raw_ns + SGI_CLOCK_HOLD_NS;
    }
}

void sgi_clock_set_test_cpu_ns(int64_t ns)
{
    /* Switching between the fixture and the real clock needs a new baseline. */
    if ((ns < 0) != (test_cpu_ns < 0)) {
        last_raw_ns = -1;
    }
    test_cpu_ns = ns;
}

/* The first vCPU thread's CPU time, or -1 while it does not exist. */
static int64_t sgi_clock_vcpu_ns(void)
{
#ifdef SGI_CLOCK_HAVE_CPU_TIME
    CPUState *cpu = first_cpu;
    struct timespec ts;
    clockid_t id;
#endif

    if (test_cpu_ns >= 0) {
        return test_cpu_ns;
    }
#ifdef SGI_CLOCK_HAVE_CPU_TIME
    if (cpu && cpu->created && cpu->thread &&
        !pthread_getcpuclockid(cpu->thread->thread, &id) &&
        !clock_gettime(id, &ts)) {
        return ts.tv_sec * NANOSECONDS_PER_SECOND + ts.tv_nsec;
    }
#endif
    return -1;
}

static int64_t sgi_clock_cpu_time_ns(void)
{
    int64_t raw_ns = sgi_clock_vcpu_ns();
    int64_t delta_ns;

    assert(bql_locked());
    if (raw_ns < 0) {
        return total_ns;
    }
    delta_ns = last_raw_ns >= 0 ? raw_ns - last_raw_ns : 0;
    if (delta_ns < 0) {
        delta_ns = 0;
    }
    /* During a pulse a long run between samples is host work. */
    if (raw_ns < hold_until_ns && delta_ns > SGI_CLOCK_GAP_NS) {
        delta_ns = SGI_CLOCK_GAP_NS;
    }
    total_ns += delta_ns;
    last_raw_ns = raw_ns;
    return total_ns;
}

int64_t sgi_clock_get_ns(SGIClockSource source)
{
    return source == SGI_CLOCK_CPU_TIME ? sgi_clock_cpu_time_ns() :
           qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}
