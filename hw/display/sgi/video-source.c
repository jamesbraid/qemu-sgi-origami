/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Video sources: the test pattern and Y4M files a board captures from.
 * See docs/system/mips/sgi/video-io.rst.
 */
#include "qemu/osdep.h"
#include "qapi/error.h"
#include "hw/display/sgi/video-port.h"
#include "hw/display/sgi/video-source.h"

#define BAR_COUNT 8
#define BOX_GREY  128

struct SGIVideoSource {
    GMappedFile *map;
    const uint8_t *data;
    unsigned width, height, chroma;     /* chroma: 420, 422 or 444 */
    size_t first, record;               /* first frame; bytes per FRAME */
    uint32_t frames;
};

/* White, yellow, cyan, green, magenta, red, blue, black; as B G R. */
static const uint8_t bars[BAR_COUNT][3] = {
    { 255, 255, 255 }, { 0, 255, 255 }, { 255, 255, 0 }, { 0, 255, 0 },
    { 255, 0, 255 }, { 0, 0, 255 }, { 255, 0, 0 }, { 0, 0, 0 },
};

/* Eight bars, and a grey box one bar wide that steps right each frame. */
static void pattern_bgr(uint32_t n, unsigned w, unsigned h, uint8_t *dst)
{
    unsigned side = MAX(w / BAR_COUNT, 1);
    unsigned x0 = ((uint64_t)n * side) % (w - side + 1);
    unsigned y0 = (h - MIN(side, h)) / 2;

    for (unsigned y = 0; y < h; y++) {
        for (unsigned x = 0; x < w; x++) {
            bool box = x >= x0 && x < x0 + side && y >= y0 && y < y0 + side;

            if (box) {
                memset(dst, BOX_GREY, 3);
            } else {
                memcpy(dst, bars[x * BAR_COUNT / w], 3);
            }
            dst += 3;
        }
    }
}

static size_t chroma_bytes(unsigned chroma, unsigned w, unsigned h)
{
    size_t cw = chroma == 444 ? w : (w + 1) / 2;
    size_t ch = chroma == 420 ? (h + 1) / 2 : h;

    return 2 * cw * ch;
}

static bool y4m_parse(SGIVideoSource *s, size_t len, Error **errp)
{
    const char *p = (const char *)s->data;
    const char *nl = len ? memchr(p, '\n', MIN(len, 1024)) : NULL;
    g_autofree char *line = nl ? g_strndup(p, nl - p) : NULL;
    g_auto(GStrv) tok = NULL;
    uint64_t width = 0, height = 0;

    if (!line || !g_str_has_prefix(line, "YUV4MPEG2")) {
        error_setg(errp, "not a Y4M file");
        return false;
    }
    s->chroma = 420;
    tok = g_strsplit(line, " ", -1);
    for (unsigned i = 1; tok[i]; i++) {
        const char *t = tok[i];

        if (t[0] == 'W') {
            width = g_ascii_strtoull(t + 1, NULL, 10);
        } else if (t[0] == 'H') {
            height = g_ascii_strtoull(t + 1, NULL, 10);
        } else if (t[0] == 'C') {
            /* Only the 8-bit spellings: C420p9 and deeper are 16-bit. */
            if (!strcmp(t + 1, "420") || !strcmp(t + 1, "420jpeg") ||
                !strcmp(t + 1, "420mpeg2") || !strcmp(t + 1, "420paldv")) {
                s->chroma = 420;
            } else if (!strcmp(t + 1, "422")) {
                s->chroma = 422;
            } else if (!strcmp(t + 1, "444")) {
                s->chroma = 444;
            } else {
                error_setg(errp, "unsupported Y4M colour space %s", t + 1);
                return false;
            }
        }
    }
    if (!width || !height || (width & 1) ||
        width > SGI_VIDEO_MAX_WIDTH || height > SGI_VIDEO_MAX_HEIGHT) {
        error_setg(errp, "Y4M raster %" PRIu64 "x%" PRIu64 " is not usable",
                   width, height);
        return false;
    }
    s->width = width;
    s->height = height;
    s->first = nl - p + 1;
    s->record = 6 + (size_t)s->width * s->height +
                chroma_bytes(s->chroma, s->width, s->height);
    s->frames = (len - s->first) / s->record;
    if (!s->frames) {
        error_setg(errp, "Y4M file holds no whole frame");
        return false;
    }
    return true;
}

