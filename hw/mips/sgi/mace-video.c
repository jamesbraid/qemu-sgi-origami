/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * MACE revision 2 video: two inputs and one output, timed by the field.
 * See docs/system/mips/sgi/hardware/mace.rst, "Video".
 */

#include "qemu/osdep.h"
#include "mace-video.h"
#include "hw/mips/sgi/crime.h"
#include "hw/mips/sgi/regs/mace_video_in.h"
#include "hw/mips/sgi/regs/mace_video_out.h"
#include "qemu/log.h"
#include "qemu/bswap.h"
#include "qemu/host-utils.h"
#include "system/dma.h"
#include "system/system.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "hw/core/qdev.h"
#include "hw/display/sgi/video-io.h"
#include "trace.h"

/* Input and output place these registers alike (test-sgi-o2-regs). */
#define VIDEO_FIELD(value, reg, field) \
    (((value) >> R_##reg##_##field##_SHIFT) & \
     (R_##reg##_##field##_MASK >> R_##reg##_##field##_SHIFT))

enum {
    R_CONTROL = R_MACE_VIDEO_IN_CONTROL,
    R_STATUS = R_MACE_VIDEO_IN_STATUS,
    R_CONFIG = R_MACE_VIDEO_IN_CONFIG,
    R_NEXT_DESC = R_MACE_VIDEO_IN_NEXT_DESC,
    R_FLD_OFFSET = R_MACE_VIDEO_IN_FLD_OFFSET,
    R_DMA_DESC = R_MACE_VIDEO_IN_DMA_DESC,
};

/* Status causes and control enables share their bit numbers. */
enum {
    CAUSE_VSYNC = 1u << 1,
    CAUSE_DMA_DONE = 1u << 2,
    CAUSE_LOST_SYNC = 1u << 3,
    CAUSE_BUFFER = 1u << 4,
    CAUSE_H_OVERFLOW = 1u << 5,
    CAUSE_V_OVERFLOW = 1u << 6,
    CAUSE_MEMORY = 1u << 8,
};

#define INPUT_CAUSES 0x3fe
#define OUTPUT_CAUSES 0x19e

/* One raster line as it is on a D1 port: 4:2:2, black where nothing drives. */
typedef struct VideoLine {
    uint8_t y[MACE_VIDEO_MAX_PIXELS];
    uint8_t cb[MACE_VIDEO_MAX_PIXELS / 2];
    uint8_t cr[MACE_VIDEO_MAX_PIXELS / 2];
} VideoLine;

static bool is_output(MACEVideo *s, MACEVideoChannel *c)
{
    return c == &s->channel[2];
}

/* Bytes a pixel, by format code; 0 is a format the model does not move. */
static unsigned format_bytes(unsigned format)
{
    static const uint8_t bytes[8] = { 4, 2, 2, 4, 4, 4 };

    return bytes[format];
}

static int64_t field_start(const MACEVideoClock *k, uint64_t field)
{
    uint64_t lines = (field / 2) * (k->lines[0] + k->lines[1]) +
                     (field & 1) * k->lines[0];

    /* 2000/27 ns a pixel. */
    return k->origin + muldiv64(lines * k->pixels, 2000, 27);
}

/* The first field that starts at or after @now. */
static uint64_t field_from(const MACEVideoClock *k, int64_t now)
{
    uint64_t frame_ns = field_start(k, 2) - k->origin;
    uint64_t field;

    if (now <= k->origin) {
        return 0;
    }
    field = 2 * ((now - k->origin) / frame_ns);
    while (field_start(k, field) < now) {
        field++;
    }
    return field;
}

static void line_black(VideoLine *l)
{
    memset(l->y, 16, sizeof(l->y));
    memset(l->cb, 128, sizeof(l->cb));
    memset(l->cr, 128, sizeof(l->cr));
}

static bool port_signal(const MACEVideo *s, unsigned port)
{
    /* VHW_CFG bits 0 and 2 release the two input ports. */
    return s->feed[port].source &&
           (s->channel[2].reg[R_MACE_VIDEO_OUT_VHW_CFG] & (1u << (2 * port)));
}

/* The raster of the host's signal: ITU-R BT.601 at 525 or 625 lines. */
static MACEVideoClock feed_clock(const MACEVideo *s)
{
    MACEVideoClock k = {
        .origin = s->epoch,
        .pixels = s->pal ? 864 : 858,
        .lines = { s->pal ? 312 : 262, s->pal ? 313 : 263 },
        .on = true,
    };

    return k;
}

/* The conversions of the specification, printed pages 24 and 25. */
static void rgb_to_yuv(int r, int g, int b, uint8_t *y, uint8_t *u,
                       uint8_t *v)
{
    *y = (263 * r + 516 * g + 100 * b + 16896) >> 10;
    *u = (-152 * r - 298 * g + 450 * b + 131584) >> 10;
    *v = (450 * r - 377 * g - 73 * b + 131584) >> 10;
}

static uint8_t clamp_rgb(int value)
{
    return value < 0 ? 0 : MIN(value >> 10, 255);
}

/* Quarter, half, quarter, centred on the even pixel. */
static void chroma_422(const uint8_t *u, const uint8_t *v, unsigned n,
                       unsigned x, VideoLine *l)
{
    for (unsigned i = 0; i < n; i += 2) {
        unsigned left = i ? i - 1 : i;
        unsigned right = MIN(i + 1, n - 1);

        l->cb[(x + i) / 2] = (u[left] + 2 * u[i] + u[right] + 2) / 4;
        l->cr[(x + i) / 2] = (v[left] + 2 * v[i] + v[right] + 2) / 4;
    }
}

static void yuv_to_rgb(int y, int u, int v, uint8_t *r, uint8_t *g,
                       uint8_t *b)
{
    *r = clamp_rgb(1192 * y + 1634 * v - 227712);
    *g = clamp_rgb(1192 * y - 832 * v - 401 * u + 139264);
    *b = clamp_rgb(1192 * y + 2066 * u - 283008);
}

static uint8_t video_mace_id(const MACEVideo *s, const MACEVideoDMA *d)
{
    if (d == &s->channel[2].dma) {
        return SGI_CRIME_MACE_VIDEO_OUT;
    }
    return d == &s->channel[1].dma ? SGI_CRIME_MACE_VIDEO_IN2 :
                                     SGI_CRIME_MACE_VIDEO_IN1;
}

/*
 * One line of a buffer, to or from memory. A tile is 512 bytes by 128 lines,
 * and the descriptor's entries name the tiles in row order. Returns the cause
 * that stopped it, or 0.
 */
static uint32_t video_page_dma(MACEVideo *s, const MACEVideoDMA *d,
                               unsigned page, unsigned within, uint8_t *data,
                               unsigned length, bool write)
{
    uint32_t addr;
    MemTxResult result;

    if (page >= ARRAY_SIZE(d->page) || !d->page[page]) {
        return CAUSE_BUFFER;
    }
    addr = (uint32_t)d->page[page] << 16 | within;
    if (addr < 0x40000000 && *s->legacy_dma) {
        addr += 0x40000000;
    }
    result = write ?
        dma_memory_write(s->as, addr, data, length, MEMTXATTRS_UNSPECIFIED) :
        dma_memory_read(s->as, addr, data, length, MEMTXATTRS_UNSPECIFIED);
    if (result != MEMTX_OK) {
        sgi_crime_mace_dma_result(result, video_mace_id(s, d));
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-mace-video: DMA failed at 0x%08x\n", addr);
        return CAUSE_MEMORY;
    }
    return 0;
}

static uint32_t video_line_dma(MACEVideo *s, const MACEVideoDMA *d,
                               unsigned row, uint8_t *data, bool write)
{
    unsigned done = 0;

    while (done < d->transfer) {
        unsigned page, within, length;
        uint32_t cause;

        if (d->across) {
            /* An interleaved field takes every other line. */
            unsigned line = d->offset / 512 + row * (d->stride / d->line_bytes);

            page = line / 128 * d->across + done / 512;
            within = line % 128 * 512 + done % 512;
            length = 512 - done % 512;
        } else {
            uint64_t cursor = d->offset + (uint64_t)row * d->stride + done;

            page = cursor >> 16;
            within = cursor & 0xffff;
            length = 0x10000 - within;
        }
        length = MIN(length, d->transfer - done);
        cause = video_page_dma(s, d, page, within, data + done, length, write);
        if (cause) {
            return cause;
        }
        done += length;
    }
    return 0;
}

/*
 * The line each fed field's picture starts on, odd then even, where IRIX's
 * default clips start.
 */
static const uint8_t feed_first[2][2] = { { 17, 16 }, { 22, 23 } };

static unsigned feed_rows(const MACEVideo *s)
{
    return s->pal ? 288 : 243;
}

/* Frame @n of a fed port, read once: a file as it is, the pattern converted. */
static void feed_frame(MACEVideo *s, MACEVideoFeed *f, uint64_t n)
{
    unsigned h = 2 * feed_rows(s);
    bool ok;

    if (!f->pixels) {
        f->pixels = g_malloc(720 * 576 * 3);
        f->frame = UINT64_MAX;
    }
    if (f->frame == n) {
        return;
    }
    if (sgi_video_source_has_yuv(f->source)) {
        ok = sgi_video_source_yuv(f->source, n, 720, h, f->pixels,
                                  f->pixels + 720 * 576,
                                  f->pixels + 720 * 576 + 360 * 576);
    } else {
        ok = sgi_video_source_bgr(f->source, n, 720, h, f->pixels);
    }
    if (!ok) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-mace-video: damaged frame in %s\n", f->path);
        memset(f->pixels, 0x80, 720 * 576 * 3);
    }
    f->frame = n;
}

/* Line @y of field @field of a fed port: 720 pixels ending the line. */
static void feed_line(MACEVideo *s, unsigned port, uint64_t field, unsigned y,
                      VideoLine *l)
{
    MACEVideoFeed *f = &s->feed[port];
    unsigned first = feed_first[s->pal][field & 1];
    unsigned x0 = feed_clock(s).pixels - 720;
    uint8_t u[720], v[720];
    unsigned row;
    const uint8_t *p;

    line_black(l);
    if (!f->source || y < first || y >= first + feed_rows(s)) {
        return;
    }
    feed_frame(s, f, field / 2);
    /* The odd field has the frame's top line. */
    row = 2 * (y - first) + (field & 1);
    if (sgi_video_source_has_yuv(f->source)) {
        memcpy(l->y + x0, f->pixels + row * 720, 720);
        memcpy(l->cb + x0 / 2, f->pixels + 720 * 576 + row * 360, 360);
        memcpy(l->cr + x0 / 2, f->pixels + 720 * 576 + 360 * 576 + row * 360,
               360);
        return;
    }
    p = f->pixels + row * 720 * 3;
    for (unsigned i = 0; i < 720; i++, p += 3) {
        rgb_to_yuv(p[2], p[1], p[0], &l->y[x0 + i], &u[i], &v[i]);
    }
    chroma_422(u, v, 720, x0, l);
}

static void clamp_line(const MACEVideoDMA *d, VideoLine *l, uint8_t low,
                       uint8_t luma, uint8_t chroma)
{
    for (unsigned i = 0; i < d->filtered; i++) {
        l->y[d->x + i] = MIN(MAX(l->y[d->x + i], low), luma);
    }
    for (unsigned i = d->x / 2; i < (d->x + d->filtered) / 2; i++) {
        l->cb[i] = MIN(MAX(l->cb[i], low), chroma);
        l->cr[i] = MIN(MAX(l->cr[i], low), chroma);
    }
}

/* A YUV sample of @step bytes; extended clamping turns 10-bit 3ff into 3fb. */
static uint8_t wire_sample(const MACEVideoDMA *d, const uint8_t *p,
                           unsigned step)
{
    if (step == 2 && p[0] == 0xff && p[1] >= 0xc0 && !d->filter && !d->notch &&
        d->clamping == MACE_VIDEO_OUT_CONFIG_CLAMPING_EXTENDED) {
        return 0xfe;
    }
    return p[0];
}

/*
 * @n samples from @m, @step apart from @at, both in 1/65536. The part's taps
 * are unknown: two, which is linear interpolation, the ends repeated.
 */
static void filter_samples(uint8_t *out, unsigned n, const uint8_t *in,
                           unsigned m, int step, int at)
{
    for (unsigned i = 0; i < n; i++) {
        int pos = at + (int)i * step;
        int k = pos >> 16;
        unsigned f = (pos >> 8) & 0xff;
        unsigned a = in[MIN(MAX(k, 0), (int)m - 1)];
        unsigned b = in[MIN(MAX(k + 1, 0), (int)m - 1)];

        out[i] = (a * (256 - f) + b * f + 128) >> 8;
    }
}

/*
 * How much of output sample @j input sample @k fills in the block scaler, in
 * 1/512: inputs are @ratio/256 wide, the first centred on the output's start.
 */
static unsigned block_weight(unsigned k, unsigned j, unsigned ratio)
{
    int low = MAX((2 * (int)k - 1) * (int)ratio, 512 * (int)j);
    int high = MIN((2 * (int)k + 1) * (int)ratio, 512 * ((int)j + 1));

    return MAX(high - low, 0);
}

static void scale_samples(uint8_t *out, unsigned n, const uint8_t *in,
                          unsigned m, unsigned ratio)
{
    for (unsigned j = 0; j < n; j++) {
        unsigned sum = 0, total = 0;

        for (unsigned k = j * 256 / ratio; k < m &&
             (2 * (int)k - 1) * (int)ratio < 512 * (int)(j + 1); k++) {
            unsigned w = block_weight(k, j, ratio);

            sum += w * in[k];
            total += w;
        }
        out[j] = total ? (sum + total / 2) / total : in[m - 1];
    }
}

/* The clipped line at d->x, through the filter and then the scaler. */
static void resize_line(const MACEVideoDMA *d, VideoLine *l, bool output)
{
    uint8_t *plane[3] = { l->y + d->x, l->cb + d->x / 2, l->cr + d->x / 2 };
    uint8_t temp[MACE_VIDEO_MAX_PIXELS];
    /* Input samples per output sample, the fixed ratios of the filter. */
    int num = 11, den = 10, step;

    if (d->filter == MACE_VIDEO_IN_HCLIP_ODD_FILTER_MODE_HALF) {
        num = 2;
        den = 1;
    } else if (d->filter ==
               MACE_VIDEO_IN_HCLIP_ODD_FILTER_MODE_PAL_NONSQUARE) {
        den = 12;
    }
    /* The output's modes are the reverse conversions. */
    step = output ? (den * 65536 + num / 2) / num :
                    (num * 65536 + den / 2) / den;

    for (unsigned i = 0; i < 3; i++) {
        unsigned half = !!i;

        if (d->filter) {
            /* Sample centres line up; chroma sits on the even pixels. */
            filter_samples(temp, d->filtered >> half, plane[i],
                           d->clip >> half, step,
                           (step - 65536) / (half ? 4 : 2));
            memcpy(plane[i], temp, d->filtered >> half);
        }
        if (d->xratio) {
            scale_samples(temp, d->pixels >> half, plane[i],
                          d->filtered >> half, d->xratio);
            memcpy(plane[i], temp, d->pixels >> half);
        }
    }
}

/* The 1/2, 0, 1/2 filter, the end samples repeated. */
static void notch(uint8_t *s, unsigned n)
{
    uint8_t before = s[0];

    for (unsigned i = 0; i < n; i++) {
        uint8_t here = s[i];

        s[i] = (before + s[MIN(i + 1, n - 1)] + 1) / 2;
        before = here;
    }
}

/*
 * The last stage of the output, on the image only.  Special expansion puts
 * the eight bits below a 01, which leaves six of them in the upper eight.
 */
static void output_levels(const MACEVideoDMA *d, VideoLine *l)
{
    bool raw = d->format == MACE_VIDEO_OUT_CONFIG_PIXEL_FORMAT_YUV422_10 &&
               !d->filter && !d->notch;

    switch (d->clamping) {
    case MACE_VIDEO_OUT_CONFIG_CLAMPING_LEGAL:
        clamp_line(d, l, 16, 235, 240);
        break;
    case MACE_VIDEO_OUT_CONFIG_CLAMPING_EXTENDED:
        /* 000 becomes 004; 8-bit ff is 3fc, not the marker 3ff. */
        clamp_line(d, l, 1, 255, 255);
        break;
    case MACE_VIDEO_OUT_CONFIG_CLAMPING_SPECIAL_EXPANSION:
        if (raw) {
            break;
        }
        for (unsigned i = 0; i < d->filtered; i++) {
            l->y[d->x + i] = 0x40 | l->y[d->x + i] >> 2;
        }
        for (unsigned i = d->x / 2; i < (d->x + d->filtered) / 2; i++) {
            l->cb[i] = 0x40 | l->cb[i] >> 2;
            l->cr[i] = 0x40 | l->cr[i] >> 2;
        }
        break;
    }
}

/* Memory pixels to a D1 line, from raster pixel d->x. */
static void memory_to_wire(const MACEVideoDMA *d, const uint8_t *data,
                           VideoLine *l)
{
    uint8_t u[MACE_VIDEO_MAX_PIXELS], v[MACE_VIDEO_MAX_PIXELS];
    unsigned n = d->pixels;

    switch (d->format) {
    case MACE_VIDEO_OUT_CONFIG_PIXEL_FORMAT_YUV422_8:
    case MACE_VIDEO_OUT_CONFIG_PIXEL_FORMAT_YUV422_10: {
        /* U Y V Y, one byte or one left-justified halfword each. */
        unsigned step = format_bytes(d->format) / 2;

        for (unsigned i = 0; i < n / 2; i++) {
            const uint8_t *p = data + 4 * step * i;

            l->cb[d->x / 2 + i] = wire_sample(d, p, step);
            l->y[d->x + 2 * i] = wire_sample(d, p + step, step);
            l->cr[d->x / 2 + i] = wire_sample(d, p + 2 * step, step);
            l->y[d->x + 2 * i + 1] = wire_sample(d, p + 3 * step, step);
        }
        if (d->notch) {
            notch(l->y + d->x, n);
        }
        break;
    }
    case MACE_VIDEO_OUT_CONFIG_PIXEL_FORMAT_RGBA5551:
        for (unsigned i = 0; i < n; i++) {
            unsigned p = lduw_be_p(data + 2 * i);
            unsigned r = (p >> 10) & 31, g = (p >> 5) & 31, b = p & 31;

            /* Approximation: how five bits widen is unknown. */
            rgb_to_yuv(r << 3 | r >> 2, g << 3 | g >> 2, b << 3 | b >> 2,
                       &l->y[d->x + i], &u[i], &v[i]);
        }
        if (d->notch) {
            notch(l->y + d->x, n);
            notch(u, n);
            notch(v, n);
        }
        chroma_422(u, v, n, d->x, l);
        break;
    default:
        for (unsigned i = 0; i < n; i++) {
            const uint8_t *p = data + 4 * i;

            if (d->format == MACE_VIDEO_OUT_CONFIG_PIXEL_FORMAT_YUVA4224) {
                /* V Y U A; only the first pixel of a pair has chroma read. */
                p = data + 4 * (i & ~1u);
                v[i] = p[0];
                u[i] = p[2];
                l->y[d->x + i] = data[4 * i + 1];
            } else {
                bool abgr =
                    d->format == MACE_VIDEO_OUT_CONFIG_PIXEL_FORMAT_ABGR32;

                rgb_to_yuv(p[abgr ? 3 : 0], p[abgr ? 2 : 1], p[abgr ? 1 : 2],
                           &l->y[d->x + i], &u[i], &v[i]);
            }
        }
        if (d->notch) {
            notch(l->y + d->x, n);
            if (d->format != MACE_VIDEO_OUT_CONFIG_PIXEL_FORMAT_YUVA4224) {
                notch(u, n);
                notch(v, n);
            }
        }
        chroma_422(u, v, n, d->x, l);
        break;
    }
}

/* D1 pixels from raster pixel d->x to memory. */
static void wire_to_memory(const MACEVideoDMA *d, const VideoLine *l,
                           uint8_t *data)
{
    unsigned n = d->pixels;

    for (unsigned i = 0; i < n; i += 2) {
        unsigned c = (d->x + i) / 2;
        unsigned next = i + 2 < n ? c + 1 : c;
        uint8_t y[2] = { l->y[d->x + i], l->y[d->x + i + 1] };
        /* The odd pixel's chroma is the truncated mean of its neighbours. */
        uint8_t u[2] = { l->cb[c], (l->cb[c] + l->cb[next]) >> 1 };
        uint8_t v[2] = { l->cr[c], (l->cr[c] + l->cr[next]) >> 1 };

        switch (d->format) {
        case MACE_VIDEO_IN_CONFIG_PIXEL_FORMAT_YUV422_8:
        case MACE_VIDEO_IN_CONFIG_PIXEL_FORMAT_YUV422_10: {
            unsigned step = format_bytes(d->format) / 2;
            uint8_t *p = data + 4 * step * (i / 2);
            const uint8_t sample[4] = { u[0], y[0], v[0], y[1] };

            for (unsigned k = 0; k < 4; k++) {
                p[k * step] = sample[k];
                if (step == 2) {
                    p[k * step + 1] = 0;
                }
            }
            break;
        }
        case MACE_VIDEO_IN_CONFIG_PIXEL_FORMAT_YUVA4224:
            for (unsigned k = 0; k < 2; k++) {
                uint8_t *p = data + 4 * (i + k);

                /* The pair's chroma goes into both pixels. */
                p[0] = v[0];
                p[1] = y[k];
                p[2] = u[0];
                p[3] = d->alpha;
            }
            break;
        case MACE_VIDEO_IN_CONFIG_PIXEL_FORMAT_RGBA5551:
            for (unsigned k = 0; k < 2; k++) {
                uint8_t r, g, b;

                yuv_to_rgb(y[k], u[k], v[k], &r, &g, &b);
                /* Approximation: each field's top bits, without dither. */
                stw_be_p(data + 2 * (i + k), (d->alpha >> 7) << 15 |
                         (r >> 3) << 10 | (g >> 3) << 5 | b >> 3);
            }
            break;
        default:
            for (unsigned k = 0; k < 2; k++) {
                uint8_t *p = data + 4 * (i + k);
                uint8_t r, g, b;

                yuv_to_rgb(y[k], u[k], v[k], &r, &g, &b);
                if (d->format == MACE_VIDEO_IN_CONFIG_PIXEL_FORMAT_ABGR32) {
                    p[0] = d->alpha;
                    p[1] = b;
                    p[2] = g;
                    p[3] = r;
                } else {
                    p[0] = r;
                    p[1] = g;
                    p[2] = b;
                    p[3] = d->alpha;
                }
            }
            break;
        }
    }
}

/* Line @y of the output field in progress, as ports E and F carry it. */
static uint32_t output_line(MACEVideo *s, unsigned y, VideoLine *l)
{
    const MACEVideoDMA *d = &s->channel[2].dma;
    uint8_t data[4 * MACE_VIDEO_MAX_PIXELS];
    uint32_t cause;

    line_black(l);
    if (!d->loaded || y < d->y || y >= d->y + d->lines) {
        return 0;
    }
    cause = video_line_dma(s, d, y - d->y, data, false);
    if (!cause) {
        memory_to_wire(d, data, l);
        if (d->filter) {
            resize_line(d, l, true);
            for (unsigned i = d->filtered; i < d->pixels; i++) {
                l->y[d->x + i] = 16;
                l->cb[(d->x + i) / 2] = 128;
                l->cr[(d->x + i) / 2] = 128;
            }
        }
        output_levels(d, l);
    }
    return cause;
}

/* One raster of the output timing registers. */
typedef struct VideoRaster {
    uint32_t pixels, lines, blank, leading, trailing, image_x, image_y;
} VideoRaster;

static bool raster_decode(uint64_t h, uint64_t v, VideoRaster *r)
{
    r->pixels = 2 * (((h >> 10) & 0x3ff) + 1);
    r->blank = 2 * ((h & 0x3ff) + 2);
    r->image_x = 2 * (((h >> 20) & 0x3ff) + 1);
    r->leading = (v & 0x3ff) + 1;
    r->trailing = ((v >> 10) & 0x3ff) + 1;
    r->lines = ((v >> 20) & 0x3ff) + 1;
    r->image_y = ((v >> 30) & 0x3ff) + 1;
    /* An all-ones SAV field is ancillary data, which is not modelled. */
    return (h & 0x3ff) != 0x3ff && r->blank <= r->image_x &&
           r->image_x < r->pixels && r->leading <= r->image_y &&
           r->image_y < r->trailing && r->trailing <= r->lines;
}

static uint64_t hpad_reg(const MACEVideoChannel *c, unsigned bank)
{
    return c->reg[bank ? R_MACE_VIDEO_OUT_HPAD_EVEN :
                         R_MACE_VIDEO_OUT_HPAD_ODD];
}

static uint64_t vpad_reg(const MACEVideoChannel *c, unsigned bank)
{
    return c->reg[bank ? R_MACE_VIDEO_OUT_VPAD_EVEN :
                         R_MACE_VIDEO_OUT_VPAD_ODD];
}

/* The raster the registers ask for. */
static bool output_raster(const MACEVideoChannel *c, unsigned bank,
                          VideoRaster *r)
{
    return raster_decode(hpad_reg(c, bank), vpad_reg(c, bank), r);
}

/* Under a millisecond a field is not video, and recording it swamps QEMU. */
static bool field_recordable(const MACEVideoClock *k)
{
    return (uint64_t)MIN(k->lines[0], k->lines[1]) * k->pixels >= 13500;
}

static bool video_recorded(const MACEVideo *s)
{
    return s->sink && field_recordable(&s->channel[2].clock);
}

/*
 * The active part of output field @bank goes into the frame for the sink,
 * which has it after the even field.
 */
static void output_frame_field(MACEVideo *s, unsigned bank)
{
    MACEVideoChannel *c = &s->channel[2];
    uint64_t cfg = c->reg[R_CONFIG];
    unsigned source = VIDEO_FIELD(cfg, MACE_VIDEO_OUT_CONFIG, PORT_E_SOURCE);
    unsigned genlock = VIDEO_FIELD(cfg, MACE_VIDEO_OUT_CONFIG, GENLOCK_SOURCE);
    VideoRaster r;
    SGIVideoFormat fmt;
    VideoLine line;

    bool passthrough;
    unsigned width, height;

    /* Port E also feeds the encoder, so it is the one recorded. */
    passthrough = source ==
        MACE_VIDEO_OUT_CONFIG_PORT_E_SOURCE_GENLOCK_PASSTHROUGH;
    if (source != MACE_VIDEO_OUT_CONFIG_PORT_E_SOURCE_YUV &&
        (!passthrough ||
         genlock < MACE_VIDEO_OUT_CONFIG_GENLOCK_SOURCE_PORT_AB)) {
        return;
    }
    if (!video_recorded(s) || !raster_decode(c->hpad, c->vpad, &r)) {
        return;
    }
    /* Passed through, the input's own picture; else the raster's. */
    width = passthrough ? 720 : r.pixels - r.blank;
    height = 2 * (passthrough ? feed_rows(s) : r.trailing - r.leading);
    fmt = (SGIVideoFormat) {
        .width = width,
        .height = height,
        .rate_num = c->clock.pixels == 858 ? 30000 : 25,
        .rate_den = c->clock.pixels == 858 ? 1001 : 1,
        .fields = SGI_VIDEO_TFF,
        .depth = 8,
    };
    if (!s->out || s->out->fmt.width != width ||
        s->out->fmt.height != height) {
        if (!sgi_video_format_valid(&fmt)) {
            return;
        }
        sgi_video_frame_free(s->out);
        s->out = sgi_video_frame_new(&fmt);
    }
    s->out->fmt = fmt;
    for (unsigned row = 0; row < height / 2; row++) {
        unsigned at = 2 * row + bank, blank = r.blank;

        if (passthrough) {
            feed_line(s, genlock -
                      MACE_VIDEO_OUT_CONFIG_GENLOCK_SOURCE_PORT_AB,
                      c->next_field - 1, feed_first[s->pal][bank] + row,
                      &line);
            blank = c->clock.pixels - width;
        } else {
            output_line(s, r.leading + row, &line);
        }
        for (unsigned x = 0; x < width; x++) {
            s->out->y[at * width + x] = line.y[blank + x];
        }
        for (unsigned x = 0; x < width / 2; x++) {
            s->out->cb[at * width / 2 + x] = line.cb[blank / 2 + x];
            s->out->cr[at * width / 2 + x] = line.cr[blank / 2 + x];
        }
    }
    if (bank) {
        sgi_video_sink_put_frame(s->sink, s->out);
    }
}

static void output_complete(MACEVideo *s)
{
    MACEVideoChannel *c = &s->channel[2];
    VideoLine line;
    uint32_t cause = 0;

    for (unsigned row = 0; row < c->dma.lines && !cause; row++) {
        cause = output_line(s, c->dma.y + row, &line);
    }
    c->reg[R_STATUS] |= cause ? cause : CAUSE_DMA_DONE;
    trace_sgi_mace_video_complete(2, c->next_field - 1, cause, c->dma.lines,
                                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    if (s->sink) {
        /* Before software can take the buffer back. */
        output_frame_field(s, (c->next_field - 1) & 1);
        s->field_sent = true;
    }
}

/* Line @y of the field in progress on the source @c selects. */
static uint32_t input_line(MACEVideo *s, MACEVideoChannel *c, unsigned y,
                           VideoLine *l)
{
    unsigned source = VIDEO_FIELD(c->reg[R_CONFIG], MACE_VIDEO_IN_CONFIG,
                                  SOURCE);

    if (source >= MACE_VIDEO_IN_CONFIG_SOURCE_LOOPBACK_E) {
        return output_line(s, y, l);
    }
    feed_line(s, source, c->next_field - 1, y, l);
    return 0;
}

/* Clipped line @row of the field, sized for the buffer's width. */
static uint32_t input_row(MACEVideo *s, MACEVideoChannel *c, unsigned row,
                          VideoLine *l)
{
    unsigned y = c->dma.y + row;
    uint32_t cause = 0;

    if (y < c->dma.black_end) {
        line_black(l);
    } else {
        cause = input_line(s, c, y, l);
    }
    if (!cause && (c->dma.filter || c->dma.xratio)) {
        resize_line(&c->dma, l, false);
    }
    return cause;
}

/* Buffer line @j of a vertically scaled field. */
static uint32_t scaled_row(MACEVideo *s, MACEVideoChannel *c, unsigned j,
                           VideoLine *l)
{
    const MACEVideoDMA *d = &c->dma;
    uint32_t sum[MACE_VIDEO_MAX_PIXELS * 2] = { 0 };
    unsigned total = 0, n = d->pixels;

    for (unsigned k = j * 256 / d->yratio; k < d->rows &&
         (2 * (int)k - 1) * (int)d->yratio < 512 * (int)(j + 1); k++) {
        unsigned w = block_weight(k, j, d->yratio);
        uint32_t cause;

        if (!w) {
            continue;
        }
        cause = input_row(s, c, k, l);
        if (cause) {
            return cause;
        }
        for (unsigned i = 0; i < n; i++) {
            sum[i] += w * l->y[d->x + i];
        }
        for (unsigned i = 0; i < n / 2; i++) {
            sum[n + i] += w * l->cb[d->x / 2 + i];
            sum[n + n / 2 + i] += w * l->cr[d->x / 2 + i];
        }
        total += w;
    }
    if (!total) {
        line_black(l);
        return 0;
    }
    for (unsigned i = 0; i < n; i++) {
        l->y[d->x + i] = (sum[i] + total / 2) / total;
    }
    for (unsigned i = 0; i < n / 2; i++) {
        l->cb[d->x / 2 + i] = (sum[n + i] + total / 2) / total;
        l->cr[d->x / 2 + i] = (sum[n + n / 2 + i] + total / 2) / total;
    }
    return 0;
}

/*
 * A field as a mipmap: level 0, then seven levels averaged in halves, packed
 * into the tiles after it where the MACE page's tables put them.
 */
static uint32_t input_mipmap(MACEVideo *s, MACEVideoChannel *c)
{
    const MACEVideoDMA *d = &c->dma;
    bool frame = d->stride != d->line_bytes;
    unsigned height = d->mip_lines;
    g_autofree uint8_t *rgb = g_malloc0(height * 512 * 3);
    unsigned a = (d->alpha >> 7) << 15;
    unsigned base = d->across * height / 128 << frame;
    unsigned field = d->offset / 512 & 1;
    unsigned row = 0, byte = 0;
    uint8_t data[2 * 512];
    uint32_t cause = 0;

    for (unsigned y = 0; y < height && !cause; y++) {
        uint8_t *p = rgb + 3 * 512 * y;
        VideoLine line;

        if (y < d->lines) {
            cause = d->yratio ? scaled_row(s, c, y, &line) :
                                input_row(s, c, y, &line);
            for (unsigned x = 0; x < MIN(d->pixels, 512) && !cause; x++) {
                unsigned pair = (d->x + x) / 2;
                unsigned next = x + 2 < d->pixels ? pair + 1 : pair;
                int u = line.cb[pair], v = line.cr[pair];

                if (x & 1) {
                    u = (u + line.cb[next]) >> 1;
                    v = (v + line.cr[next]) >> 1;
                }
                yuv_to_rgb(line.y[d->x + x], u, v, p + 3 * x, p + 3 * x + 1,
                           p + 3 * x + 2);
            }
        }
    }

    for (unsigned k = 0; k < 8 && !cause; k++) {
        unsigned w = 512 >> k, h = height >> k;

        /* In place: a level is never ahead of the one it is made from. */
        for (unsigned i = 0; k && i < w * h * 3; i++) {
            unsigned x = i / 3 % w, y = i / 3 / w;
            const uint8_t *q = rgb + 3 * (4 * w * y + 2 * x) + i % 3;

            rgb[i] = (q[0] + q[3] + q[6 * w] + q[6 * w + 3] + 2) / 4;
        }
        for (unsigned y = 0; y < h && !cause; y++) {
            for (unsigned x = 0; x < w; x++) {
                const uint8_t *p = rgb + 3 * (w * y + x);

                stw_be_p(data + 2 * x, a | (p[0] >> 3) << 10 |
                         (p[1] >> 3) << 5 | p[2] >> 3);
            }
            if (!k) {
                cause = video_line_dma(s, d, y, data, true);
            } else {
                /* Levels 4 to 6 use every 2nd, 4th and 8th row. */
                unsigned at = row + (y << MAX((int)k - 3, 0));

                at = frame ? 2 * at + field : at;
                cause = video_page_dma(s, d, base + at / 128,
                                       at % 128 * 512 + byte, data, 2 * w,
                                       true);
            }
        }
        /* Where the next level starts. */
        if (k >= 3) {
            row += 1 << (k - 3);
            byte += 2 * w;
        } else if (k) {
            row += h;
        }
    }
    return cause;
}

static void input_complete(MACEVideo *s, MACEVideoChannel *c)
{
    const MACEVideoDMA *d = &c->dma;
    uint8_t data[4 * MACE_VIDEO_MAX_PIXELS];
    uint32_t cause = 0;

    if (d->mip_lines) {
        cause = input_mipmap(s, c);
    }
    for (unsigned row = 0; !d->mip_lines && row < d->lines && !cause; row++) {
        VideoLine line;

        cause = d->yratio ? scaled_row(s, c, row, &line) :
                            input_row(s, c, row, &line);
        if (!cause) {
            wire_to_memory(d, &line, data);
            cause = video_line_dma(s, d, row, data, true);
        }
    }
    c->reg[R_STATUS] |= cause ? cause : CAUSE_DMA_DONE | d->causes;
    trace_sgi_mace_video_complete(c - s->channel, c->next_field - 1, cause,
                                  d->lines,
                                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
}

/* The buffer a queued descriptor asks for, or false if it cannot be moved. */
static bool input_geometry(MACEVideoChannel *c, unsigned bank,
                           MACEVideoDMA *d)
{
    uint64_t cfg = c->reg[R_CONFIG];
    uint64_t h = c->reg[bank ? R_MACE_VIDEO_IN_HCLIP_EVEN :
                               R_MACE_VIDEO_IN_HCLIP_ODD];
    uint64_t v = c->reg[bank ? R_MACE_VIDEO_IN_VCLIP_EVEN :
                               R_MACE_VIDEO_IN_VCLIP_ODD];
    unsigned hs = VIDEO_FIELD(h, MACE_VIDEO_IN_HCLIP_ODD, START);
    unsigned he = VIDEO_FIELD(h, MACE_VIDEO_IN_HCLIP_ODD, END);
    unsigned vs = VIDEO_FIELD(v, MACE_VIDEO_IN_VCLIP_ODD, START);
    unsigned ve = VIDEO_FIELD(v, MACE_VIDEO_IN_VCLIP_ODD, END);
    unsigned black = VIDEO_FIELD(v, MACE_VIDEO_IN_VCLIP_ODD, BLANK_END);
    unsigned format = VIDEO_FIELD(cfg, MACE_VIDEO_IN_CONFIG, PIXEL_FORMAT);
    unsigned bytes = format_bytes(format);
    unsigned mode = VIDEO_FIELD(cfg, MACE_VIDEO_IN_CONFIG, MEM_MODE);

    bool mipmap = mode >= MACE_VIDEO_IN_CONFIG_MEM_MODE_MIPMAP_512X128;

    if (!bytes ||
        (mipmap && format != MACE_VIDEO_IN_CONFIG_PIXEL_FORMAT_RGBA5551) ||
        (h >> 41) || (v >> 39) || he < hs || ve < vs ||
        (hs & 1) || !((he - hs) & 1)) {
        return false;
    }
    d->format = format;
    d->x = hs + 2;
    d->y = vs;
    d->clip = he - hs + 1;
    d->rows = ve - vs + 1;
    d->black_end = black;
    d->line_bytes = c->reg[R_MACE_VIDEO_IN_LINE_WIDTH] &
                    R_MACE_VIDEO_IN_LINE_WIDTH_BYTES_MASK;
    d->filter = VIDEO_FIELD(h, MACE_VIDEO_IN_HCLIP_ODD, FILTER_MODE);
    d->filtered = d->clip;
    if (d->filter) {
        /* The spec has the count both as the pixels out and one less. */
        d->filtered = (VIDEO_FIELD(h, MACE_VIDEO_IN_HCLIP_ODD,
                                   FILT_COUNT) + 1) & ~1u;
    }
    d->pixels = d->filtered;
    if (VIDEO_FIELD(h, MACE_VIDEO_IN_HCLIP_ODD, SCALE_ON)) {
        d->xratio = VIDEO_FIELD(h, MACE_VIDEO_IN_HCLIP_ODD, SCALE_RATIO);
        if (!d->xratio) {
            return false;
        }
        /* The pairs IRIX's library counts on the scaler to deliver. */
        d->pixels = 2 * ((int)(d->xratio * ((int)d->filtered / 2 - 2) +
                               d->xratio / 2) / 256 + 1);
    }
    d->lines = d->rows;
    if (VIDEO_FIELD(v, MACE_VIDEO_IN_VCLIP_ODD, SCALE_ON)) {
        d->yratio = VIDEO_FIELD(v, MACE_VIDEO_IN_VCLIP_ODD, SCALE_RATIO);
        if (!d->yratio) {
            return false;
        }
        /* The part's line count for this ratio; never negative. */
        d->lines = (((int)d->rows - 2) * (int)d->yratio + d->yratio / 2 +
                    256) / 256;
    }
    d->stride = d->line_bytes <<
                !!(cfg & R_MACE_VIDEO_IN_CONFIG_INTERLEAVED_MASK);
    d->across = mode == MACE_VIDEO_IN_CONFIG_MEM_MODE_TILED ?
                DIV_ROUND_UP(d->line_bytes, 512) : 0;
    if (mipmap) {
        /* Level 0 is 512 pixels wide, two tiles. */
        d->mip_lines = mode == MACE_VIDEO_IN_CONFIG_MEM_MODE_MIPMAP_512X256 ?
                       256 : 128;
        d->line_bytes = 1024;
        d->stride = 1024 << !!(cfg & R_MACE_VIDEO_IN_CONFIG_INTERLEAVED_MASK);
        d->across = 2;
    }
    d->alpha = c->reg[bank ? R_MACE_VIDEO_IN_ALPHA_EVEN :
                             R_MACE_VIDEO_IN_ALPHA_ODD];
    if (mipmap) {
        d->transfer = d->line_bytes;
    } else if (d->across) {
        d->transfer = MIN(d->line_bytes, d->pixels * bytes);
    } else {
        /*
         * A linear line is not cut to the width, which is added after it
         * when interleaved and unused otherwise.
         */
        d->transfer = d->pixels * bytes;
        d->stride = d->transfer + d->stride - d->line_bytes;
    }
    return d->pixels && d->filtered && d->line_bytes &&
           d->filtered <= MACE_VIDEO_MAX_PIXELS - d->x &&
           d->pixels <= MACE_VIDEO_MAX_PIXELS - d->x;
}

static bool output_geometry(MACEVideoChannel *c, unsigned bank,
                            MACEVideoDMA *d, VideoRaster *r)
{
    uint64_t cfg = c->reg[R_CONFIG];
    uint64_t h = c->reg[bank ? R_MACE_VIDEO_OUT_HPAD_EVEN :
                               R_MACE_VIDEO_OUT_HPAD_ODD];
    uint64_t size = c->reg[R_MACE_VIDEO_OUT_FIELD_SIZE];
    unsigned format = VIDEO_FIELD(cfg, MACE_VIDEO_OUT_CONFIG, PIXEL_FORMAT);
    unsigned bytes = format_bytes(format);

    if (!bytes || !output_raster(c, bank, r) ||
        !(size & R_MACE_VIDEO_OUT_FIELD_SIZE_BYTES_MASK)) {
        return false;
    }
    d->format = format;
    d->clamping = VIDEO_FIELD(cfg, MACE_VIDEO_OUT_CONFIG, CLAMPING);
    d->line_bytes = size & R_MACE_VIDEO_OUT_FIELD_SIZE_BYTES_MASK;
    d->lines = VIDEO_FIELD(size, MACE_VIDEO_OUT_FIELD_SIZE, LINES);
    d->stride = d->line_bytes <<
                !!(cfg & R_MACE_VIDEO_OUT_CONFIG_INTERLEAVED_MASK);
    d->across = VIDEO_FIELD(cfg, MACE_VIDEO_OUT_CONFIG, MEM_MODE) ==
                MACE_VIDEO_OUT_CONFIG_MEM_MODE_TILED ?
                DIV_ROUND_UP(d->line_bytes, 512) : 0;
    d->pixels = d->line_bytes / bytes;
    d->notch = cfg & R_MACE_VIDEO_OUT_CONFIG_NOTCH_FILTER_MASK;
    d->x = r->image_x;
    d->y = r->image_y;
    d->rows = d->lines;
    d->transfer = d->line_bytes;
    d->clip = d->filtered = d->pixels;
    d->filter = VIDEO_FIELD(h, MACE_VIDEO_OUT_HPAD_ODD, FILTER_MODE);
    if (d->filter) {
        /* As on input, a count of one less than even means the even one. */
        d->filtered = (VIDEO_FIELD(h, MACE_VIDEO_OUT_HPAD_ODD,
                                   FILTER_COUNT) + 1) & ~1u;
    }
    return d->pixels && !(d->pixels & 1) && d->filtered && d->lines &&
           d->pixels * bytes == d->line_bytes &&
           d->pixels <= MACE_VIDEO_MAX_PIXELS - d->x &&
           d->x + d->filtered <= r->pixels &&
           d->y + d->lines <= r->trailing;
}

/*
 * The descriptor and the field offset are double-buffered. Turning DMA on
 * copies a waiting one at once, and the register takes the next.
 */
static void video_take_descriptor(MACEVideo *s, MACEVideoChannel *c)
{
    uint64_t descriptor = c->reg[R_NEXT_DESC];
    MACEVideoDMA d = { 0 };
    VideoRaster r;
    bool ok;

    if ((c->next_desc & R_MACE_VIDEO_IN_NEXT_DESC_VALID_MASK) ||
        !(descriptor & R_MACE_VIDEO_IN_NEXT_DESC_VALID_MASK)) {
        return;
    }
    if (is_output(s, c)) {
        ok = output_geometry(c, descriptor & 1, &d, &r);
    } else {
        ok = input_geometry(c, (descriptor &
             R_MACE_VIDEO_IN_NEXT_DESC_FIELD_SELECT_MASK) ==
             MACE_VIDEO_IN_NEXT_DESC_FIELD_SELECT_EVEN, &d);
    }
    if (!ok) {
        return;
    }
    c->next_desc = descriptor;
    c->next_offset = c->reg[R_FLD_OFFSET];
    c->reg[R_NEXT_DESC] &=
        ~(uint64_t)R_MACE_VIDEO_IN_NEXT_DESC_VALID_MASK;
    trace_sgi_mace_video_queue(c - s->channel, descriptor, c->next_offset);
}

/* A taken descriptor that cannot be used after all goes back, if it fits. */
static void video_return_descriptor(MACEVideoChannel *c)
{
    if ((c->next_desc & R_MACE_VIDEO_IN_NEXT_DESC_VALID_MASK) &&
        !(c->reg[R_NEXT_DESC] & R_MACE_VIDEO_IN_NEXT_DESC_VALID_MASK)) {
        c->reg[R_NEXT_DESC] = c->next_desc;
        c->reg[R_FLD_OFFSET] = c->next_offset;
    }
    c->next_desc = 0;
    /* The two fields' clips differ, so it takes two to give up. */
    c->refusals = MIN(c->refusals + 1, 2);
}

/* Start of field: take the queued descriptor, if it is for this field. */
static void video_admit(MACEVideo *s, MACEVideoChannel *c, unsigned bank,
                        int64_t start)
{
    bool taken = c->next_desc & R_MACE_VIDEO_IN_NEXT_DESC_VALID_MASK;
    uint64_t descriptor = taken ? c->next_desc : c->reg[R_NEXT_DESC];
    unsigned select = descriptor & R_MACE_VIDEO_IN_NEXT_DESC_FIELD_SELECT_MASK;
    MACEVideoDMA d = { 0 };
    uint8_t table[64];
    uint32_t addr;
    uint32_t end_line;
    MemTxResult result;

    if (c->dma.active) {
        trace_sgi_mace_video_drop(c - s->channel, c->next_field - 1,
                                  "next field before the transfer");
    }
    c->dma.active = false;
    c->dma.loaded = false;
    if (!(c->reg[R_CONTROL] & 1) ||
        !(descriptor & R_MACE_VIDEO_IN_NEXT_DESC_VALID_MASK)) {
        return;
    }
    if (is_output(s, c)) {
        VideoRaster r;

        if ((descriptor & 1) != bank) {
            return;
        }
        if (!output_geometry(c, bank, &d, &r)) {
            goto unsupported;
        }
        end_line = d.y + d.rows;
    } else {
        if ((select == MACE_VIDEO_IN_NEXT_DESC_FIELD_SELECT_ODD && bank) ||
            (select == MACE_VIDEO_IN_NEXT_DESC_FIELD_SELECT_EVEN && !bank)) {
            return;
        }
        if (!input_geometry(c, bank, &d)) {
            goto unsupported;
        }
        if (d.x + d.clip > c->clock.pixels) {
            c->reg[R_STATUS] |= CAUSE_H_OVERFLOW;
            video_return_descriptor(c);
            return;
        }
        if (d.y + d.rows > c->clock.lines[bank]) {
            d.causes = CAUSE_V_OVERFLOW;
            d.rows = c->clock.lines[bank] > d.y ?
                     c->clock.lines[bank] - d.y : 0;
            d.lines = d.yratio ? d.rows * d.yratio / 256 : d.rows;
        }
        end_line = d.y + d.rows;
    }
    if (taken) {
        c->next_desc = 0;
    } else {
        c->reg[R_NEXT_DESC] &=
            ~(uint64_t)R_MACE_VIDEO_IN_NEXT_DESC_VALID_MASK;
    }
    addr = descriptor & R_MACE_VIDEO_IN_NEXT_DESC_TABLE_ADDRESS_MASK;
    if (addr < 0x40000000 && *s->legacy_dma) {
        addr += 0x40000000;
    }
    result = dma_memory_read(s->as, addr, table, sizeof(table),
                             MEMTXATTRS_UNSPECIFIED);
    if (result != MEMTX_OK) {
        sgi_crime_mace_dma_result(result, video_mace_id(s, &c->dma));
        c->reg[R_STATUS] |= CAUSE_MEMORY;
        return;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(d.page); i++) {
        d.page[i] = lduw_be_p(table + 2 * i);
    }
    for (unsigned i = 0; i < MACE_VIDEO_IN_DMA_DESC_COUNT; i++) {
        c->reg[R_DMA_DESC + i] = ldq_be_p(table + 8 * i);
    }
    d.offset = taken ? c->next_offset : c->reg[R_FLD_OFFSET];
    /* Once for a descriptor that is taken, not for each refusal. */
    if (d.across && d.offset % 512) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-mace-video: tiled field offset "
                      "0x%x is not 512-byte aligned\n", d.offset);
    }
    if (d.line_bytes != d.pixels * format_bytes(d.format)) {
        qemu_log_mask(LOG_UNIMP, "sgi-mace-video: line width %u for %u "
                      "pixels\n", d.line_bytes, d.pixels);
    }
    if (!is_output(s, c) &&
        d.format == MACE_VIDEO_IN_CONFIG_PIXEL_FORMAT_RGBA5551 &&
        (c->reg[R_CONFIG] & R_MACE_VIDEO_IN_CONFIG_DITHER_MASK)) {
        qemu_log_mask(LOG_UNIMP, "sgi-mace-video: capture dither is not "
                      "modelled\n");
    }
    d.done = start + muldiv64((uint64_t)end_line * c->clock.pixels, 2000, 27);
    d.active = true;
    d.loaded = true;
    c->dma = d;
    trace_sgi_mace_video_admit(c - s->channel, c->next_field - 1, descriptor,
                               d.page[0], d.offset, d.done);
    return;

unsupported:
    video_return_descriptor(c);
    if (!c->refused) {
        c->refused = true;
        qemu_log_mask(LOG_UNIMP,
                      "sgi-mace-video: unsupported %s field buffer\n",
                      is_output(s, c) ? "output" : "input");
    }
}

static void video_stop(MACEVideoChannel *c);
static void video_update_inputs(MACEVideo *s, int64_t now);

/* The registers ask for a raster the output is not running yet. */
static bool raster_pending(const MACEVideo *s)
{
    const MACEVideoChannel *c = &s->channel[2];

    VideoRaster odd, even;

    return c->clock.on && output_raster(c, 0, &odd) &&
           output_raster(c, 1, &even) && odd.pixels == even.pixels &&
           (odd.pixels != c->clock.pixels || odd.lines != c->clock.lines[0] ||
            even.lines != c->clock.lines[1]);
}

/*
 * Take the padding for the field starting at @start: a new raster keeps the
 * field count and begins here. False if it lost the genlock source.
 */
static bool output_latch(MACEVideo *s, unsigned bank, int64_t start)
{
    MACEVideoChannel *c = &s->channel[2];
    MACEVideoClock k = c->clock;
    VideoRaster r, other;

    c->hpad = hpad_reg(c, bank);
    c->vpad = vpad_reg(c, bank);
    if (!raster_decode(c->hpad, c->vpad, &r) ||
        !output_raster(c, !bank, &other)) {
        return true;
    }
    if (other.pixels != r.pixels) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-mace-video: odd and even line widths differ\n");
        return true;
    }
    k.pixels = r.pixels;
    k.lines[bank] = r.lines;
    k.lines[!bank] = other.lines;
    if (k.pixels == c->clock.pixels && k.lines[0] == c->clock.lines[0] &&
        k.lines[1] == c->clock.lines[1]) {
        return true;
    }
    if (VIDEO_FIELD(c->reg[R_CONFIG], MACE_VIDEO_OUT_CONFIG, GENLOCK_SOURCE)) {
        MACEVideoClock ref = feed_clock(s);

        if (k.pixels != ref.pixels || k.lines[0] != ref.lines[0] ||
            k.lines[1] != ref.lines[1]) {
            c->reg[R_STATUS] |= CAUSE_LOST_SYNC;
            video_stop(c);
            video_update_inputs(s, start);
            return false;
        }
    }
    k.origin = 0;
    k.origin = start - field_start(&k, c->next_field);
    c->clock = k;
    if (field_recordable(&k) == false && s->sink) {
        qemu_log_mask(LOG_UNIMP, "sgi-mace-video: this raster is too small "
                      "to record\n");
    }
    for (unsigned i = 0; i < 2; i++) {
        MACEVideoChannel *in = &s->channel[i];

        if (in->clock.on && VIDEO_FIELD(in->reg[R_CONFIG],
            MACE_VIDEO_IN_CONFIG, SOURCE) >=
            MACE_VIDEO_IN_CONFIG_SOURCE_LOOPBACK_E) {
            in->clock = k;
            in->refusals = 0;
        }
    }
    return true;
}

static void video_start_of_field(MACEVideo *s, MACEVideoChannel *c)
{
    int64_t start = field_start(&c->clock, c->next_field);
    unsigned bank = c->next_field & 1;

    if (is_output(s, c)) {
        if (c->open && s->sink && !s->field_sent) {
            output_frame_field(s, !bank);
        }
        s->field_sent = false;
        if (!output_latch(s, bank, start)) {
            return;
        }
    }
    /*
     * The count ends odd or even as the field now starting.  It counts across
     * a channel reset too: the signal has not gone.
     */
    c->msc += ((c->msc + 1) & 1) == bank ? 1 : 2;
    c->open = true;
    c->next_field++;
    c->ust = s->get_ust(s->opaque, start);
    c->reg[R_STATUS] |= CAUSE_VSYNC;
    video_admit(s, c, bank, start);
}

/* A descriptor both fields refused waits for a write, not for the timer. */
static bool video_queued(const MACEVideoChannel *c)
{
    return (c->reg[R_CONTROL] & 1) && c->refusals < 2 &&
           ((c->reg[R_NEXT_DESC] | c->next_desc) &
            R_MACE_VIDEO_IN_NEXT_DESC_VALID_MASK);
}

/* When the channel next does something, or INT64_MAX. */
static int64_t video_next(const MACEVideoChannel *c)
{
    if (!c->clock.on) {
        return INT64_MAX;
    }
    return c->dma.active ? c->dma.done :
                           field_start(&c->clock, c->next_field);
}

void mace_video_irq(MACEVideo *s)
{
    unsigned levels = 0;

    for (unsigned i = 0; i < MACE_VIDEO_CHANNELS; i++) {
        const MACEVideoChannel *c = &s->channel[i];

        levels |= !!(c->reg[R_CONTROL] & c->reg[R_STATUS] &
                     (i < 2 ? INPUT_CAUSES : OUTPUT_CAUSES)) << i;
    }
    trace_sgi_mace_video_irq(levels);
    s->update_irq(s->opaque, levels);
}

/*
 * The timer runs only while a field can be seen to do something: a transfer,
 * or an enabled interrupt. Otherwise fields are counted when read.
 */
static void video_schedule(MACEVideo *s)
{
    int64_t next = INT64_MAX;

    for (unsigned i = 0; i < MACE_VIDEO_CHANNELS; i++) {
        const MACEVideoChannel *c = &s->channel[i];
        uint32_t causes = i < 2 ? INPUT_CAUSES : OUTPUT_CAUSES;

        if (c->dma.active || video_queued(c) ||
            (i == 2 && (video_recorded(s) || raster_pending(s))) ||
            (c->reg[R_CONTROL] & causes & ~c->reg[R_STATUS])) {
            next = MIN(next, video_next(c));
        }
    }
    if (next == INT64_MAX) {
        timer_del(s->timer);
    } else {
        timer_mod_ns(s->timer, next);
    }
}

/* Count, without visiting them, all but the last few fields due. */
static void video_skip(MACEVideoChannel *c, int64_t now)
{
    uint64_t due = field_from(&c->clock, now);

    if (due > c->next_field + 4) {
        uint64_t skip = due - c->next_field - 4;

        c->next_field += skip;
        c->msc += skip;
        c->open = true;
        if (!c->dma.active) {
            c->dma.loaded = false;
        }
    }
}

void mace_video_sync(MACEVideo *s)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    /* Count, without visiting them, the fields that had nothing to move. */
    for (unsigned i = 0; i < MACE_VIDEO_CHANNELS; i++) {
        MACEVideoChannel *c = &s->channel[i];

        if (!c->clock.on || c->dma.active || video_queued(c) ||
            (i == 2 && video_recorded(s)) || raster_pending(s)) {
            continue;
        }
        video_skip(c, now);
    }
    for (;;) {
        /* In time order; the output goes first, as loopback reads it. */
        MACEVideoChannel *c = &s->channel[2];

        for (unsigned i = 0; i < 2; i++) {
            if (video_next(&s->channel[i]) < video_next(c)) {
                c = &s->channel[i];
            }
        }
        if (video_next(c) > now) {
            break;
        }
        if (!c->dma.active) {
            video_start_of_field(s, c);
            continue;
        }
        c->dma.active = false;
        if (is_output(s, c)) {
            output_complete(s);
        } else {
            input_complete(s, c);
        }
    }
    mace_video_irq(s);
    video_schedule(s);
}

