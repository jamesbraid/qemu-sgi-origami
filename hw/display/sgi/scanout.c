/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI graphics scanout. See the header for the model.
 */
#include "qemu/osdep.h"
#include "qemu/bitmap.h"
#include "qemu/host-utils.h"
#include "qemu/log.h"
#include "qemu/main-loop.h"
#include "hw/core/qdev.h"
#include "ui/surface.h"
#include "ui/sgi-display-shm.h"
#include "ui/display-shm.h"
#include "hw/display/sgi/scanout.h"
#include "trace.h"

static uint32_t sgi_scanout_fields(const SGIScanoutMode *mode)
{
    return mode->fields ? mode->fields : 1;
}

static SGIVideoTiming sgi_scanout_timing(const SGIScanoutMode *mode)
{
    return (SGIVideoTiming) {
        .frame_clocks = mode->frame_clocks, .clock_hz = mode->clock_hz,
        .fields = mode->fields, .lines = mode->lines,
    };
}

int64_t sgi_scanout_retrace_time(const SGIScanout *s, uint64_t n)
{
    SGIVideoTiming t = sgi_scanout_timing(&s->mode);

    return sgi_video_timing_retrace_time(&t, s->epoch, n);
}

bool sgi_scanout_beam(const SGIScanout *s, int64_t now_ns,
                      SGIScanoutBeam *beam)
{
    SGIVideoTiming t = sgi_scanout_timing(&s->mode);

    return sgi_video_timing_beam(&t, s->epoch, now_ns, beam);
}

/*
 * A mode may be derived from guest-programmed timing tables, so it is
 * checked before anything is allocated or armed from it. A size past
 * SGI_SCANOUT_MAX_DIM presents nothing, and timing the retrace cannot run
 * (see sgi_video_timing_sanitize()) has no retrace. Returns whether the
 * mode was used as given.
 */
static bool sgi_scanout_sanitize(SGIScanoutMode *mode)
{
    SGIVideoTiming t = sgi_scanout_timing(mode);
    bool ok = true;

    if (mode->width > SGI_SCANOUT_MAX_DIM ||
        mode->height > SGI_SCANOUT_MAX_DIM) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-scanout: %ux%u exceeds the "
                      "largest mode, %ux%u\n", mode->width, mode->height,
                      SGI_SCANOUT_MAX_DIM, SGI_SCANOUT_MAX_DIM);
        mode->width = mode->height = 0;
        ok = false;
    }
    ok &= sgi_video_timing_sanitize(&t, "sgi-scanout");
    mode->clock_hz = t.clock_hz;
    return ok;
}

static void sgi_scanout_arm(SGIScanout *s)
{
    int64_t when = sgi_scanout_retrace_time(s, s->frames + 1);

    if (when < 0) {
        timer_del(s->retrace_timer);
        dshm_head_retrace_stopped(s->dshm);
    } else {
        timer_mod(s->retrace_timer, when);
    }
}

static void sgi_scanout_restart(SGIScanout *s)
{
    s->epoch = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    s->frames = 0;
    sgi_scanout_arm(s);
}

void sgi_scanout_set_next_retrace(SGIScanout *s, int64_t when)
{
    int64_t next = sgi_scanout_retrace_time(s, s->frames + 1);

    if (next < 0) {
        return;
    }
    /*
     * A negative retrace time reads as no retrace, which would stop the
     * retrace for good; an idle timer's -1 is a request for one now.
     */
    if (when < 0) {
        when = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    }
    /*
     * Move the epoch rather than restart the count, so retrace n stays
     * epoch plus n periods and the next one, frames + 1, lands on when.
     */
    s->epoch = when - (next - s->epoch);
    sgi_scanout_arm(s);
}

static void sgi_scanout_tap_frames(SGIScanout *s);

