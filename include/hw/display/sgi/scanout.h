/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI graphics scanout: one head's binding to a QEMU console.
 *
 * SGIScanout owns the console, the presented frame, which display lines
 * are dirty, the cursor, the vertical-retrace timer and the queue of swap
 * records. The family owns what a pixel looks like: the scanout asks its
 * resolve_row() hook for each dirty line and presents only those lines.
 * Display line 0 is the top of the monitor.
 *
 * The retrace period is a parameter the family derives from its own mode
 * tables: frame_clocks clocks of a clock_hz clock per frame, blanking
 * included, in `fields` evenly spaced retraces (interlaced and
 * field-sequential formats have more than one). Retrace n falls at
 * epoch + n * frame_clocks / (fields * clock_hz) seconds on
 * QEMU_CLOCK_VIRTUAL, from the epoch each time so the phase does not drift;
 * retrace 0 and every fields-th after it start a frame. A mode with
 * clock_hz 0 has no retrace. The mode may come from guest-programmed
 * tables, so it is checked: a size past SGI_SCANOUT_MAX_DIM presents
 * nothing, and timing the retrace cannot run has none, each with a guest
 * error.
 *
 * Timing and pixels are independent. The retrace runs with nothing looking
 * at the picture, and lines are resolved only for a console update, a
 * display-shm sample or a tap (below). After a retrace's swap, family hook
 * and taps the device's "sgi-vsync" output pulses ("sgi-vsync-N" for head
 * N). sgi_scanout_beam() gives the line counter and the last edge's stamp
 * as functions of the mode, the epoch and the time asked.
 *
 * A swap record takes effect at the first retrace after it is queued, one
 * record per retrace, in order: that retrace publishes SWAPPED with the
 * record's cookie before calling the family's retrace() hook, so the
 * family's bank select and its interrupt see the same frame, and then
 * marks every line dirty so the next update shows the new bank. One record
 * per retrace follows MGRAS, whose kernel flips one bank per retrace
 * interrupt; a family that completes many tags at one retrace keeps its
 * own list and does that from retrace().
 *
 * The cursor is by default the host's, through qemu_console_set_cursor()
 * and qemu_console_set_mouse(), so moving it costs no repaint; a screendump
 * then does not show it. With composite_cursor set the scanout draws it
 * into the presented frame instead, repainting the lines it covered and
 * covers.
 *
 * A video board's overlay windows (scanout-overlay.h) are drawn by the CPU
 * resolve and, for a lent picture, by the lending glue (gpu-lend.c).
 *
 * Every field is main-loop owned, except that sgi_scanout_invalidate() may
 * be called from several threads.
 */
#ifndef HW_DISPLAY_SGI_SCANOUT_H
#define HW_DISPLAY_SGI_SCANOUT_H

#include "qemu/timer.h"
#include "qemu/queue.h"
#include "hw/core/irq.h"
#include "migration/vmstate.h"
#include "ui/console.h"
#include "ui/display-shm.h"
#include "hw/display/sgi/board-memory.h"
#include "hw/display/sgi/head-ops.h"
#include "hw/display/sgi/scanout-overlay.h"
#include "hw/display/sgi/video-timing.h"

#define SGI_CURSOR_MAX 64
#define SGI_SWAP_MAX 16
#define SGI_SCANOUT_MAX_DIM 16384
#define SGI_SCANOUT_MIN_PERIOD_NS SGI_VIDEO_MIN_PERIOD_NS

#define SGI_SCANOUT_MAX_FIELDS SGI_VIDEO_MAX_FIELDS

typedef struct SGIScanoutMode {
    uint32_t width, height;     /* visible pixels and lines */
    uint64_t frame_clocks;      /* clocks per frame, blanking included */
    uint32_t clock_hz;          /* the clock they count; 0: no retrace */
    uint32_t fields;            /* retraces per frame; 0 is 1 */
    uint32_t lines;             /* lines per frame, blanking included; 0: not
                                   known, so no line counter */
} SGIScanoutMode;

typedef SGIVideoBeam SGIScanoutBeam;

/* A picture handed to a tap: complete, cursor drawn, rows from the top. */
typedef struct SGIScanoutFrame {
    uint32_t width, height;
    const uint32_t *rgb;        /* 0x00RRGGBB */
    /*
     * x2b10g10r10 words (DRM XBGR2101010: red 9:0, green 19:10, blue 29:20),
     * or NULL when
     * the family resolves no more than 8 bits or the tap did not ask. Then
     * rgb is made from these: each channel is the top 8 bits of this one.
     */
    const uint32_t *rgb10;
    uint64_t retrace;           /* the retrace that took it */
    int64_t time_ns;            /* its virtual time */
    uint32_t field, fields;     /* which field's retrace, of how many */
} SGIScanoutFrame;

