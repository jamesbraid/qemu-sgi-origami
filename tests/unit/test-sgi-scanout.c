/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI graphics scanout: retrace period and phase, swap records, dirty
 * lines, both cursor paths, and migration.
 *
 * The console is a recorder: the few console entry points the scanout
 * calls are defined here and log what they were given. The virtual clock
 * is a variable the tests advance, and timers are QEMU's own.
 */
#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/module.h"
#include "io/channel-buffer.h"
#include "migration/vmstate.h"
#include "../migration/qemu-file.h"
#include "system/cpu-timers.h"
#include "hw/display/sgi/scanout.h"

static int64_t virtual_ns;

/* The stub producer counts the modes published to it. */
extern unsigned dshm_stub_mode_publishes;

int64_t cpus_get_virtual_clock(void)
{
    return virtual_ns;
}

void cpus_set_virtual_clock(int64_t new_time)
{
    virtual_ns = new_time;
}

/* The vsync pin: raises are counted, as the pulse's level is back at once. */
static unsigned vsync_raises;
static int fake_irq;

void qemu_set_irq(qemu_irq irq, int level)
{
    g_assert(irq == (qemu_irq)&fake_irq);
    vsync_raises += level;
}

typedef struct Update {
    int y, h;
} Update;

static struct {
    GArray *updates;            /* of Update */
    DisplaySurface *surface;
    uint8_t *surface_data;
    bool placeholder;
    int mouse_x, mouse_y, mouse_calls;
    bool mouse_on;
    int cursor_calls, cursor_w, cursor_h, cursor_hot_x, cursor_hot_y;
    uint32_t cursor_pixel0;
} con;

static int fake_console;
static const GraphicHwOps *console_ops;
static void *console_opaque;
static unsigned console_updates_done;

QemuConsole *qemu_graphic_console_create(DeviceState *dev, uint32_t head,
                                         const GraphicHwOps *ops,
                                         void *opaque)
{
    console_ops = ops;
    console_opaque = opaque;
    return (QemuConsole *)&fake_console;
}

static void surface_free(DisplaySurface *surface)
{
    if (surface && surface->image) {
        pixman_image_unref(surface->image);
    }
    g_free(surface);
}

void qemu_graphic_console_close(QemuConsole *c)
{
    surface_free(con.surface);
    con.surface = NULL;
}

DisplaySurface *qemu_create_displaysurface_from(int width, int height,
                                                pixman_format_code_t format,
                                                int linesize, uint8_t *data)
{
    g_assert_cmpint(linesize, ==, width * 4);
    con.surface_data = data;
    con.placeholder = false;
    return g_new0(DisplaySurface, 1);
}

DisplaySurface *qemu_create_displaysurface_pixman(pixman_image_t *image)
{
    DisplaySurface *surface = g_new0(DisplaySurface, 1);

    con.surface_data = (uint8_t *)pixman_image_get_data(image);
    con.placeholder = false;
    surface->image = pixman_image_ref(image);
    return surface;
}

DisplaySurface *qemu_create_placeholder_surface(int w, int h,
                                                const char *msg)
{
    con.surface_data = NULL;
    con.placeholder = true;
    return g_new0(DisplaySurface, 1);
}

void qemu_console_set_surface(QemuConsole *c, DisplaySurface *surface)
{
    surface_free(con.surface);
    con.surface = surface;
}

void qemu_console_update(QemuConsole *c, int x, int y, int w, int h)
{
    Update u = { .y = y, .h = h };

    g_array_append_val(con.updates, u);
}

void qemu_console_hw_update_done(QemuConsole *c)
{
    console_updates_done++;
}

void qemu_console_set_mouse(QemuConsole *c, int x, int y, bool on)
{
    con.mouse_x = x;
    con.mouse_y = y;
    con.mouse_on = on;
    con.mouse_calls++;
}

void qemu_console_set_cursor(QemuConsole *c, QEMUCursor *cursor)
{
    con.cursor_calls++;
    con.cursor_w = cursor->width;
    con.cursor_h = cursor->height;
    con.cursor_hot_x = cursor->hot_x;
    con.cursor_hot_y = cursor->hot_y;
    con.cursor_pixel0 = cursor->data[0];
}

QEMUCursor *cursor_alloc(uint16_t width, uint16_t height)
{
    QEMUCursor *c = g_malloc0(sizeof(QEMUCursor) +
                              sizeof(uint32_t) * width * height);

    c->width = width;
    c->height = height;
    c->refcount = 1;
    return c;
}

void cursor_unref(QEMUCursor *c)
{
    if (c && --c->refcount == 0) {
        g_free(c);
    }
}

typedef struct Head {
    SGIScanout scanout;
    unsigned resolved[2048];    /* resolve_row() calls per line */
    GString *events;            /* swaps and retraces, in order */
} Head;

/* Line y resolves to a colour naming the line and the column. */
static uint32_t line_colour(unsigned y, unsigned x)
{
    return 0x100000 * (y + 1) + x;
}

static void head_resolve_row(void *opaque, unsigned y, uint32_t *dst)
{
    Head *h = opaque;

    h->resolved[y]++;
    for (unsigned x = 0; x < h->scanout.mode.width; x++) {
        dst[x] = line_colour(y, x);
    }
}

static void head_publish(void *opaque, const SGICompletion *c)
{
    Head *h = opaque;

    g_string_append_printf(h->events, "%s:%" PRIx64 " ",
                           c->kind == SGI_DONE_SWAPPED ? "swap" : "fail",
                           c->cookie);
}

static void head_retrace(void *opaque)
{
    Head *h = opaque;

    g_string_append_printf(h->events, "retrace:%" PRIu64 " ",
                           h->scanout.frames);
}

static const SGIHeadOps head_ops = {
    .publish = head_publish,
    .resolve_row = head_resolve_row,
    .retrace = head_retrace,
};

/* A family with 10-bit maps: the line's colour and two more bits each. */
static void head_resolve_row10(void *opaque, unsigned y, uint32_t *dst)
{
    for (unsigned x = 0; x < ((Head *)opaque)->scanout.mode.width; x++) {
        uint32_t c = line_colour(y, x), out = 0;

        for (int i = 0; i < 3; i++) {
            out |= ((((c >> (8 * i)) & 0xff) << 2) | (x & 3)) <<
                   (10 * (2 - i));
        }
        dst[x] = out;
    }
}

static const SGIHeadOps head_ops10 = {
    .publish = head_publish,
    .resolve_row = head_resolve_row,
    .resolve_row10 = head_resolve_row10,
    .retrace = head_retrace,
};

/* 1280x1024 at 60 on MGRAS: 1680x1065 clocks at the PLL's 107.25 MHz. */
static const SGIScanoutMode mgras_1280x1024_60 = {
    .width = 1280, .height = 1024,
    .frame_clocks = 1680 * 1065,
    .clock_hz = 107250000,
};

/* 1080i: 1125 lines of 2200 clocks at 74.25 MHz, two fields of 16.67 ms. */
static const SGIScanoutMode hd_1080i = {
    .width = 1920, .height = 1080,
    .frame_clocks = 2200 * 1125,
    .clock_hz = 74250000,
    .fields = 2, .lines = 1125,
};

static Head *head_new_ops(bool composite, const SGIHeadOps *ops)
{
    Head *h = g_new0(Head, 1);

    con.updates = g_array_new(false, true, sizeof(Update));
    h->events = g_string_new("");
    h->scanout.composite_cursor = composite;
    sgi_scanout_init(&h->scanout, NULL, ops, h);
    h->scanout.vsync = (qemu_irq)&fake_irq;
    vsync_raises = 0;
    return h;
}

static Head *head_new(bool composite)
{
    return head_new_ops(composite, &head_ops);
}

static void head_free(Head *h)
{
    sgi_scanout_cleanup(&h->scanout);
    g_string_free(h->events, true);
    g_array_free(con.updates, true);
    g_free(h);
    memset(&con, 0, sizeof(con));
}

static void run_to(int64_t ns)
{
    virtual_ns = ns;
    qemu_clock_run_timers(QEMU_CLOCK_VIRTUAL);
}

/*
 * The period is the mode's clocks over its clock, 59.943 Hz for this one,
 * and retrace n is computed from the epoch, so a thousand frames later the
 * phase is still exact to the nanosecond.
 */
static void test_retrace_period(void)
{
    Head *h = head_new(false);
    SGIScanout *s = &h->scanout;

    virtual_ns = 5000;
    sgi_scanout_set_mode(s, &mgras_1280x1024_60);
    g_assert_cmpint(s->epoch, ==, 5000);
    g_assert_cmpint(sgi_scanout_retrace_time(s, 1), ==, 5000 + 16682517);
    g_assert_cmpint(sgi_scanout_retrace_time(s, 1000), ==,
                    5000 + 16682517482ll);
    g_assert_cmpint(sgi_scanout_retrace_time(s, 60000), ==,
                    5000 + 1000951048951ll);
    g_assert_cmpfloat_with_epsilon(
        1000 * 1e9 / (sgi_scanout_retrace_time(s, 1000) - 5000), 59.943,
        0.0005);

    run_to(5000 + 16682516);
    g_assert_cmpuint(s->frames, ==, 0);
    run_to(5000 + 16682517);
    g_assert_cmpuint(s->frames, ==, 1);
    g_assert_cmpstr(h->events->str, ==, "retrace:1 ");
    for (uint64_t n = 2; n <= 1000; n++) {
        run_to(sgi_scanout_retrace_time(s, n));
    }
    g_assert_cmpuint(s->frames, ==, 1000);
    g_assert_cmpint(timer_expire_time_ns(s->retrace_timer), ==,
                    sgi_scanout_retrace_time(s, 1001));

    /* Exact far out, where n * frame_clocks alone approaches 2^64. */
    g_assert_cmpint(sgi_scanout_retrace_time(s, 10000000000ull), ==,
                    5000 + 166825174825174825ll);

    /* No clock, no retrace. */
    sgi_scanout_set_mode(s, &(SGIScanoutMode) { .width = 8, .height = 8 });
    g_assert_cmpint(sgi_scanout_retrace_time(s, 1), ==, -1);
    g_assert_false(timer_pending(s->retrace_timer));

    /*
     * A period a guest's timing tables could program but no display has:
     * one clock at 1 GHz would re-arm the timer every nanosecond. It gets
     * no retrace, and neither does a frame too long to count.
     */
    sgi_scanout_set_mode(s, &(SGIScanoutMode) {
        .width = 8, .height = 8, .frame_clocks = 1, .clock_hz = 1000000000,
    });
    g_assert_cmpint(sgi_scanout_retrace_time(s, 1), ==, -1);
    g_assert_false(timer_pending(s->retrace_timer));
    sgi_scanout_set_mode(s, &(SGIScanoutMode) {
        .width = 8, .height = 8, .frame_clocks = 1ull << 40, .clock_hz = 1,
    });
    g_assert_false(timer_pending(s->retrace_timer));
    /* The floor itself is allowed: 1 kHz. */
    sgi_scanout_set_mode(s, &(SGIScanoutMode) {
        .width = 8, .height = 8, .frame_clocks = 1000, .clock_hz = 1000000,
    });
    g_assert_true(timer_pending(s->retrace_timer));
    head_free(h);
}