static void sgi_scanout_retrace(void *opaque)
{
    SGIScanout *s = opaque;
    bool swapped = false;

    s->frames++;
    trace_sgi_scanout_retrace(s->frames, s->swap_count,
                              sgi_scanout_retrace_time(s, s->frames),
                              qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    if (s->swap_count) {
        SGISwapRecord rec = s->swaps[s->swap_head];

        s->swap_head = (s->swap_head + 1) % SGI_SWAP_MAX;
        s->swap_count--;
        trace_sgi_scanout_swap(rec.seq, rec.cookie, s->frames);
        sgi_head_publish(s->ops, s->opaque, rec.seq, SGI_DONE_SWAPPED,
                         rec.cookie, 0);
        swapped = true;
    }
    if (s->ops->retrace) {
        s->ops->retrace(s->opaque);
    }
    /* The family flipped what the lines resolve to: repaint them all. */
    if (swapped) {
        sgi_scanout_invalidate_all(s);
    }
    if (!QLIST_EMPTY(&s->taps)) {
        sgi_scanout_tap_frames(s);
    }
    /* A sample that waited for a retrace takes this one, swap included. */
    dshm_head_retrace(s->dshm);
    /* Last, so a consumer of the edge sees the retrace's state. */
    if (s->vsync) {
        qemu_irq_pulse(s->vsync);
    }
    sgi_scanout_arm(s);
}

/* A GPU compose in flight, until the main loop has told display-shm. */
struct SGIScanoutGpu {
    SGIScanout *s;              /* NULL once the scanout is gone */
    const SGIScanoutGpuOps *ops;
    void *opaque;
    unsigned inflight;
};

void sgi_scanout_invalidate(SGIScanout *s, int first, int count)
{
    int h = s->frame ? s->mode.height : 0;
    int last = first + count - 1;

    first = MAX(first, 0);
    last = MIN(last, h - 1);
    if (first > last) {
        return;
    }
    /*
     * A family publishing its own planes tells the reader before the
     * cheap exit below: the reader clears its bits on its own schedule.
     */
    sgi_display_head_invalidated(s, first, last - first + 1);
    /* Its GPU frames are drawn from marks of their own, never from dirty. */
    if (s->gpu) {
        if (s->gpu->ops->damaged) {
            s->gpu->ops->damaged(s->gpu->opaque, first, last - first + 1);
        }
        if (dshm_head_active(s->dshm)) {
            dshm_head_mark(s->dshm, first, last - first + 1);
        }
    }
    /*
     * A band-parallel draw marks rows from several threads at once, a
     * pixel at a time: leave a row already marked alone rather than make
     * every pixel's store contend for its word.
     */
    if (first == last &&
        qatomic_read(&s->dirty[BIT_WORD(first)]) & BIT_MASK(first)) {
        return;
    }
    bitmap_set_atomic(s->dirty, first, last - first + 1);
    if (dshm_head_active(s->dshm)) {
        dshm_head_marked(s->dshm);
    }
}

void sgi_scanout_invalidate_all(SGIScanout *s)
{
    sgi_scanout_invalidate(s, 0, s->mode.height);
}

void sgi_scanout_invalidate_plane(SGIScanout *s, const SGIPlane *p,
                                  int y0, int y1)
{
    if (p->bottom_origin) {
        int first = (int)p->height - 1 - MAX(y0, y1);
        int last = (int)p->height - 1 - MIN(y0, y1);

        sgi_scanout_invalidate(s, first, last - first + 1);
    } else {
        sgi_scanout_invalidate(s, MIN(y0, y1), ABS(y1 - y0) + 1);
    }
}

/* The display lines the cursor image covers now; first > last if none. */
static void sgi_scanout_cursor_span(const SGIScanout *s, int *first,
                                    int *last)
{
    int top = s->cursor_y - s->cursor_hot_y;

    if (!s->cursor_on || !s->cursor_w || !s->cursor_h) {
        *first = 0;
        *last = -1;
        return;
    }
    *first = top;
    *last = top + (int)s->cursor_h - 1;
}

/* A composited cursor changed: repaint where it was and where it is. */
static void sgi_scanout_cursor_invalidate(SGIScanout *s)
{
    int first, last;

    sgi_scanout_invalidate(s, s->cursor_drawn_first,
                           s->cursor_drawn_last - s->cursor_drawn_first + 1);
    sgi_scanout_cursor_span(s, &first, &last);
    sgi_scanout_invalidate(s, first, last - first + 1);
}

static uint32_t sgi_scanout_blend(uint32_t src, uint32_t dst)
{
    unsigned a = src >> 24;
    uint32_t out = 0;

    if (a == 0xff) {
        return src & 0xffffff;
    }
    for (int sh = 0; sh < 24; sh += 8) {
        unsigned s8 = (src >> sh) & 0xff, d8 = (dst >> sh) & 0xff;

        out |= ((s8 * a + d8 * (255 - a) + 127) / 255) << sh;
    }
    return out;
}

/* Draw the cursor over display line y, whose pixels are at dst. */
static void sgi_scanout_draw_cursor_row(SGIScanout *s, int y, uint32_t *dst)
{
    int left = s->cursor_x - s->cursor_hot_x;
    int top = s->cursor_y - s->cursor_hot_y;
    int w = s->mode.width;
    const uint32_t *src;

    if (!s->cursor_on || y < top || y > top + (int)s->cursor_h - 1) {
        return;
    }
    src = &s->cursor_image[(y - top) * s->cursor_w];
    for (int i = 0; i < (int)s->cursor_w; i++) {
        int x = left + i;

        if (x < 0 || x >= w || !(src[i] >> 24)) {
            continue;
        }
        dst[x] = sgi_scanout_blend(src[i], dst[x]);
    }
}

/*
 * Resolve one line for a reader that sees the frame's memory: into a spare
 * row first, so the frame changes, and the line is marked, only where its
 * pixels do. An unchanged line costs the compare and no store.
 */
static bool sgi_scanout_resolve_published(SGIScanout *s, unsigned long line)
{
    size_t bytes = (size_t)s->mode.width * sizeof(uint32_t);
    uint32_t *dst = &s->frame[line * s->mode.width];

    s->ops->resolve_row(s->opaque, line, s->row);
    if (s->composite_cursor) {
        sgi_scanout_draw_cursor_row(s, line, s->row);
    }
    if (memcmp(dst, s->row, bytes)) {
        memcpy(dst, s->row, bytes);
        sgi_display_head_presented(s, line, 1);
        dshm_head_changed(s->dshm, line, 1);
        return true;
    }
    return false;
}

/* An update after the family's pre_update: resolve the dirty lines. */
static void sgi_scanout_resolve_dirty(void *opaque)
{
    SGIScanout *s = opaque;
    unsigned long h, y, end;
    unsigned resolved = 0, changed = 0;
    bool published;

    if (!s->frame) {
        return;
    }
    dshm_head_sample_start(s->dshm);
    published = sgi_display_head_exact(s) || dshm_head_active(s->dshm);
    h = s->mode.height;
    for (y = find_first_bit(s->dirty, h); y < h;
         y = find_next_bit(s->dirty, h, end)) {
        end = find_next_zero_bit(s->dirty, h, y);
        for (unsigned long line = y; line < end; line++) {
            if (published) {
                changed += sgi_scanout_resolve_published(s, line);
                resolved++;
            } else {
                s->ops->resolve_row(s->opaque, line,
                                    &s->frame[line * s->mode.width]);
                if (s->composite_cursor) {
                    sgi_scanout_draw_cursor_row(s, line,
                        &s->frame[line * s->mode.width]);
                }
            }
        }
        bitmap_clear(s->dirty, y, end - y);
        trace_sgi_scanout_update(y, end - 1);
        qemu_console_update(s->con, 0, y, s->mode.width, end - y);
    }
    if (resolved) {
        trace_sgi_scanout_frame(resolved, changed);
    }
    sgi_display_head_published(s);
    dshm_head_produced(s->dshm, resolved);
    dshm_head_sample_end(s->dshm);
    if (s->composite_cursor) {
        int first, last;

        /*
         * The whole span the cursor covers now, not just the lines this
         * pass repainted: they are what the next change must repaint.
         */
        sgi_scanout_cursor_span(s, &first, &last);
        s->cursor_drawn_first = first;
        s->cursor_drawn_last = last;
    }
}

void sgi_scanout_update(SGIScanout *s)
{
    if (s->ops->pre_update) {
        s->ops->pre_update(s->opaque);
    }
    sgi_scanout_resolve_dirty(s);
}

/* An 8-bit channel as a 10-bit one, the top bits repeated below. */
static unsigned sgi_scanout_widen(unsigned c8)
{
    return (c8 << 2) | (c8 >> 6);
}

/* sgi_scanout_blend() for x2b10g10r10 pixels under an 8-bit cursor. */
static uint32_t sgi_scanout_blend10(uint32_t src, uint32_t dst)
{
    unsigned a = src >> 24;
    uint32_t out = 0;

    /* The cursor's channel i is blue, green, red; red is the low field. */
    for (int i = 0; i < 3; i++) {
        unsigned s10 = sgi_scanout_widen((src >> (8 * i)) & 0xff);
        unsigned d10 = (dst >> (10 * (2 - i))) & 0x3ff;

        out |= ((s10 * a + d10 * (255 - a) + 127) / 255) << (10 * (2 - i));
    }
    return out;
}

static void sgi_scanout_draw_cursor_row10(SGIScanout *s, int y, uint32_t *dst)
{
    int left = s->cursor_x - s->cursor_hot_x;
    int top = s->cursor_y - s->cursor_hot_y;
    int w = s->mode.width;
    const uint32_t *src;

    if (!s->cursor_on || y < top || y > top + (int)s->cursor_h - 1) {
        return;
    }
    src = &s->cursor_image[(y - top) * s->cursor_w];
    for (int i = 0; i < (int)s->cursor_w; i++) {
        int x = left + i;

        if (x < 0 || x >= w || !(src[i] >> 24)) {
            continue;
        }
        dst[x] = sgi_scanout_blend10(src[i], dst[x]);
    }
}

/* Every line again as wide pixels: no dirty marks, as only a tap reads them. */
static void sgi_scanout_resolve_wide(SGIScanout *s)
{
    uint32_t w = s->mode.width, h = s->mode.height;

    if (!s->frame10) {
        s->frame10 = g_new(uint32_t, (size_t)w * h);
        s->frame8 = g_new(uint32_t, (size_t)w * h);
    }
    for (uint32_t y = 0; y < h; y++) {
        uint32_t *dst = &s->frame10[(size_t)y * w];
        uint32_t *dst8 = &s->frame8[(size_t)y * w];

        s->ops->resolve_row10(s->opaque, y, dst);
        if (s->composite_cursor) {
            sgi_scanout_draw_cursor_row10(s, y, dst);
        }
        /* The 8-bit picture a wide tap sees is the wide one's top bits. */
        for (uint32_t x = 0; x < w; x++) {
            dst8[x] = (((dst[x] >> 2) & 0xff) << 16) |
                      (((dst[x] >> 12) & 0xff) << 8) | ((dst[x] >> 22) & 0xff);
        }
    }
}

static bool sgi_scanout_tap_wants(const SGIScanoutTap *tap, uint32_t field)
{
    return tap->every_field || field == 0;
}

void sgi_scanout_tap_add(SGIScanout *s, SGIScanoutTap *tap)
{
    QLIST_INSERT_HEAD(&s->taps, tap, next);
}

void sgi_scanout_tap_remove(SGIScanout *s, SGIScanoutTap *tap)
{
    QLIST_REMOVE(tap, next);
}

/* The retrace's picture to every tap that wants this retrace. */
static void sgi_scanout_tap_frames(SGIScanout *s)
{
    uint32_t fields = sgi_scanout_fields(&s->mode);
    uint32_t field = s->frames % fields;
    SGIScanoutTap *tap, *next;
    SGIScanoutFrame f;
    bool wanted = false, wide = false;

    QLIST_FOREACH(tap, &s->taps, next) {
        if (sgi_scanout_tap_wants(tap, field)) {
            wanted = true;
            wide |= tap->wide;
        }
    }
    if (!wanted) {
        return;
    }
    sgi_scanout_update(s);
    if (!s->frame) {
        return;
    }
    wide = wide && s->ops->resolve_row10;
    if (wide) {
        sgi_scanout_resolve_wide(s);
    }
    f = (SGIScanoutFrame) {
        .width = s->mode.width, .height = s->mode.height,
        .rgb = s->frame,
        .retrace = s->frames,
        .time_ns = sgi_scanout_retrace_time(s, s->frames),
        .field = field, .fields = fields,
    };
    trace_sgi_scanout_tap(s->frames, field, wide);
    /* A tap may remove itself from its callback. */
    QLIST_FOREACH_SAFE(tap, &s->taps, next, next) {
        if (sgi_scanout_tap_wants(tap, field)) {
            f.rgb10 = wide && tap->wide ? s->frame10 : NULL;
            f.rgb = f.rgb10 ? s->frame8 : s->frame;
            tap->frame(tap->opaque, &f);
        }
    }
}

static void sgi_scanout_host_cursor(SGIScanout *s)
{
    /* An empty image is one transparent pixel, replacing the old image. */
    QEMUCursor *c = cursor_alloc(MAX(s->cursor_w, 1), MAX(s->cursor_h, 1));

    c->hot_x = s->cursor_hot_x;
    c->hot_y = s->cursor_hot_y;
    memcpy(c->data, s->cursor_image,
           sizeof(uint32_t) * s->cursor_w * s->cursor_h);
    qemu_console_set_cursor(s->con, c);
    cursor_unref(c);
}

void sgi_scanout_cursor_define(SGIScanout *s, uint32_t w, uint32_t h,
                               int hot_x, int hot_y, const uint32_t *argb)
{
    uint32_t cw = MIN(w, SGI_CURSOR_MAX), ch = MIN(h, SGI_CURSOR_MAX);

    if (cw != w || ch != h) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-scanout: a %ux%u cursor is "
                      "clipped to %ux%u\n", w, h, cw, ch);
    }
    s->cursor_w = cw;
    s->cursor_h = ch;
    s->cursor_hot_x = hot_x;
    s->cursor_hot_y = hot_y;
    memset(s->cursor_image, 0, sizeof(s->cursor_image));
    for (uint32_t y = 0; y < ch; y++) {
        memcpy(&s->cursor_image[y * cw], &argb[(size_t)y * w],
               sizeof(uint32_t) * cw);
    }
    if (s->composite_cursor) {
        sgi_scanout_cursor_invalidate(s);
    } else {
        sgi_scanout_host_cursor(s);
    }
}

