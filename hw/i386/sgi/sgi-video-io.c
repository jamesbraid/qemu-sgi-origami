/*
 * SPDX-License-Identifier: BSD-3-Clause
 * SGI Visual Workstation video in and out: four register files and the four
 * time stamp pairs. Rated in docs/system/i386/sgi/video-io.rst; the register
 * state is in rust/hw/i386/sgi-visws-io.
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/log.h"
#include "hw/core/resettable.h"
#include "migration/vmstate.h"
#include "system/memory.h"
#include "sgi-video-io.h"

#define WINDOW_BYTES 0x90
#define PAIR_BYTES 0x20

typedef struct SGIVideoIOWindow {
    SGIVideoIOState *s;
    unsigned index;
} SGIVideoIOWindow;

struct SGIVideoIOState {
    SysBusDevice parent_obj;

    MemoryRegion window_mr[SGI_VIDEO_IO_CHANNELS];
    MemoryRegion pairs_mr;
    SGIVideoIOWindow window[SGI_VIDEO_IO_CHANNELS];
    SGIVideoIOCore core;
};

static uint64_t window_read(void *opaque, hwaddr addr, unsigned size)
{
    SGIVideoIOWindow *w = opaque;

    return extract32(sgi_video_io_window_read(&w->s->core, w->index,
                                              addr & ~3),
                     (addr & 3) * 8, size * 8);
}

static void window_write(void *opaque, hwaddr addr, uint64_t val,
                         unsigned size)
{
    SGIVideoIOWindow *w = opaque;

    sgi_video_io_window_write(&w->s->core, w->index, addr & ~3,
                              (uint32_t)val << ((addr & 3) * 8),
                              ((1u << size) - 1) << (addr & 3));
}

static uint64_t pairs_read(void *opaque, hwaddr addr, unsigned size)
{
    SGIVideoIOState *s = opaque;

    return extract32(sgi_video_io_pair_read(&s->core, addr & ~3),
                     (addr & 3) * 8, size * 8);
}

static void pairs_write(void *opaque, hwaddr addr, uint64_t val,
                        unsigned size)
{
    SGIVideoIOState *s = opaque;

    sgi_video_io_pair_write(&s->core, addr & ~3,
                            (uint32_t)val << ((addr & 3) * 8),
                            ((1u << size) - 1) << (addr & 3));
}

static const MemoryRegionOps window_ops = {
    .read = window_read,
    .write = window_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static const MemoryRegionOps pairs_ops = {
    .read = pairs_read,
    .write = pairs_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static void video_io_reset_hold(Object *obj, ResetType type)
{
    sgi_video_io_reset(&SGI_VIDEO_IO(obj)->core);
}

static void video_io_init(Object *obj)
{
    SGIVideoIOState *s = SGI_VIDEO_IO(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    for (unsigned i = 0; i < SGI_VIDEO_IO_CHANNELS; i++) {
        g_autofree char *name = g_strdup_printf("sgi-video-io.window%u", i);

        s->window[i] = (SGIVideoIOWindow){ .s = s, .index = i };
        memory_region_init_io(&s->window_mr[i], obj, &window_ops,
                              &s->window[i], name, WINDOW_BYTES);
        sysbus_init_mmio(sbd, &s->window_mr[i]);
    }
    memory_region_init_io(&s->pairs_mr, obj, &pairs_ops, s,
                          "sgi-video-io.pairs", PAIR_BYTES);
    sysbus_init_mmio(sbd, &s->pairs_mr);
}

static void video_io_realize(DeviceState *dev, Error **errp)
{
    SGIVideoIOState *s = SGI_VIDEO_IO(dev);

    g_assert(sgi_video_io_size() == sizeof(s->core));
}

static const VMStateDescription video_io_vmstate = {
    .name = "sgi-video-io",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_2DARRAY(core.win, SGIVideoIOState,
                               SGI_VIDEO_IO_CHANNELS, WINDOW_BYTES / 4),
        VMSTATE_UINT32_ARRAY(core.pair, SGIVideoIOState, PAIR_BYTES / 4),
        VMSTATE_END_OF_LIST()
    }
};

static void video_io_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "SGI Visual Workstation video in and out";
    dc->realize = video_io_realize;
    dc->vmsd = &video_io_vmstate;
    rc->phases.hold = video_io_reset_hold;
}

static const TypeInfo video_io_type = {
    .name = TYPE_SGI_VIDEO_IO,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SGIVideoIOState),
    .instance_init = video_io_init,
    .class_init = video_io_class_init,
};

static void video_io_register_types(void)
{
    type_register_static(&video_io_type);
}

type_init(video_io_register_types)
