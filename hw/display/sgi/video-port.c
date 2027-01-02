/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI video frames. See the header for the layout.
 */
#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/bswap.h"
#include "hw/display/sgi/video-port.h"

bool sgi_video_format_valid(const SGIVideoFormat *fmt)
{
    return fmt->width && fmt->height && !(fmt->width & 1) &&
           fmt->width <= SGI_VIDEO_MAX_WIDTH &&
           fmt->height <= SGI_VIDEO_MAX_HEIGHT &&
           fmt->rate_num && fmt->rate_den &&
           (fmt->depth == 8 || fmt->depth == 10) &&
           fmt->fields <= SGI_VIDEO_BFF;
}

static void frame_planes(SGIVideoFrame *f)
{
    const SGIVideoFormat *fmt = &f->fmt;
    size_t luma = (size_t)fmt->width * fmt->height;
    uint16_t black = 16 << (fmt->depth - 8), grey = 128 << (fmt->depth - 8);

    f->y = g_new(uint16_t, luma * 2);
    f->cb = f->y + luma;
    f->cr = f->cb + luma / 2;
    for (size_t i = 0; i < luma; i++) {
        f->y[i] = black;
    }
    for (size_t i = 0; i < luma / 2; i++) {
        f->cb[i] = f->cr[i] = grey;
    }
}

SGIVideoFrame *sgi_video_frame_new(const SGIVideoFormat *fmt)
{
    SGIVideoFrame *f = g_new0(SGIVideoFrame, 1);

    f->fmt = *fmt;
    frame_planes(f);
    return f;
}

SGIVideoFrame *sgi_video_frame_new_packed(const SGIVideoFormat *fmt,
                                          SGIVideoPacking p, uint8_t *packed)
{
    SGIVideoFrame *f = g_new0(SGIVideoFrame, 1);

    f->fmt = *fmt;
    f->packed = packed;
    f->packed_as = p;
    return f;
}

void sgi_video_frame_unpack(SGIVideoFrame *f)
{
    size_t row;

    if (f->y) {
        return;
    }
    row = sgi_video_packed_row_bytes(f->packed_as, f->fmt.width);
    frame_planes(f);
    for (unsigned y = 0; y < f->fmt.height; y++) {
        sgi_video_unpack_row(f->packed_as, f->packed + y * row, f, y);
    }
}

SGIVideoFrame *sgi_video_frame_dup(const SGIVideoFrame *f)
{
    SGIVideoFrame *d;

    if (!f->y) {
        size_t row = sgi_video_packed_row_bytes(f->packed_as, f->fmt.width);

        return sgi_video_frame_new_packed(&f->fmt, f->packed_as,
                                          g_memdup2(f->packed,
                                                    row * f->fmt.height));
    }
    d = sgi_video_frame_new(&f->fmt);
    memcpy(d->y, f->y, (size_t)f->fmt.width * f->fmt.height * 2 *
                       sizeof(uint16_t));
    return d;
}

void sgi_video_frame_free(SGIVideoFrame *f)
{
    if (f) {
        g_free(f->y);
        g_free(f->packed);
        g_free(f);
    }
}

size_t sgi_video_frame_bytes(const SGIVideoFormat *fmt)
{
    return (size_t)fmt->width * fmt->height * 2 * (fmt->depth > 8 ? 2 : 1);
}

static uint8_t clamp8(int v)
{
    return v < 0 ? 0 : v > 255 ? 255 : v;
}

uint32_t sgi_video_yuv_rgb(int y, int cb, int cr, bool hd)
{
    /* Integer BT.601 and BT.709 limited-range matrices, 8 fractional bits. */
    int rv = hd ? 459 : 409, gu = hd ? 55 : 100, gv = hd ? 136 : 208;
    int bu = hd ? 541 : 516;
    int l = 298 * (y - 16), u = cb - 128, v = cr - 128;

    return (clamp8((l + rv * v + 128) >> 8) << 16) |
           (clamp8((l - gu * u - gv * v + 128) >> 8) << 8) |
           clamp8((l + bu * u + 128) >> 8);
}

static bool packing_is_rgb(SGIVideoPacking p)
{
    return p == SGI_PACK_444_8 || p == SGI_PACK_444_10;
}

