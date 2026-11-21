/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The DG5-2's GVO option board: the pipe's engine calls it for the display-bus
 * accesses the firmware makes. Registers and ratings: kona.rst.
 */

#include "qemu/osdep.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/resettable.h"
#include "hw/display/sgi/video-io.h"
#include "hw/misc/sgi-kona-gvo.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "qemu/log.h"
#include "qemu/module.h"

#define GVO_MODE_WORD       0x8400
#define GVO_LOAD_CONTROL    0x8900
#define GVO_LOAD_DATA       0x8a02
#define GVO_CTRL_FIRST      0xc000
#define GVO_CTRL_LAST       0xc216
#define GVO_MATRIX_LAST     0xc213
#define GVO_GENLOCK_DATA    0xc400
#define GVO_GENLOCK_STROBE  0xc401
#define GVO_FB_PORT         0xc600
#define GVO_VOC0            0xc800
#define GVO_VOC1            0xc900
#define GVO_STATUS          0xcf00
#define GVO_VOC_BOTH        0xe800
#define GVO_LUT             0xf000
#define GVO_VOC_REGS        0xa0
#define GVO_LUT_WORDS       1024

/* A healthy output: TRS present (bit 0 clear), both serializer PLLs locked. */
#define GVO_STATUS_HEALTHY  0x0c
/* Bit 7 of the load data: the byte was taken. */
#define GVO_LOAD_ACK        0x80

struct SGIKonaGvoState {
    DeviceState parent_obj;

    char *sink_id;
    Object *sink;
    uint64_t frames;

    uint32_t mode_word;
    uint32_t load_control;
    uint32_t load_ack;
    uint32_t logic_bytes;
    uint32_t logic_sum;
    uint32_t ctrl[GVO_CTRL_LAST - GVO_CTRL_FIRST + 1];
    uint32_t genlock[2];
    uint32_t fb_port;
    uint32_t voc[2][GVO_VOC_REGS];
    uint32_t lut[GVO_LUT_WORDS];
};

static bool gvo_ctrl_valid(uint32_t a)
{
    switch (a) {
    case 0xc000: case 0xc001: case 0xc003: case 0xc006: case 0xc007:
    case 0xc008:
        return true;
    }
    return (a >= 0xc100 && a <= 0xc104) ||
           (a >= 0xc200 && a <= GVO_CTRL_LAST);
}

/* The storage behind a readable register, or NULL. */
static uint32_t *gvo_readable(SGIKonaGvoState *s, uint32_t a)
{
    if (a == GVO_MODE_WORD) {
        return &s->mode_word;
    }
    if (a == GVO_LOAD_CONTROL) {
        return &s->load_control;
    }
    /* The write-only delay register, the genlock serial port and strobe. */
    if (a == 0xc008) {
        return NULL;
    }
    if (gvo_ctrl_valid(a)) {
        return &s->ctrl[a - GVO_CTRL_FIRST];
    }
    if (a == GVO_FB_PORT) {
        return &s->fb_port;
    }
    if (a >= GVO_VOC0 && a < GVO_VOC0 + GVO_VOC_REGS) {
        return &s->voc[0][a - GVO_VOC0];
    }
    if (a >= GVO_VOC1 && a < GVO_VOC1 + GVO_VOC_REGS) {
        return &s->voc[1][a - GVO_VOC1];
    }
    if (a >= GVO_LUT && a < GVO_LUT + GVO_LUT_WORDS) {
        return &s->lut[a - GVO_LUT];
    }
    return NULL;
}

int sgi_kona_gvo_bus_read(void *opaque, uint32_t addr, uint32_t *data)
{
    SGIKonaGvoState *s = opaque;
    uint32_t *reg;

    if (addr == GVO_LOAD_DATA) {
        *data = s->load_ack;
        return 1;
    }
    if (addr == GVO_STATUS) {
        *data = GVO_STATUS_HEALTHY;
        return 1;
    }
    reg = gvo_readable(s, addr);
    if (!reg) {
        qemu_log_mask(LOG_UNIMP, "sgi-kona-gvo: read of 0x%x, which the "
                      "model does not answer\n", addr);
        return 0;
    }
    *data = *reg;
    return 1;
}