/*
 * Something that consumes the picture. frame() runs in the main loop at
 * each retrace the tap wants, after the family's retrace() hook and the
 * swap it published, and must not keep the frame past its return.
 */
typedef struct SGIScanoutTap {
    void (*frame)(void *opaque, const SGIScanoutFrame *f);
    void *opaque;
    bool every_field;           /* each retrace; else frame starts only */
    bool wide;                  /* wants rgb10 where the family has it */
    QLIST_ENTRY(SGIScanoutTap) next;
} SGIScanoutTap;

typedef struct SGISwapRecord {
    uint64_t seq;
    uint64_t cookie;
} SGISwapRecord;

/*
 * Hooks a family sets with sgi_scanout_set_gpu() to compose its picture on a
 * GPU for viewers that import GPU images. Main loop, except done.
 */
typedef struct SGIScanoutGpuOps {
    /* The image id for the head's mode; as DShmGpuOps. */
    bool (*slot_new)(void *opaque, uint32_t id, uint32_t width,
                     uint32_t height, DisplayShmGpuSlot *out);
    void (*slot_free)(void *opaque, uint32_t id);
    /* Optional: false while the GPU is still opening. */
    bool (*ready)(void *opaque);
    /* Whether the picture can be composed on the GPU now. */
    bool (*usable)(void *opaque);
    /*
     * Start composing the picture into image id. done runs on any thread
     * once the GPU has finished it, and only after QUEUED.
     */
    DShmCompose (*compose)(void *opaque, uint32_t id,
                           void (*done)(void *done_opaque, bool ok),
                           void *done_opaque);
    /* No compose is running or will call done after this returns. */
    void (*quiesce)(void *opaque);
    /*
     * Optional: display lines first .. first + count - 1 were invalidated.
     * Any thread, and not a mark of what the next compose reads.
     */
    void (*damaged)(void *opaque, int first, int count);
    /* Optional, instead of pre_update before a GPU sample: cpu, a viewer reads resolve_row(); gpu, one gets the GPU picture. */
    void (*pre_sample)(void *opaque, bool cpu, bool gpu);
} SGIScanoutGpuOps;

typedef struct SGIScanoutGpu SGIScanoutGpu;

typedef struct SGIScanout {
    QemuConsole *con;
    DeviceState *dev;
    const SGIHeadOps *ops;
    void *opaque;
    bool composite_cursor;      /* draw the cursor into the frame */
    qemu_irq vsync;             /* "sgi-vsync": pulsed at every retrace */
    QLIST_HEAD(, SGIScanoutTap) taps;
    uint32_t *frame10, *frame8; /* the last wide tap frame, and its 8 bits */
    void *test_tap;             /* scanout-test-tap.c, under qtest */

    SGIScanoutMode mode;
    uint32_t *frame;            /* width x height of 0x00RRGGBB */
    /* The display-shm (protocol version 4) head, or NULL without the device. */
    struct DShmHead *dshm;
    DisplayChangeListener vga_dcl; /* polls a head with ops->vga_update */
    DisplaySurface *vga_surface; /* the VGA picture display-shm shows */
    unsigned long *dirty;       /* one bit per display line */
    uint32_t *row;              /* a spare line for a published frame */
    uint32_t frame_width, frame_height; /* what frame was allocated for */

    QEMUTimer *retrace_timer;
    int64_t epoch;              /* virtual time of retrace 0 */
    uint64_t frames;            /* retraces since the epoch */
    uint64_t lines_resolved;    /* lines resolved for a published frame */

    SGISwapRecord swaps[SGI_SWAP_MAX];
    uint32_t swap_head, swap_count;

    /* 0xAARRGGBB, row-major, cursor_w x cursor_h */
    uint32_t cursor_image[SGI_CURSOR_MAX * SGI_CURSOR_MAX];
    uint32_t cursor_w, cursor_h;
    int32_t cursor_hot_x, cursor_hot_y;
    int32_t cursor_x, cursor_y; /* the hot spot, in display coordinates */
    bool cursor_on;
    /* the guest cursor last reported to a viewer, and whether it is shown */
    int32_t guest_x, guest_y;
    bool guest_shown;
    /* lines the composited cursor was last drawn over, first > last: none */
    int32_t cursor_drawn_first, cursor_drawn_last;

    SGIScanoutGpu *gpu;         /* sgi_scanout_set_gpu(), or NULL */
    /* A GPU family's CPU frame read back off the main loop, until done. */
    bool rb_busy;
    bool rb_console;            /* a console update waits for it */
    bool rb_again;              /* ... and asked after it began */
    bool rb_marked;             /* a line was marked during it, any thread */
    bool rb_extra;              /* it is the one more read for rb_again */
    void (*rb_finish)(void *opaque); /* the deferred sample's rest */
    /* An async_tap tap frame: due, and whether the compose out is its. */
    SGIScanoutFrame tap_frame;
    bool tap_wide, tap_due, tap_started;
    struct SGIScanoutOverlay *overlay; /* scanout-overlay.h, or NULL */
} SGIScanout;

