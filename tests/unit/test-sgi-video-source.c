/* SPDX-License-Identifier: BSD-3-Clause */
/* SGI video sources: the test pattern's pixels, and Y4M files read back. */
#include "qemu/osdep.h"
#include "qapi/error.h"
#include "hw/display/sgi/video-port.h"
#include "hw/display/sgi/video-source.h"

static void px(const uint8_t *img, unsigned w, unsigned x, unsigned y,
               uint8_t b, uint8_t g, uint8_t r)
{
    const uint8_t *p = img + (y * w + x) * 3;

    g_assert_cmphex(p[0], ==, b);
    g_assert_cmphex(p[1], ==, g);
    g_assert_cmphex(p[2], ==, r);
}

/* Bars in B G R order; the grey box is one bar wide and moves each frame. */
static void test_pattern(void)
{
    SGIVideoSource *s = sgi_video_source_new(NULL, &error_abort);
    uint8_t a[64 * 16 * 3], b[64 * 16 * 3];

    g_assert_true(sgi_video_source_bgr(s, 0, 64, 16, a));
    g_assert_true(sgi_video_source_bgr(s, 1, 64, 16, b));
    px(a, 64, 0, 4, 128, 128, 128);         /* box over the white bar */
    px(a, 64, 0, 0, 255, 255, 255);
    px(a, 64, 8, 0, 0, 255, 255);           /* yellow */
    px(a, 64, 16, 0, 255, 255, 0);          /* cyan */
    px(a, 64, 40, 0, 0, 0, 255);            /* red */
    px(a, 64, 63, 15, 0, 0, 0);             /* black */
    px(b, 64, 0, 4, 255, 255, 255);
    px(b, 64, 8, 4, 128, 128, 128);
    g_assert_cmpint(memcmp(a, b, sizeof(a)), !=, 0);
    /* No raster, no pixels, and no division by zero. */
    g_assert_false(sgi_video_source_bgr(s, 0, 0, 16, a));
    g_assert_false(sgi_video_source_bgr(s, 0, 64, 0, a));
    sgi_video_source_free(s);
}

/* Within a few levels: the YCbCr conversion rounds. */
static void px_near(const uint8_t *img, unsigned w, unsigned x, unsigned y,
                    uint8_t b, uint8_t g, uint8_t r)
{
    const uint8_t *p = img + (y * w + x) * 3;

    g_assert_cmpint(abs(p[0] - b), <=, 3);
    g_assert_cmpint(abs(p[1] - g), <=, 3);
    g_assert_cmpint(abs(p[2] - r), <=, 3);
}

static char *write_y4m(const char *chroma, unsigned w, unsigned h,
                       const uint8_t *planes, size_t plane_len,
                       unsigned frames)
{
    GString *g = g_string_new(NULL);
    char *path = NULL;
    int fd = g_file_open_tmp("sgi-source-XXXXXX.y4m", &path, NULL);

    g_assert_cmpint(fd, >=, 0);
    g_string_append_printf(g, "YUV4MPEG2 W%u H%u F30000:1001 Ip A0:0 %s\n",
                           w, h, chroma);
    for (unsigned i = 0; i < frames; i++) {
        g_string_append(g, "FRAME\n");
        g_string_append_len(g, (const char *)planes, plane_len);
    }
    g_assert_cmpint(write(fd, g->str, g->len), ==, g->len);
    close(fd);
    g_string_free(g, true);
    return path;
}

/* White then black, 4:2:0, 2 by 2: a frame loops and scales to 4 by 4. */
static void test_y4m(void)
{
    const uint8_t white[] = { 235, 235, 235, 235, 128, 128 };
    g_autofree char *path = write_y4m("C420jpeg", 2, 2, white,
                                      sizeof(white), 2);
    SGIVideoSource *s = sgi_video_source_new(path, &error_abort);
    uint8_t out[4 * 4 * 3];

    g_assert_true(sgi_video_source_bgr(s, 5, 4, 4, out));
    px(out, 4, 0, 0, 255, 255, 255);
    px(out, 4, 3, 3, 255, 255, 255);
    sgi_video_source_free(s);
    g_assert_cmpint(unlink(path), ==, 0);
}