void sgi_scanout_cursor_move(SGIScanout *s, int x, int y, bool on)
{
    s->cursor_x = x;
    s->cursor_y = y;
    s->cursor_on = on;
    if (s->composite_cursor) {
        sgi_scanout_cursor_invalidate(s);
        /* No host cursor, but absolute input still needs to see it move. */
        sgi_display_head_guest_cursor(s, x, y);
        dshm_head_cursor_move(s->dshm, x, y, on);
    } else {
        qemu_console_set_mouse(s->con, x, y, on);
    }
}

void sgi_scanout_cursor_report(SGIScanout *s, int x, int y)
{
    sgi_display_head_guest_cursor(s, x, y);
    dshm_head_guest_cursor(s->dshm, 2, x, y);
}

void sgi_scanout_queue_swap(SGIScanout *s, uint64_t seq, uint64_t cookie)
{
    if (s->swap_count == SGI_SWAP_MAX) {
        sgi_head_publish(s->ops, s->opaque, seq, SGI_DONE_FAILED, cookie,
                         SGI_FAIL_FULL);
        return;
    }
    s->swaps[(s->swap_head + s->swap_count) % SGI_SWAP_MAX] =
        (SGISwapRecord) { .seq = seq, .cookie = cookie };
    s->swap_count++;
}