static void video_timer(void *opaque)
{
    mace_video_sync(opaque);
}

/* The raster the output's registers and genlock source ask for. */
static MACEVideoClock output_clock(MACEVideo *s, int64_t now)
{
    MACEVideoChannel *c = &s->channel[2];
    uint64_t cfg = c->reg[R_CONFIG];
    MACEVideoClock k = { 0 };
    VideoRaster odd, even;
    unsigned genlock;

    if (!(cfg & R_MACE_VIDEO_OUT_CONFIG_CHANNEL_ENABLE_MASK) ||
        !(cfg & R_MACE_VIDEO_OUT_CONFIG_GENLOCK_RESET_MASK)) {
        return k;
    }
    genlock = VIDEO_FIELD(cfg, MACE_VIDEO_OUT_CONFIG, GENLOCK_SOURCE);
    /* No source drives the external sync, so that reference never locks. */
    if (genlock == MACE_VIDEO_OUT_CONFIG_GENLOCK_SOURCE_EXTERNAL ||
        (genlock &&
         !port_signal(s, genlock -
                      MACE_VIDEO_OUT_CONFIG_GENLOCK_SOURCE_PORT_AB))) {
        return k;
    }
    if (c->clock.on) {
        /* New padding waits for a start of field. */
        k.pixels = c->clock.pixels;
        k.lines[0] = c->clock.lines[0];
        k.lines[1] = c->clock.lines[1];
    } else if (!output_raster(c, 0, &odd) || !output_raster(c, 1, &even) ||
               odd.pixels != even.pixels) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-mace-video: unsupported output raster\n");
        return k;
    } else {
        k.pixels = odd.pixels;
        k.lines[0] = odd.lines;
        k.lines[1] = even.lines;
        if (s->sink && !field_recordable(&k)) {
            qemu_log_mask(LOG_UNIMP, "sgi-mace-video: this raster is too "
                          "small to record\n");
        }
    }
    k.on = true;
    if (genlock) {
        MACEVideoClock ref = feed_clock(s);

        if (k.pixels != ref.pixels || k.lines[0] != ref.lines[0] ||
            k.lines[1] != ref.lines[1]) {
            qemu_log_mask(LOG_UNIMP, "sgi-mace-video: output raster does "
                          "not match the genlock source\n");
            k.on = false;
            return k;
        }
        /* 15 byte clocks from a D1 source, then the programmed delay. */
        k.origin = ref.origin + muldiv64(15 + c->reg[R_MACE_VIDEO_OUT_GEN_DLY],
                                         1000, 27);
        return k;
    }
    k.origin = c->clock.on && c->clock.pixels == k.pixels &&
               c->clock.lines[0] == k.lines[0] &&
               c->clock.lines[1] == k.lines[1] ? c->clock.origin : now;
    return k;
}