/* RGB of pixel x of a row, full range, at the packing's depth. */
static void rgb_load(SGIVideoPacking p, const uint8_t *src, unsigned x,
                     int c[3])
{
    if (p == SGI_PACK_444_10) {
        /* Like GL_RGBA GL_UNSIGNED_INT_10_10_10_2: R high, alpha low. */
        uint32_t w = ldl_be_p(src + 4 * x);

        c[0] = w >> 22;
        c[1] = (w >> 12) & 0x3ff;
        c[2] = (w >> 2) & 0x3ff;
        return;
    }
    for (int k = 0; k < 3; k++) {
        c[k] = src[3 * x + k];
    }
}

static void packed_row_rgb(const SGIVideoFrame *f, unsigned y, uint32_t *dst)
{
    const uint8_t *src = f->packed +
        y * sgi_video_packed_row_bytes(f->packed_as, f->fmt.width);
    unsigned shift = f->fmt.depth - 8;

    for (unsigned x = 0; x < f->fmt.width; x++) {
        int c[3];

        rgb_load(f->packed_as, src, x, c);
        dst[x] = c[0] >> shift << 16 | c[1] >> shift << 8 | c[2] >> shift;
    }
}

void sgi_video_row_rgb(SGIVideoFrame *f, unsigned y, uint32_t *dst)
{
    unsigned shift = f->fmt.depth - 8;
    bool hd = f->fmt.width > 720;

    if (!f->y && packing_is_rgb(f->packed_as)) {
        packed_row_rgb(f, y, dst);
        return;
    }
    sgi_video_frame_unpack(f);
    for (unsigned x = 0; x < f->fmt.width; x++) {
        size_t c = (size_t)y * (f->fmt.width / 2) + x / 2;

        dst[x] = sgi_video_yuv_rgb(f->y[(size_t)y * f->fmt.width + x] >> shift,
                                   f->cb[c] >> shift, f->cr[c] >> shift, hd);
    }
}

static const struct {
    const char *name;
    unsigned depth;
} packings[SGI_PACK_COUNT] = {
    [SGI_PACK_8] = { "8", 8 },
    [SGI_PACK_10] = { "10", 10 },
    [SGI_PACK_10IN16L] = { "10in16l", 10 },
    [SGI_PACK_10IN16R] = { "10in16r", 10 },
    [SGI_PACK_444_8] = { "444_8", 8 },
    [SGI_PACK_444_10] = { "444_10", 10 },
};

int sgi_video_packing_parse(const char *name)
{
    for (int i = 0; i < SGI_PACK_COUNT; i++) {
        if (!strcmp(packings[i].name, name)) {
            return i;
        }
    }
    return -1;
}

const char *sgi_video_packing_name(SGIVideoPacking p)
{
    return packings[p].name;
}

unsigned sgi_video_packing_depth(SGIVideoPacking p)
{
    return packings[p].depth;
}

size_t sgi_video_packed_row_bytes(SGIVideoPacking p, unsigned width)
{
    switch (p) {
    case SGI_PACK_8:
        return 2 * (size_t)width;
    case SGI_PACK_10:
        return 5 * (size_t)width / 2;
    case SGI_PACK_444_8:
        return 3 * (size_t)width;
    default:
        return 4 * (size_t)width;
    }
}

/*
 * RGB to 4:2:2, full-range RGB to limited-range BT.601, or BT.709 above 720
 * pixels, with chroma averaged over each pixel pair (mid-sited); the
 * converter's coefficients are unknown.
 */
static void unpack_row_rgb(SGIVideoPacking p, const uint8_t *src,
                           SGIVideoFrame *f, unsigned y)
{
    size_t luma = (size_t)y * f->fmt.width;
    size_t chroma = (size_t)y * (f->fmt.width / 2);
    unsigned sh = f->fmt.depth - 8;
    /* Over 256 for BT.601 and over 1024 for BT.709. */
    static const int matrix[2][3][3] = {
        { { 66, 129, 25 }, { -38, -74, 112 }, { 112, -94, -18 } },
        { { 187, 629, 63 }, { -103, -347, 450 }, { 450, -409, -41 } },
    };
    bool hd = f->fmt.width > 720;
    const int (*m)[3] = matrix[hd];
    unsigned q = hd ? 10 : 8;

    for (unsigned i = 0; i < f->fmt.width / 2; i++) {
        int a[3], b[3], sum[3];

        rgb_load(p, src, 2 * i, a);
        rgb_load(p, src, 2 * i + 1, b);
        for (int k = 0; k < 3; k++) {
            sum[k] = a[k] + b[k];
        }
        f->y[luma + 2 * i] = (16 << sh) +
            ((m[0][0] * a[0] + m[0][1] * a[1] + m[0][2] * a[2] +
              (1 << q) / 2) >> q);
        f->y[luma + 2 * i + 1] = (16 << sh) +
            ((m[0][0] * b[0] + m[0][1] * b[1] + m[0][2] * b[2] +
              (1 << q) / 2) >> q);
        f->cb[chroma + i] = (128 << sh) +
            ((m[1][0] * sum[0] + m[1][1] * sum[1] + m[1][2] * sum[2] +
              (1 << q)) >> (q + 1));
        f->cr[chroma + i] = (128 << sh) +
            ((m[2][0] * sum[0] + m[2][1] * sum[1] + m[2][2] * sum[2] +
              (1 << q)) >> (q + 1));
    }
}