SGIVideoSource *sgi_video_source_new(const char *y4m_path, Error **errp)
{
    SGIVideoSource *s = g_new0(SGIVideoSource, 1);
    g_autoptr(GError) err = NULL;

    if (!y4m_path) {
        return s;
    }
    s->map = g_mapped_file_new(y4m_path, false, &err);
    if (!s->map) {
        error_setg(errp, "cannot read %s: %s", y4m_path, err->message);
    } else {
        s->data = (const uint8_t *)g_mapped_file_get_contents(s->map);
        if (y4m_parse(s, g_mapped_file_get_length(s->map), errp)) {
            return s;
        }
    }
    sgi_video_source_free(s);
    return NULL;
}

void sgi_video_source_free(SGIVideoSource *s)
{
    if (s) {
        if (s->map) {
            g_mapped_file_unref(s->map);
        }
        g_free(s);
    }
}

static bool file_bgr(SGIVideoSource *s, uint32_t n, unsigned w, unsigned h,
                     uint8_t *dst)
{
    const uint8_t *rec = s->data + s->first + (size_t)(n % s->frames) *
                         s->record;
    const uint8_t *yp = rec + 6;
    const uint8_t *cb = yp + (size_t)s->width * s->height;
    size_t cw = s->chroma == 444 ? s->width : s->width / 2;
    size_t ch = s->chroma == 420 ? (s->height + 1) / 2 : s->height;
    g_autofree uint32_t *row = g_new(uint32_t, s->width);
    SGIVideoFormat fmt = {
        .width = s->width, .height = 1, .rate_num = 30000, .rate_den = 1001,
        .fields = SGI_VIDEO_PROGRESSIVE, .depth = 8,
    };
    SGIVideoFrame *f;

    if (memcmp(rec, "FRAME\n", 6)) {
        return false;
    }
    /* One line at a time, with its chroma brought to 4:2:2. */
    f = sgi_video_frame_new(&fmt);
    for (unsigned y = 0; y < h; y++) {
        unsigned sy = (uint64_t)y * s->height / h;
        size_t cy = s->chroma == 420 ? sy / 2 : sy;

        for (unsigned x = 0; x < s->width; x++) {
            f->y[x] = yp[(size_t)sy * s->width + x];
        }
        for (unsigned x = 0; x < s->width / 2; x++) {
            size_t c = s->chroma == 444 ? 2 * x : x;

            f->cb[x] = cb[cy * cw + c];
            f->cr[x] = cb[cw * ch + cy * cw + c];
        }
        sgi_video_row_rgb(f, 0, row);
        for (unsigned x = 0; x < w; x++) {
            uint32_t px = row[(uint64_t)x * s->width / w];

            *dst++ = px;
            *dst++ = px >> 8;
            *dst++ = px >> 16;
        }
    }
    sgi_video_frame_free(f);
    return true;
}

bool sgi_video_source_has_yuv(const SGIVideoSource *s)
{
    return s->map != NULL;
}

bool sgi_video_source_yuv(SGIVideoSource *s, uint32_t n, unsigned w,
                          unsigned h, uint8_t *y, uint8_t *cb, uint8_t *cr)
{
    const uint8_t *rec = s->data + s->first + (size_t)(n % s->frames) *
                         s->record;
    const uint8_t *yp = rec + 6;
    const uint8_t *cbp = yp + (size_t)s->width * s->height;
    size_t cw = s->chroma == 444 ? s->width : s->width / 2;
    size_t ch = s->chroma == 420 ? (s->height + 1) / 2 : s->height;

    if (memcmp(rec, "FRAME\n", 6)) {
        return false;
    }
    for (unsigned row = 0; row < h; row++) {
        unsigned sy = (uint64_t)row * s->height / h;
        size_t cy = (s->chroma == 420 ? sy / 2 : sy) * cw;

        for (unsigned x = 0; x < w; x++) {
            *y++ = yp[(size_t)sy * s->width + (uint64_t)x * s->width / w];
        }
        for (unsigned x = 0; x < w; x += 2) {
            unsigned sx = (uint64_t)x * s->width / w;
            size_t c = cy + (s->chroma == 444 ? sx : sx / 2);

            *cb++ = cbp[c];
            *cr++ = cbp[cw * ch + c];
        }
    }
    return true;
}

bool sgi_video_source_bgr(SGIVideoSource *s, uint32_t n, unsigned w,
                          unsigned h, uint8_t *dst)
{
    if (!w || !h) {
        return false;
    }
    if (!s->map) {
        pattern_bgr(n, w, h, dst);
        return true;
    }
    return file_bgr(s, n, w, h, dst);
}
