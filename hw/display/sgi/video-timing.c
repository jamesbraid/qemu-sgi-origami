/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI video output timing: retrace times and the beam. See the header.
 */
#include "qemu/osdep.h"
#include "qemu/host-utils.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "hw/display/sgi/video-timing.h"

static uint32_t sgi_video_fields(const SGIVideoTiming *t)
{
    return t->fields ? t->fields : 1;
}

/* The clock a retrace is counted in: frame_clocks / this is a field's. */
static uint64_t sgi_video_retrace_hz(const SGIVideoTiming *t)
{
    return (uint64_t)t->clock_hz * sgi_video_fields(t);
}

int64_t sgi_video_timing_retrace_time(const SGIVideoTiming *t, int64_t epoch,
                                      uint64_t n)
{
    uint64_t hz = sgi_video_retrace_hz(t), fc = t->frame_clocks;

    if (!hz || !fc) {
        return -1;
    }
    /* n * fc / hz seconds: whole seconds first, so the product fits. */
    return epoch + (n / hz) * fc * NANOSECONDS_PER_SECOND +
           muldiv64((n % hz) * fc, NANOSECONDS_PER_SECOND, hz);
}

bool sgi_video_timing_beam(const SGIVideoTiming *t, int64_t epoch,
                           int64_t now_ns, SGIVideoBeam *beam)
{
    uint64_t hz = sgi_video_retrace_hz(t), fc = t->frame_clocks;
    uint64_t n;
    int64_t since;

    if (!hz || !fc || now_ns < epoch) {
        return false;
    }
    /* A float estimate, then the exact walk to the retrace at or before now. */
    n = (double)(now_ns - epoch) * hz / ((double)fc * NANOSECONDS_PER_SECOND);
    while (sgi_video_timing_retrace_time(t, epoch, n + 1) <= now_ns) {
        n++;
    }
    while (n && sgi_video_timing_retrace_time(t, epoch, n) > now_ns) {
        n--;
    }
    beam->retrace = n;
    beam->vsync_ns = sgi_video_timing_retrace_time(t, epoch, n);
    beam->field = n % sgi_video_fields(t);
    since = now_ns - beam->vsync_ns;
    if (t->lines) {
        /* Clocks into the field, then lines of the frame's fc clocks. */
        uint64_t clocks = muldiv64(since, t->clock_hz, NANOSECONDS_PER_SECOND);

        beam->line = muldiv64(clocks, t->lines, fc);
    } else {
        beam->line = -1;
    }
    return true;
}

bool sgi_video_timing_sanitize(SGIVideoTiming *t, const char *who)
{
    if (t->fields > SGI_VIDEO_MAX_FIELDS) {
        qemu_log_mask(LOG_GUEST_ERROR, "%s: %u fields a frame, more than the "
                      "%u modelled\n", who, t->fields, SGI_VIDEO_MAX_FIELDS);
        t->clock_hz = 0;
        return false;
    }
    if (t->clock_hz &&
        (t->frame_clocks > UINT32_MAX ||
         sgi_video_retrace_hz(t) > UINT32_MAX ||
         muldiv64(t->frame_clocks, NANOSECONDS_PER_SECOND,
                  sgi_video_retrace_hz(t)) < SGI_VIDEO_MIN_PERIOD_NS)) {
        qemu_log_mask(LOG_GUEST_ERROR, "%s: a frame of %" PRIu64 " clocks at "
                      "%u Hz in %u fields is outside the retrace periods "
                      "modelled\n", who, t->frame_clocks, t->clock_hz,
                      sgi_video_fields(t));
        t->clock_hz = 0;
        return false;
    }
    return true;
}
