/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The timing of one video output as pure arithmetic: when its retraces
 * fall and where its beam is at a time, from the clocks a frame takes, the
 * clock that counts them and the fields a frame has. SGIScanout uses it
 * for the boards that present through it; a board that does not (the
 * PsiTech RAD4) uses it directly. See scanout.h for the model.
 */
#ifndef HW_DISPLAY_SGI_VIDEO_TIMING_H
#define HW_DISPLAY_SGI_VIDEO_TIMING_H

/* 1 kHz: well above any SGI display's field rate. */
#define SGI_VIDEO_MIN_PERIOD_NS 1000000
/* A frame of more fields than any format has is a bad table. */
#define SGI_VIDEO_MAX_FIELDS 8

typedef struct SGIVideoTiming {
    uint64_t frame_clocks;      /* clocks per frame, blanking included */
    uint32_t clock_hz;          /* the clock they count; 0: no retrace */
    uint32_t fields;            /* retraces per frame; 0 is 1 */
    uint32_t lines;             /* lines per frame; 0: no line counter */
} SGIVideoTiming;

/*
 * Where the beam is at a virtual time: the last retrace at or before it,
 * and how far into its field the beam has run.
 */
typedef struct SGIVideoBeam {
    uint64_t retrace;           /* the retrace's number */
    int64_t vsync_ns;           /* its virtual time */
    uint32_t field;             /* retrace % fields */
    int32_t line;               /* lines since the retrace; -1: not known */
} SGIVideoBeam;

/*
 * Check timing that may come from guest-programmed tables. Too many
 * fields, a frame too long to count, or a field period under
 * SGI_VIDEO_MIN_PERIOD_NS, which would re-arm a timer faster than the main
 * loop can run it, leaves no retrace (clock_hz 0), with a guest error that
 * names who. Returns whether the timing was used as given.
 */
bool sgi_video_timing_sanitize(SGIVideoTiming *t, const char *who);

/*
 * Retrace n falls at epoch + n * frame_clocks / (fields * clock_hz)
 * seconds, computed from the epoch each time so the phase does not drift by
 * a rounded period per field. Retrace 0 and every fields-th after it start
 * a frame. -1 with no retrace.
 */
int64_t sgi_video_timing_retrace_time(const SGIVideoTiming *t, int64_t epoch,
                                      uint64_t n);

/*
 * The beam at virtual time now_ns, not before the epoch: false with no
 * retrace. Pure, so it is exact for a time between a retrace and its timer.
 */
bool sgi_video_timing_beam(const SGIVideoTiming *t, int64_t epoch,
                           int64_t now_ns, SGIVideoBeam *beam);

#endif