/*
 * The reader's view of the mode and of the frame that holds it, in one
 * layout update so it never sees the new size with the old frame.
 */
static void sgi_scanout_publish_mode(SGIScanout *s)
{
    uint32_t mhz = 0;

    if (s->mode.clock_hz && s->mode.frame_clocks) {
        mhz = muldiv64(s->mode.clock_hz, 1000, s->mode.frame_clocks);
    }
    sgi_display_head_set_frame(s, s->frame ? s->frame_region : NULL,
                               s->frame ? s->mode.width : 0,
                               s->frame ? s->mode.height : 0, mhz);
    dshm_head_set_cursor_embedded(s->dshm, s->composite_cursor);
    dshm_head_set_mode(s->dshm, s->frame ? s->mode.width : 0,
                       s->frame ? s->mode.height : 0, mhz, s->frame,
                       (size_t)s->mode.width * sizeof(uint32_t));
}

static void sgi_scanout_frame_free(pixman_image_t *image, void *mem)
{
    g_free(mem);
}

/* Plain frame memory belongs to the surface: a retained reader keeps it. */
static DisplaySurface *sgi_scanout_surface(SGIScanout *s, uint32_t w,
                                           uint32_t h)
{
    void *mem;

    if (sgi_display_region_take_local(s->frame_region, &mem)) {
        pixman_image_t *image = pixman_image_create_bits(PIXMAN_x8r8g8b8, w, h,
                                                         mem, w * 4);

        pixman_image_set_destroy_function(image, sgi_scanout_frame_free, mem);
        s->frame_region = NULL;
        return qemu_create_displaysurface_pixman(image);
    }
    return qemu_create_displaysurface_from(w, h, PIXMAN_x8r8g8b8, w * 4,
                                           (uint8_t *)s->frame);
}