/* Two fields retrace twice a frame, the pin pulsing at each. */
static void test_field_retrace(void)
{
    Head *h = head_new(false);
    SGIScanout *s = &h->scanout;

    virtual_ns = 5000;
    sgi_scanout_set_mode(s, &hd_1080i);
    /* 2475000 clocks at 74.25 MHz is 33.33 ms: 16666666.67 ns a field. */
    g_assert_cmpint(sgi_scanout_retrace_time(s, 1), ==, 5000 + 16666666);
    g_assert_cmpint(sgi_scanout_retrace_time(s, 2), ==, 5000 + 33333333);
    g_assert_cmpint(sgi_scanout_retrace_time(s, 6000), ==,
                    5000 + 100000000000ll);
    run_to(5000 + 16666665);
    g_assert_cmpuint(s->frames, ==, 0);
    run_to(5000 + 16666666);
    g_assert_cmpuint(s->frames, ==, 1);
    run_to(5000 + 33333333);
    g_assert_cmpstr(h->events->str, ==, "retrace:1 retrace:2 ");
    g_assert_cmpuint(vsync_raises, ==, 2);
    g_assert_cmpint(timer_expire_time_ns(s->retrace_timer), ==,
                    sgi_scanout_retrace_time(s, 3));

    /* One field is a frame: the same mode unlaced retraces at half the rate. */
    sgi_scanout_set_mode(s, &(SGIScanoutMode) {
        .width = 1920, .height = 1080, .frame_clocks = 2200 * 1125,
        .clock_hz = 74250000, .fields = 1, .lines = 1125,
    });
    g_assert_cmpint(sgi_scanout_retrace_time(s, 1) - s->epoch, ==, 33333333);

    /* More fields than a format has, or a field too short to arm. */
    sgi_scanout_set_mode(s, &(SGIScanoutMode) {
        .width = 8, .height = 8, .frame_clocks = 1000, .clock_hz = 1000,
        .fields = SGI_SCANOUT_MAX_FIELDS + 1,
    });
    g_assert_cmpint(sgi_scanout_retrace_time(s, 1), ==, -1);
    sgi_scanout_set_mode(s, &(SGIScanoutMode) {
        .width = 8, .height = 8, .frame_clocks = 1000, .clock_hz = 1000000,
        .fields = 2,
    });
    g_assert_false(timer_pending(s->retrace_timer));
    sgi_scanout_set_mode(s, &(SGIScanoutMode) {
        .width = 8, .height = 8, .frame_clocks = 2000, .clock_hz = 1000000,
        .fields = 2,
    });
    g_assert_true(timer_pending(s->retrace_timer));
    head_free(h);
}

/* The beam depends on the time asked, not on what the timer has run. */
static void test_beam(void)
{
    Head *h = head_new(false);
    SGIScanout *s = &h->scanout;
    SGIScanoutBeam b;

    virtual_ns = 1000;
    sgi_scanout_set_mode(s, &hd_1080i);
    g_assert_false(sgi_scanout_beam(s, 999, &b));
    g_assert_true(sgi_scanout_beam(s, 1000, &b));
    g_assert_cmpuint(b.retrace, ==, 0);
    g_assert_cmpint(b.vsync_ns, ==, 1000);
    g_assert_cmpuint(b.field, ==, 0);
    g_assert_cmpint(b.line, ==, 0);

    /* 10 ms is 742500 clocks: line 337 of the field. */
    g_assert_true(sgi_scanout_beam(s, 1000 + 10000000, &b));
    g_assert_cmpint(b.line, ==, 337);
    /* The timer has not run, and the answer is the same as if it had. */
    g_assert_cmpuint(s->frames, ==, 0);
    g_assert_true(sgi_scanout_beam(s, 1000 + 16666665, &b));
    g_assert_cmpuint(b.retrace, ==, 0);
    g_assert_cmpint(b.line, ==, 562);

    /* The second field starts at retrace 1; the third is a frame start. */
    g_assert_true(sgi_scanout_beam(s, 1000 + 16666666, &b));
    g_assert_cmpuint(b.retrace, ==, 1);
    g_assert_cmpuint(b.field, ==, 1);
    g_assert_cmpint(b.vsync_ns, ==, 1000 + 16666666);
    g_assert_cmpint(b.line, ==, 0);
    g_assert_true(sgi_scanout_beam(s, 1000 + 33333334, &b));
    g_assert_cmpuint(b.retrace, ==, 2);
    g_assert_cmpuint(b.field, ==, 0);
    /* Far out, exact where a float would not be. */
    g_assert_true(sgi_scanout_beam(
        s, sgi_scanout_retrace_time(s, 10000000001ull), &b));
    g_assert_cmpuint(b.retrace, ==, 10000000001ull);
    g_assert_cmpuint(b.field, ==, 1);
    g_assert_true(sgi_scanout_beam(s,
                      sgi_scanout_retrace_time(s, 10000000001ull) - 1, &b));
    g_assert_cmpuint(b.retrace, ==, 10000000000ull);

    /* No line count in the mode: the retrace, and no line. */
    sgi_scanout_set_mode(s, &mgras_1280x1024_60);
    g_assert_true(sgi_scanout_beam(s, s->epoch + 20000000, &b));
    g_assert_cmpuint(b.retrace, ==, 1);
    g_assert_cmpint(b.line, ==, -1);
    /* No clock: no beam. */
    sgi_scanout_set_mode(s, &(SGIScanoutMode) { .width = 8, .height = 8 });
    g_assert_false(sgi_scanout_beam(s, s->epoch + 1, &b));
    head_free(h);
}

typedef struct TapLog {
    Head *head;
    unsigned frames;
    SGIScanoutFrame last;
    uint32_t px;                /* rgb of the first line's column 3 */
    uint32_t px10;              /* rgb10 of it, or 0 */
    bool had_rgb10;
} TapLog;

static void tap_frame(void *opaque, const SGIScanoutFrame *f)
{
    TapLog *t = opaque;

    t->frames++;
    t->last = *f;
    t->px = f->rgb[3];
    t->had_rgb10 = f->rgb10;
    t->px10 = f->rgb10 ? f->rgb10[3] : 0;
    g_string_append_printf(t->head->events, "tap:%" PRIu64 ":%u ", f->retrace,
                           f->field);
}

static unsigned resolved_lines(const Head *h)
{
    unsigned n = 0;

    for (unsigned y = 0; y < ARRAY_SIZE(h->resolved); y++) {
        n += h->resolved[y];
    }
    return n;
}

/* No tap, no line resolved. A frame tap gets every other field's retrace. */
static void test_taps(void)
{
    Head *h = head_new(false);
    SGIScanout *s = &h->scanout;
    TapLog frames = { .head = h }, fields = { .head = h };
    SGIScanoutTap frame_tap = { .frame = tap_frame, .opaque = &frames };
    SGIScanoutTap field_tap = { .frame = tap_frame, .opaque = &fields,
                                .every_field = true };

    virtual_ns = 0;
    sgi_scanout_set_mode(s, &hd_1080i);
    for (uint64_t n = 1; n <= 100; n++) {
        run_to(sgi_scanout_retrace_time(s, n));
    }
    g_assert_cmpuint(s->frames, ==, 100);
    g_assert_cmpuint(resolved_lines(h), ==, 0);
    g_assert_cmpuint(con.updates->len, ==, 0);

    g_string_truncate(h->events, 0);
    sgi_scanout_tap_add(s, &frame_tap);
    run_to(sgi_scanout_retrace_time(s, 101));
    run_to(sgi_scanout_retrace_time(s, 102));
    g_assert_cmpstr(h->events->str, ==, "retrace:101 retrace:102 tap:102:0 ");
    g_assert_cmpuint(frames.frames, ==, 1);
    g_assert_cmpuint(frames.last.width, ==, 1920);
    g_assert_cmpuint(frames.last.height, ==, 1080);
    g_assert_cmpuint(frames.last.field, ==, 0);
    g_assert_cmpuint(frames.last.fields, ==, 2);
    g_assert_cmpint(frames.last.time_ns, ==, sgi_scanout_retrace_time(s, 102));
    g_assert_cmpuint(frames.px, ==, line_colour(0, 3));
    g_assert_false(frames.had_rgb10);
    /* The whole picture was dirty once; later frames cost no line. */
    g_assert_cmpuint(resolved_lines(h), ==, 1080);
    run_to(sgi_scanout_retrace_time(s, 104));
    g_assert_cmpuint(frames.frames, ==, 2);
    g_assert_cmpuint(resolved_lines(h), ==, 1080);

    /* A change is resolved at the next retrace a tap wants, and only it. */
    sgi_scanout_invalidate(s, 40, 2);
    sgi_scanout_tap_add(s, &field_tap);
    run_to(sgi_scanout_retrace_time(s, 105));
    g_assert_cmpuint(fields.frames, ==, 1);
    g_assert_cmpuint(fields.last.field, ==, 1);
    g_assert_cmpuint(frames.frames, ==, 2);
    g_assert_cmpuint(resolved_lines(h), ==, 1082);

    sgi_scanout_tap_remove(s, &field_tap);
    sgi_scanout_tap_remove(s, &frame_tap);
    run_to(sgi_scanout_retrace_time(s, 108));
    g_assert_cmpuint(fields.frames, ==, 1);
    g_assert_cmpuint(frames.frames, ==, 2);
    head_free(h);
}