/* Samples of a row in memory order: Cb Y Cr Y for each pair of pixels. */
void sgi_video_unpack_row(SGIVideoPacking p, const uint8_t *src,
                          SGIVideoFrame *f, unsigned y)
{
    size_t luma = (size_t)y * f->fmt.width;
    size_t chroma = (size_t)y * (f->fmt.width / 2);

    if (packing_is_rgb(p)) {
        unpack_row_rgb(p, src, f, y);
        return;
    }
    for (unsigned i = 0; i < f->fmt.width / 2; i++) {
        uint16_t s[4];

        switch (p) {
        case SGI_PACK_8:
            for (int k = 0; k < 4; k++) {
                s[k] = src[4 * i + k];
            }
            break;
        case SGI_PACK_10: {
            uint64_t b = 0;

            for (int k = 0; k < 5; k++) {
                b = (b << 8) | src[5 * i + k];
            }
            for (int k = 0; k < 4; k++) {
                s[k] = (b >> (30 - 10 * k)) & 0x3ff;
            }
            break;
        }
        case SGI_PACK_10IN16L:
            for (int k = 0; k < 4; k++) {
                s[k] = lduw_be_p(src + 8 * i + 2 * k) >> 6;
            }
            break;
        default:
            for (int k = 0; k < 4; k++) {
                s[k] = lduw_be_p(src + 8 * i + 2 * k) & 0x3ff;
            }
            break;
        }
        f->cb[chroma + i] = s[0];
        f->y[luma + 2 * i] = s[1];
        f->cr[chroma + i] = s[2];
        f->y[luma + 2 * i + 1] = s[3];
    }
}

static uint16_t scale_depth(uint16_t v, unsigned from, unsigned to)
{
    return to >= from ? v << (to - from) : v >> (from - to);
}

/* One pixel to the packing, from components of 0 to 1023. */
static void rgb_store(SGIVideoPacking p, uint8_t *dst, unsigned x,
                      const int c[3])
{
    if (p == SGI_PACK_444_10) {
        /* The alpha bits are left clear. */
        stl_be_p(dst + 4 * x, ((uint32_t)c[0] << 22) | (c[1] << 12) |
                               (c[2] << 2));
        return;
    }
    for (int k = 0; k < 3; k++) {
        dst[3 * x + k] = MIN((c[k] + 2) >> 2, 255);
    }
}

/*
 * 4:2:2 to RGB, the inverse of the output direction, chroma repeated over
 * the pair. Worked at 10 bits whatever the depths.
 */
static void pack_row_rgb(SGIVideoPacking p, const SGIVideoFrame *f,
                         unsigned y, uint8_t *dst)
{
    size_t luma = (size_t)y * f->fmt.width;
    size_t chroma = (size_t)y * (f->fmt.width / 2);
    unsigned up = 10 - f->fmt.depth;
    bool hd = f->fmt.width > 720;
    int rv = hd ? 459 : 409, gu = hd ? 55 : 100, gv = hd ? 136 : 208;
    int bu = hd ? 541 : 516;

    for (unsigned x = 0; x < f->fmt.width; x++) {
        int l = 298 * ((f->y[luma + x] << up) - 64);
        int u = (f->cb[chroma + x / 2] << up) - 512;
        int v = (f->cr[chroma + x / 2] << up) - 512;
        int c[3] = {
            (l + rv * v + 128) >> 8,
            (l - gu * u - gv * v + 128) >> 8,
            (l + bu * u + 128) >> 8,
        };

        for (int k = 0; k < 3; k++) {
            c[k] = c[k] < 0 ? 0 : MIN(c[k], 1023);
        }
        rgb_store(p, dst, x, c);
    }
}