static bool loopback_clock(MACEVideo *s, unsigned source, MACEVideoClock *k)
{
    uint64_t cfg = s->channel[2].reg[R_CONFIG];
    unsigned port = source == MACE_VIDEO_IN_CONFIG_SOURCE_LOOPBACK_E ?
        VIDEO_FIELD(cfg, MACE_VIDEO_OUT_CONFIG, PORT_E_SOURCE) :
        VIDEO_FIELD(cfg, MACE_VIDEO_OUT_CONFIG, PORT_F_SOURCE);

    if (port != MACE_VIDEO_OUT_CONFIG_PORT_E_SOURCE_YUV) {
        return false;
    }
    *k = s->channel[2].clock;
    return true;
}

static MACEVideoClock input_clock(MACEVideo *s, unsigned channel)
{
    uint64_t cfg = s->channel[channel].reg[R_CONFIG];
    unsigned source = VIDEO_FIELD(cfg, MACE_VIDEO_IN_CONFIG, SOURCE);
    MACEVideoClock k = { 0 };

    if (!(cfg & R_MACE_VIDEO_IN_CONFIG_CHANNEL_RESET_MASK) ||
        !(cfg & R_MACE_VIDEO_IN_CONFIG_D1_RESET_MASK)) {
        return k;
    }
    if (source >= MACE_VIDEO_IN_CONFIG_SOURCE_LOOPBACK_E) {
        loopback_clock(s, source, &k);
    } else if (port_signal(s, source)) {
        k = feed_clock(s);
    }
    return k;
}