/* A wide tap gets 10 bits and the 8-bit picture made from them. */
static void test_wide_taps(void)
{
    Head *h = head_new_ops(true, &head_ops10);
    SGIScanout *s = &h->scanout;
    TapLog narrow = { .head = h }, wide = { .head = h };
    SGIScanoutTap narrow_tap = { .frame = tap_frame, .opaque = &narrow };
    SGIScanoutTap wide_tap = { .frame = tap_frame, .opaque = &wide,
                               .wide = true };
    static const uint32_t red[1] = { 0xffff0000 };
    uint32_t px8, px10;

    virtual_ns = 0;
    sgi_scanout_set_mode(s, &mgras_1280x1024_60);
    sgi_scanout_tap_add(s, &narrow_tap);
    sgi_scanout_tap_add(s, &wide_tap);
    run_to(sgi_scanout_retrace_time(s, 1));
    g_assert_cmpuint(narrow.frames, ==, 1);
    g_assert_cmpuint(wide.frames, ==, 1);
    g_assert_false(narrow.had_rgb10);
    g_assert_true(wide.had_rgb10);
    px8 = wide.px;
    px10 = wide.px10;
    for (int i = 0; i < 3; i++) {
        g_assert_cmpuint((px10 >> (10 * (2 - i) + 2)) & 0xff, ==,
                         (px8 >> (8 * i)) & 0xff);
        g_assert_cmpuint((px10 >> (10 * (2 - i))) & 3, ==, 3);
    }

    /* An opaque cursor is the 8-bit colour widened. */
    sgi_scanout_cursor_define(s, 1, 1, 0, 0, red);
    sgi_scanout_cursor_move(s, 3, 0, true);
    run_to(sgi_scanout_retrace_time(s, 2));
    g_assert_cmpuint(wide.px, ==, 0xff0000);
    g_assert_cmpuint(wide.px10, ==, 0x3ff);
    g_assert_cmpuint(narrow.px, ==, 0xff0000);
    /*
     * A translucent cursor blends in 10 bits for the wide tap, and the 8-bit
     * picture it gets is those bits' top 8, whatever rounding the blend did.
     */
    {
        static const uint32_t half[1] = { 0x80ff7f01 };

        sgi_scanout_cursor_define(s, 1, 1, 0, 0, half);
        run_to(sgi_scanout_retrace_time(s, 3));
        g_assert_true(wide.had_rgb10);
        for (int i = 0; i < 3; i++) {
            g_assert_cmpuint((wide.px10 >> (10 * (2 - i) + 2)) & 0xff, ==,
                             (wide.px >> (8 * i)) & 0xff);
        }
        g_assert_cmphex(wide.px10, !=, 0x3ff);
    }
    sgi_scanout_tap_remove(s, &narrow_tap);
    sgi_scanout_tap_remove(s, &wide_tap);
    head_free(h);

    /* A family with 8 bits has no wide rows to hand over. */
    h = head_new(false);
    s = &h->scanout;
    wide = (TapLog) { .head = h };
    sgi_scanout_set_mode(s, &mgras_1280x1024_60);
    sgi_scanout_tap_add(s, &wide_tap);
    run_to(sgi_scanout_retrace_time(s, 1));
    g_assert_cmpuint(wide.frames, ==, 1);
    g_assert_false(wide.had_rgb10);
    sgi_scanout_tap_remove(s, &wide_tap);
    head_free(h);
}

GPtrArray *test_pin_names;

/* Head 0's vsync pin is "sgi-vsync"; a later head's is numbered, not a clash. */
static void test_vsync_pin_names(void)
{
    static int fake_dev;
    SGIScanout a = { 0 }, b = { 0 }, c = { 0 };
    Head *h = head_new(false);

    test_pin_names = g_ptr_array_new_with_free_func(g_free);
    sgi_scanout_init_head(&a, (DeviceState *)&fake_dev, 0, &head_ops, h);
    sgi_scanout_init_head(&b, (DeviceState *)&fake_dev, 1, &head_ops, h);
    sgi_scanout_init_head(&c, (DeviceState *)&fake_dev, 7, &head_ops, h);
    g_assert_cmpuint(test_pin_names->len, ==, 3);
    g_assert_cmpstr(g_ptr_array_index(test_pin_names, 0), ==, "sgi-vsync");
    g_assert_cmpstr(g_ptr_array_index(test_pin_names, 1), ==, "sgi-vsync-1");
    g_assert_cmpstr(g_ptr_array_index(test_pin_names, 2), ==, "sgi-vsync-7");
    sgi_scanout_cleanup(&a);
    sgi_scanout_cleanup(&b);
    sgi_scanout_cleanup(&c);
    g_ptr_array_free(test_pin_names, true);
    test_pin_names = NULL;
    head_free(h);
}

/* A phase set from a family's own start: no retrace before now replays. */
static void test_set_epoch(void)
{
    Head *h = head_new(false);
    SGIScanout *s = &h->scanout;

    virtual_ns = 1000;
    sgi_scanout_set_mode(s, &hd_1080i);
    virtual_ns = 40000000;
    sgi_scanout_set_epoch(s, 10000);
    g_assert_cmpint(s->epoch, ==, 10000);
    g_assert_cmpuint(s->frames, ==, 2);
    g_assert_cmpint(timer_expire_time_ns(s->retrace_timer), ==,
                    sgi_scanout_retrace_time(s, 3));
    g_assert_cmpuint(h->events->len, ==, 0);

    /* Restating the mode leaves the phase; a new one restarts it. */
    g_assert_false(sgi_scanout_set_mode_if_changed(s, &hd_1080i));
    g_assert_cmpint(s->epoch, ==, 10000);
    g_assert_true(sgi_scanout_set_mode_if_changed(s, &mgras_1280x1024_60));
    g_assert_cmpint(s->epoch, ==, virtual_ns);
    /* A mode the checks alter (too many fields) compares as it was kept. */
    {
        const SGIScanoutMode bad = {
            .width = 8, .height = 8, .frame_clocks = 1000,
            .clock_hz = 1000000, .fields = SGI_SCANOUT_MAX_FIELDS + 1,
        };

        g_assert_true(sgi_scanout_set_mode_if_changed(s, &bad));
        g_assert_false(sgi_scanout_set_mode_if_changed(s, &bad));
    }
    sgi_scanout_set_mode(s, &hd_1080i);

    /* A start still to come: no retrace has fallen, the first is a field on. */
    sgi_scanout_set_epoch(s, virtual_ns + 5000);
    g_assert_cmpuint(s->frames, ==, 0);
    g_assert_cmpint(timer_expire_time_ns(s->retrace_timer), ==,
                    virtual_ns + 5000 + 16666666);
    head_free(h);
}

/*
 * One swap takes effect per retrace, in order, published before the
 * family's retrace hook; a seventeenth waiting swap fails at once.
 */
static void test_swaps(void)
{
    Head *h = head_new(false);
    SGIScanout *s = &h->scanout;

    virtual_ns = 0;
    sgi_scanout_set_mode(s, &mgras_1280x1024_60);
    sgi_scanout_queue_swap(s, 1, 0xa);
    sgi_scanout_queue_swap(s, 2, 0xb);
    sgi_scanout_update(s);
    memset(h->resolved, 0, sizeof(h->resolved));
    run_to(sgi_scanout_retrace_time(s, 1));
    /* The swap changed what every line resolves to: all are repainted. */
    sgi_scanout_update(s);
    g_assert_cmpuint(h->resolved[0], ==, 1);
    g_assert_cmpuint(h->resolved[1023], ==, 1);
    g_assert_cmpint(g_array_index(con.updates, Update,
                                  con.updates->len - 1).h, ==, 1024);
    run_to(sgi_scanout_retrace_time(s, 2));
    run_to(sgi_scanout_retrace_time(s, 3));
    /* A retrace with no swap repaints nothing. */
    g_array_set_size(con.updates, 0);
    sgi_scanout_update(s);
    sgi_scanout_update(s);
    g_assert_cmpuint(con.updates->len, ==, 1);
    g_assert_cmpstr(h->events->str, ==,
                    "swap:a retrace:1 swap:b retrace:2 retrace:3 ");

    g_string_truncate(h->events, 0);
    for (unsigned i = 0; i < SGI_SWAP_MAX; i++) {
        sgi_scanout_queue_swap(s, 10 + i, 0x100 + i);
    }
    g_assert_cmpstr(h->events->str, ==, "");
    sgi_scanout_queue_swap(s, 99, 0xdead);
    g_assert_cmpstr(h->events->str, ==, "fail:dead ");
    run_to(sgi_scanout_retrace_time(s, 4));
    g_assert_cmpstr(h->events->str, ==, "fail:dead swap:100 retrace:4 ");

    /* Reset drops what is waiting and restarts the phase. */
    g_string_truncate(h->events, 0);
    virtual_ns += 1234;
    sgi_scanout_reset(s);
    g_assert_cmpuint(s->swap_count, ==, 0);
    g_assert_cmpint(s->epoch, ==, virtual_ns);
    run_to(sgi_scanout_retrace_time(s, 1));
    g_assert_cmpstr(h->events->str, ==, "retrace:1 ");
    head_free(h);
}

/*
 * A destination restarted its phase at its own reset, long before the
 * source's next retrace. Setting the next retrace puts that retrace at the
 * time given and the rest a period apart, counting on from where the count
 * was, with none of the retraces the stale phase says were missed.
 */