void sgi_video_pack_row(SGIVideoPacking p, const SGIVideoFrame *f,
                        unsigned y, uint8_t *dst)
{
    size_t luma = (size_t)y * f->fmt.width;
    size_t chroma = (size_t)y * (f->fmt.width / 2);
    unsigned to = packings[p].depth;

    if (packing_is_rgb(p)) {
        pack_row_rgb(p, f, y, dst);
        return;
    }
    for (unsigned i = 0; i < f->fmt.width / 2; i++) {
        uint16_t s[4] = {
            f->cb[chroma + i], f->y[luma + 2 * i],
            f->cr[chroma + i], f->y[luma + 2 * i + 1],
        };

        for (int k = 0; k < 4; k++) {
            s[k] = scale_depth(s[k], f->fmt.depth, to);
        }
        switch (p) {
        case SGI_PACK_8:
            for (int k = 0; k < 4; k++) {
                dst[4 * i + k] = s[k];
            }
            break;
        case SGI_PACK_10: {
            uint64_t b = ((uint64_t)s[0] << 30) | ((uint64_t)s[1] << 20) |
                         (s[2] << 10) | s[3];

            for (int k = 0; k < 5; k++) {
                dst[5 * i + k] = b >> (32 - 8 * k);
            }
            break;
        }
        case SGI_PACK_10IN16L:
            /* The six pad bits repeat the sample's top bits. */
            for (int k = 0; k < 4; k++) {
                stw_be_p(dst + 8 * i + 2 * k, (s[k] << 6) | (s[k] >> 4));
            }
            break;
        default:
            for (int k = 0; k < 4; k++) {
                stw_be_p(dst + 8 * i + 2 * k, s[k]);
            }
            break;
        }
    }
}

void sgi_video_frame_pack(SGIVideoFrame *f, SGIVideoPacking p)
{
    size_t row = sgi_video_packed_row_bytes(p, f->fmt.width);

    g_free(f->packed);
    f->packed = g_malloc(row * f->fmt.height);
    f->packed_as = p;
    for (unsigned y = 0; y < f->fmt.height; y++) {
        sgi_video_pack_row(p, f, y, f->packed + y * row);
    }
}

char *sgi_y4m_header(const SGIVideoFormat *fmt)
{
    static const char order[] = { 'p', 't', 'b' };

    return g_strdup_printf("YUV4MPEG2 W%u H%u F%u:%u I%c A0:0 C422%s\n",
                           fmt->width, fmt->height, fmt->rate_num,
                           fmt->rate_den, order[fmt->fields],
                           fmt->depth > 8 ? "p10" : "");
}

bool sgi_y4m_parse_header(const char *line, SGIVideoFormat *fmt, Error **errp)
{
    g_auto(GStrv) tok = g_strsplit(line, " ", -1);
    SGIVideoFormat f = { .fields = SGI_VIDEO_PROGRESSIVE, .depth = 0 };
    bool chroma_ok = false;

    if (!tok[0] || strcmp(tok[0], "YUV4MPEG2")) {
        error_setg(errp, "not a Y4M header");
        return false;
    }
    for (char **t = tok + 1; *t; t++) {
        char *p = g_strchomp(*t);

        switch (p[0]) {
        case 'W':
            f.width = g_ascii_strtoull(p + 1, NULL, 10);
            break;
        case 'H':
            f.height = g_ascii_strtoull(p + 1, NULL, 10);
            break;
        case 'F':
            if (sscanf(p + 1, "%u:%u", &f.rate_num, &f.rate_den) != 2) {
                f.rate_num = 0;
            }
            break;
        case 'I':
            f.fields = p[1] == 't' ? SGI_VIDEO_TFF :
                       p[1] == 'b' ? SGI_VIDEO_BFF : SGI_VIDEO_PROGRESSIVE;
            break;
        case 'C':
            chroma_ok = !strcmp(p + 1, "422") || !strcmp(p + 1, "422p10");
            f.depth = strcmp(p + 1, "422p10") ? 8 : 10;
            break;
        }
    }
    if (!chroma_ok) {
        error_setg(errp, "only 4:2:2 Y4M (C422, C422p10) is supported");
        return false;
    }
    if (!sgi_video_format_valid(&f)) {
        error_setg(errp, "Y4M header has an unusable raster or rate");
        return false;
    }
    *fmt = f;
    return true;
}

