/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * A tap for qtests, under qtest only: x-test-tap attaches one to a device's
 * first head; x-test-tap-frames and the -hash and -hash10 (0 if no wide
 * rows) properties read what it was handed. No machine has a real consumer.
 * x-test-overlay registers an overlay provider with one window; the
 * x-test-overlay-* properties set its rectangle, enable, scale and colour.
 */
#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "system/qtest.h"
#include "hw/display/sgi/scanout.h"

#define OVERLAY_W 16
#define OVERLAY_H 8

typedef struct SGIScanoutTestTap {
    SGIScanoutTap tap;
    SGIScanout *scanout;
    bool on;
    uint64_t frames, hash, hash10;
    SGIOverlayProvider overlay;
    bool overlay_on;
    uint32_t ovl_enable, ovl_left, ovl_right, ovl_top, ovl_bottom;
    uint32_t ovl_scale, ovl_colour, ovl_drawn;
    uint64_t ovl_generation;
    uint32_t ovl_pixels[OVERLAY_W * OVERLAY_H];
} SGIScanoutTestTap;

static void sgi_scanout_test_tap_frame(void *opaque, const SGIScanoutFrame *f)
{
    SGIScanoutTestTap *t = opaque;
    uint64_t h = 0xcbf29ce484222325ull;

    for (size_t i = 0; i < (size_t)f->width * f->height; i++) {
        h = (h ^ f->rgb[i]) * 0x100000001b3ull;
    }
    t->frames++;
    t->hash = h;
    h = 0xcbf29ce484222325ull;
    for (size_t i = 0; f->rgb10 && i < (size_t)f->width * f->height; i++) {
        h = (h ^ f->rgb10[i]) * 0x100000001b3ull;
    }
    t->hash10 = f->rgb10 ? h : 0;
}

static void sgi_scanout_test_tap_set_on(Object *obj, Visitor *v,
                                        const char *name, void *opaque,
                                        Error **errp)
{
    SGIScanoutTestTap *t = opaque;
    bool on;

    if (!visit_type_bool(v, name, &on, errp) || on == t->on) {
        return;
    }
    t->on = on;
    if (on) {
        sgi_scanout_tap_add(t->scanout, &t->tap);
    } else {
        sgi_scanout_tap_remove(t->scanout, &t->tap);
    }
}

static void sgi_scanout_test_tap_get_on(Object *obj, Visitor *v,
                                        const char *name, void *opaque,
                                        Error **errp)
{
    SGIScanoutTestTap *t = opaque;

    visit_type_bool(v, name, &t->on, errp);
}

/* Pixel (x, y) is red = colour, green = y, blue = x. */
static void sgi_scanout_test_overlay_get(void *opaque,
                                         SGIOverlayWindow win[])
{
    SGIScanoutTestTap *t = opaque;

    if (t->ovl_colour != t->ovl_drawn) {
        for (unsigned i = 0; i < OVERLAY_W * OVERLAY_H; i++) {
            t->ovl_pixels[i] = (t->ovl_colour & 0xff) << 16 |
                               (i / OVERLAY_W) << 8 | (i % OVERLAY_W);
        }
        t->ovl_drawn = t->ovl_colour;
        t->ovl_generation++;
    }
    win[0] = (SGIOverlayWindow) {
        .enable = t->ovl_enable, .left = t->ovl_left, .right = t->ovl_right,
        .top = t->ovl_top, .bottom = t->ovl_bottom, .scale = t->ovl_scale,
        .frame = {
            .format = SGI_OVERLAY_X8R8G8B8, .width = OVERLAY_W,
            .height = OVERLAY_H, .stride = OVERLAY_W * 4,
            .data = t->ovl_pixels, .generation = t->ovl_generation,
        },
    };
}