static void test_set_next_retrace(void)
{
    Head *h = head_new(false);
    SGIScanout *s = &h->scanout;
    int64_t period, when;

    virtual_ns = 1000;
    sgi_scanout_set_mode(s, &mgras_1280x1024_60);
    run_to(sgi_scanout_retrace_time(s, 1));
    run_to(sgi_scanout_retrace_time(s, 2));
    g_assert_cmpstr(h->events->str, ==, "retrace:1 retrace:2 ");
    g_string_truncate(h->events, 0);
    period = sgi_scanout_retrace_time(s, 3) - sgi_scanout_retrace_time(s, 2);

    /* A hundred periods on, without the timer having run, off phase. */
    virtual_ns = sgi_scanout_retrace_time(s, 102) + 12345;
    when = virtual_ns + 777;
    sgi_scanout_set_next_retrace(s, when);
    g_assert_cmpint(timer_expire_time_ns(s->retrace_timer), ==, when);
    g_assert_cmpint(sgi_scanout_retrace_time(s, 3), ==, when);

    run_to(when - 1);
    g_assert_cmpstr(h->events->str, ==, "");
    run_to(when);
    g_assert_cmpstr(h->events->str, ==, "retrace:3 ");
    g_assert_cmpint(timer_expire_time_ns(s->retrace_timer), ==,
                    sgi_scanout_retrace_time(s, 4));
    run_to(sgi_scanout_retrace_time(s, 4) - 1);
    g_assert_cmpstr(h->events->str, ==, "retrace:3 ");
    run_to(sgi_scanout_retrace_time(s, 4));
    run_to(sgi_scanout_retrace_time(s, 5));
    g_assert_cmpstr(h->events->str, ==, "retrace:3 retrace:4 retrace:5 ");
    g_assert_cmpuint(s->frames, ==, 5);
    /* The period is the mode's, to within the rounding of one frame. */
    g_assert_cmpint(ABS(sgi_scanout_retrace_time(s, 5) - when - 2 * period),
                    <=, 1);

    /*
     * An idle timer's expiry, -1, means now: the retrace fires at once and
     * keeps going, rather than reading as no retrace and stopping.
     */
    g_string_truncate(h->events, 0);
    virtual_ns = sgi_scanout_retrace_time(s, 5) + 4321;
    when = virtual_ns;
    sgi_scanout_set_next_retrace(s, -1);
    g_assert_cmpint(timer_expire_time_ns(s->retrace_timer), ==, when);
    run_to(when);
    g_assert_cmpstr(h->events->str, ==, "retrace:6 ");
    g_assert_cmpint(sgi_scanout_retrace_time(s, 6), ==, when);
    run_to(sgi_scanout_retrace_time(s, 7));
    g_assert_cmpstr(h->events->str, ==, "retrace:6 retrace:7 ");

    /*
     * A when already past fires at once, with every retrace between it
     * and now: here the one at when and the two a period and two after.
     */
    g_string_truncate(h->events, 0);
    virtual_ns = sgi_scanout_retrace_time(s, 8) + 1000;
    when = virtual_ns - 2 * period - 10;
    sgi_scanout_set_next_retrace(s, when);
    run_to(virtual_ns);
    g_assert_cmpstr(h->events->str, ==, "retrace:8 retrace:9 retrace:10 ");
    g_assert_cmpint(sgi_scanout_retrace_time(s, 8), ==, when);
    g_assert_cmpint(timer_expire_time_ns(s->retrace_timer), >, virtual_ns);

    /* No retrace in the mode: nothing to put anywhere. */
    sgi_scanout_set_mode(s, &(SGIScanoutMode) { .width = 8, .height = 8 });
    sgi_scanout_set_next_retrace(s, virtual_ns + 1000);
    g_assert_false(timer_pending(s->retrace_timer));
    head_free(h);
}

static const SGIScanoutMode small = { .width = 8, .height = 6 };

static void assert_resolved(Head *h, const unsigned *want)
{
    for (unsigned y = 0; y < small.height; y++) {
        g_assert_cmpuint(h->resolved[y], ==, want[y]);
    }
    memset(h->resolved, 0, sizeof(h->resolved));
}

/* Only dirty lines are resolved and presented, in runs. */
static void test_dirty_lines(void)
{
    Head *h = head_new(false);
    SGIScanout *s = &h->scanout;
    SGIPlane bottom = { .width = 8, .height = 6, .bottom_origin = true };
    SGIPlane top = { .width = 8, .height = 6 };
    Update *u;

    sgi_scanout_set_mode(s, &small);
    g_assert_true(con.surface_data == (uint8_t *)s->frame);
    sgi_scanout_update(s);
    assert_resolved(h, (unsigned[]) { 1, 1, 1, 1, 1, 1 });
    g_assert_cmpuint(con.updates->len, ==, 1);
    u = &g_array_index(con.updates, Update, 0);
    g_assert_cmpint(u->y, ==, 0);
    g_assert_cmpint(u->h, ==, 6);
    g_assert_cmphex(s->frame[5 * 8 + 7], ==, line_colour(5, 7));

    sgi_scanout_update(s);
    assert_resolved(h, (unsigned[]) { 0, 0, 0, 0, 0, 0 });
    g_assert_cmpuint(con.updates->len, ==, 1);

    sgi_scanout_invalidate(s, 2, 2);
    sgi_scanout_invalidate(s, 5, 10);   /* clipped to the last line */
    sgi_scanout_update(s);
    assert_resolved(h, (unsigned[]) { 0, 0, 1, 1, 0, 1 });
    g_assert_cmpuint(con.updates->len, ==, 3);
    u = &g_array_index(con.updates, Update, 1);
    g_assert_cmpint(u->y, ==, 2);
    g_assert_cmpint(u->h, ==, 2);

    /* A bottom-origin plane's rows 0 and 1 are the bottom two lines. */
    sgi_scanout_invalidate_plane(s, &bottom, 0, 1);
    sgi_scanout_update(s);
    assert_resolved(h, (unsigned[]) { 0, 0, 0, 0, 1, 1 });
    sgi_scanout_invalidate_plane(s, &top, 1, 0);
    sgi_scanout_update(s);
    assert_resolved(h, (unsigned[]) { 1, 1, 0, 0, 0, 0 });

    /* A new mode of the same size keeps the frame and repaints it. */
    sgi_scanout_set_mode(s, &small);
    sgi_scanout_update(s);
    assert_resolved(h, (unsigned[]) { 1, 1, 1, 1, 1, 1 });

    /*
     * A mode with no pixels frees the frame, so the console must stop
     * showing it first: it gets a placeholder, and nothing is resolved.
     */
    sgi_scanout_set_mode(s, &(SGIScanoutMode) { 0 });
    g_assert_true(con.placeholder);
    g_assert_null(s->frame);
    sgi_scanout_invalidate_all(s);
    sgi_scanout_update(s);
    assert_resolved(h, (unsigned[]) { 0, 0, 0, 0, 0, 0 });

    /* A size past the largest mode is refused the same way. */
    sgi_scanout_set_mode(s, &small);
    g_assert_false(con.placeholder);
    sgi_scanout_set_mode(s, &(SGIScanoutMode) {
        .width = SGI_SCANOUT_MAX_DIM + 1, .height = 4,
    });
    g_assert_true(con.placeholder);
    g_assert_null(s->frame);
    g_assert_cmpuint(s->mode.width, ==, 0);
    head_free(h);
}

typedef struct FlagHead {
    Head head;                  /* first: the ops take either */
    bool drawn;                 /* the family's whole-frame dirty flag */
    unsigned calls;
    unsigned resolved_before;   /* lines resolved this update, at the call */
} FlagHead;

static unsigned total_resolved(Head *h)
{
    unsigned n = 0;

    for (unsigned y = 0; y < ARRAY_SIZE(h->resolved); y++) {
        n += h->resolved[y];
    }
    return n;
}

static void flag_pre_update(void *opaque)
{
    FlagHead *f = opaque;

    f->calls++;
    f->resolved_before = total_resolved(&f->head);
    if (f->drawn) {
        f->drawn = false;
        sgi_scanout_invalidate(&f->head.scanout, 3, 1);
    }
}

static const SGIHeadOps flag_head_ops = {
    .publish = head_publish,
    .resolve_row = head_resolve_row,
    .retrace = head_retrace,
    .pre_update = flag_pre_update,
};

/*
 * The pre-update hook runs once per update, before any line is resolved,
 * and a line it invalidates is resolved and presented by that update.
 */
static void test_pre_update(void)
{
    FlagHead *f = g_new0(FlagHead, 1);
    Head *h = &f->head;
    SGIScanout *s = &h->scanout;

    con.updates = g_array_new(false, true, sizeof(Update));
    h->events = g_string_new("");
    sgi_scanout_init(s, NULL, &flag_head_ops, h);

    /* No frame yet: the hook still runs, and nothing is resolved. */
    sgi_scanout_update(s);
    g_assert_cmpuint(f->calls, ==, 1);

    sgi_scanout_set_mode(s, &small);
    sgi_scanout_update(s);
    g_assert_cmpuint(f->calls, ==, 2);
    g_assert_cmpuint(f->resolved_before, ==, 0);
    assert_resolved(h, (unsigned[]) { 1, 1, 1, 1, 1, 1 });

    /* Nothing drawn: nothing resolved, but the hook ran. */
    sgi_scanout_update(s);
    g_assert_cmpuint(f->calls, ==, 3);
    assert_resolved(h, (unsigned[]) { 0, 0, 0, 0, 0, 0 });

    g_array_set_size(con.updates, 0);
    f->drawn = true;
    sgi_scanout_update(s);
    g_assert_cmpuint(f->calls, ==, 4);
    g_assert_cmpuint(f->resolved_before, ==, 0);
    g_assert_false(f->drawn);
    assert_resolved(h, (unsigned[]) { 0, 0, 0, 1, 0, 0 });
    g_assert_cmpuint(con.updates->len, ==, 1);
    g_assert_cmpint(g_array_index(con.updates, Update, 0).y, ==, 3);

    /* Lines already dirty are resolved after the hook, not before. */
    sgi_scanout_invalidate(s, 0, 2);
    sgi_scanout_update(s);
    g_assert_cmpuint(f->resolved_before, ==, 0);
    assert_resolved(h, (unsigned[]) { 1, 1, 0, 0, 0, 0 });

    sgi_scanout_cleanup(s);
    g_string_free(h->events, true);
    g_array_free(con.updates, true);
    g_free(f);
    memset(&con, 0, sizeof(con));
}

/*
 * A composited cursor is drawn over the lines it covers, with its hot spot
 * at the position given; moving it repaints where it was and where it is,
 * and nothing else.
 */