size_t sgi_y4m_frame_put(const SGIVideoFrame *f, uint8_t *dst)
{
    size_t luma = (size_t)f->fmt.width * f->fmt.height;
    const uint16_t *plane[3] = { f->y, f->cb, f->cr };
    size_t count[3] = { luma, luma / 2, luma / 2 };
    uint8_t *p = dst;

    memcpy(p, "FRAME\n", 6);
    p += 6;
    for (int k = 0; k < 3; k++) {
        for (size_t i = 0; i < count[k]; i++) {
            if (f->fmt.depth > 8) {
                stw_le_p(p, plane[k][i]);
                p += 2;
            } else {
                *p++ = plane[k][i];
            }
        }
    }
    return p - dst;
}

bool sgi_y4m_parse_frame_line(const char *line, Error **errp)
{
    if (strcmp(line, "FRAME")) {
        error_setg(errp, "Y4M frame marker is not a plain FRAME line");
        return false;
    }
    return true;
}

void sgi_y4m_frame_get(SGIVideoFrame *f, const uint8_t *src)
{
    size_t luma = (size_t)f->fmt.width * f->fmt.height;
    uint16_t *plane[3] = { f->y, f->cb, f->cr };
    size_t count[3] = { luma, luma / 2, luma / 2 };

    for (int k = 0; k < 3; k++) {
        for (size_t i = 0; i < count[k]; i++) {
            if (f->fmt.depth > 8) {
                plane[k][i] = lduw_le_p(src) & 0x3ff;
                src += 2;
            } else {
                plane[k][i] = *src++;
            }
        }
    }
}

static unsigned tc_nominal(const SGIVideoFormat *fmt)
{
    return (fmt->rate_num + fmt->rate_den - 1) / fmt->rate_den;
}

bool sgi_tc_drop_capable(const SGIVideoFormat *fmt)
{
    return fmt->rate_den == 1001 &&
           (fmt->rate_num == 30000 || fmt->rate_num == 60000);
}

int64_t sgi_tc_parse(const char *text, const SGIVideoFormat *fmt, bool *drop)
{
    unsigned hh, mm, ss, ff, fps = tc_nominal(fmt);
    char sep;

    /* Exactly HH:MM:SS:FF, no blanks, signs or trailing text. */
    if (strlen(text) != 11) {
        return -1;
    }
    for (unsigned i = 0; i < 11; i++) {
        if (i % 3 != 2 && !g_ascii_isdigit(text[i])) {
            return -1;
        }
    }
    if (sscanf(text, "%2u:%2u:%2u%c%2u", &hh, &mm, &ss, &sep, &ff) != 5 ||
        (sep != ':' && sep != ';') || mm > 59 || ss > 59 || ff >= fps ||
        hh > 23 || (sep == ';' && !sgi_tc_drop_capable(fmt))) {
        return -1;
    }
    *drop = sep == ';';
    if (*drop) {
        unsigned skip = fps / 15, minutes = 60 * hh + mm;

        /* A dropped number is not a valid label. */
        if (ss == 0 && ff < skip && mm % 10) {
            return -1;
        }
        return ((int64_t)hh * 3600 + mm * 60 + ss) * fps + ff -
               (int64_t)skip * (minutes - minutes / 10);
    }
    return ((int64_t)hh * 3600 + mm * 60 + ss) * fps + ff;
}

void sgi_tc_format(uint64_t n, const SGIVideoFormat *fmt, bool drop,
                   char out[12])
{
    unsigned fps = tc_nominal(fmt);

    if (drop) {
        uint64_t per10 = 600ULL * fps - 9 * (fps / 15);
        uint64_t per_min = 60ULL * fps - fps / 15;
        uint64_t d = n / per10, m = n % per10;

        n += 9 * (fps / 15) * d;
        if (m >= fps / 15) {
            n += (fps / 15) * ((m - fps / 15) / per_min);
        }
    }
    /* Fields are bounded to two digits so the label always fits. */
    snprintf(out, 12, "%02u:%02u:%02u%c%02u",
             (unsigned)(n / fps / 3600 % 24) % 100,
             (unsigned)(n / fps / 60 % 60) % 100,
             (unsigned)(n / fps % 60) % 100, drop ? ';' : ':',
             (unsigned)(n % fps) % 100);
}
