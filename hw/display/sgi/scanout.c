/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI graphics scanout. See the header for the model.
 */
#include "qemu/osdep.h"
#include "qemu/bitmap.h"
#include "qemu/bswap.h"
#include "qemu/host-utils.h"
#include "qemu/log.h"
#include "qemu/main-loop.h"
#include "hw/core/qdev.h"
#include "ui/surface.h"
#include "ui/display-shm.h"
#include "hw/display/sgi/scanout.h"
#include "hw/display/sgi/video-port.h"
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
static void sgi_scanout_overlay_pull(SGIScanout *s);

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
    sgi_scanout_overlay_pull(s);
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

struct SGIScanoutGpu {
    const SGIScanoutGpuOps *ops;
    void *opaque;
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
    if (qatomic_read(&s->rb_busy)) {
        qatomic_set(&s->rb_marked, true);
    }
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

/* An 8-bit channel as a 10-bit one, the top bits repeated below. */
static unsigned sgi_scanout_widen(unsigned c8)
{
    return (c8 << 2) | (c8 >> 6);
}

/* The windows the provider gave at the last pull, and how many are on. */
typedef struct SGIScanoutOverlay {
    SGIOverlayProvider *provider;
    SGIOverlayWindow win[SGI_OVERLAY_WINDOWS];
    unsigned active;
} SGIScanoutOverlay;

static bool sgi_overlay_usable(const SGIOverlayWindow *w)
{
    const SGIOverlayFrame *f = &w->frame;
    size_t row;

    if (!w->enable || w->left >= w->right || w->top >= w->bottom ||
        !f->data || !f->width || !f->height ||
        f->width > SGI_OVERLAY_MAX_DIM || f->height > SGI_OVERLAY_MAX_DIM) {
        return false;
    }
    switch (f->format) {
    case SGI_OVERLAY_X8R8G8B8:
        row = (size_t)f->width * 4;
        break;
    case SGI_OVERLAY_B8G8R8:
        row = (size_t)f->width * 3;
        break;
    case SGI_OVERLAY_CBYCRY8:
        row = (size_t)f->width * 2;
        break;
    case SGI_OVERLAY_YUV422P:
        if (!f->cb || !f->cr || (f->depth != 8 && f->depth != 10)) {
            return false;
        }
        row = (size_t)f->width * 2;
        break;
    default:
        return false;
    }
    /* 4:2:2 shares a chroma pair between two pixels. */
    if ((f->format == SGI_OVERLAY_CBYCRY8 ||
         f->format == SGI_OVERLAY_YUV422P) && (f->width & 1)) {
        return false;
    }
    return f->stride >= row;
}

static bool sgi_overlay_same(const SGIOverlayWindow *a,
                             const SGIOverlayWindow *b)
{
    const SGIOverlayFrame *fa = &a->frame, *fb = &b->frame;

    return a->enable == b->enable && (!a->enable ||
        (a->left == b->left && a->right == b->right && a->top == b->top &&
         a->bottom == b->bottom && a->scale == b->scale &&
         a->src_x == b->src_x && a->src_y == b->src_y &&
         a->scale_num == b->scale_num && a->scale_den == b->scale_den &&
         fa->format == fb->format && fa->width == fb->width &&
         fa->height == fb->height && fa->stride == fb->stride &&
         fa->data == fb->data && fa->cb == fb->cb && fa->cr == fb->cr &&
         fa->depth == fb->depth && fa->generation == fb->generation));
}

/* Repaint the lines under an enabled window's rectangle. */
static void sgi_overlay_dirty(SGIScanout *s, const SGIOverlayWindow *w)
{
    uint32_t bottom = MIN(w->bottom, s->mode.height);

    if (w->enable && w->top < bottom) {
        sgi_scanout_invalidate(s, w->top, bottom - w->top);
    }
}

static void sgi_scanout_overlay_pull(SGIScanout *s)
{
    SGIScanoutOverlay *o = s->overlay;
    SGIOverlayWindow cur[SGI_OVERLAY_WINDOWS] = {};

    if (!o) {
        return;
    }
    o->provider->get_windows(o->provider->opaque, cur);
    o->active = 0;
    for (int i = 0; i < SGI_OVERLAY_WINDOWS; i++) {
        cur[i].enable = sgi_overlay_usable(&cur[i]);
        cur[i].scale_num = MAX(cur[i].scale_num, 1);
        cur[i].scale_den = MAX(cur[i].scale_den, 1);
        if (!sgi_overlay_same(&o->win[i], &cur[i])) {
            trace_sgi_scanout_overlay(i, cur[i].enable, cur[i].left,
                                      cur[i].top, cur[i].right, cur[i].bottom,
                                      cur[i].frame.generation);
            sgi_overlay_dirty(s, &o->win[i]);
            sgi_overlay_dirty(s, &cur[i]);
        }
        o->win[i] = cur[i];
        o->active += cur[i].enable;
    }
}

/* Pixels x0 .. x1 - 1 of frame line y as 0x00RRGGBB, at dst[x]. */
static void sgi_overlay_frame_row(const SGIOverlayFrame *f, unsigned y,
                                  unsigned x0, unsigned x1, uint32_t *dst)
{
    const uint8_t *row = (const uint8_t *)f->data + y * f->stride;
    bool hd = f->width > 720;

    for (unsigned x = x0; x < x1; x++) {
        switch (f->format) {
        case SGI_OVERLAY_X8R8G8B8:
            dst[x] = ldl_he_p(row + x * 4) & 0xffffff;
            break;
        case SGI_OVERLAY_B8G8R8:
            dst[x] = (row[x * 3 + 2] << 16) | (row[x * 3 + 1] << 8) |
                     row[x * 3];
            break;
        case SGI_OVERLAY_CBYCRY8: {
            const uint8_t *p = row + (x & ~1u) * 2;

            dst[x] = sgi_video_yuv_rgb(p[1 + (x & 1) * 2], p[0], p[2], hd);
            break;
        }
        default: {
            unsigned shift = f->depth - 8, c = (x >> 1) * 2;
            const uint8_t *cb = (const uint8_t *)f->cb + y * (f->stride / 2);
            const uint8_t *cr = (const uint8_t *)f->cr + y * (f->stride / 2);

            dst[x] = sgi_video_yuv_rgb(lduw_he_p(row + x * 2) >> shift,
                                       lduw_he_p(cb + c) >> shift,
                                       lduw_he_p(cr + c) >> shift, hd);
        }
        }
    }
}

/* The video pixel (or line) d pixels into the rectangle shows. */
static int64_t sgi_overlay_map(const SGIOverlayWindow *w, bool vertical,
                               uint32_t d)
{
    uint64_t frame = vertical ? w->frame.height : w->frame.width;
    uint64_t rect = vertical ? w->bottom - w->top : w->right - w->left;
    int64_t src = vertical ? w->src_y : w->src_x;

    if (w->scale == SGI_OVERLAY_NEAREST) {
        return (int64_t)(d * frame / rect);
    }
    return src + (int64_t)(d * (uint64_t)w->scale_den / w->scale_num);
}

/* Draw the enabled windows over display line y, 8-bit or wide pixels. */
static __attribute__((noinline)) void
sgi_overlay_draw_row(const SGIScanout *s, unsigned y, uint32_t *dst, bool wide)
{
    const SGIScanoutOverlay *o = s->overlay;
    uint32_t line[SGI_OVERLAY_MAX_DIM];

    for (int i = 0; i < SGI_OVERLAY_WINDOWS; i++) {
        const SGIOverlayWindow *w = &o->win[i];
        uint32_t xe = MIN(w->right, s->mode.width);
        int64_t sy, lo, hi;

        if (!w->enable || y < w->top || y >= w->bottom || xe <= w->left) {
            continue;
        }
        sy = sgi_overlay_map(w, true, y - w->top);
        /* Only the span of the frame line the rectangle reaches. */
        lo = MAX(sgi_overlay_map(w, false, 0), 0);
        hi = MIN(sgi_overlay_map(w, false, xe - 1 - w->left),
                 (int64_t)w->frame.width - 1);
        if (sy < 0 || sy >= w->frame.height || lo > hi) {
            continue;
        }
        sgi_overlay_frame_row(&w->frame, sy, lo, hi + 1, line);
        for (uint32_t x = w->left; x < xe; x++) {
            int64_t sx = sgi_overlay_map(w, false, x - w->left);
            uint32_t c;

            if (sx < lo || sx > hi) {
                continue;
            }
            c = line[sx];
            dst[x] = !wide ? c : sgi_scanout_widen(c >> 16 & 0xff) |
                (sgi_scanout_widen(c >> 8 & 0xff) << 10) |
                (sgi_scanout_widen(c & 0xff) << 20);
        }
    }
}

/* Whether an enabled window covers line y; the row buffer is in the callee. */
static bool sgi_overlay_covers(const SGIScanout *s, unsigned y)
{
    for (int i = 0; i < SGI_OVERLAY_WINDOWS; i++) {
        const SGIOverlayWindow *w = &s->overlay->win[i];

        if (w->enable && y >= w->top && y < w->bottom &&
            MIN(w->right, s->mode.width) > w->left) {
            return true;
        }
    }
    return false;
}

static inline void sgi_scanout_overlay_row(const SGIScanout *s, unsigned y,
                                           uint32_t *dst, bool wide)
{
    if (s->overlay && s->overlay->active && sgi_overlay_covers(s, y)) {
        sgi_overlay_draw_row(s, y, dst, wide);
    }
}

bool sgi_scanout_overlay_register(SGIScanout *s, SGIOverlayProvider *provider)
{
    if (s->overlay) {
        return false;
    }
    s->overlay = g_new0(SGIScanoutOverlay, 1);
    s->overlay->provider = provider;
    return true;
}

void sgi_scanout_overlay_unregister(SGIScanout *s, SGIOverlayProvider *provider)
{
    SGIScanoutOverlay *o = s->overlay;

    g_assert(o && o->provider == provider);
    s->overlay = NULL;
    for (int i = 0; i < SGI_OVERLAY_WINDOWS; i++) {
        sgi_overlay_dirty(s, &o->win[i]);
    }
    g_free(o);
}

unsigned sgi_scanout_overlay_resolve(SGIScanout *s, SGIOverlayWindow *win,
                                     int32_t *xmap, int32_t *ymap)
{
    uint32_t w = s->mode.width, h = s->mode.height;
    unsigned n = 0;

    for (int i = 0; s->overlay && i < SGI_OVERLAY_WINDOWS; i++) {
        const SGIOverlayWindow *ow = &s->overlay->win[i];
        uint32_t xe = MIN(ow->right, w), ye = MIN(ow->bottom, h);
        int32_t *xm = &xmap[n * w], *ym = &ymap[n * h];

        if (!ow->enable || xe <= ow->left || ye <= ow->top) {
            continue;
        }
        /* A pixel the frame does not have shows the graphics, as in the rows. */
        for (uint32_t x = 0; x < w; x++) {
            int64_t sx = x >= ow->left && x < xe ?
                sgi_overlay_map(ow, false, x - ow->left) : -1;

            xm[x] = sx >= 0 && sx < ow->frame.width ? sx : -1;
        }
        for (uint32_t y = 0; y < h; y++) {
            int64_t sy = y >= ow->top && y < ye ?
                sgi_overlay_map(ow, true, y - ow->top) : -1;

            ym[y] = sy >= 0 && sy < ow->frame.height ? sy : -1;
        }
        win[n++] = *ow;
    }
    return n;
}

unsigned sgi_scanout_overlay_active(SGIScanout *s)
{
    return s->overlay ? s->overlay->active : 0;
}

bool sgi_scanout_gpu_lendable(SGIScanout *s)
{
    return s->gpu && s->frame && s->gpu->ops->usable(s->gpu->opaque);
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
    sgi_scanout_overlay_row(s, line, s->row, false);
    if (s->composite_cursor) {
        sgi_scanout_draw_cursor_row(s, line, s->row);
    }
    if (memcmp(dst, s->row, bytes)) {
        memcpy(dst, s->row, bytes);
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
    published = dshm_head_active(s->dshm);
    h = s->mode.height;
    for (y = find_first_bit(s->dirty, h); y < h;
         y = find_next_bit(s->dirty, h, end)) {
        end = find_next_zero_bit(s->dirty, h, y);
        for (unsigned long line = y; line < end; line++) {
            if (published) {
                changed += sgi_scanout_resolve_published(s, line);
                resolved++;
                s->lines_resolved++;
            } else {
                s->ops->resolve_row(s->opaque, line,
                                    &s->frame[line * s->mode.width]);
                sgi_scanout_overlay_row(s, line,
                                        &s->frame[line * s->mode.width],
                                        false);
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
    sgi_scanout_overlay_pull(s);
    if (s->ops->pre_update) {
        s->ops->pre_update(s->opaque);
    }
    sgi_scanout_resolve_dirty(s);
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
        sgi_scanout_overlay_row(s, y, dst, true);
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

/* A frame already resolved, to every tap that wants its retrace. */
static void sgi_scanout_tap_deliver(SGIScanout *s, SGIScanoutFrame f,
                                    bool wide, bool resolve)
{
    SGIScanoutTap *tap, *next;

    if (!s->frame) {
        return;
    }
    wide = wide && s->ops->resolve_row10;
    if (wide && resolve) {
        sgi_scanout_resolve_wide(s);
    }
    f.width = s->mode.width;
    f.height = s->mode.height;
    trace_sgi_scanout_tap(f.retrace, f.field, wide);
    /* A tap may remove itself from its callback. */
    QLIST_FOREACH_SAFE(tap, &s->taps, next, next) {
        if (sgi_scanout_tap_wants(tap, f.field)) {
            f.rgb10 = wide && tap->wide ? s->frame10 : NULL;
            f.rgb = f.rgb10 ? s->frame8 : s->frame;
            tap->frame(tap->opaque, &f);
        }
    }
}

static bool sgi_scanout_rb_start(SGIScanout *s);

/* The due tap frame's compose, off the main loop; false: nothing to compose. */
static bool sgi_scanout_tap_start(SGIScanout *s)
{
    sgi_scanout_overlay_pull(s);
    s->tap_started = sgi_scanout_rb_start(s);
    return s->tap_started;
}

/* The due tap frame, composed here. */
static void sgi_scanout_tap_now(SGIScanout *s)
{
    s->tap_due = s->tap_started = false;
    sgi_scanout_update(s);
    sgi_scanout_tap_deliver(s, s->tap_frame, s->tap_wide, true);
}

/* The retrace's picture to every tap that wants this retrace. */
static void sgi_scanout_tap_frames(SGIScanout *s)
{
    uint32_t fields = sgi_scanout_fields(&s->mode);
    uint32_t field = s->frames % fields;
    SGIScanoutTap *tap;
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
    /* One frame waits at most: the one before goes out first. */
    if (s->tap_due) {
        if (s->rb_busy && (!s->tap_wide || s->frame10)) {
            /* Its compose is late: repeat the last picture, don't wait. */
            sgi_scanout_tap_deliver(s, s->tap_frame, s->tap_wide, false);
        } else {
            sgi_scanout_tap_now(s);
        }
    }
    s->tap_frame = (SGIScanoutFrame) {
        .retrace = s->frames,
        .time_ns = sgi_scanout_retrace_time(s, s->frames),
        .field = field, .fields = fields,
    };
    s->tap_wide = wide;
    s->tap_due = true;
    /* With a compose out already, its done starts this one. */
    if (s->ops->async_tap && s->ops->pre_update_async &&
        (s->rb_busy || sgi_scanout_tap_start(s))) {
        return;
    }
    sgi_scanout_tap_now(s);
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
        dshm_head_cursor_move(s->dshm, x, y, on);
    } else {
        qemu_console_set_mouse(s->con, x, y, on);
    }
}

void sgi_scanout_cursor_report(SGIScanout *s, int x, int y)
{
    if (s->guest_shown && x == s->guest_x && y == s->guest_y) {
        return;
    }
    s->guest_x = x;
    s->guest_y = y;
    /* A head not published yet was told nothing, so a repeat must go out. */
    s->guest_shown = dshm_head_guest_cursor(s->dshm, 2, x, y);
}

void sgi_scanout_cursor_hide(SGIScanout *s)
{
    if (s->guest_shown) {
        s->guest_shown = false;
        /* Kind 0 keeps the last place, which a step in flight still reads. */
        dshm_head_guest_cursor(s->dshm, 0, s->guest_x, s->guest_y);
    }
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

/* The display-shm head's mode, with the frame that holds it. */
static void sgi_scanout_publish_mode(SGIScanout *s)
{
    uint32_t mhz = 0;

    s->vga_surface = NULL;
    if (s->mode.clock_hz && s->mode.frame_clocks) {
        mhz = muldiv64(s->mode.clock_hz, 1000, s->mode.frame_clocks);
    }
    dshm_head_set_cursor_embedded(s->dshm, s->composite_cursor);
    dshm_head_set_mode(s->dshm, s->frame ? s->mode.width : 0,
                       s->frame ? s->mode.height : 0, mhz, s->frame,
                       (size_t)s->mode.width * sizeof(uint32_t));
}

static void sgi_scanout_frame_free(pixman_image_t *image, void *mem)
{
    g_free(mem);
}

/* The frame belongs to the surface: a retained reader keeps it. */
static DisplaySurface *sgi_scanout_surface(SGIScanout *s, uint32_t w,
                                           uint32_t h)
{
    pixman_image_t *image = pixman_image_create_bits(PIXMAN_x8r8g8b8, w, h,
                                                     s->frame, w * 4);
    DisplaySurface *surface;

    pixman_image_set_destroy_function(image, sgi_scanout_frame_free,
                                      s->frame);
    surface = qemu_create_displaysurface_pixman(image);
    /* The surface took its own reference; drop the creator's. */
    pixman_image_unref(image);
    return surface;
}

/* Forget the frame and what goes with it; its surface owns the pixels. */
static void sgi_scanout_drop_frame(SGIScanout *s)
{
    g_free(s->dirty);
    g_free(s->row);
    g_free(s->frame10);
    g_free(s->frame8);
    s->frame10 = s->frame8 = NULL;
    s->row = NULL;
    s->frame = NULL;
    s->dirty = NULL;
    s->frame_width = s->frame_height = 0;
}

/*
 * A frame, dirty map and surface for the mode, when its size changed; true
 * if that published the mode to display-shm.
 */
static bool sgi_scanout_alloc(SGIScanout *s)
{
    uint32_t w = s->mode.width, h = s->mode.height;
    uint32_t *old = s->frame;

    if (old && w == s->frame_width && h == s->frame_height) {
        return false;
    }
    sgi_scanout_drop_frame(s);
    /* The size is sanitized, so w * 4 fits an int. */
    QEMU_BUILD_BUG_ON(SGI_SCANOUT_MAX_DIM > INT_MAX / 4);
    if (w && h) {
        s->frame = g_malloc0((size_t)w * h * 4);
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
    return (w && h) || old;
}

void sgi_scanout_set_mode(SGIScanout *s, const SGIScanoutMode *mode)
{
    s->mode = *mode;
    sgi_scanout_sanitize(&s->mode);
    trace_sgi_scanout_mode(s->mode.width, s->mode.height,
                           s->mode.frame_clocks, s->mode.clock_hz);
    trace_sgi_scanout_fields(sgi_scanout_fields(&s->mode), s->mode.lines);
    /* A second publish of one mode change restarts the producer's sample. */
    if (!sgi_scanout_alloc(s)) {
        sgi_scanout_publish_mode(s);
    }
    s->cursor_drawn_first = 0;
    s->cursor_drawn_last = -1;
    sgi_scanout_invalidate_all(s);
    sgi_scanout_restart(s);
}

void sgi_scanout_release_frame(SGIScanout *s)
{
    sgi_scanout_drop_frame(s);
    sgi_scanout_publish_mode(s);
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

void sgi_scanout_set_steerable(SGIScanout *s, bool steerable)
{
    dshm_head_set_steerable(s->dshm, steerable);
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
    /* The guest's cursor is gone with its registers; tell the viewer. */
    sgi_scanout_cursor_hide(s);
    s->guest_x = s->guest_y = 0;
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

/* The frame is read: the tap and sample that waited, then the console. */
static void sgi_scanout_rb_done(void *opaque)
{
    SGIScanout *s = opaque;
    void (*finish)(void *) = s->rb_finish;
    bool again = s->rb_again && qatomic_read(&s->rb_marked) && !s->rb_extra;

    qatomic_set(&s->rb_busy, false);
    s->rb_finish = NULL;
    if (s->tap_due && s->tap_started) {
        s->tap_due = s->tap_started = false;
        sgi_scanout_resolve_dirty(s);
        sgi_scanout_tap_deliver(s, s->tap_frame, s->tap_wide, true);
    }
    if (finish) {
        dshm_head_sample_resume(s->dshm, finish, s);
    }
    if (s->rb_console) {
        sgi_scanout_resolve_dirty(s);
        s->rb_again = false;
        s->rb_extra = false;
        /* A draw during the read, after a request: one more read, no more. */
        if (again) {
            sgi_scanout_invalidate_all(s);
            if (sgi_scanout_rb_start(s)) {
                s->rb_extra = true;
                return;
            }
        }
        s->rb_console = false;
        qemu_console_hw_update_done(s->con);
    }
    /* A tap frame that waited behind this compose. */
    if (s->tap_due && !s->rb_busy && !sgi_scanout_tap_start(s)) {
        sgi_scanout_tap_now(s);
    }
}

/* Read the frame back on the family's own thread; false: nothing to read. */
static bool sgi_scanout_rb_start(SGIScanout *s)
{
    bool started;

    /* Busy and unmarked before the snapshot, so a later mark is not lost. */
    qatomic_set(&s->rb_busy, true);
    qatomic_set(&s->rb_marked, false);
    started = s->ops->pre_update_async(s->opaque, sgi_scanout_rb_done, s);
    qatomic_set(&s->rb_busy, started);
    return started;
}

/* A GPU or async_console family makes its frame off the main loop. */
static bool sgi_scanout_rb_ok(SGIScanout *s)
{
    return (s->gpu || s->ops->async_console) && s->ops->pre_update_async;
}

/*
 * A VGA core draws into the console surface, not the frame: update it and
 * give display-shm that surface as the head's picture.
 */
static bool sgi_scanout_vga_update(SGIScanout *s)
{
    DisplaySurface *ds;

    if (!s->ops->vga_update || !s->ops->vga_update(s->opaque)) {
        return false;
    }
    ds = qemu_console_surface(s->con);
    if (dshm_head_active(s->dshm)) {
        /* Guest VGA writes mark nothing, so a viewer alone needs the poll. */
        qemu_console_listener_set_refresh(&s->vga_dcl,
                                          GUI_REFRESH_INTERVAL_DEFAULT);
        if (ds != s->vga_surface) {
            s->vga_surface = ds;
            dshm_head_set_mode_owned(s->dshm, surface_width(ds),
                                     surface_height(ds), 0);
        }
    }
    return true;
}

/* Standard VGA modes draw 32-bit surfaces. */
static void sgi_scanout_vga_resolve(void *opaque, unsigned y, uint32_t *dst)
{
    DisplaySurface *ds = ((SGIScanout *)opaque)->vga_surface;

    memcpy(dst, (uint8_t *)surface_data(ds) + (size_t)y * surface_stride(ds),
           (size_t)surface_width(ds) * 4);
}

static void sgi_scanout_vga_refresh(DisplayChangeListener *dcl)
{
    SGIScanout *s = container_of(dcl, SGIScanout, vga_dcl);

    if (!dshm_head_active(s->dshm) || !sgi_scanout_vga_update(s)) {
        qemu_console_listener_set_refresh(dcl, GUI_REFRESH_INTERVAL_IDLE);
    }
}

static void sgi_scanout_vga_gfx_update(DisplayChangeListener *dcl,
                                       int x, int y, int w, int h)
{
    SGIScanout *s = container_of(dcl, SGIScanout, vga_dcl);

    if (s->vga_surface) {
        dshm_head_mark(s->dshm, y, h);
    }
}

static void sgi_scanout_vga_gfx_switch(DisplayChangeListener *dcl,
                                       DisplaySurface *new_surface)
{
    SGIScanout *s = container_of(dcl, SGIScanout, vga_dcl);

    s->vga_surface = NULL;
}

static const DisplayChangeListenerOps sgi_scanout_vga_dcl_ops = {
    .dpy_name = "sgi-vga",
    .dpy_refresh = sgi_scanout_vga_refresh,
    .dpy_gfx_update = sgi_scanout_vga_gfx_update,
    .dpy_gfx_switch = sgi_scanout_vga_gfx_switch,
};

static bool sgi_scanout_gfx_update(void *opaque)
{
    SGIScanout *s = opaque;

    if (sgi_scanout_vga_update(s)) {
        return true;
    }
    if (sgi_scanout_rb_ok(s)) {
        if (s->rb_busy) {
            s->rb_console = s->rb_again = true;
            return false;
        }
        sgi_scanout_overlay_pull(s);
        if (sgi_scanout_rb_start(s)) {
            s->rb_console = true;
            return false;
        }
    }
    sgi_scanout_update(s);
    return true;
}

static const GraphicHwOps sgi_scanout_gfx_ops = {
    .invalidate = sgi_scanout_gfx_invalidate,
    .gfx_update = sgi_scanout_gfx_update,
};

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

static DShmCompose sgi_scanout_gpu_compose_op(void *opaque, uint32_t id,
                                              void (*done)(void *done_opaque,
                                                           bool ok),
                                              void *done_opaque)
{
    SGIScanout *s = opaque;

    return s->gpu->ops->compose(s->gpu->opaque, id, done, done_opaque);
}

static const DShmGpuOps sgi_scanout_dshm_gpu_ops = {
    .slot_new = sgi_scanout_gpu_slot_new,
    .slot_free = sgi_scanout_gpu_slot_free,
    .ready = sgi_scanout_gpu_ready_op,
    .compose = sgi_scanout_gpu_compose_op,
};

/* The shared-memory viewers' line, as resolve_row() and the cursor give it. */
void sgi_scanout_resolve_line(SGIScanout *s, unsigned y, uint32_t *dst)
{
    s->ops->resolve_row(s->opaque, y, dst);
    sgi_scanout_overlay_row(s, y, dst, false);
    if (s->composite_cursor) {
        sgi_scanout_draw_cursor_row(s, y, dst);
    }
}

static void sgi_scanout_dshm_resolve(void *opaque, unsigned y, uint32_t *dst)
{
    sgi_scanout_resolve_line(opaque, y, dst);
}

/*
 * A sample with a GPU board: marks and shared-memory lines. The producer
 * then has the board compose the image (sgi_scanout_gpu_compose_op).
 */
static void sgi_scanout_gpu_sample_rest(void *opaque)
{
    SGIScanout *s = opaque;

    if (s->gpu) {
        dshm_head_sample_marks(s->dshm, sgi_scanout_dshm_resolve, s);
    }
}

static void sgi_scanout_gpu_sample(SGIScanout *s)
{
    SGIScanoutGpu *g = s->gpu;
    bool cpu = dshm_head_cpu_wanted(s->dshm);
    bool gpu = dshm_head_gpu_wanted(s->dshm);

    if (g->ops->pre_sample) {
        if (cpu && sgi_scanout_rb_ok(s) &&
            (s->rb_busy || sgi_scanout_rb_start(s))) {
            /* The lent image follows the CPU frame, read back meanwhile. */
            g->ops->pre_sample(g->opaque, false, gpu);
            s->rb_finish = sgi_scanout_gpu_sample_rest;
            dshm_head_sample_defer(s->dshm);
            return;
        }
        g->ops->pre_sample(g->opaque, cpu, gpu);
    } else if (s->ops->pre_update) {
        s->ops->pre_update(s->opaque);
    }
    sgi_scanout_gpu_sample_rest(s);
}

static void sgi_scanout_dshm_composed(void *opaque)
{
    SGIScanout *s = opaque;

    dshm_head_sample_resume(s->dshm, sgi_scanout_resolve_dirty, s);
}

static void sgi_scanout_dshm_sample(void *opaque)
{
    SGIScanout *s = opaque;

    if (sgi_scanout_vga_update(s)) {
        dshm_head_sample_marks(s->dshm, sgi_scanout_vga_resolve, s);
        return;
    }
    sgi_scanout_overlay_pull(s);
    if (s->gpu) {
        /* A board that cannot compose now ends its GPU viewers' connections. */
        dshm_head_set_lend(s->dshm, sgi_scanout_gpu_lendable(s));
    }
    if (sgi_scanout_gpu_lendable(s)) {
        sgi_scanout_gpu_sample(s);
        return;
    }
    if (sgi_scanout_rb_ok(s)) {
        if (s->rb_busy || sgi_scanout_rb_start(s)) {
            s->rb_finish = sgi_scanout_resolve_dirty;
            dshm_head_sample_defer(s->dshm);
            return;
        }
    } else if (s->ops->pre_update_async &&
               s->ops->pre_update_async(s->opaque, sgi_scanout_dshm_composed,
                                        s)) {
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
    s->dshm = dshm_head_add(s->con, &sgi_scanout_dshm_ops, s, "sgi");
    dshm_head_set_steerable(s->dshm, true);
    if (ops->vga_update) {
        qemu_console_register_listener(s->con, &s->vga_dcl,
                                       &sgi_scanout_vga_dcl_ops);
    }
    sgi_scanout_test_tap_init(s, head);
}

void sgi_scanout_gpu_detach(SGIScanout *s)
{
    if (!s->gpu) {
        return;
    }
    /* No compose is running after this, so none ends in a freed producer. */
    s->gpu->ops->quiesce(s->gpu->opaque);
    /* Frees the head's images through s->gpu. */
    dshm_head_set_gpu(s->dshm, NULL);
    g_free(s->gpu);
    s->gpu = NULL;
}

void sgi_scanout_cleanup(SGIScanout *s)
{
    sgi_scanout_test_tap_cleanup(s);
    /* A tap that outlives the head would be handed a freed frame. */
    assert(QLIST_EMPTY(&s->taps));
    assert(!s->overlay);
    sgi_scanout_gpu_detach(s);
    timer_free(s->retrace_timer);
    s->retrace_timer = NULL;
    qemu_console_unregister_listener(&s->vga_dcl);
    dshm_head_remove(s->dshm);
    s->dshm = NULL;
    qemu_graphic_console_close(s->con);
    s->con = NULL;
    g_free(s->dirty);
    g_free(s->row);
    g_free(s->frame10);
    g_free(s->frame8);
    s->frame = NULL;
    s->frame10 = s->frame8 = NULL;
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
    /* As set_mode: a second publish restarts the producer's sample. */
    if (!sgi_scanout_alloc(s)) {
        sgi_scanout_publish_mode(s);
    }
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