static void test_cursor_composite(void)
{
    Head *h = head_new(true);
    SGIScanout *s = &h->scanout;
    /* 2x2: opaque red, transparent, half-alpha green, opaque white. */
    static const uint32_t image[4] = {
        0xffff0000, 0x00123456, 0x8000ff00, 0xffffffff,
    };
    uint32_t under = line_colour(2, 3);
    uint32_t half = ((0x00 * 0x80 + ((under >> 16) & 0xff) * 0x7f + 127) /
                     255) << 16 |
                    ((0xff * 0x80 + ((under >> 8) & 0xff) * 0x7f + 127) /
                     255) << 8 |
                    ((0x00 * 0x80 + (under & 0xff) * 0x7f + 127) / 255);

    sgi_scanout_set_mode(s, &small);
    sgi_scanout_update(s);
    memset(h->resolved, 0, sizeof(h->resolved));

    sgi_scanout_cursor_define(s, 2, 2, 1, 1, image);
    sgi_scanout_cursor_move(s, 4, 2, true);
    sgi_scanout_update(s);
    assert_resolved(h, (unsigned[]) { 0, 1, 1, 0, 0, 0 });
    g_assert_cmphex(s->frame[1 * 8 + 3], ==, 0xff0000);
    g_assert_cmphex(s->frame[1 * 8 + 4], ==, line_colour(1, 4));
    g_assert_cmphex(s->frame[2 * 8 + 3], ==, half);
    g_assert_cmphex(s->frame[2 * 8 + 4], ==, 0xffffff);
    g_assert_cmphex(s->frame[2 * 8 + 5], ==, line_colour(2, 5));
    g_assert_cmpint(con.mouse_calls, ==, 0);
    g_assert_cmpint(con.cursor_calls, ==, 0);

    /* Down two lines: the old lines come back clean. */
    sgi_scanout_cursor_move(s, 4, 4, true);
    sgi_scanout_update(s);
    assert_resolved(h, (unsigned[]) { 0, 1, 1, 1, 1, 0 });
    g_assert_cmphex(s->frame[1 * 8 + 3], ==, line_colour(1, 3));
    g_assert_cmphex(s->frame[3 * 8 + 3], ==, 0xff0000);

    /* A repaint elsewhere keeps the cursor where it is drawn. */
    sgi_scanout_invalidate(s, 0, 1);
    sgi_scanout_update(s);
    assert_resolved(h, (unsigned[]) { 1, 0, 0, 0, 0, 0 });
    sgi_scanout_cursor_move(s, 4, 4, false);
    sgi_scanout_update(s);
    assert_resolved(h, (unsigned[]) { 0, 0, 0, 1, 1, 0 });
    g_assert_cmphex(s->frame[3 * 8 + 3], ==, line_colour(3, 3));

    /* Partly off the left and bottom edges. */
    sgi_scanout_cursor_move(s, 0, 6, true);
    sgi_scanout_update(s);
    g_assert_cmphex(s->frame[5 * 8 + 0], ==, line_colour(5, 0));
    sgi_scanout_cursor_move(s, 1, 6, true);
    sgi_scanout_update(s);
    g_assert_cmphex(s->frame[5 * 8 + 0], ==, 0xff0000);
    head_free(h);
}

/* The host cursor: defined and moved through the console, no repaint. */
static void test_cursor_host(void)
{
    Head *h = head_new(false);
    SGIScanout *s = &h->scanout;
    static const uint32_t image[4] = { 0xff00ff00, 0, 0, 0 };

    sgi_scanout_set_mode(s, &small);
    sgi_scanout_update(s);
    memset(h->resolved, 0, sizeof(h->resolved));
    sgi_scanout_cursor_define(s, 2, 2, 1, 0, image);
    g_assert_cmpint(con.cursor_calls, ==, 1);
    g_assert_cmpint(con.cursor_w, ==, 2);
    g_assert_cmpint(con.cursor_hot_x, ==, 1);
    g_assert_cmpint(con.cursor_hot_y, ==, 0);
    g_assert_cmphex(con.cursor_pixel0, ==, 0xff00ff00);
    sgi_scanout_cursor_move(s, 5, 3, true);
    g_assert_cmpint(con.mouse_x, ==, 5);
    g_assert_cmpint(con.mouse_y, ==, 3);
    g_assert_true(con.mouse_on);
    sgi_scanout_update(s);
    assert_resolved(h, (unsigned[]) { 0, 0, 0, 0, 0, 0 });
    g_assert_cmphex(s->frame[3 * 8 + 4], ==, line_colour(3, 4));

    /* An empty image replaces the old one with a transparent pixel. */
    sgi_scanout_cursor_define(s, 0, 0, 0, 0, image);
    g_assert_cmpint(con.cursor_calls, ==, 2);
    g_assert_cmpint(con.cursor_w, ==, 1);
    g_assert_cmphex(con.cursor_pixel0, ==, 0);
    head_free(h);
}

/*
 * Cursor sizes can come from the guest: one past SGI_CURSOR_MAX keeps its
 * top-left SGI_CURSOR_MAX square instead of stopping QEMU.
 */
static void test_cursor_clamp(void)
{
    Head *h = head_new(true);
    SGIScanout *s = &h->scanout;
    g_autofree uint32_t *image = g_new0(uint32_t, 100 * 100);

    image[0] = 0xff000001;
    image[1 * 100 + 63] = 0xff000002;
    image[1 * 100 + 64] = 0xff000003;
    sgi_scanout_set_mode(s, &small);
    sgi_scanout_cursor_define(s, 100, 100, 0, 0, image);
    g_assert_cmpuint(s->cursor_w, ==, SGI_CURSOR_MAX);
    g_assert_cmpuint(s->cursor_h, ==, SGI_CURSOR_MAX);
    g_assert_cmphex(s->cursor_image[0], ==, 0xff000001);
    g_assert_cmphex(s->cursor_image[1 * 64 + 63], ==, 0xff000002);
    g_assert_cmphex(s->cursor_image[2 * 64], ==, 0);
    head_free(h);
}

typedef struct TestHead {
    uint32_t reg;
    SGIScanout scanout;
} TestHead;

DEFINE_VMSTATE_SGI_SCANOUT(vmstate_test_head_scanout, "test-head/scanout",
                           TestHead, scanout);

/* The family's own description, with the scanout as a subsection. */
static const VMStateDescription vmstate_test_head = {
    .name = "test-head",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(reg, TestHead),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_test_head_scanout,
        NULL
    },
};

/*
 * The retrace phase, the waiting swaps and the cursor travel; the loaded
 * scanout resizes to the saved mode, repaints everything and re-arms at
 * the next retrace of the saved phase.
 */
static void migration_case(const SGIScanoutMode *mode)
{
    Head *h = head_new(false);
    TestHead src = { .reg = 1 }, dst = { 0 };
    SGIScanout *s = &src.scanout;
    QIOChannelBuffer *bioc = qio_channel_buffer_new(65536);
    QEMUFile *f = qemu_file_new_output(QIO_CHANNEL(bioc));
    g_autoptr(GByteArray) stream = g_byte_array_new();
    static const uint32_t image[1] = { 0xff123456 };
    unsigned published;
    int64_t next;

    sgi_scanout_init(s, NULL, &head_ops, h);
    virtual_ns = 100;
    sgi_scanout_set_mode(s, mode);
    run_to(sgi_scanout_retrace_time(s, 3));
    sgi_scanout_queue_swap(s, 7, 0x77);
    sgi_scanout_cursor_define(s, 1, 1, 0, 0, image);
    sgi_scanout_cursor_move(s, 10, 20, true);
    /* A phase set by the family travels as the scanout's own. */
    next = sgi_scanout_retrace_time(s, 4) + 5000;
    sgi_scanout_set_next_retrace(s, next);

    g_assert_cmpint(vmstate_save_state(f, &vmstate_test_head, &src, NULL,
                                       &error_abort), ==, 0);
    g_assert_cmpint(qemu_fflush(f), ==, 0);
    g_byte_array_append(stream, bioc->data, bioc->usage);
    /*
     * What follows a device in a real stream: loading peeks one byte past
     * the device for a subsection, and a stream that ends there is an error.
     */
    g_byte_array_append(stream, (const guint8 *)"", 1);
    qemu_fclose(f);
    object_unref(OBJECT(bioc));
    sgi_scanout_cleanup(s);

    sgi_scanout_init(&dst.scanout, NULL, &head_ops, h);
    published = dshm_stub_mode_publishes;
    sgi_scanout_set_mode(&dst.scanout, &small);
    g_assert_cmpuint(dshm_stub_mode_publishes - published, ==, 1);
    con.cursor_calls = 0;
    con.mouse_on = false;
    published = dshm_stub_mode_publishes;
    bioc = qio_channel_buffer_new(stream->len);
    memcpy(bioc->data, stream->data, stream->len);
    bioc->usage = stream->len;
    f = qemu_file_new_input(QIO_CHANNEL(bioc));
    g_assert_cmpint(vmstate_load_state(f, &vmstate_test_head, &dst, 1,
                                       &error_abort), ==, 0);
    qemu_fclose(f);
    object_unref(OBJECT(bioc));

    /* A second publish would restart the producer's sample. */
    g_assert_cmpuint(dshm_stub_mode_publishes - published, ==, 1);
    g_assert_cmpuint(dst.reg, ==, 1);
    g_assert_cmpuint(dst.scanout.mode.width, ==, mode->width);
    g_assert_cmpuint(dst.scanout.mode.fields, ==, mode->fields);
    g_assert_cmpuint(dst.scanout.mode.lines, ==, mode->lines);
    g_assert_cmpuint(dst.scanout.frame_width, ==, mode->width);
    g_assert_cmpuint(dst.scanout.frames, ==, 3);
    g_assert_cmpuint(dst.scanout.swap_count, ==, 1);
    g_assert_cmpint(timer_expire_time_ns(dst.scanout.retrace_timer), ==,
                    next);
    g_assert_cmpint(find_first_zero_bit(dst.scanout.dirty, mode->height), ==,
                    mode->height);
    g_assert_cmpint(con.cursor_calls, ==, 1);
    g_assert_cmpint(con.mouse_x, ==, 10);
    g_assert_true(con.mouse_on);

    sgi_scanout_cleanup(&dst.scanout);
    head_free(h);
}