static void video_stop(MACEVideoChannel *c)
{
    c->clock.on = false;
    c->open = false;
    c->dma.active = false;
    c->dma.loaded = false;
}

static void video_set_clock(MACEVideoChannel *c, MACEVideoClock k,
                            bool enabled, int64_t now)
{
    if (k.on == c->clock.on && (!k.on || (k.origin == c->clock.origin &&
        k.pixels == c->clock.pixels && k.lines[0] == c->clock.lines[0] &&
        k.lines[1] == c->clock.lines[1]))) {
        return;
    }
    /* A signal that goes away under an enabled channel is lost sync. */
    if (c->clock.on && !k.on && enabled) {
        c->reg[R_STATUS] |= CAUSE_LOST_SYNC;
    }
    video_stop(c);
    c->clock = k;
    if (k.on) {
        c->next_field = field_from(&k, now);
    }
}

/* Follow a register write: which rasters run, and from when. */
static void video_update(MACEVideo *s)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    uint64_t out = s->channel[2].reg[R_CONFIG];

    video_set_clock(&s->channel[2], output_clock(s, now),
        (out & R_MACE_VIDEO_OUT_CONFIG_CHANNEL_ENABLE_MASK) &&
        (out & R_MACE_VIDEO_OUT_CONFIG_GENLOCK_RESET_MASK), now);
    video_update_inputs(s, now);
}