/* A frame, dirty map and surface for the mode, when its size changed. */
static void sgi_scanout_alloc(SGIScanout *s)
{
    uint32_t w = s->mode.width, h = s->mode.height;
    uint32_t *old = s->frame;
    SGIDisplayRegion *old_region = s->frame_region;

    if (old && w == s->frame_width && h == s->frame_height) {
        return;
    }
    g_free(s->dirty);
    g_free(s->row);
    g_free(s->frame10);
    g_free(s->frame8);
    s->frame10 = s->frame8 = NULL;
    s->row = NULL;
    s->frame = NULL;
    s->frame_region = NULL;
    s->dirty = NULL;
    s->frame_width = s->frame_height = 0;
    /* The size is sanitized, so w * 4 fits an int. */
    QEMU_BUILD_BUG_ON(SGI_SCANOUT_MAX_DIM > INT_MAX / 4);
    if (w && h) {
        s->frame = sgi_display_region_alloc(OBJECT(s->dev), "frame",
                                            (uint64_t)w * h * 4,
                                            SGI_SHM_KIND_PLANE,
                                            &s->frame_region);
        s->dirty = bitmap_new(h);
        s->row = g_new(uint32_t, w);
        s->frame_width = w;
        s->frame_height = h;
        sgi_scanout_publish_mode(s);
        qemu_console_set_surface(s->con, sgi_scanout_surface(s, w, h));
    } else if (old) {
        sgi_scanout_publish_mode(s);
        /* Nothing to show, and the old surface must not outlive its frame. */
        qemu_console_set_surface(s->con,
            qemu_create_placeholder_surface(640, 480, "No display mode"));
    }
    /* Only now: the console's previous surface pointed into it. */
    sgi_display_region_free(old_region);
}