typedef struct OvlTest {
    SGIOverlayProvider provider;
    SGIOverlayWindow win[SGI_OVERLAY_WINDOWS];
} OvlTest;

static void ovl_get(void *opaque, SGIOverlayWindow *win)
{
    memcpy(win, ((OvlTest *)opaque)->win,
           sizeof(SGIOverlayWindow) * SGI_OVERLAY_WINDOWS);
}

static SGIOverlayWindow ovl_xrgb(uint32_t left, uint32_t right, uint32_t top,
                                 uint32_t bottom, const uint32_t *px,
                                 uint32_t w, uint32_t h, uint64_t gen)
{
    return (SGIOverlayWindow) {
        .enable = true, .left = left, .right = right, .top = top,
        .bottom = bottom,
        .frame = { .format = SGI_OVERLAY_X8R8G8B8, .width = w, .height = h,
                   .stride = w * 4, .data = px, .generation = gen },
    };
}

static void ovl_attach(OvlTest *o, SGIScanout *s)
{
    o->provider = (SGIOverlayProvider) { .get_windows = ovl_get, .opaque = o };
    g_assert_true(sgi_scanout_overlay_register(s, &o->provider));
}

/* Rows resolved since the last call, as assert_resolved() wants them. */
static void assert_resolved_reset(Head *h, const unsigned *want)
{
    assert_resolved(h, want);
    memset(h->resolved, 0, sizeof(h->resolved));
}

/* A window's pixels replace the graphics under its rectangle, and only it. */
static void test_overlay_window(void)
{
    Head *h = head_new(false);
    SGIScanout *s = &h->scanout;
    OvlTest o = { 0 };
    uint32_t px[8] = { 0x110000, 0x110001, 0x110002, 0x110003,
                       0x120000, 0x120001, 0x120002, 0x120003 };
    uint32_t px2[4] = { 0x440000, 0x440001, 0x440002, 0x440003 };

    sgi_scanout_set_mode(s, &small);
    sgi_scanout_update(s);
    memset(h->resolved, 0, sizeof(h->resolved));

    /* A provider with every window off changes nothing. */
    ovl_attach(&o, s);
    g_assert_false(sgi_scanout_overlay_register(s, &o.provider));
    sgi_scanout_update(s);
    assert_resolved_reset(h, (unsigned[]) { 0, 0, 0, 0, 0, 0 });

    o.win[0] = ovl_xrgb(2, 6, 1, 3, px, 4, 2, 1);
    sgi_scanout_update(s);
    assert_resolved_reset(h, (unsigned[]) { 0, 1, 1, 0, 0, 0 });
    g_assert_cmphex(s->frame[1 * 8 + 2], ==, 0x110000);
    g_assert_cmphex(s->frame[1 * 8 + 5], ==, 0x110003);
    g_assert_cmphex(s->frame[2 * 8 + 2], ==, 0x120000);
    g_assert_cmphex(s->frame[1 * 8 + 1], ==, line_colour(1, 1));
    g_assert_cmphex(s->frame[1 * 8 + 6], ==, line_colour(1, 6));
    g_assert_cmphex(s->frame[3 * 8 + 2], ==, line_colour(3, 2));
    sgi_scanout_update(s);
    assert_resolved_reset(h, (unsigned[]) { 0, 0, 0, 0, 0, 0 });

    /* A move repaints where the window was and where it is. */
    o.win[0] = ovl_xrgb(0, 4, 4, 6, px, 4, 2, 1);
    sgi_scanout_update(s);
    assert_resolved_reset(h, (unsigned[]) { 0, 1, 1, 0, 1, 1 });
    g_assert_cmphex(s->frame[1 * 8 + 2], ==, line_colour(1, 2));
    g_assert_cmphex(s->frame[4 * 8 + 0], ==, 0x110000);
    g_assert_cmphex(s->frame[5 * 8 + 3], ==, 0x120003);

    /* A new frame generation repaints the window's lines. */
    px[0] = 0x330000;
    o.win[0].frame.generation = 2;
    sgi_scanout_update(s);
    assert_resolved_reset(h, (unsigned[]) { 0, 0, 0, 0, 1, 1 });
    g_assert_cmphex(s->frame[4 * 8 + 0], ==, 0x330000);

    /* Off, the graphics come back. */
    o.win[0].enable = false;
    sgi_scanout_update(s);
    assert_resolved_reset(h, (unsigned[]) { 0, 0, 0, 0, 1, 1 });
    g_assert_cmphex(s->frame[4 * 8 + 0], ==, line_colour(4, 0));

    /* A frame that cannot be read is no window. */
    o.win[0] = ovl_xrgb(0, 4, 4, 6, px, 4, 2, 1);
    o.win[0].frame.stride = 4;
    sgi_scanout_update(s);
    assert_resolved_reset(h, (unsigned[]) { 0, 0, 0, 0, 0, 0 });

    /* The frame's top-left at the rectangle's; what it lacks shows graphics. */
    o.win[0] = ovl_xrgb(0, 8, 0, 2, px, 3, 1, 1);
    sgi_scanout_update(s);
    g_assert_cmphex(s->frame[0 * 8 + 2], ==, 0x110002);
    g_assert_cmphex(s->frame[0 * 8 + 3], ==, line_colour(0, 3));
    g_assert_cmphex(s->frame[1 * 8 + 0], ==, line_colour(1, 0));

    /* Later windows lie over earlier ones. */
    o.win[0] = ovl_xrgb(0, 4, 0, 2, px, 4, 2, 1);
    o.win[1] = ovl_xrgb(2, 6, 1, 3, px2, 4, 1, 1);
    sgi_scanout_update(s);
    g_assert_cmphex(s->frame[0 * 8 + 3], ==, 0x110003);
    g_assert_cmphex(s->frame[1 * 8 + 1], ==, 0x120001);
    g_assert_cmphex(s->frame[1 * 8 + 2], ==, 0x440000);
    g_assert_cmphex(s->frame[1 * 8 + 5], ==, 0x440003);

    sgi_scanout_overlay_unregister(s, &o.provider);
    sgi_scanout_update(s);
    g_assert_cmphex(s->frame[1 * 8 + 2], ==, line_colour(1, 2));
    head_free(h);
}

/* Frame formats, and a frame stretched to its rectangle. */
static void test_overlay_formats(void)
{
    Head *h = head_new(false);
    SGIScanout *s = &h->scanout;
    OvlTest o = { 0 };
    static const uint8_t bgr[6] = { 0x03, 0x02, 0x01, 0x30, 0x20, 0x10 };
    /* Cb Y Cr Y: white then black, in limited range. */
    static const uint8_t cbycry[4] = { 128, 235, 128, 16 };
    static const uint16_t y10[2] = { 940, 64 }, c10[1] = { 512 };
    static const uint16_t y8[2] = { 235, 16 }, c8[1] = { 128 };
    static const uint32_t four[4] = { 0xff0000, 0x00ff00, 0x0000ff, 0xffffff };

    sgi_scanout_set_mode(s, &small);
    ovl_attach(&o, s);

    o.win[0] = (SGIOverlayWindow) {
        .enable = true, .left = 0, .right = 2, .top = 0, .bottom = 1,
        .frame = { .format = SGI_OVERLAY_B8G8R8, .width = 2, .height = 1,
                   .stride = 6, .data = bgr },
    };
    o.win[1] = o.win[0];
    o.win[1].top = 1;
    o.win[1].bottom = 2;
    o.win[1].frame = (SGIOverlayFrame) {
        .format = SGI_OVERLAY_CBYCRY8, .width = 2, .height = 1, .stride = 4,
        .data = cbycry,
    };
    o.win[2] = o.win[0];
    o.win[2].top = 2;
    o.win[2].bottom = 3;
    o.win[2].frame = (SGIOverlayFrame) {
        .format = SGI_OVERLAY_YUV422P, .width = 2, .height = 1, .stride = 4,
        .data = y10, .cb = c10, .cr = c10, .depth = 10,
    };
    sgi_scanout_update(s);
    g_assert_cmphex(s->frame[0], ==, 0x010203);
    g_assert_cmphex(s->frame[1], ==, 0x102030);
    g_assert_cmphex(s->frame[1 * 8 + 0], ==, 0xffffff);
    g_assert_cmphex(s->frame[1 * 8 + 1], ==, 0x000000);
    g_assert_cmphex(s->frame[2 * 8 + 0], ==, 0xffffff);
    g_assert_cmphex(s->frame[2 * 8 + 1], ==, 0x000000);

    o.win[2].frame.depth = 8;
    o.win[2].frame.data = y8;
    o.win[2].frame.cb = o.win[2].frame.cr = c8;
    o.win[2].frame.generation++;
    sgi_scanout_update(s);
    g_assert_cmphex(s->frame[2 * 8 + 0], ==, 0xffffff);
    g_assert_cmphex(s->frame[2 * 8 + 1], ==, 0x000000);

    /* Nearest: a 2x2 frame over a 4x4 rectangle, each pixel doubled. */
    memset(o.win, 0, sizeof(o.win));
    o.win[0] = ovl_xrgb(2, 6, 2, 6, four, 2, 2, 1);
    o.win[0].scale = SGI_OVERLAY_NEAREST;
    sgi_scanout_update(s);
    g_assert_cmphex(s->frame[2 * 8 + 2], ==, 0xff0000);
    g_assert_cmphex(s->frame[3 * 8 + 3], ==, 0xff0000);
    g_assert_cmphex(s->frame[2 * 8 + 4], ==, 0x00ff00);
    g_assert_cmphex(s->frame[5 * 8 + 3], ==, 0x0000ff);
    g_assert_cmphex(s->frame[5 * 8 + 5], ==, 0xffffff);

    sgi_scanout_overlay_unregister(s, &o.provider);
    head_free(h);
}

/* Video pixel (x, y) of the 8x4 frame the zoom cases read. */
static uint32_t zoom_px(unsigned x, unsigned y)
{
    return 0x200000 | y << 8 | x;
}