static void video_update_inputs(MACEVideo *s, int64_t now)
{
    for (unsigned i = 0; i < 2; i++) {
        uint64_t cfg = s->channel[i].reg[R_CONFIG];

        video_set_clock(&s->channel[i], input_clock(s, i),
            (cfg & R_MACE_VIDEO_IN_CONFIG_CHANNEL_RESET_MASK) &&
            (cfg & R_MACE_VIDEO_IN_CONFIG_D1_RESET_MASK), now);
    }
}

/* The bits software can set; the descriptor words take all 64. */
static uint64_t video_mask(unsigned channel, unsigned reg)
{
    static const uint64_t masks[2][12] = {
        { 0x3ff, 0, 0x1ffff, 0xffffffc7, 0xfff8, 0xff8,
          0x1ffffffffff, 0x7fffffffff, 0xff,
          0x1ffffffffff, 0x7fffffffff, 0xff },
        { 0x19f, 0, 0x3ffffff, 0xffffffc5, 0xfff8, 0x3ffff8,
          0x3ffffffffff, 0xffffffffff, 0x3ffffffffff,
          0xffffffffff, 0x7ff, 0x7fffff },
    };

    return reg < ARRAY_SIZE(masks[0]) ? masks[channel == 2][reg] : UINT64_MAX;
}

