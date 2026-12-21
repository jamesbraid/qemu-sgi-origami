/* SPDX-License-Identifier: BSD-3-Clause */
/* The Indigo Entry board's console: a fixed 1024 by 768 mode, no retrace. */
#include "qemu/osdep.h"
#include "hw/display/sgi-lg1.h"
#include "hw/display/sgi/scanout.h"
#include "hw/misc/sgi-mc.h"
#include "hw/misc/sgi-pic1.h"
#include "qom/object.h"

struct SGILg1Scanout {
    SGIScanout scanout;
    SGIHeadOps ops;
};

SGILg1Scanout *sgi_lg1_scanout_new(DeviceState *dev, SGILg1ResolveFn resolve,
                                   void *opaque)
{
    SGILg1Scanout *l = g_new0(SGILg1Scanout, 1);
    const SGIScanoutMode mode = { .width = 1024, .height = 768 };

    l->ops.resolve_row = resolve;
    sgi_scanout_init(&l->scanout, dev, &l->ops, opaque);
    sgi_scanout_set_mode(&l->scanout, &mode);
    return l;
}

void sgi_lg1_scanout_invalidate(SGILg1Scanout *l, int first, int count)
{
    sgi_scanout_invalidate(&l->scanout, first, count);
}

void sgi_lg1_scanout_cursor(SGILg1Scanout *l, bool shown, int x, int y)
{
    if (shown) {
        sgi_scanout_cursor_report(&l->scanout, x, y);
    } else {
        sgi_scanout_cursor_hide(&l->scanout);
    }
}

typedef struct Lg1Gdma {
    DeviceState *dev;
    uint32_t base;
} Lg1Gdma;

static bool lg1_gdma_write(void *opaque, uint32_t gio_addr,
                           const uint8_t *data, uint32_t len)
{
    Lg1Gdma *g = opaque;

    return sgi_lg1_gdma(g->dev, gio_addr - g->base, (uint8_t *)data, len, true);
}

static bool lg1_gdma_read(void *opaque, uint32_t gio_addr, uint8_t *data,
                          uint32_t len)
{
    Lg1Gdma *g = opaque;

    return sgi_lg1_gdma(g->dev, gio_addr - g->base, data, len, false);
}

static const SGIMCGdmaOps lg1_gdma_ops = {
    .write = lg1_gdma_write,
    .read = lg1_gdma_read,
};

bool sgi_lg1_gdma_register(DeviceState *dev, uint32_t base, uint32_t size)
{
    Object *mc = object_resolve_path_type("", TYPE_SGI_MC, NULL);
    Object *pic1 = object_resolve_path_type("", TYPE_SGI_PIC1, NULL);
    Lg1Gdma *g;

    if (!mc && !pic1) {
        return false;
    }
    g = g_new0(Lg1Gdma, 1);
    g->dev = dev;
    g->base = base;
    if (mc ? !sgi_mc_gdma_register_target(SGI_MC(mc), base, size,
                                          &lg1_gdma_ops, g)
           : !sgi_pic1_gdma_register_target(SGI_PIC1(pic1), base, size,
                                            &lg1_gdma_ops, g)) {
        g_free(g);
        return false;
    }
    return true;
}