void sgi_scanout_set_mode(SGIScanout *s, const SGIScanoutMode *mode)
{
    s->mode = *mode;
    sgi_scanout_sanitize(&s->mode);
    trace_sgi_scanout_mode(s->mode.width, s->mode.height,
                           s->mode.frame_clocks, s->mode.clock_hz);
    trace_sgi_scanout_fields(sgi_scanout_fields(&s->mode), s->mode.lines);
    sgi_scanout_alloc(s);
    sgi_scanout_publish_mode(s);
    s->cursor_drawn_first = 0;
    s->cursor_drawn_last = -1;
    sgi_scanout_invalidate_all(s);
    sgi_scanout_restart(s);
}

bool sgi_scanout_set_mode_if_changed(SGIScanout *s,
                                     const SGIScanoutMode *mode)
{
    const SGIScanoutMode *cur = &s->mode;
    SGIScanoutMode want = *mode;

    /* What set_mode() would keep, so a mode the checks alter compares equal. */
    sgi_scanout_sanitize(&want);
    if (s->frame && want.width == cur->width && want.height == cur->height &&
        want.frame_clocks == cur->frame_clocks &&
        want.clock_hz == cur->clock_hz && want.fields == cur->fields &&
        want.lines == cur->lines) {
        return false;
    }
    sgi_scanout_set_mode(s, mode);
    return true;
}

void sgi_scanout_set_epoch(SGIScanout *s, int64_t epoch)
{
    SGIScanoutBeam beam;

    s->epoch = epoch;
    /* The retraces before now have fallen elsewhere: none to catch up. */
    s->frames = sgi_scanout_beam(s, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                                 &beam) ? beam.retrace : 0;
    sgi_scanout_arm(s);
}

void sgi_scanout_set_lines(SGIScanout *s, uint32_t lines)
{
    s->mode.lines = lines;
}

void sgi_scanout_reset(SGIScanout *s)
{
    s->swap_head = 0;
    s->swap_count = 0;
    s->cursor_on = false;
    if (!s->composite_cursor) {
        qemu_console_set_mouse(s->con, s->cursor_x, s->cursor_y, false);
    }
    sgi_scanout_invalidate_all(s);
    sgi_scanout_restart(s);
}

static void sgi_scanout_gfx_invalidate(void *opaque)
{
    sgi_scanout_invalidate_all(opaque);
}

static bool sgi_scanout_gfx_update(void *opaque)
{
    sgi_scanout_update(opaque);
    return true;
}

static const GraphicHwOps sgi_scanout_gfx_ops = {
    .invalidate = sgi_scanout_gfx_invalidate,
    .gfx_update = sgi_scanout_gfx_update,
};

typedef struct SGIScanoutGpuJob {
    SGIScanoutGpu *g;
    uint32_t id;
    bool ok;
} SGIScanoutGpuJob;

static bool sgi_scanout_gpu_slot_new(void *opaque, uint32_t id, uint32_t w,
                                     uint32_t h, DisplayShmGpuSlot *out)
{
    SGIScanout *s = opaque;

    return s->gpu->ops->slot_new(s->gpu->opaque, id, w, h, out);
}

static void sgi_scanout_gpu_slot_free(void *opaque, uint32_t id)
{
    SGIScanout *s = opaque;

    s->gpu->ops->slot_free(s->gpu->opaque, id);
}

static bool sgi_scanout_gpu_ready_op(void *opaque)
{
    SGIScanout *s = opaque;

    return !s->gpu->ops->ready || s->gpu->ops->ready(s->gpu->opaque);
}

static const DShmGpuOps sgi_scanout_dshm_gpu_ops = {
    .slot_new = sgi_scanout_gpu_slot_new,
    .slot_free = sgi_scanout_gpu_slot_free,
    .ready = sgi_scanout_gpu_ready_op,
};

/* The shared-memory viewers' line, as resolve_row() and the cursor give it. */
void sgi_scanout_resolve_line(SGIScanout *s, unsigned y, uint32_t *dst)
{
    s->ops->resolve_row(s->opaque, y, dst);
    if (s->composite_cursor) {
        sgi_scanout_draw_cursor_row(s, y, dst);
    }
}

static void sgi_scanout_dshm_resolve(void *opaque, unsigned y, uint32_t *dst)
{
    sgi_scanout_resolve_line(opaque, y, dst);
}