static bool video_register(unsigned channel, hwaddr addr, unsigned size)
{
    unsigned reg = addr / 8;

    if (size != 8 || (addr & 7) ||
        (reg > R_MACE_VIDEO_OUT_VHW_CFG &&
         (reg < R_DMA_DESC ||
          reg >= R_DMA_DESC + MACE_VIDEO_IN_DMA_DESC_COUNT)) ||
        (channel < 2 && reg > R_MACE_VIDEO_IN_ALPHA_EVEN &&
         reg < R_DMA_DESC)) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-mace-video: no register for channel %u access at "
                      "0x%" HWADDR_PRIx " size %u\n", channel, addr, size);
        return false;
    }
    return true;
}

static MemTxResult video_read(void *opaque, hwaddr addr, uint64_t *data,
                              unsigned size, MemTxAttrs attrs)
{
    MACEVideoPort *p = opaque;
    MACEVideo *s = p->video;
    MACEVideoChannel *c = &s->channel[p->channel];
    bool guest = sgi_crime_guest_access(attrs);
    uint64_t value;

    *data = 0;
    if (!video_register(p->channel, addr, size)) {
        return MEMTX_OK;
    }
    /* A debugger sees the stored state: no field runs and nothing clears. */
    if (guest) {
        mace_video_sync(s);
    }
    value = c->reg[addr / 8];
    if (p->channel == 2 && addr == A_MACE_VIDEO_OUT_VHW_CFG) {
        /* Revision 2.0 reports 1: hinv prints major version 1. */
        value |= 1ull << R_MACE_VIDEO_OUT_VHW_CFG_REVISION_SHIFT;
    }
    if (addr == A_MACE_VIDEO_IN_STATUS) {
        value |= c->dma.active ? R_MACE_VIDEO_IN_STATUS_DMA_ACTIVE_MASK : 0;
        value |= p->channel < 2 && c->clock.on ?
                 R_MACE_VIDEO_IN_STATUS_SYNC_PRESENT_MASK : 0;
        if (guest) {
            c->reg[R_STATUS] = 0;
            mace_video_irq(s);
            video_schedule(s);
        }
    }
    *data = value;
    return MEMTX_OK;
}

