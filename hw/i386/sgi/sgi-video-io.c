/*
 * SPDX-License-Identifier: BSD-3-Clause
 * SGI Visual Workstation video in and out: the MMIO windows, a field timer and
 * guest memory for each channel. Rated in docs/system/i386/sgi/video-io.rst;
 * the registers and field transfers are in rust/hw/i386/sgi-visws-io.
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/error-report.h"
#include "qemu/log.h"
#include "qemu/rcu.h"
#include "qapi/error.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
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
    MemoryRegion *dma_mr;
    AddressSpace dma_as;
    bool pattern;
    char *out_file;
    uint32_t out_max;
    FILE *out_fp;
    uint32_t out_fields;
    bool sink_failed;
    uint32_t skip_logged[SGI_VIDEO_IO_CHANNELS];
};

static const char *const skip_why[] = {
    NULL,
    "scaled output, or scaled capture outside format 4",
    "a filter field is set",
    "a pixel format the model lacks",
    "the page table cannot be read, or a page is not RAM",
};

/* RAM only: a device window would be written to while this device runs. */
static bool dma_is_ram(SGIVideoIOState *s, uint64_t addr, size_t len,
                       bool is_write)
{
    hwaddr xlat, l = len;
    MemoryRegion *mr;

    RCU_READ_LOCK_GUARD();
    mr = address_space_translate(&s->dma_as, addr, &xlat, &l, is_write,
                                 MEMTXATTRS_UNSPECIFIED);
    return memory_region_is_ram(mr) && l == len;
}

static bool dma_read(void *opaque, uint64_t addr, uint8_t *buf, size_t len)
{
    SGIVideoIOState *s = opaque;

    return dma_is_ram(s, addr, len, false) &&
           address_space_read(&s->dma_as, addr, MEMTXATTRS_UNSPECIFIED, buf,
                              len) == MEMTX_OK;
}

static bool dma_write(void *opaque, uint64_t addr, const uint8_t *buf,
                      size_t len)
{
    SGIVideoIOState *s = opaque;

    return dma_is_ram(s, addr, len, true) &&
           address_space_write(&s->dma_as, addr, MEMTXATTRS_UNSPECIFIED, buf,
                               len) == MEMTX_OK;
}

/* A failed write turns the sink off; the last record may be partial. */
static void sink_field(void *opaque, const uint8_t *buf, size_t len)
{
    SGIVideoIOState *s = opaque;

    if (fwrite(buf, 1, len, s->out_fp) != len || fflush(s->out_fp)) {
        error_report("sgi-video-io: cannot write %s: %s; the file sink is off",
                     s->out_file, g_strerror(errno));
        s->sink_failed = true;
        return;
    }
    s->out_fields++;
}

static void video_io_update(SGIVideoIOState *s, unsigned ch)
{
    bool run = sgi_video_io_running(&s->core, ch);

    if (run && !timer_pending(s->field_timer[ch])) {
        timer_mod(s->field_timer[ch],
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  sgi_video_io_field_ns(&s->core, ch));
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
    bool sink = s->out_fp && !s->sink_failed &&
                (!s->out_max || s->out_fields < s->out_max);
    SGIVideoIOOps ops = {
        .opaque = s,
        .read = dma_read,
        .write = dma_write,
        .sink = sink ? sink_field : NULL,
        .pattern = s->pattern,
    };
    uint32_t skip;

    /* The time stamp counts microseconds since reset, like the audio page's. */
    skip = sgi_video_io_field_tick(&s->core, w->index,
                                   (uint32_t)((now - s->epoch_ns) / 1000),
                                   &ops);
    if (skip && !(s->skip_logged[w->index] & BIT(skip))) {
        s->skip_logged[w->index] |= BIT(skip);
        qemu_log_mask(skip == 4 ? LOG_GUEST_ERROR : LOG_UNIMP,
                      "sgi-video-io: channel %u: %s: a field moved no data\n",
                      w->index, skip_why[skip]);
    }
    timer_mod(s->field_timer[w->index],
              now + sgi_video_io_field_ns(&s->core, w->index));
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
    if (!s->dma_mr) {
        error_setg(errp, "sgi-video-io: the dma-memory link is not set");
        return;
    }
    if (s->out_file) {
        s->out_fp = fopen(s->out_file, "wb");
        if (!s->out_fp) {
            error_setg_errno(errp, errno, "sgi-video-io: cannot open %s",
                             s->out_file);
            return;
        }
    }
    address_space_init(&s->dma_as, s->dma_mr, "sgi-video-io.dma");
    for (unsigned i = 0; i < SGI_VIDEO_IO_CHANNELS; i++) {
        s->field_timer[i] = timer_new_ns(QEMU_CLOCK_VIRTUAL, video_io_field,
                                         &s->window[i]);
    }
}

static void video_io_unrealize(DeviceState *dev)
{
    SGIVideoIOState *s = SGI_VIDEO_IO(dev);

    for (unsigned i = 0; i < SGI_VIDEO_IO_CHANNELS; i++) {
        timer_free(s->field_timer[i]);
    }
    address_space_destroy(&s->dma_as);
    if (s->out_fp) {
        fclose(s->out_fp);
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
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = video_io_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_2DARRAY(core.win, SGIVideoIOState,
                               SGI_VIDEO_IO_CHANNELS, WINDOW_BYTES / 4),
        VMSTATE_UINT32_ARRAY(core.pair, SGIVideoIOState, PAIR_BYTES / 4),
        VMSTATE_UINT32_ARRAY(core.status, SGIVideoIOState,
                             SGI_VIDEO_IO_CHANNELS),
        VMSTATE_UINT32_ARRAY(core.next_second, SGIVideoIOState,
                             SGI_VIDEO_IO_CHANNELS),
        VMSTATE_UINT32_ARRAY(core.in_service, SGIVideoIOState,
                             SGI_VIDEO_IO_CHANNELS),
        VMSTATE_UINT32_ARRAY(core.line, SGIVideoIOState,
                             SGI_VIDEO_IO_CHANNELS),
        VMSTATE_INT64(epoch_ns, SGIVideoIOState),
        VMSTATE_UINT32_ARRAY(core.taken, SGIVideoIOState,
                             SGI_VIDEO_IO_CHANNELS * 2 * 8),
        VMSTATE_END_OF_LIST()
    }
};

static const Property video_io_properties[] = {
    DEFINE_PROP_LINK("dma-memory", SGIVideoIOState, dma_mr,
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_BOOL("x-video-in-pattern", SGIVideoIOState, pattern, true),
    DEFINE_PROP_STRING("x-video-out-file", SGIVideoIOState, out_file),
    DEFINE_PROP_UINT32("x-video-out-max-fields", SGIVideoIOState, out_max,
                       600),
};

static void video_io_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "SGI Visual Workstation video in and out";
    device_class_set_props(dc, video_io_properties);
    dc->realize = video_io_realize;
    dc->unrealize = video_io_unrealize;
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