static void sgi_scanout_gpu_finish(void *opaque)
{
    SGIScanoutGpuJob *job = opaque;
    SGIScanoutGpu *g = job->g;

    g->inflight--;
    if (g->s && g->s->dshm) {
        if (job->ok) {
            dshm_head_gpu_publish(g->s->dshm, job->id);
        } else {
            dshm_head_gpu_abort(g->s->dshm, job->id);
        }
    }
    g_free(job);
    if (!g->s && !g->inflight) {
        g_free(g);
    }
}

/* Any thread: the GPU is done with the image; the main loop publishes it. */
static void sgi_scanout_gpu_done(void *opaque, bool ok)
{
    SGIScanoutGpuJob *job = opaque;

    job->ok = ok;
    aio_bh_schedule_oneshot(qemu_get_aio_context(), sgi_scanout_gpu_finish,
                            job);
}

/* A sample with a GPU board: marks, shared-memory lines, then the image. */
static void sgi_scanout_gpu_sample(SGIScanout *s)
{
    SGIScanoutGpu *g = s->gpu;
    SGIScanoutGpuJob *job;
    uint32_t id;

    if (g->ops->pre_sample) {
        g->ops->pre_sample(g->opaque, dshm_head_cpu_wanted(s->dshm),
                           dshm_head_gpu_wanted(s->dshm));
    } else if (s->ops->pre_update) {
        s->ops->pre_update(s->opaque);
    }
    id = dshm_head_sample_marks_gpu(s->dshm, sgi_scanout_dshm_resolve, s);
    if (!id) {
        return;
    }
    job = g_new0(SGIScanoutGpuJob, 1);
    job->g = g;
    job->id = id;
    g->inflight++;
    if (!g->ops->compose(g->opaque, id, sgi_scanout_gpu_done, job)) {
        g->inflight--;
        g_free(job);
        dshm_head_gpu_abort(s->dshm, id);
    }
}

static void sgi_scanout_dshm_composed(void *opaque)
{
    SGIScanout *s = opaque;

    dshm_head_sample_resume(s->dshm, sgi_scanout_resolve_dirty, s);
}

static void sgi_scanout_dshm_sample(void *opaque)
{
    SGIScanout *s = opaque;

    if (s->gpu && s->frame && s->gpu->ops->usable(s->gpu->opaque)) {
        sgi_scanout_gpu_sample(s);
        return;
    }
    if (s->ops->pre_update_async &&
        s->ops->pre_update_async(s->opaque, sgi_scanout_dshm_composed, s)) {
        dshm_head_sample_defer(s->dshm);
        return;
    }
    sgi_scanout_update(s);
}

void sgi_scanout_set_gpu(SGIScanout *s, const SGIScanoutGpuOps *ops,
                         void *opaque)
{
    assert(!s->gpu);
    s->gpu = g_new0(SGIScanoutGpu, 1);
    s->gpu->s = s;
    s->gpu->ops = ops;
    s->gpu->opaque = opaque;
    dshm_head_set_gpu(s->dshm, &sgi_scanout_dshm_gpu_ops);
}

void sgi_scanout_gpu_ready(SGIScanout *s)
{
    if (s->gpu) {
        dshm_head_gpu_ready(s->dshm);
    }
}

static bool sgi_scanout_dshm_retrace_armed(void *opaque)
{
    SGIScanout *s = opaque;

    return s->retrace_timer && timer_pending(s->retrace_timer);
}

static const DShmSourceOps sgi_scanout_dshm_ops = {
    .sample = sgi_scanout_dshm_sample,
    .retrace_armed = sgi_scanout_dshm_retrace_armed,
};

void sgi_scanout_init(SGIScanout *s, DeviceState *dev,
                      const SGIHeadOps *ops, void *opaque)
{
    sgi_scanout_init_head(s, dev, 0, ops, opaque);
}

void sgi_scanout_init_head(SGIScanout *s, DeviceState *dev, uint32_t head,
                           const SGIHeadOps *ops, void *opaque)
{
    assert(ops->resolve_row);
    s->ops = ops;
    s->opaque = opaque;
    s->dev = dev;
    s->cursor_drawn_first = 0;
    s->cursor_drawn_last = -1;
    QLIST_INIT(&s->taps);
    if (dev) {
        /* Head 0's pin is "sgi-vsync"; a device's others are numbered. */
        g_autofree char *pin = head ? g_strdup_printf("sgi-vsync-%u", head) :
                                      g_strdup("sgi-vsync");

        qdev_init_gpio_out_named(dev, &s->vsync, pin, 1);
    }
    s->retrace_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, sgi_scanout_retrace,
                                    s);
    s->con = qemu_graphic_console_create(dev, head, &sgi_scanout_gfx_ops, s);
    /* Until a model converts, every head reaches the reader as xrgb. */
    sgi_display_head_bind(s, SGI_SHM_FAMILY_XRGB, 1);
    s->dshm = dshm_head_add(s->con, &sgi_scanout_dshm_ops, s, "sgi");
    dshm_head_set_steerable(s->dshm, true);
    sgi_scanout_test_tap_init(s, head);
}