static void video_write(void *opaque, hwaddr addr, uint64_t value,
                        unsigned size)
{
    MACEVideoPort *p = opaque;
    MACEVideo *s = p->video;
    MACEVideoChannel *c = &s->channel[p->channel];
    unsigned reg = addr / 8;
    bool enabled;

    if (!video_register(p->channel, addr, size) || reg == R_STATUS) {
        return;
    }
    mace_video_sync(s);
    /* Any register, on any channel, may make a refused buffer usable. */
    for (unsigned i = 0; i < MACE_VIDEO_CHANNELS; i++) {
        s->channel[i].refusals = 0;
    }
    value &= video_mask(p->channel, reg);
    /* Past the two input ports' reset and select bits. */
    if (p->channel == 2 && reg == R_MACE_VIDEO_OUT_VHW_CFG &&
        ((c->reg[reg] ^ value) & ~0xfull)) {
        qemu_log_mask(LOG_UNIMP, "sgi-mace-video: the audio sync, GBE "
                      "framelock and output pin are not connected\n");
    }
    enabled = reg == R_CONTROL && !(c->reg[reg] & 1) && (value & 1);
    c->reg[reg] = value;
    if (reg == R_NEXT_DESC) {
        c->refused = false;
    }
    if (reg == R_CONTROL && !(value & 1)) {
        /* Stops the DMA engine and resets it. */
        if (c->dma.active) {
            trace_sgi_mace_video_drop(p->channel, c->next_field - 1,
                                      "control disabled");
        }
        c->dma.active = false;
        c->dma.loaded = false;
        c->next_desc = 0;
    }
    video_update(s);
    if (enabled) {
        video_take_descriptor(s, c);
    }
    mace_video_sync(s);
}