/*
 * Bind a scanout to a new console of dev. ops->resolve_row is required;
 * ops->publish is required once a swap is queued. No mode yet: nothing
 * is presented and no retrace runs until sgi_scanout_set_mode().
 */
void sgi_scanout_init(SGIScanout *s, DeviceState *dev,
                      const SGIHeadOps *ops, void *opaque);
/*
 * The same, for a family with several outputs: the console is dev's head
 * `head`, which a screendump's "head" argument names.
 */
void sgi_scanout_init_head(SGIScanout *s, DeviceState *dev, uint32_t head,
                           const SGIHeadOps *ops, void *opaque);
void sgi_scanout_cleanup(SGIScanout *s);

/* A new mode: new frame, everything dirty, retrace phase restarted now. */
void sgi_scanout_set_mode(SGIScanout *s, const SGIScanoutMode *mode);
/*
 * Forget the frame before another producer takes the console; the surface
 * frees its pixels. The next set_mode() makes a new one.
 */
void sgi_scanout_release_frame(SGIScanout *s);
/*
 * sgi_scanout_set_mode() unless the mode is the one already set: a family
 * that restates its mode each pump leaves what a viewer was shown alone.
 */
bool sgi_scanout_set_mode_if_changed(SGIScanout *s,
                                     const SGIScanoutMode *mode);
/*
 * Whether a viewer may steer the pointer by this head: true by default. A
 * model that reports no cursor position (it draws its cursor into its pixels
 * and calls neither sgi_scanout_cursor_move() nor sgi_scanout_cursor_report())
 * gives a steered viewer nothing to close its loop on, so it says false.
 */
void sgi_scanout_set_steerable(SGIScanout *s, bool steerable);
/*
 * Put the retrace phase at epoch, virtual time of retrace 0: for a family
 * whose own timing generator started it earlier than the scan-out learned the
 * mode. Retraces already past are not replayed.
 */
void sgi_scanout_set_epoch(SGIScanout *s, int64_t epoch);
/* The frame's line count, without restarting the retrace phase. */
void sgi_scanout_set_lines(SGIScanout *s, uint32_t lines);
/* Forget swaps and the cursor, repaint, restart the retrace phase. */
void sgi_scanout_reset(SGIScanout *s);

/* Virtual time of retrace n of the current mode, or -1 with no retrace. */
int64_t sgi_scanout_retrace_time(const SGIScanout *s, uint64_t n);

/*
 * The beam at virtual time now_ns, which is not before the epoch: false
 * with no retrace in the mode. Pure: it reads no timer, so it is exact
 * for a time between a retrace and the timer running its handler.
 */
bool sgi_scanout_beam(const SGIScanout *s, int64_t now_ns,
                      SGIScanoutBeam *beam);

/*
 * Add or remove a consumer of the picture. A tap's memory is the caller's
 * and stays valid while it is added. The first tap makes every retrace of
 * the wanted kind resolve the dirty lines, as a console update would.
 */
void sgi_scanout_tap_add(SGIScanout *s, SGIScanoutTap *tap);
void sgi_scanout_tap_remove(SGIScanout *s, SGIScanoutTap *tap);

/* Under qtest, a device's first head gets properties that drive a tap. */
void sgi_scanout_test_tap_init(SGIScanout *s, uint32_t head);
void sgi_scanout_test_tap_cleanup(SGIScanout *s);

/*
 * Put the next retrace at virtual time when, with the ones after it a
 * period apart. The retrace count carries on from where it is. For a
 * family whose own migration stream holds the retrace phase: it calls this
 * from its post_load, after the scanout's, so the destination neither
 * replays every retrace since its own reset nor drifts off the source's
 * phase. A when already past fires at once, and so does every retrace
 * between it and now. A negative when, such as the -1 of an idle timer's
 * expiry, means now: the next retrace fires at once and the rest follow a
 * period apart. With no retrace in the current mode this does nothing.
 */
void sgi_scanout_set_next_retrace(SGIScanout *s, int64_t when);