/* A zoom shows each video pixel num / den times, from the source offset. */
static void test_overlay_zoom(void)
{
    Head *h = head_new(false);
    SGIScanout *s = &h->scanout;
    OvlTest o = { 0 };
    uint32_t px[32];

    for (unsigned i = 0; i < 32; i++) {
        px[i] = zoom_px(i % 8, i / 8);
    }
    sgi_scanout_set_mode(s, &small);
    ovl_attach(&o, s);

    /* 2x from video (1, 1) into columns 1-6, lines 1-4. */
    o.win[0] = ovl_xrgb(1, 7, 1, 5, px, 8, 4, 1);
    o.win[0].src_x = o.win[0].src_y = 1;
    o.win[0].scale_num = 2;
    o.win[0].scale_den = 1;
    sgi_scanout_update(s);
    g_assert_cmphex(s->frame[1 * 8 + 1], ==, zoom_px(1, 1));
    g_assert_cmphex(s->frame[2 * 8 + 2], ==, zoom_px(1, 1));
    g_assert_cmphex(s->frame[1 * 8 + 3], ==, zoom_px(2, 1));
    g_assert_cmphex(s->frame[3 * 8 + 5], ==, zoom_px(3, 2));
    g_assert_cmphex(s->frame[4 * 8 + 6], ==, zoom_px(3, 2));
    g_assert_cmphex(s->frame[0 * 8 + 1], ==, line_colour(0, 1));
    g_assert_cmphex(s->frame[1 * 8 + 7], ==, line_colour(1, 7));

    /* A negative offset leaves the pixels before the frame to the graphics. */
    o.win[0].src_x = -1;
    o.win[0].src_y = 0;
    sgi_scanout_update(s);
    g_assert_cmphex(s->frame[1 * 8 + 2], ==, line_colour(1, 2));
    g_assert_cmphex(s->frame[1 * 8 + 3], ==, zoom_px(0, 0));
    g_assert_cmphex(s->frame[1 * 8 + 5], ==, zoom_px(1, 0));
    g_assert_cmphex(s->frame[3 * 8 + 3], ==, zoom_px(0, 1));

    sgi_scanout_overlay_unregister(s, &o.provider);
    head_free(h);
}

/* A decimation by 1/2 shows every second video pixel and line. */
static void test_overlay_decimate(void)
{
    Head *h = head_new(false);
    SGIScanout *s = &h->scanout;
    OvlTest o = { 0 };
    uint32_t px[32];

    for (unsigned i = 0; i < 32; i++) {
        px[i] = zoom_px(i % 8, i / 8);
    }
    sgi_scanout_set_mode(s, &small);
    ovl_attach(&o, s);

    o.win[0] = ovl_xrgb(0, 4, 0, 2, px, 8, 4, 1);
    o.win[0].scale_num = 1;
    o.win[0].scale_den = 2;
    sgi_scanout_update(s);
    g_assert_cmphex(s->frame[0 * 8 + 0], ==, zoom_px(0, 0));
    g_assert_cmphex(s->frame[0 * 8 + 1], ==, zoom_px(2, 0));
    g_assert_cmphex(s->frame[0 * 8 + 3], ==, zoom_px(6, 0));
    g_assert_cmphex(s->frame[1 * 8 + 2], ==, zoom_px(4, 2));
    g_assert_cmphex(s->frame[1 * 8 + 4], ==, line_colour(1, 4));

    sgi_scanout_overlay_unregister(s, &o.provider);
    head_free(h);
}

/* Chroma away from 128 and the width switch, with values worked by hand. */
static void test_overlay_chroma(void)
{
    Head *h = head_new(false);
    SGIScanout *s = &h->scanout;
    OvlTest o = { 0 };
    /* Cb Y Cr Y: Cb 100, Cr 160, Y 126 then 60. */
    static uint8_t sd[4] = { 100, 126, 160, 60 };
    static uint8_t hd[722 * 2] = { 100, 126, 160, 60 };

    sgi_scanout_set_mode(s, &small);
    ovl_attach(&o, s);
    o.win[0] = (SGIOverlayWindow) {
        .enable = true, .right = 2, .bottom = 1,
        .frame = { .format = SGI_OVERLAY_CBYCRY8, .width = 2, .height = 1,
                   .stride = 4, .data = sd },
    };
    sgi_scanout_update(s);
    g_assert_cmphex(s->frame[0], ==, 0xb37148);
    g_assert_cmphex(s->frame[1], ==, 0x662400);

    /* Wider than 720: the BT.709 matrix. */
    o.win[0].frame.width = 722;
    o.win[0].frame.stride = sizeof(hd);
    o.win[0].frame.data = hd;
    sgi_scanout_update(s);
    g_assert_cmphex(s->frame[0], ==, 0xb97545);
    g_assert_cmphex(s->frame[1], ==, 0x6d2800);

    sgi_scanout_overlay_unregister(s, &o.provider);
    head_free(h);
}

