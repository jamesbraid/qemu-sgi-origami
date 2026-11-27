/*
 * SPDX-License-Identifier: BSD-3-Clause
 * SGI Visual Workstation video in and out: four register files, the four time
 * stamp pairs and a field timer for each channel. Rated in
 * docs/system/i386/sgi/video-io.rst; the register state is in
 * rust/hw/i386/sgi-visws-io.
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/log.h"
#include "hw/core/irq.h"
#include "hw/core/resettable.h"
#include "qemu/timer.h"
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
    QEMUTimer *field_timer[SGI_VIDEO_IO_CHANNELS];
    qemu_irq irq[SGI_VIDEO_IO_CHANNELS];
    int64_t epoch_ns;
    SGIVideoIOCore core;
};

static void video_io_update(SGIVideoIOState *s, unsigned ch)
{
    bool run = sgi_video_io_running(&s->core, ch);

    if (run && !timer_pending(s->field_timer[ch])) {
        timer_mod(s->field_timer[ch],
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  sgi_video_io_field_ns());
    } else if (!run) {
        timer_del(s->field_timer[ch]);
    }
    qemu_set_irq(s->irq[ch], sgi_video_io_irq(&s->core, ch));
}

static void video_io_field(void *opaque)
{
    SGIVideoIOWindow *w = opaque;
    SGIVideoIOState *s = w->s;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    /* The time stamp counts microseconds since reset, like the audio page's. */
    sgi_video_io_field_tick(&s->core, w->index,
                            (uint32_t)((now - s->epoch_ns) / 1000));
    timer_mod(s->field_timer[w->index], now + sgi_video_io_field_ns());
    video_io_update(s, w->index);
}

static MemTxResult window_read(void *opaque, hwaddr addr, uint64_t *data,
                               unsigned size, MemTxAttrs attrs)
{
    SGIVideoIOWindow *w = opaque;
    uint32_t val;

    /* A debugger's read must not clear status or drop the line. */
    if (attrs.debug) {
        val = sgi_video_io_window_peek(&w->s->core, w->index, addr & ~3);
    } else {
        val = sgi_video_io_window_read(&w->s->core, w->index, addr & ~3);
        video_io_update(w->s, w->index);
    }
    *data = extract32(val, (addr & 3) * 8, size * 8);
    return MEMTX_OK;
}

static void window_write(void *opaque, hwaddr addr, uint64_t val,
                         unsigned size)
{
    SGIVideoIOWindow *w = opaque;

    sgi_video_io_window_write(&w->s->core, w->index, addr & ~3,
                              (uint32_t)val << ((addr & 3) * 8),
                              ((1u << size) - 1) << (addr & 3));
    video_io_update(w->s, w->index);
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
    .read_with_attrs = window_read,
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
    SGIVideoIOState *s = SGI_VIDEO_IO(obj);

    sgi_video_io_reset(&s->core);
    s->epoch_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    for (unsigned i = 0; i < SGI_VIDEO_IO_CHANNELS; i++) {
        video_io_update(s, i);
    }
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
        sysbus_init_irq(sbd, &s->irq[i]);
    }
    memory_region_init_io(&s->pairs_mr, obj, &pairs_ops, s,
                          "sgi-video-io.pairs", PAIR_BYTES);
    sysbus_init_mmio(sbd, &s->pairs_mr);
}

static void video_io_realize(DeviceState *dev, Error **errp)
{
    SGIVideoIOState *s = SGI_VIDEO_IO(dev);

    g_assert(sgi_video_io_size() == sizeof(s->core));
    for (unsigned i = 0; i < SGI_VIDEO_IO_CHANNELS; i++) {
        s->field_timer[i] = timer_new_ns(QEMU_CLOCK_VIRTUAL, video_io_field,
                                         &s->window[i]);
    }
}

static int video_io_post_load(void *opaque, int version_id)
{
    SGIVideoIOState *s = opaque;

    for (unsigned i = 0; i < SGI_VIDEO_IO_CHANNELS; i++) {
        video_io_update(s, i);
    }
    return 0;
}

static const VMStateDescription video_io_vmstate = {
    .name = "sgi-video-io",
    .version_id = 2,
    .minimum_version_id = 1,
    .post_load = video_io_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_2DARRAY(core.win, SGIVideoIOState,
                               SGI_VIDEO_IO_CHANNELS, WINDOW_BYTES / 4),
        VMSTATE_UINT32_ARRAY(core.pair, SGIVideoIOState, PAIR_BYTES / 4),
        VMSTATE_UINT32_ARRAY_V(core.status, SGIVideoIOState,
                               SGI_VIDEO_IO_CHANNELS, 2),
        VMSTATE_UINT32_ARRAY_V(core.next_second, SGIVideoIOState,
                               SGI_VIDEO_IO_CHANNELS, 2),
        VMSTATE_UINT32_ARRAY_V(core.in_service, SGIVideoIOState,
                               SGI_VIDEO_IO_CHANNELS, 2),
        VMSTATE_UINT32_ARRAY_V(core.line, SGIVideoIOState,
                               SGI_VIDEO_IO_CHANNELS, 2),
        VMSTATE_INT64_V(epoch_ns, SGIVideoIOState, 2),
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