void sgi_scanout_invalidate(SGIScanout *s, int first, int count);
void sgi_scanout_invalidate_all(SGIScanout *s);
/*
 * Plane rows y0 .. y1 changed. The plane is the displayed one and exactly
 * as tall as the mode: a bottom-origin row maps to display line
 * p->height - 1 - y.
 */
void sgi_scanout_invalidate_plane(SGIScanout *s, const SGIPlane *p,
                                  int y0, int y1);

/*
 * Lend GPU-image viewers the family's GPU-composed picture; others keep
 * resolve_row(). Call after sgi_scanout_init(). With composite_cursor set the
 * composed picture has to carry the cursor image as sgi_scanout_resolve_line()
 * draws it.
 */
void sgi_scanout_set_gpu(SGIScanout *s, const SGIScanoutGpuOps *ops,
                         void *opaque);
/*
 * Before the GPU is destroyed: no compose runs or will call done, and the
 * head stops using the GPU. Does not give a running head CPU frames.
 */
void sgi_scanout_gpu_detach(SGIScanout *s);
/* The family's GPU has finished opening: viewers refused for it may have it. */
void sgi_scanout_gpu_ready(SGIScanout *s);
/* Whether viewers may be lent the GPU picture now. */
bool sgi_scanout_gpu_lendable(SGIScanout *s);
/*
 * The windows on, in drawing order; window n's xmap[n * width + x] and
 * ymap[n * height + y] are the frame pixel the CPU resolve shows, or -1.
 */
unsigned sgi_scanout_overlay_resolve(SGIScanout *s, SGIOverlayWindow *win,
                                     int32_t *xmap, int32_t *ymap);
/* How many overlay windows are on at the last pull. */
unsigned sgi_scanout_overlay_active(SGIScanout *s);
/* Display line y as a shared-memory viewer sees it: resolved, cursor drawn. */
void sgi_scanout_resolve_line(SGIScanout *s, unsigned y, uint32_t *dst);

/* Resolve the dirty lines, draw the cursor if composited, present. */
void sgi_scanout_update(SGIScanout *s);

/*
 * A new cursor image, w x h pixels of 0xAARRGGBB (alpha 0 transparent),
 * with its hot spot at (hot_x, hot_y) in the image. A size past
 * SGI_CURSOR_MAX keeps the image's top-left SGI_CURSOR_MAX square, with a
 * guest error; an empty image hides the cursor.
 */
void sgi_scanout_cursor_define(SGIScanout *s, uint32_t w, uint32_t h,
                               int hot_x, int hot_y, const uint32_t *argb);
/* The hot spot is at display (x, y); on is whether the cursor shows. */
void sgi_scanout_cursor_move(SGIScanout *s, int x, int y, bool on);
/*
 * A model that draws its cursor into the pixels it resolves, and so calls
 * neither of the above, reports where the guest put it: the position, in
 * display pixels, of the point the guest means by the cursor. The
 * shared-memory display's absolute pointer closes its loop on it. Nothing
 * is drawn or shown from this and cursor_on stays 0. A repeat of the last
 * position is dropped.
 */
void sgi_scanout_cursor_report(SGIScanout *s, int x, int y);
/*
 * The guest hid that cursor: tell the viewer there is none, so it stops
 * steering toward a place nothing is drawn. Free to call while hidden.
 */
void sgi_scanout_cursor_hide(SGIScanout *s);

/*
 * Queue a swap to take effect at a coming retrace. With SGI_SWAP_MAX
 * already waiting, publishes FAILED with SGI_FAIL_FULL at once.
 */
void sgi_scanout_queue_swap(SGIScanout *s, uint64_t seq, uint64_t cookie);

/*
 * Migration: mode, retrace phase, queued swaps and the cursor, as a
 * subsection of the family's own description, defined the same way as the
 * board memory's (see board-memory.h). Loading marks everything dirty and
 * re-arms the retrace on the saved phase.
 */
extern const VMStateDescription vmstate_sgi_scanout;

#define VMSTATE_SGI_SCANOUT(_field, _state)                              \
    VMSTATE_STRUCT(_field, _state, 0, vmstate_sgi_scanout, SGIScanout)

#define DEFINE_VMSTATE_SGI_SCANOUT(_vmsd, _name, _state, _field)         \
    static const VMStateDescription _vmsd = {                            \
        .name = (_name),                                                 \
        .version_id = 1,                                                 \
        .minimum_version_id = 1,                                         \
        .fields = (const VMStateField[]) {                               \
            VMSTATE_SGI_SCANOUT(_field, _state),                         \
            VMSTATE_END_OF_LIST()                                        \
        },                                                               \
    }

#endif
