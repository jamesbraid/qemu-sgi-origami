/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * A tap for qtests, under qtest only: x-test-tap on the device attaches one
 * to its first head, and x-test-tap-frames and x-test-tap-hash read how many
 * pictures it was handed and an FNV-1a 64 hash of the last one's 0x00RRGGBB
 * words. It stands in for a real consumer, which no machine has yet.
 */
#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "system/qtest.h"
#include "hw/display/sgi/scanout.h"

typedef struct SGIScanoutTestTap {
    SGIScanoutTap tap;
    SGIScanout *scanout;
    bool on;
    uint64_t frames, hash;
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
    };
    t->scanout = s;
    s->test_tap = t;
    object_property_add(obj, "x-test-tap", "bool", NULL,
                        sgi_scanout_test_tap_get_on,
                        sgi_scanout_test_tap_set_on, NULL, t);
    object_property_add_uint64_ptr(obj, "x-test-tap-frames", &t->frames,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-tap-hash", &t->hash,
                                   OBJ_PROP_FLAG_READ);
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
    if (t->on) {
        sgi_scanout_tap_remove(s, &t->tap);
    }
    g_free(t);
    s->test_tap = NULL;
}