int sgi_kona_gvo_bus_write(void *opaque, uint32_t addr, uint32_t data)
{
    SGIKonaGvoState *s = opaque;
    uint32_t *reg;

    switch (addr) {
    case GVO_LOAD_CONTROL:
        if (data & 1) {
            s->logic_bytes = 0;
            s->logic_sum = 0;
            s->load_ack = 0;
        }
        break;
    case GVO_LOAD_DATA:
        s->logic_bytes++;
        s->logic_sum += data & 0xff;
        s->load_ack = GVO_LOAD_ACK;
        return 1;
    case GVO_STATUS:
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-kona-gvo: write of 0x%x to the "
                      "read-only status register\n", data);
        return 0;
    case GVO_GENLOCK_DATA:
    case GVO_GENLOCK_STROBE:
        s->genlock[addr - GVO_GENLOCK_DATA] = data;
        qemu_log_mask(LOG_UNIMP, "sgi-kona-gvo: genlock chip port 0x%x "
                      "written 0x%x; its image is stored, not decoded\n",
                      addr, data);
        return 1;
    default:
        break;
    }
    if (addr >= GVO_VOC_BOTH && addr < GVO_VOC_BOTH + GVO_VOC_REGS) {
        s->voc[0][addr - GVO_VOC_BOTH] = s->voc[1][addr - GVO_VOC_BOTH] = data;
        return 1;
    }
    if (addr == 0xc008) {
        s->ctrl[addr - GVO_CTRL_FIRST] = data;
        return 1;
    }
    reg = gvo_readable(s, addr);
    if (!reg) {
        qemu_log_mask(LOG_UNIMP, "sgi-kona-gvo: write of 0x%x to 0x%x, which "
                      "the model does not take\n", data, addr);
        return 0;
    }
    *reg = data;
    if (addr >= 0xc200 && addr <= GVO_MATRIX_LAST) {
        qemu_log_mask(LOG_UNIMP, "sgi-kona-gvo: converter matrix 0x%x set to "
                      "0x%x; stored, the output uses BT.601\n", addr, data);
    }
    return 1;
}

bool sgi_kona_gvo_wants_frames(SGIKonaGvoState *s)
{
    return s->sink;
}

void sgi_kona_gvo_resolve_sink(SGIKonaGvoState *s)
{
    bool ambiguous = false;

    if (s->sink || !s->sink_id || !*s->sink_id) {
        return;
    }
    s->sink = object_resolve_path_type(s->sink_id, TYPE_SGI_VIDEO_SINK,
                                       &ambiguous);
    if (s->sink) {
        object_ref(s->sink);
    } else {
        error_report("sgi-kona-gvo: %s %s device \"%s\"; its frames are "
                     "dropped", ambiguous ? "more than one" : "no",
                     TYPE_SGI_VIDEO_SINK, s->sink_id);
    }
}

static unsigned gvo_ten(uint32_t eight)
{
    return (eight << 2) | (eight >> 6);
}

/* A pixel as 10-bit red, green and blue, from the wide or the 8-bit word. */
static void gvo_rgb10(const SGIScanoutFrame *f, size_t i, int *r, int *g,
                      int *b)
{
    if (f->rgb10) {
        *r = f->rgb10[i] & 0x3ff;
        *g = f->rgb10[i] >> 10 & 0x3ff;
        *b = f->rgb10[i] >> 20 & 0x3ff;
    } else {
        *r = gvo_ten(f->rgb[i] >> 16 & 0xff);
        *g = gvo_ten(f->rgb[i] >> 8 & 0xff);
        *b = gvo_ten(f->rgb[i] & 0xff);
    }
}

/* Studio-range 10-bit BT.601, 16 fractional bits: 876/1023 and 896/1023. */
static int gvo_luma(int r, int g, int b)
{
    return 64 + ((16780 * r + 32942 * g + 6397 * b + 32768) >> 16);
}

static int gvo_cb(int r, int g, int b)
{
    return 512 + ((-9686 * r - 19015 * g + 28701 * b + 32768) >> 16);
}

static int gvo_cr(int r, int g, int b)
{
    return 512 + ((28701 * r - 24033 * g - 4668 * b + 32768) >> 16);
}

static uint64_t gvo_gcd(uint64_t a, uint64_t b)
{
    while (b) {
        uint64_t t = a % b;

        a = b;
        b = t;
    }
    return a;
}