/* A frame that cannot be read, or that the source misses, is no window. */
static void test_overlay_rejects(void)
{
    static const uint32_t px[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
    static const uint16_t samples[8];
    Head *h = head_new(false);
    SGIScanout *s = &h->scanout;
    OvlTest o = { 0 };

    sgi_scanout_set_mode(s, &small);
    ovl_attach(&o, s);
    for (unsigned i = 0; i < 12; i++) {
        SGIOverlayWindow *w = &o.win[0];

        *w = ovl_xrgb(0, 4, 0, 1, px, 4, 1, 1);
        switch (i) {
        case 0:
            w->frame.data = NULL;
            break;
        case 1:
            w->frame.width = 0;
            break;
        case 2:
            w->frame.height = 0;
            break;
        case 3:
            w->frame.width = SGI_OVERLAY_MAX_DIM + 1;
            w->frame.stride = w->frame.width * 4;
            break;
        case 4:
            w->frame.stride = 15;
            break;
        case 5:
            w->frame.format = SGI_OVERLAY_CBYCRY8;
            w->frame.width = 3;
            w->frame.stride = 6;
            break;
        case 6:
            w->frame.format = SGI_OVERLAY_YUV422P;
            w->frame.width = 2;
            w->frame.stride = 4;
            w->frame.data = samples;
            w->frame.depth = 9;
            w->frame.cb = w->frame.cr = samples;
            break;
        case 7:
            w->frame.format = SGI_OVERLAY_YUV422P;
            w->frame.width = 2;
            w->frame.stride = 4;
            w->frame.data = samples;
            w->frame.depth = 8;
            break;
        case 8:
            w->frame.format = 99;
            break;
        case 9:
            w->right = w->left;
            break;
        case 10:
            w->src_x = 4;
            break;
        default:
            w->src_y = 1;
            break;
        }
        sgi_scanout_update(s);
        for (unsigned x = 0; x < 4; x++) {
            g_assert_cmphex(s->frame[x], ==, line_colour(0, x));
        }
    }

    /* A negative source line skips the first rectangle line only. */
    o.win[0] = ovl_xrgb(0, 4, 0, 2, px, 4, 2, 1);
    o.win[0].src_y = -1;
    sgi_scanout_update(s);
    g_assert_cmphex(s->frame[0 * 8 + 0], ==, line_colour(0, 0));
    g_assert_cmphex(s->frame[1 * 8 + 0], ==, 1);

    sgi_scanout_overlay_unregister(s, &o.provider);
    head_free(h);
}

/* Wide taps see the window widened, and the cursor stays over it. */
static void test_overlay_wide_cursor(void)
{
    Head *h = head_new_ops(true, &head_ops10);
    SGIScanout *s = &h->scanout;
    TapLog wide = { .head = h };
    SGIScanoutTap wide_tap = { .frame = tap_frame, .opaque = &wide,
                               .wide = true };
    static const uint32_t px[1] = { 0x102030 }, red[1] = { 0xffff0000 };
    OvlTest o = { 0 };

    virtual_ns = 0;
    sgi_scanout_set_mode(s, &mgras_1280x1024_60);
    ovl_attach(&o, s);
    sgi_scanout_tap_add(s, &wide_tap);
    o.win[0] = ovl_xrgb(3, 4, 0, 1, px, 1, 1, 1);
    run_to(sgi_scanout_retrace_time(s, 1));
    g_assert_cmphex(wide.px, ==, 0x102030);
    g_assert_cmphex(wide.px10, ==, (0xc0 << 20) | (0x80 << 10) | 0x40);

    sgi_scanout_cursor_define(s, 1, 1, 0, 0, red);
    sgi_scanout_cursor_move(s, 3, 0, true);
    run_to(sgi_scanout_retrace_time(s, 2));
    g_assert_cmphex(wide.px, ==, 0xff0000);
    g_assert_cmphex(wide.px10, ==, 0x3ff);

    sgi_scanout_tap_remove(s, &wide_tap);
    sgi_scanout_overlay_unregister(s, &o.provider);
    head_free(h);
}

static bool fake_gpu_usable(void *opaque)
{
    return true;
}

static bool fake_gpu_slot_new(void *opaque, uint32_t id, uint32_t width,
                              uint32_t height, DisplayShmGpuSlot *out)
{
    return false;
}

static void fake_gpu_slot_free(void *opaque, uint32_t id)
{
}

static DShmCompose fake_gpu_compose(void *opaque, uint32_t id,
                                    void (*done)(void *done_opaque, bool ok),
                                    void *done_opaque)
{
    return DSHM_COMPOSE_RESIZING;
}

static void fake_gpu_quiesce(void *opaque)
{
}

static const SGIScanoutGpuOps fake_gpu_ops = {
    .slot_new = fake_gpu_slot_new, .slot_free = fake_gpu_slot_free,
    .usable = fake_gpu_usable, .compose = fake_gpu_compose,
    .quiesce = fake_gpu_quiesce,
};

/* A window leaves the GPU lend on; the maps are what the CPU resolve shows. */
static void test_overlay_lend(void)
{
    static const int32_t x_crop[8] = { -1, -1, 0, 1, 2, 3, -1, -1 };
    static const int32_t y_crop[6] = { -1, 0, 1, -1, -1, -1 };
    static const int32_t x_near[8] = { 0, 0, 0, 0, 1, 1, 1, 1 };
    static const int32_t y_near[6] = { 0, 0, 0, 1, 1, 1 };
    static const uint32_t px[4] = { 0x102030, 0x102030, 0x102030, 0x102030 };
    SGIOverlayWindow win[SGI_OVERLAY_WINDOWS];
    int32_t xmap[SGI_OVERLAY_WINDOWS * 8], ymap[SGI_OVERLAY_WINDOWS * 6];
    Head *h = head_new(false);
    SGIScanout *s = &h->scanout;
    OvlTest o = { 0 };

    virtual_ns = 0;
    sgi_scanout_set_mode(s, &(SGIScanoutMode) {
        .width = 8, .height = 6, .frame_clocks = 16667, .clock_hz = 1000000,
    });
    sgi_scanout_set_gpu(s, &fake_gpu_ops, NULL);
    ovl_attach(&o, s);
    o.win[0] = ovl_xrgb(2, 6, 1, 3, px, 4, 2, 1);
    o.win[1] = ovl_xrgb(0, 8, 0, 6, px, 2, 2, 1);
    o.win[1].scale = SGI_OVERLAY_NEAREST;
    run_to(sgi_scanout_retrace_time(s, 1));
    g_assert_true(sgi_scanout_gpu_lendable(s));
    g_assert_cmpuint(sgi_scanout_overlay_active(s), ==, 2);
    g_assert_cmpuint(sgi_scanout_overlay_resolve(s, win, xmap, ymap), ==, 2);
    g_assert_true(win[1].scale == SGI_OVERLAY_NEAREST);
    g_assert_cmpmem(xmap, sizeof(x_crop), x_crop, sizeof(x_crop));
    g_assert_cmpmem(ymap, sizeof(y_crop), y_crop, sizeof(y_crop));
    g_assert_cmpmem(xmap + 8, sizeof(x_near), x_near, sizeof(x_near));
    g_assert_cmpmem(ymap + 6, sizeof(y_near), y_near, sizeof(y_near));

    o.win[0].enable = false;
    run_to(sgi_scanout_retrace_time(s, 2));
    g_assert_cmpuint(sgi_scanout_overlay_resolve(s, win, xmap, ymap), ==, 1);
    g_assert_cmpmem(xmap, sizeof(x_near), x_near, sizeof(x_near));
    g_assert_true(sgi_scanout_gpu_lendable(s));

    sgi_scanout_overlay_unregister(s, &o.provider);
    g_assert_cmpuint(sgi_scanout_overlay_resolve(s, win, xmap, ymap), ==, 0);
    g_assert_true(sgi_scanout_gpu_lendable(s));
    head_free(h);
}

/* A GPU head's frame is read on the family's thread, held here until done. */
static unsigned reads;
static void (*read_done)(void *);
static void *read_done_opaque;

static bool mark_in_read;

static bool read_async(void *opaque, void (*done)(void *), void *done_opaque)
{
    reads++;
    read_done = done;
    read_done_opaque = done_opaque;
    if (mark_in_read) {
        /* What another thread does after the read's snapshot. */
        sgi_scanout_invalidate(&((Head *)opaque)->scanout, 1, 1);
        mark_in_read = false;
    }
    return true;
}

static const SGIHeadOps read_head_ops = {
    .resolve_row = head_resolve_row,
    .pre_update_async = read_async,
};

static void read_finish(void)
{
    read_done(read_done_opaque);
}

/* Requests during a read join it; a draw during it earns one more read. */
static void test_gpu_readback_requests(void)
{
    Head *h = head_new_ops(false, &read_head_ops);
    SGIScanout *s = &h->scanout;

    reads = console_updates_done = 0;
    sgi_scanout_set_mode(s, &small);
    sgi_scanout_set_gpu(s, &fake_gpu_ops, NULL);

    g_assert_false(console_ops->gfx_update(console_opaque));
    g_assert_cmpuint(reads, ==, 1);
    for (unsigned i = 0; i < 50; i++) {
        g_assert_false(console_ops->gfx_update(console_opaque));
    }
    read_finish();
    g_assert_cmpuint(reads, ==, 1);
    g_assert_cmpuint(console_updates_done, ==, 1);

    g_assert_false(console_ops->gfx_update(console_opaque));
    sgi_scanout_invalidate(s, 1, 1);
    for (unsigned i = 0; i < 50; i++) {
        g_assert_false(console_ops->gfx_update(console_opaque));
    }
    read_finish();
    g_assert_cmpuint(reads, ==, 3);
    g_assert_cmpuint(console_updates_done, ==, 1);
    for (unsigned i = 0; i < 50; i++) {
        g_assert_false(console_ops->gfx_update(console_opaque));
    }
    read_finish();
    g_assert_cmpuint(reads, ==, 3);
    g_assert_cmpuint(console_updates_done, ==, 2);

    /* A mark made inside the family's call, as the read starts, counts. */
    mark_in_read = true;
    g_assert_false(console_ops->gfx_update(console_opaque));
    g_assert_false(console_ops->gfx_update(console_opaque));
    read_finish();
    g_assert_cmpuint(reads, ==, 5);
    g_assert_cmpuint(console_updates_done, ==, 2);
    read_finish();
    g_assert_cmpuint(console_updates_done, ==, 3);
    head_free(h);
}

static unsigned sync_updates;

static void count_pre_update(void *opaque)
{
    sync_updates++;
}

static const SGIHeadOps async_tap_ops = {
    .resolve_row = head_resolve_row,
    .retrace = head_retrace,
    .pre_update = count_pre_update,
    .pre_update_async = read_async,
    .async_tap = true,
};

/*
 * An async_tap family's tap frame goes out when its compose is done, with
 * the asking retrace's number. One still due at the next tap retrace goes
 * out first, composed here; the next waits behind the compose out.
 */
static void test_async_tap(void)
{
    Head *h = head_new_ops(false, &async_tap_ops);
    SGIScanout *s = &h->scanout;
    TapLog frames = { .head = h };
    SGIScanoutTap tap = { .frame = tap_frame, .opaque = &frames };

    reads = sync_updates = 0;
    virtual_ns = 0;
    sgi_scanout_set_mode(s, &hd_1080i);
    sgi_scanout_tap_add(s, &tap);
    run_to(sgi_scanout_retrace_time(s, 2));
    g_assert_cmpuint(reads, ==, 1);
    g_assert_cmpuint(frames.frames, ==, 0);
    read_finish();
    g_assert_cmpuint(frames.frames, ==, 1);
    g_assert_cmpuint(frames.last.retrace, ==, 2);
    g_assert_cmpint(frames.last.time_ns, ==, sgi_scanout_retrace_time(s, 2));

    /* 4's compose is out when 6 is due: 4 goes first, 6 waits behind. */
    g_string_truncate(h->events, 0);
    run_to(sgi_scanout_retrace_time(s, 4));
    g_assert_cmpuint(reads, ==, 2);
    run_to(sgi_scanout_retrace_time(s, 6));
    g_assert_cmpuint(sync_updates, ==, 1);
    g_assert_cmpuint(reads, ==, 2);
    g_assert_cmpstr(h->events->str, ==,
                    "retrace:3 retrace:4 retrace:5 retrace:6 tap:4:0 ");
    read_finish();
    g_assert_cmpuint(reads, ==, 3);
    g_assert_cmpuint(frames.frames, ==, 2);
    read_finish();
    g_assert_cmpstr(h->events->str, ==,
                    "retrace:3 retrace:4 retrace:5 retrace:6 tap:4:0 "
                    "tap:6:0 ");
    sgi_scanout_tap_remove(s, &tap);
    head_free(h);
}

static void test_migration(void)
{
    migration_case(&mgras_1280x1024_60);
}

/* Fields and lines travel in a subsection; a mode without them sends none. */
static void test_migration_fields(void)
{
    migration_case(&hd_1080i);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    module_call_init(MODULE_INIT_QOM);
    qemu_init_clocks(NULL);
    qemu_clock_enable(QEMU_CLOCK_VIRTUAL, true);
    g_test_add_func("/sgi-scanout/retrace-period", test_retrace_period);
    g_test_add_func("/sgi-scanout/field-retrace", test_field_retrace);
    g_test_add_func("/sgi-scanout/beam", test_beam);
    g_test_add_func("/sgi-scanout/set-epoch", test_set_epoch);
    g_test_add_func("/sgi-scanout/vsync-pin-names", test_vsync_pin_names);
    g_test_add_func("/sgi-scanout/taps", test_taps);
    g_test_add_func("/sgi-scanout/wide-taps", test_wide_taps);
    g_test_add_func("/sgi-scanout/async-tap", test_async_tap);
    g_test_add_func("/sgi-scanout/swaps", test_swaps);
    g_test_add_func("/sgi-scanout/set-next-retrace", test_set_next_retrace);
    g_test_add_func("/sgi-scanout/dirty-lines", test_dirty_lines);
    g_test_add_func("/sgi-scanout/pre-update", test_pre_update);
    g_test_add_func("/sgi-scanout/cursor-composite", test_cursor_composite);
    g_test_add_func("/sgi-scanout/cursor-host", test_cursor_host);
    g_test_add_func("/sgi-scanout/cursor-clamp", test_cursor_clamp);
    g_test_add_func("/sgi-scanout/overlay-window", test_overlay_window);
    g_test_add_func("/sgi-scanout/overlay-formats", test_overlay_formats);
    g_test_add_func("/sgi-scanout/overlay-zoom", test_overlay_zoom);
    g_test_add_func("/sgi-scanout/overlay-decimate", test_overlay_decimate);
    g_test_add_func("/sgi-scanout/overlay-chroma", test_overlay_chroma);
    g_test_add_func("/sgi-scanout/overlay-rejects", test_overlay_rejects);
    g_test_add_func("/sgi-scanout/overlay-wide-cursor",
                    test_overlay_wide_cursor);
    g_test_add_func("/sgi-scanout/overlay-lend", test_overlay_lend);
    g_test_add_func("/sgi-scanout/gpu-readback-requests",
                    test_gpu_readback_requests);
    g_test_add_func("/sgi-scanout/migration", test_migration);
    g_test_add_func("/sgi-scanout/migration-fields", test_migration_fields);
    return g_test_run();
}