static const MemoryRegionOps video_ops = {
    .read_with_attrs = video_read,
    .write = video_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

MemTxResult mace_video_timestamp(MACEVideo *s, hwaddr offset, uint64_t *value,
                                 unsigned size, bool write, bool debug)
{
    MACEVideoChannel *c = &s->channel[offset / 8];

    if (!debug) {
        mace_video_sync(s);
    }
    /* MSC in the high word, UST in the low, as the drivers read them. */
    if (write) {
        if (size == 8) {
            c->msc = *value >> 32;
            c->ust = *value;
        } else if (offset & 4) {
            c->ust = *value;
        } else {
            c->msc = *value;
        }
    } else if (size == 8) {
        *value = (uint64_t)c->msc << 32 | c->ust;
    } else {
        *value = offset & 4 ? c->ust : c->msc;
    }
    return MEMTX_OK;
}

void mace_video_init(MACEVideo *s, Object *owner, AddressSpace *as,
                     uint32_t (*get_ust)(void *, int64_t),
                     void (*update_irq)(void *, unsigned), void *opaque)
{
    static const char *const names[] = {
        "sgi-mace-video-in1", "sgi-mace-video-in2", "sgi-mace-video-out",
    };

    s->as = as;
    s->get_ust = get_ust;
    s->update_irq = update_irq;
    s->opaque = opaque;
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, video_timer, s);
    for (unsigned i = 0; i < MACE_VIDEO_CHANNELS; i++) {
        s->port[i].video = s;
        s->port[i].channel = i;
        memory_region_init_io(&s->port[i].mmio, owner, &video_ops,
                              &s->port[i], names[i], 0x80000);
    }
}

static void video_find_sink(MACEVideo *s)
{
    Object *sink = object_resolve_path(s->sink_id, NULL);

    if (!sink || !object_dynamic_cast(sink, TYPE_SGI_VIDEO_SINK)) {
        error_report("sgi-mace: video-sink '%s' is not a video sink",
                     s->sink_id);
        return;
    }
    s->sink = sink;
    object_ref(sink);
}

static void video_machine_ready(Notifier *n, void *data)
{
    MACEVideo *s = container_of(n, MACEVideo, ready);

    video_find_sink(s);
    video_schedule(s);
}

bool mace_video_realize(MACEVideo *s, Error **errp)
{
    if (s->standard && strcmp(s->standard, "ntsc") &&
        strcmp(s->standard, "pal")) {
        error_setg(errp, "sgi-mace video-standard is ntsc or pal, not '%s'",
                   s->standard);
        return false;
    }
    s->pal = s->standard && !strcmp(s->standard, "pal");
    for (unsigned i = 0; i < 2; i++) {
        MACEVideoFeed *f = &s->feed[i];

        if (!f->path || !f->path[0]) {
            continue;
        }
        f->source = sgi_video_source_new(
            strcmp(f->path, "pattern") ? f->path : NULL, errp);
        if (!f->source) {
            return false;
        }
    }
    if (s->sink_id && s->sink_id[0]) {
        if (phase_check(PHASE_MACHINE_READY)) {
            video_find_sink(s);
        } else {
            s->ready.notify = video_machine_ready;
            s->waiting = true;
            qemu_add_machine_init_done_notifier(&s->ready);
        }
    }
    return true;
}

void mace_video_cleanup(MACEVideo *s)
{
    if (s->waiting) {
        qemu_remove_machine_init_done_notifier(&s->ready);
        s->waiting = false;
    }
    for (unsigned i = 0; i < 2; i++) {
        sgi_video_source_free(s->feed[i].source);
        s->feed[i].source = NULL;
        g_free(s->feed[i].pixels);
        s->feed[i].pixels = NULL;
    }
    if (s->sink) {
        object_unref(s->sink);
        s->sink = NULL;
    }
    sgi_video_frame_free(s->out);
    s->out = NULL;
    if (s->timer) {
        timer_free(s->timer);
        s->timer = NULL;
    }
}

void mace_video_reset(MACEVideo *s)
{
    timer_del(s->timer);
    memset(s->channel, 0, sizeof(s->channel));
    s->epoch = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    s->field_sent = false;
    mace_video_irq(s);
}

int mace_video_post_load(MACEVideo *s)
{
    for (unsigned i = 0; i < MACE_VIDEO_CHANNELS; i++) {
        const MACEVideoChannel *c = &s->channel[i];
        const MACEVideoClock *k = &c->clock;
        const MACEVideoDMA *d = &c->dma;

        if (k->on && (!k->pixels || k->pixels > MACE_VIDEO_MAX_PIXELS ||
                      !k->lines[0] || !k->lines[1])) {
            return -EINVAL;
        }
        if ((d->active || d->loaded) &&
            (d->format > 7 || !format_bytes(d->format) ||
             (d->across && d->transfer > d->line_bytes) ||
             /* A mipmap line is its own width, not the capture's. */
             (!d->mip_lines &&
              d->transfer > d->pixels * format_bytes(d->format)) ||
             d->line_bytes > 4088 ||
             (d->across && (!d->line_bytes || d->across > 8)) ||
            (d->mip_lines && ((d->mip_lines != 128 && d->mip_lines != 256) ||
                              d->line_bytes != 1024 || d->across != 2 ||
                              d->transfer != 1024)) ||
             ((d->filter || d->xratio) &&
              (d->clip < 2 || d->filtered < 2 || d->pixels < 2 ||
               (d->clip & 1) || (d->filtered & 1))) ||
             d->x > MACE_VIDEO_MAX_PIXELS ||
             d->pixels > MACE_VIDEO_MAX_PIXELS - d->x || (d->x & 1) ||
             (d->pixels & 1) || d->lines > 1024 || d->rows > 1024 ||
             d->clip > MACE_VIDEO_MAX_PIXELS - d->x ||
             d->filtered > MACE_VIDEO_MAX_PIXELS - d->x ||
             d->filter > 3 || d->xratio > 255 || d->yratio > 255)) {
            return -EINVAL;
        }
    }
    /* A source the stream had and this emulator lacks is lost sync. */
    video_update(s);
    /*
     * A refused channel saves an old field count, and the retry count is not
     * saved: skip before the queued buffer has every field visited.
     */
    for (unsigned i = 0; i < MACE_VIDEO_CHANNELS; i++) {
        if (s->channel[i].clock.on) {
            video_skip(&s->channel[i], qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
        }
    }
    mace_video_irq(s);
    video_schedule(s);
    return 0;
}

static const VMStateDescription vmstate_video_clock = {
    .name = "sgi-mace-video/clock",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_INT64(origin, MACEVideoClock),
        VMSTATE_UINT32(pixels, MACEVideoClock),
        VMSTATE_UINT32_ARRAY(lines, MACEVideoClock, 2),
        VMSTATE_BOOL(on, MACEVideoClock),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_video_dma = {
    .name = "sgi-mace-video/dma",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_INT64(done, MACEVideoDMA),
        VMSTATE_UINT16_ARRAY(page, MACEVideoDMA, 32),
        VMSTATE_UINT32(offset, MACEVideoDMA),
        VMSTATE_UINT32(line_bytes, MACEVideoDMA),
        VMSTATE_UINT32(transfer, MACEVideoDMA),
        VMSTATE_UINT32(stride, MACEVideoDMA),
        VMSTATE_UINT32(across, MACEVideoDMA),
        VMSTATE_UINT32(mip_lines, MACEVideoDMA),
        VMSTATE_UINT32(x, MACEVideoDMA),
        VMSTATE_UINT32(y, MACEVideoDMA),
        VMSTATE_UINT32(pixels, MACEVideoDMA),
        VMSTATE_UINT32(lines, MACEVideoDMA),
        VMSTATE_UINT32(clip, MACEVideoDMA),
        VMSTATE_UINT32(filtered, MACEVideoDMA),
        VMSTATE_UINT32(rows, MACEVideoDMA),
        VMSTATE_UINT32(filter, MACEVideoDMA),
        VMSTATE_UINT32(xratio, MACEVideoDMA),
        VMSTATE_UINT32(yratio, MACEVideoDMA),
        VMSTATE_UINT32(black_end, MACEVideoDMA),
        VMSTATE_UINT32(format, MACEVideoDMA),
        VMSTATE_UINT32(causes, MACEVideoDMA),
        VMSTATE_UINT8(alpha, MACEVideoDMA),
        VMSTATE_UINT8(clamping, MACEVideoDMA),
        VMSTATE_BOOL(notch, MACEVideoDMA),
        VMSTATE_BOOL(active, MACEVideoDMA),
        VMSTATE_BOOL(loaded, MACEVideoDMA),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_video_channel = {
    .name = "sgi-mace-video/channel",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64_ARRAY(reg, MACEVideoChannel, MACE_VIDEO_REGS),
        VMSTATE_STRUCT(clock, MACEVideoChannel, 0, vmstate_video_clock,
                       MACEVideoClock),
        VMSTATE_STRUCT(dma, MACEVideoChannel, 0, vmstate_video_dma,
                       MACEVideoDMA),
        VMSTATE_UINT64(next_desc, MACEVideoChannel),
        VMSTATE_UINT64(next_offset, MACEVideoChannel),
        VMSTATE_UINT64(next_field, MACEVideoChannel),
        VMSTATE_UINT32(ust, MACEVideoChannel),
        VMSTATE_UINT32(msc, MACEVideoChannel),
        VMSTATE_BOOL(open, MACEVideoChannel),
        VMSTATE_UINT64(hpad, MACEVideoChannel),
        VMSTATE_UINT64(vpad, MACEVideoChannel),
        VMSTATE_END_OF_LIST()
    },
};

const VMStateDescription vmstate_mace_video = {
    .name = "sgi-mace-video",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_INT64(epoch, MACEVideo),
        VMSTATE_BOOL(field_sent, MACEVideo),
        VMSTATE_STRUCT_ARRAY(channel, MACEVideo, MACE_VIDEO_CHANNELS, 0,
                             vmstate_video_channel, MACEVideoChannel),
        VMSTATE_END_OF_LIST()
    },
};
