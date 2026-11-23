/* SPDX-License-Identifier: BSD-3-Clause */
/* The Indigo Entry board's console: a fixed 1024 by 768 mode, no retrace. */
#include "qemu/osdep.h"
#include "hw/display/sgi-lg1.h"
#include "hw/display/sgi/scanout.h"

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
    /* The cursor is drawn into the pixels and its position is never reported. */
    sgi_scanout_set_steerable(&l->scanout, false);
    sgi_scanout_set_mode(&l->scanout, &mode);
    return l;
}

void sgi_lg1_scanout_invalidate(SGILg1Scanout *l, int first, int count)
{
    sgi_scanout_invalidate(&l->scanout, first, count);
}