void sgi_kona_gvo_frame(SGIKonaGvoState *s, const SGIScanoutFrame *f,
                        const SGIVideoTiming *t)
{
    Object *sink = s->sink;
    uint64_t g = gvo_gcd(t->frame_clocks, t->clock_hz);
    SGIVideoFormat fmt;
    SGIVideoFrame *out;

    if (!sink || !g) {
        return;
    }
    /* The frame rate, clock_hz clocks a second over frame_clocks a frame. */
    fmt = (SGIVideoFormat) {
        .width = f->width, .height = f->height,
        .rate_num = t->clock_hz / g,
        .rate_den = t->frame_clocks / g,
        .fields = t->fields > 1 ? SGI_VIDEO_TFF : SGI_VIDEO_PROGRESSIVE,
        .depth = 10,
    };
    if (t->frame_clocks / g > UINT32_MAX || !sgi_video_format_valid(&fmt)) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-kona-gvo: a %ux%u picture at "
                      "%" PRIu32 " clocks over %" PRIu64 " is not a video "
                      "format; dropped\n", f->width, f->height,
                      t->clock_hz, t->frame_clocks);
        return;
    }
    out = sgi_video_frame_new(&fmt);
    for (uint32_t y = 0; y < f->height; y++) {
        for (uint32_t x = 0; x < f->width; x += 2) {
            size_t i = (size_t)y * f->width + x;
            int r0, g0, b0, r1, g1, b1, r, gr, b;

            gvo_rgb10(f, i, &r0, &g0, &b0);
            gvo_rgb10(f, i + 1, &r1, &g1, &b1);
            r = (r0 + r1 + 1) >> 1;
            gr = (g0 + g1 + 1) >> 1;
            b = (b0 + b1 + 1) >> 1;
            out->y[i] = gvo_luma(r0, g0, b0);
            out->y[i + 1] = gvo_luma(r1, g1, b1);
            out->cb[i / 2] = gvo_cb(r, gr, b);
            out->cr[i / 2] = gvo_cr(r, gr, b);
        }
    }
    sgi_video_sink_put_frame(sink, out);
    sgi_video_frame_free(out);
    s->frames++;
}

static void gvo_reset_hold(Object *obj, ResetType type)
{
    SGIKonaGvoState *s = SGI_KONA_GVO(obj);

    s->mode_word = s->load_control = s->load_ack = 0;
    s->logic_bytes = s->logic_sum = 0;
    memset(s->ctrl, 0, sizeof(s->ctrl));
    memset(s->genlock, 0, sizeof(s->genlock));
    s->fb_port = 0;
    memset(s->voc, 0, sizeof(s->voc));
    memset(s->lut, 0, sizeof(s->lut));
}

static void gvo_init(Object *obj)
{
    SGIKonaGvoState *s = SGI_KONA_GVO(obj);

    object_property_add_uint32_ptr(obj, "logic-bytes", &s->logic_bytes,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "logic-sum", &s->logic_sum,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "frames", &s->frames,
                                   OBJ_PROP_FLAG_READ);
}

static void gvo_finalize(Object *obj)
{
    SGIKonaGvoState *s = SGI_KONA_GVO(obj);

    if (s->sink) {
        object_unref(s->sink);
    }
}

static const Property gvo_properties[] = {
    DEFINE_PROP_STRING("out-sink", SGIKonaGvoState, sink_id),
};

static const VMStateDescription vmstate_gvo = {
    .name = TYPE_SGI_KONA_GVO,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(mode_word, SGIKonaGvoState),
        VMSTATE_UINT32(load_control, SGIKonaGvoState),
        VMSTATE_UINT32(load_ack, SGIKonaGvoState),
        VMSTATE_UINT32(logic_bytes, SGIKonaGvoState),
        VMSTATE_UINT32(logic_sum, SGIKonaGvoState),
        VMSTATE_UINT32_ARRAY(ctrl, SGIKonaGvoState,
                             GVO_CTRL_LAST - GVO_CTRL_FIRST + 1),
        VMSTATE_UINT32_ARRAY(genlock, SGIKonaGvoState, 2),
        VMSTATE_UINT32(fb_port, SGIKonaGvoState),
        VMSTATE_UINT32_2DARRAY(voc, SGIKonaGvoState, 2, GVO_VOC_REGS),
        VMSTATE_UINT32_ARRAY(lut, SGIKonaGvoState, GVO_LUT_WORDS),
        VMSTATE_END_OF_LIST()
    },
};

static void gvo_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "SGI DG5-2 GVO option board (030-1184)";
    dc->vmsd = &vmstate_gvo;
    /* A part of the pipe: only the KONA pipe creates it. */
    dc->user_creatable = false;
    device_class_set_props(dc, gvo_properties);
    rc->phases.hold = gvo_reset_hold;
}

static const TypeInfo gvo_types[] = {
    {
        .name = TYPE_SGI_KONA_GVO,
        .parent = TYPE_DEVICE,
        .instance_size = sizeof(SGIKonaGvoState),
        .instance_init = gvo_init,
        .instance_finalize = gvo_finalize,
        .class_init = gvo_class_init,
    },
};

DEFINE_TYPES(gvo_types)