/* 4:2:2 and 4:4:4 files, and a 4:2:0 file of odd height, scale to 4 by 4. */
static void test_y4m_chroma(void)
{
    /* 2 by 2: a black line over a white one. */
    const uint8_t c422[] = { 16, 16, 235, 235, 128, 128, 128, 128 };
    const uint8_t c444[] = { 16, 16, 235, 235, 128, 128, 128, 128,
                             128, 128, 128, 128 };
    /* 2 by 3, 4:2:0: chroma lines (3 + 1) / 2 = 2. */
    const uint8_t odd[] = { 235, 235, 235, 235, 235, 235, 128, 128, 128, 128 };
    g_autofree char *p422 = write_y4m("C422", 2, 2, c422, sizeof(c422), 1);
    g_autofree char *p444 = write_y4m("C444", 2, 2, c444, sizeof(c444), 1);
    g_autofree char *p420 = write_y4m("C420", 2, 3, odd, sizeof(odd), 1);
    const char *paths[] = { p422, p444 };
    uint8_t out[4 * 4 * 3];

    for (unsigned i = 0; i < 2; i++) {
        SGIVideoSource *s = sgi_video_source_new(paths[i], &error_abort);

        g_assert_true(sgi_video_source_bgr(s, 0, 4, 4, out));
        px(out, 4, 0, 0, 0, 0, 0);
        px(out, 4, 3, 3, 255, 255, 255);
        sgi_video_source_free(s);
    }
    {
        SGIVideoSource *s = sgi_video_source_new(p420, &error_abort);

        g_assert_true(sgi_video_source_bgr(s, 0, 4, 4, out));
        px(out, 4, 3, 3, 255, 255, 255);
        sgi_video_source_free(s);
    }
    unlink(p422);
    unlink(p444);
    unlink(p420);
}

/*
 * A red 2 by 2 frame (Y 81, Cb 90, Cr 240) in each layout. The planes differ,
 * so a swapped Cb and Cr, a wrong Cr offset or red and blue exchanged in the
 * output all show; grey, with both chroma planes 128, would not.
 */
static void test_y4m_colour(void)
{
    const struct {
        const char *tag;
        unsigned cn;                    /* bytes in each chroma plane */
    } modes[] = { { "C420", 1 }, { "C420mpeg2", 1 }, { "C422", 2 },
                  { "C444", 4 } };

    for (unsigned i = 0; i < ARRAY_SIZE(modes); i++) {
        uint8_t planes[4 + 2 * 4];
        uint8_t out[4 * 4 * 3];
        g_autofree char *path = NULL;
        SGIVideoSource *s;

        memset(planes, 81, 4);
        memset(planes + 4, 90, modes[i].cn);
        memset(planes + 4 + modes[i].cn, 240, modes[i].cn);
        path = write_y4m(modes[i].tag, 2, 2, planes, 4 + 2 * modes[i].cn, 1);
        s = sgi_video_source_new(path, &error_abort);
        g_assert_true(sgi_video_source_bgr(s, 0, 4, 4, out));
        px_near(out, 4, 0, 0, 0, 0, 255);
        px_near(out, 4, 3, 3, 0, 0, 255);
        sgi_video_source_free(s);
        unlink(path);
    }
}

static void test_y4m_bad(void)
{
    const uint8_t one[] = { 16, 16, 16, 16, 128, 128 };
    g_autofree char *deep = write_y4m("C420p10", 2, 2, one, sizeof(one), 1);
    g_autofree char *nine = write_y4m("C420p9", 2, 2, one, sizeof(one), 1);
    g_autofree char *odd = write_y4m("C420", 3, 2, one, sizeof(one), 1);
    g_autofree char *none = write_y4m("C420", 2, 2, one, 3, 1);
    Error *err = NULL;

    g_assert_null(sgi_video_source_new(deep, &err));
    error_free(err);
    err = NULL;
    g_assert_null(sgi_video_source_new(nine, &err));
    error_free(err);
    err = NULL;
    g_assert_null(sgi_video_source_new(odd, &err));
    error_free(err);
    err = NULL;
    g_assert_null(sgi_video_source_new(none, &err));
    error_free(err);
    err = NULL;
    g_assert_null(sgi_video_source_new("/nonexistent/in.y4m", &err));
    error_free(err);
    unlink(deep);
    unlink(nine);
    unlink(odd);
    unlink(none);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/sgi-video-source/pattern", test_pattern);
    g_test_add_func("/sgi-video-source/y4m", test_y4m);
    g_test_add_func("/sgi-video-source/y4m-chroma", test_y4m_chroma);
    g_test_add_func("/sgi-video-source/y4m-colour", test_y4m_colour);
    g_test_add_func("/sgi-video-source/y4m-bad", test_y4m_bad);
    return g_test_run();
}