static void sgi_scanout_test_overlay_set_on(Object *obj, Visitor *v,
                                            const char *name, void *opaque,
                                            Error **errp)
{
    SGIScanoutTestTap *t = opaque;
    bool on;

    if (!visit_type_bool(v, name, &on, errp) || on == t->overlay_on) {
        return;
    }
    if (on && !sgi_scanout_overlay_register(t->scanout, &t->overlay)) {
        error_setg(errp, "the head has an overlay provider already");
        return;
    }
    if (!on) {
        sgi_scanout_overlay_unregister(t->scanout, &t->overlay);
    }
    t->overlay_on = on;
}

static void sgi_scanout_test_overlay_get_on(Object *obj, Visitor *v,
                                            const char *name, void *opaque,
                                            Error **errp)
{
    SGIScanoutTestTap *t = opaque;

    visit_type_bool(v, name, &t->overlay_on, errp);
}

static const struct {
    const char *name;
    size_t offset;
} overlay_props[] = {
    { "x-test-overlay-enable", offsetof(SGIScanoutTestTap, ovl_enable) },
    { "x-test-overlay-left", offsetof(SGIScanoutTestTap, ovl_left) },
    { "x-test-overlay-right", offsetof(SGIScanoutTestTap, ovl_right) },
    { "x-test-overlay-top", offsetof(SGIScanoutTestTap, ovl_top) },
    { "x-test-overlay-bottom", offsetof(SGIScanoutTestTap, ovl_bottom) },
    { "x-test-overlay-scale", offsetof(SGIScanoutTestTap, ovl_scale) },
    { "x-test-overlay-colour", offsetof(SGIScanoutTestTap, ovl_colour) },
};

void sgi_scanout_test_tap_init(SGIScanout *s, uint32_t head)
{
    SGIScanoutTestTap *t;
    Object *obj = OBJECT(s->dev);

    if (!qtest_driver() || head || !obj) {
        return;
    }
    t = g_new0(SGIScanoutTestTap, 1);
    t->tap = (SGIScanoutTap) {
        .frame = sgi_scanout_test_tap_frame, .opaque = t, .every_field = true,
        .wide = true,
    };
    t->scanout = s;
    t->overlay = (SGIOverlayProvider) {
        .get_windows = sgi_scanout_test_overlay_get, .opaque = t,
    };
    t->ovl_drawn = UINT32_MAX;
    s->test_tap = t;
    object_property_add(obj, "x-test-tap", "bool", NULL,
                        sgi_scanout_test_tap_get_on,
                        sgi_scanout_test_tap_set_on, NULL, t);
    object_property_add_uint64_ptr(obj, "x-test-tap-frames", &t->frames,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-tap-hash", &t->hash,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-tap-hash10", &t->hash10,
                                   OBJ_PROP_FLAG_READ);
    object_property_add(obj, "x-test-overlay", "bool", NULL,
                        sgi_scanout_test_overlay_get_on,
                        sgi_scanout_test_overlay_set_on, NULL, t);
    for (unsigned i = 0; i < ARRAY_SIZE(overlay_props); i++) {
        object_property_add_uint32_ptr(obj, overlay_props[i].name,
            (uint32_t *)((char *)t + overlay_props[i].offset),
            OBJ_PROP_FLAG_READWRITE);
    }
}

void sgi_scanout_test_tap_cleanup(SGIScanout *s)
{
    SGIScanoutTestTap *t = s->test_tap;

    if (!t) {
        return;
    }
    object_property_del(OBJECT(s->dev), "x-test-tap");
    object_property_del(OBJECT(s->dev), "x-test-tap-frames");
    object_property_del(OBJECT(s->dev), "x-test-tap-hash");
    object_property_del(OBJECT(s->dev), "x-test-tap-hash10");
    object_property_del(OBJECT(s->dev), "x-test-overlay");
    for (unsigned i = 0; i < ARRAY_SIZE(overlay_props); i++) {
        object_property_del(OBJECT(s->dev), overlay_props[i].name);
    }
    if (t->overlay_on) {
        sgi_scanout_overlay_unregister(s, &t->overlay);
    }
    if (t->on) {
        sgi_scanout_tap_remove(s, &t->tap);
    }
    g_free(t);
    s->test_tap = NULL;
}