void sgi_scanout_cleanup(SGIScanout *s)
{
    sgi_scanout_test_tap_cleanup(s);
    /* A tap that outlives the head would be handed a freed frame. */
    assert(QLIST_EMPTY(&s->taps));
    if (s->gpu) {
        /* Jobs already queued as bottom halves find the scanout gone. */
        s->gpu->ops->quiesce(s->gpu->opaque);
        s->gpu->s = NULL;
        if (!s->gpu->inflight) {
            g_free(s->gpu);
        }
        s->gpu = NULL;
    }
    timer_free(s->retrace_timer);
    s->retrace_timer = NULL;
    sgi_display_head_unbind(s);
    dshm_head_remove(s->dshm);
    s->dshm = NULL;
    qemu_graphic_console_close(s->con);
    s->con = NULL;
    sgi_display_region_free(s->frame_region);
    g_free(s->dirty);
    g_free(s->row);
    g_free(s->frame10);
    g_free(s->frame8);
    s->frame = NULL;
    s->frame10 = s->frame8 = NULL;
    s->frame_region = NULL;
    s->dirty = NULL;
    s->row = NULL;
}

static int sgi_scanout_post_load(void *opaque, int version_id)
{
    SGIScanout *s = opaque;

    if (s->swap_head >= SGI_SWAP_MAX || s->swap_count > SGI_SWAP_MAX ||
        s->cursor_w > SGI_CURSOR_MAX || s->cursor_h > SGI_CURSOR_MAX ||
        !sgi_scanout_sanitize(&s->mode)) {
        return -EINVAL;
    }
    sgi_scanout_alloc(s);
    sgi_scanout_publish_mode(s);
    s->cursor_drawn_first = 0;
    s->cursor_drawn_last = -1;
    sgi_scanout_invalidate_all(s);
    if (!s->composite_cursor) {
        sgi_scanout_host_cursor(s);
        qemu_console_set_mouse(s->con, s->cursor_x, s->cursor_y,
                               s->cursor_on);
    }
    sgi_scanout_arm(s);
    return 0;
}

static const VMStateDescription vmstate_sgi_swap_record = {
    .name = "sgi-swap-record",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64(seq, SGISwapRecord),
        VMSTATE_UINT64(cookie, SGISwapRecord),
        VMSTATE_END_OF_LIST()
    },
};

/*
 * Only a mode with fields is sent, so a progressive head's stream still loads
 * in an older build; the family re-derives the line count when it loads.
 */
static bool sgi_scanout_timing_needed(void *opaque)
{
    SGIScanout *s = opaque;

    return s->mode.fields > 1;
}

static const VMStateDescription vmstate_sgi_scanout_timing = {
    .name = "sgi-scanout/timing",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = sgi_scanout_timing_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(mode.fields, SGIScanout),
        VMSTATE_UINT32(mode.lines, SGIScanout),
        VMSTATE_END_OF_LIST()
    },
};

const VMStateDescription vmstate_sgi_scanout = {
    .name = "sgi-scanout",
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = sgi_scanout_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(mode.width, SGIScanout),
        VMSTATE_UINT32(mode.height, SGIScanout),
        VMSTATE_UINT64(mode.frame_clocks, SGIScanout),
        VMSTATE_UINT32(mode.clock_hz, SGIScanout),
        VMSTATE_INT64(epoch, SGIScanout),
        VMSTATE_UINT64(frames, SGIScanout),
        VMSTATE_STRUCT_ARRAY(swaps, SGIScanout, SGI_SWAP_MAX, 1,
                             vmstate_sgi_swap_record, SGISwapRecord),
        VMSTATE_UINT32(swap_head, SGIScanout),
        VMSTATE_UINT32(swap_count, SGIScanout),
        VMSTATE_UINT32_ARRAY(cursor_image, SGIScanout,
                             SGI_CURSOR_MAX * SGI_CURSOR_MAX),
        VMSTATE_UINT32(cursor_w, SGIScanout),
        VMSTATE_UINT32(cursor_h, SGIScanout),
        VMSTATE_INT32(cursor_hot_x, SGIScanout),
        VMSTATE_INT32(cursor_hot_y, SGIScanout),
        VMSTATE_INT32(cursor_x, SGIScanout),
        VMSTATE_INT32(cursor_y, SGIScanout),
        VMSTATE_BOOL(cursor_on, SGIScanout),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_sgi_scanout_timing,
        NULL
    },
};
