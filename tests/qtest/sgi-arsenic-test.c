/*
 * SPDX-License-Identifier: BSD-3-Clause
 * Register contract and scan-out of the Arsenic display back end, on
 * visws320.
 */

#include "qemu/osdep.h"
#include "libqtest.h"

#define BASE 0xd0000000ULL
#define RETRACE 0xca000000ULL
#define COBALT "/machine/cobalt"
#define MS 1000000LL
#define FB 0x2000000ULL
#define W 1024
#define H 768

static char *tmp_dir;
static char *log_path;
static unsigned serial;

static QTestState *start(void)
{
    g_free(log_path);
    log_path = g_strdup_printf("%s/log-%u", tmp_dir, serial++);
    return qtest_initf("-machine visws320 -nic none -d unimp,guest_errors "
                       "-D %s", log_path);
}

static bool log_has(const char *text)
{
    for (unsigned i = 0; i < 50; i++) {
        g_autofree char *contents = NULL;

        if (g_file_get_contents(log_path, &contents, NULL, NULL) &&
            strstr(contents, text)) {
            return true;
        }
        g_usleep(100000);
    }
    return false;
}

static uint32_t rd(QTestState *qts, uint32_t off)
{
    return qtest_readl(qts, BASE + off);
}

static void wr(QTestState *qts, uint32_t off, uint32_t val)
{
    qtest_writel(qts, BASE + off, val);
}

static void identification(void)
{
    QTestState *qts = start();

    g_assert_cmphex(rd(qts, 0x014), ==, 0x666);
    wr(qts, 0x014, 0);
    g_assert_true(log_has("write to the identification word"));
    g_assert_cmphex(rd(qts, 0x014), ==, 0x666);
    /* Revision 2 in the low nibble, and bit 25, whatever is written. */
    g_assert_cmphex(rd(qts, 0x000) & 0x0200000f, ==, 0x02000002);
    wr(qts, 0x000, 0x20000000);
    g_assert_cmphex(rd(qts, 0x000) >> 28, ==, 2);
    g_assert_cmphex(rd(qts, 0x000) & 0x0200000f, ==, 0x02000002);
    /* The built-in test finishes at once and passes. */
    wr(qts, 0x01c, 0);
    g_assert_cmphex(rd(qts, 0x01c) >> 31, ==, 1);
    g_assert_cmphex((rd(qts, 0x01c) >> 24) & 0xf, ==, 0);
    /* No device on either I2C bus. */
    wr(qts, 0x008, 3);
    wr(qts, 0x010, 3);
    g_assert_cmphex(rd(qts, 0x008), ==, 0);
    g_assert_cmphex(rd(qts, 0x010), ==, 0);
    qtest_quit(qts);
}

static void widths_and_extent(void)
{
    QTestState *qts = start();

    /* The byte loads that read a live bit or the freeze bit are answered. */
    wr(qts, 0x3000c, 3);
    g_assert_cmphex(qtest_readb(qts, BASE + 0x30008), ==, 1);
    wr(qts, 0x20008, 1);
    g_assert_cmphex(qtest_readb(qts, BASE + 0x20004), ==, 1);
    wr(qts, 0x40004, 0x10000);
    g_assert_cmphex(qtest_readb(qts, BASE + 0x40002), ==, 1);
    wr(qts, 0x10000, 0x80000000);
    g_assert_cmphex(qtest_readb(qts, BASE + 0x10003), ==, 0x80);
    /* Other widths are logged and read 0, and the block ends at 0x81000. */
    g_assert_cmphex(qtest_readw(qts, BASE + 0x30000), ==, 0);
    g_assert_true(log_has("read of 2 bytes at 0x30000"));
    g_assert_cmphex(qtest_readb(qts, BASE + 0x30001), ==, 0);
    g_assert_true(log_has("read of 1 bytes at 0x30001"));
    g_assert_cmphex(qtest_readl(qts, BASE + 0x80ffc), ==, 0);
    g_assert_cmphex(qtest_readl(qts, BASE + 0x81000), ==, 0xffffffff);
    qtest_quit(qts);
}

/* A live copy of a control bit follows its shadow both ways. */
static void live_copies(void)
{
    static const struct { uint32_t live, shadow; unsigned bit; } pairs[] = {
        { 0x30008, 0x3000c, 0 }, { 0x20004, 0x20008, 0 },
        { 0x40000, 0x40004, 16 },
    };
    QTestState *qts = start();

    for (unsigned i = 0; i < ARRAY_SIZE(pairs); i++) {
        uint32_t bit = 1u << pairs[i].bit;

        wr(qts, pairs[i].shadow, bit);
        g_assert_cmphex(rd(qts, pairs[i].live) & bit, ==, bit);
        wr(qts, pairs[i].shadow, 0);
        g_assert_cmphex(rd(qts, pairs[i].live) & bit, ==, 0);
    }
    qtest_quit(qts);
}

static void colour_map_fifo(void)
{
    QTestState *qts = start();

    g_assert_cmpuint(rd(qts, 0x58000) & 0x3f, >, 0x30);
    wr(qts, 0x50000, 0xff000000);
    g_assert_cmphex(rd(qts, 0x50000), ==, 0xff000000);
    g_assert_cmpuint(rd(qts, 0x58000) & 0x3f, >, 0x30);
    qtest_quit(qts);
}

static void scan_line(void)
{
    QTestState *qts = start();
    unsigned seen = 0;
    uint32_t line, frozen;

    wr(qts, 0x10004, 100 << 12 | 1000);
    for (unsigned i = 0; i < 20; i++) {
        line = rd(qts, 0x10000) >> 12 & 0xfff;
        g_assert_cmpuint(line, <, 100);
        seen |= line > 50 ? 2 : 1;
        qtest_clock_step(qts, 7 * 16667);
    }
    g_assert_cmpuint(seen, ==, 3);
    /* The freeze bit holds the line and reads back until written clear. */
    qtest_clock_step(qts, 37 * 16667 + 5000);
    line = rd(qts, 0x10000) >> 12 & 0xfff;
    g_assert_cmpuint(line, >, 0);
    wr(qts, 0x10000, 0x80000000);
    frozen = rd(qts, 0x10000);
    g_assert_cmphex(frozen >> 31, ==, 1);
    g_assert_cmphex(frozen >> 12 & 0xfff, ==, line);
    qtest_clock_step(qts, 10 * MS);
    g_assert_cmphex(rd(qts, 0x10000), ==, frozen);
    wr(qts, 0x10000, 0);
    g_assert_cmphex(rd(qts, 0x10000) >> 31, ==, 0);
    qtest_quit(qts);
}

static void retrace(void)
{
    QTestState *qts = start();
    uint32_t seen;

    qtest_irq_intercept_in(qts, COBALT);
    g_assert_cmphex(qtest_readl(qts, RETRACE), ==, 0);
    g_assert_false(qtest_get_irq(qts, 24));
    /* A frame of 800 lines at 75 Hz ends, and the bit latches. */
    qtest_clock_step(qts, 14 * MS);
    seen = qtest_readl(qts, RETRACE);
    g_assert_cmphex(seen & 2, ==, 2);
    g_assert_true(qtest_get_irq(qts, 24));
    qtest_clock_step(qts, 30 * MS);
    g_assert_true(qtest_get_irq(qts, 24));
    /* The handler writes back the complement of what it read. */
    qtest_writel(qts, RETRACE, ~seen);
    g_assert_cmphex(qtest_readl(qts, RETRACE) & 2, ==, 0);
    g_assert_false(qtest_get_irq(qts, 24));
    qtest_clock_step(qts, 14 * MS);
    g_assert_true(qtest_get_irq(qts, 24));
    qtest_quit(qts);
}

/* The PROM's walk of 40 registers: set, clear and two patterns under a mask. */
static void register_walk(void)
{
    static const struct { uint32_t off, mask; } walk[] = {
        { 0x018, 0xef }, { 0x10018, 0x7f }, { 0x20000, 0x3fff },
        { 0x20004, 0xffffffe3 }, { 0x20008, 0xffffffe3 },
        { 0x30000, 0xffff }, { 0x30004, 0xffff0000 },
        { 0x30008, 0xfffffe03 }, { 0x3000c, 0xfffffe03 },
        { 0x40000, 0xffffffff }, { 0x40004, 0xffffffff },
        { 0x70000, 0xffffffff }, { 0x70004, 0x3 },
        { 0x70008, 0xffffff00 }, { 0x7000c, 0xffffff00 },
        { 0x80000, 0x00ffffff }, { 0x80004, 0x00ffffff }, { 0x80008, 0x1f },
        { 0x80010, 0xffffffff }, { 0x80014, 0xffffffff },
        { 0x80018, 0xffffffff }, { 0x80020, 0xffffffff },
    };
    static const uint32_t patterns[] = {
        0xffffffff, 0, 0x55555555, 0xaaaaaaaa,
    };
    QTestState *qts = start();

    for (unsigned i = 0; i < ARRAY_SIZE(walk) + 19; i++) {
        /* 0x10004 to 0x1004c, except 0x10018, which is listed above. */
        uint32_t off = i < ARRAY_SIZE(walk) ? walk[i].off :
                       0x10004 + 4 * (i - ARRAY_SIZE(walk));
        uint32_t mask = i < ARRAY_SIZE(walk) ? walk[i].mask : 0x00ffffff;
        uint32_t orig;

        if (off == 0x10018) {
            continue;
        }
        orig = rd(qts, off);
        for (unsigned p = 0; p < ARRAY_SIZE(patterns); p++) {
            wr(qts, off, (orig & ~mask) | (patterns[p] & mask));
            rd(qts, off + 4);
            g_assert_cmphex(rd(qts, off) & mask, ==, patterns[p] & mask);
        }
        wr(qts, off, orig);
    }
    /* Neighbours that are not walked still answer. */
    g_assert_cmphex(rd(qts, 0x1001c), ==, 0);
    g_assert_cmphex(rd(qts, 0x8000c), ==, 0);
    qtest_quit(qts);
}

/* The PROM's setup of a 1024 by 768 linear console, with a gamma ramp. */
static void console_setup(QTestState *qts)
{
    for (unsigned i = 0; i < 32; i++) {
        wr(qts, 0x48000 + 4 * i, 3);
    }
    for (unsigned i = 0; i < 256; i++) {
        wr(qts, 0x60000 + 4 * i, i * 0x01010100);
    }
    wr(qts, 0x30000, 0x40);
    wr(qts, 0x30004, 0x03000000);
    wr(qts, 0x3000c, FB | 3);
}

/* QMP screendump of the console into a PPM; returns its RGB bytes. */
static uint8_t *screendump(QTestState *qts, unsigned *w, unsigned *h,
                           char **path)
{
    g_autofree char *contents = NULL;
    gsize len;
    unsigned max, hdr;
    uint8_t *rgb;

    g_free(*path);
    *path = g_strdup_printf("%s/shot-%u.ppm", tmp_dir, serial++);
    qtest_qmp_assert_success(qts, "{'execute': 'screendump', 'arguments': "
                             "{'filename': %s}}", *path);
    g_assert_true(g_file_get_contents(*path, &contents, &len, NULL));
    g_assert_cmpint(sscanf(contents, "P6\n%u %u\n%u\n%n", w, h, &max, &hdr),
                    ==, 3);
    g_assert_cmpuint(len, ==, hdr + *w * *h * 3);
    rgb = g_memdup2(contents + hdr, *w * *h * 3);
    return rgb;
}

static uint32_t px(const uint8_t *rgb, unsigned w, unsigned x, unsigned y)
{
    const uint8_t *p = rgb + (y * w + x) * 3;

    return p[0] << 16 | p[1] << 8 | p[2];
}

static void scan_out_linear(void)
{
    QTestState *qts = start();
    g_autofree char *path = NULL;
    g_autofree uint8_t *line = g_malloc0(W);
    g_autofree uint8_t *rgb = NULL;
    unsigned w, h;

    console_setup(qts);
    wr(qts, 0x50000 + 4 * 7, 0x10203000);
    wr(qts, 0x50000 + 4 * 10, 0xff000000);
    line[0] = 7;
    line[W - 1] = 10;
    qtest_memwrite(qts, FB + 5 * W, line, W);
    rgb = screendump(qts, &w, &h, &path);
    g_assert_cmpuint(w, ==, W);
    g_assert_cmpuint(h, ==, H);
    g_assert_cmphex(px(rgb, w, 0, 5), ==, 0x102030);
    g_assert_cmphex(px(rgb, w, W - 1, 5), ==, 0xff0000);
    g_assert_cmphex(px(rgb, w, 1, 5), ==, 0);
    g_assert_cmphex(px(rgb, w, 0, 4), ==, 0);

    /* A colour-map write shows in the next frame, a gamma entry too. */
    wr(qts, 0x50000 + 4 * 7, 0x01020300);
    wr(qts, 0x60000 + 4 * 1, 0x80000000);
    g_free(rgb);
    rgb = screendump(qts, &w, &h, &path);
    g_assert_cmphex(px(rgb, w, 0, 5), ==, 0x800203);

    /* Turning the plane off blanks the console. */
    wr(qts, 0x3000c, 0);
    g_free(rgb);
    rgb = screendump(qts, &w, &h, &path);
    g_assert_cmpuint(w, !=, W);
    unlink(path);
    qtest_quit(qts);
}

static void scan_out_cursor(void)
{
    QTestState *qts = start();
    g_autofree char *path = NULL;
    g_autofree uint8_t *rgb = NULL;
    unsigned w, h;

    console_setup(qts);
    wr(qts, 0x50000 + 4 * 7, 0x10203000);
    wr(qts, 0x70008, 0xff000000);
    wr(qts, 0x7000c, 0x00ff0000);
    wr(qts, 0x70010, 0x0000ff00);
    /* Row 0 of the glyph: colours 1, 2, 3 then transparent. */
    wr(qts, 0x78000, 0x6c000000);
    wr(qts, 0x70000, 20 << 16 | 100);
    wr(qts, 0x70004, 1);
    rgb = screendump(qts, &w, &h, &path);
    g_assert_cmphex(px(rgb, w, 100, 20), ==, 0xff0000);
    g_assert_cmphex(px(rgb, w, 101, 20), ==, 0x00ff00);
    g_assert_cmphex(px(rgb, w, 102, 20), ==, 0x0000ff);
    g_assert_cmphex(px(rgb, w, 103, 20), ==, 0);
    g_assert_cmphex(px(rgb, w, 100, 21), ==, 0);
    /* The cursor off. */
    wr(qts, 0x70004, 0);
    g_free(rgb);
    rgb = screendump(qts, &w, &h, &path);
    g_assert_cmphex(px(rgb, w, 100, 20), ==, 0);
    /* Both fields are 12-bit signed: -2, -1 puts glyph row 1 pixel 2 at 0,0. */
    wr(qts, ARS_CRS_GLYPH_OFFSET + 2 * ARS_CRS_GLYPH_STRIDE, 0x6c000000);
    wr(qts, ARS_CRS_POS_OFFSET,
       (-1 & ARS_CRS_POS_Y_MASK) << ARS_CRS_POS_Y_SHIFT |
       (-2 & ARS_CRS_POS_X_MASK) << ARS_CRS_POS_X_SHIFT);
    wr(qts, ARS_CRS_CTL_OFFSET, ARS_CRS_CTL_SHOW_INPLACE);
    g_free(rgb);
    rgb = screendump(qts, &w, &h, &path);
    g_assert_cmphex(px(rgb, w, 0, 0), ==, 0x0000ff);
    g_assert_cmphex(px(rgb, w, 1, 0), ==, 0);
    /* The parked value is -32 in each field and shows nothing. */
    wr(qts, ARS_CRS_POS_OFFSET, ARS_CURSOR_PARK_POS);
    g_free(rgb);
    rgb = screendump(qts, &w, &h, &path);
    g_assert_cmphex(px(rgb, w, 0, 0), ==, 0);
    unlink(path);
    qtest_quit(qts);
}

/* Tile numbers in the list are 64 KiB units, 512 bytes by 128 lines each. */
static void scan_out_tiled(void)
{
    QTestState *qts = start();
    g_autofree char *path = NULL;
    g_autofree uint8_t *rgb = NULL;
    uint16_t list[2 * 6];
    uint8_t pix = 7;
    unsigned w, h;

    console_setup(qts);
    wr(qts, 0x3000c, 0x1000000 | 1);
    wr(qts, 0x50000 + 4 * 7, 0x10203000);
    for (unsigned i = 0; i < ARRAY_SIZE(list); i++) {
        /* Tile i sits at 0x3000000 + 64 KiB * i, backwards in the second
         * column so that the order of the list shows. */
        list[i] = GUINT16_TO_LE(0x300 + (i ^ 1));
    }
    qtest_memwrite(qts, 0x1000000, list, sizeof(list));
    /* Column 1 of tile row 0 is list entry 1, which names tile 0. */
    qtest_memwrite(qts, 0x3000000 + 3 * 512 + 4, &pix, 1);
    rgb = screendump(qts, &w, &h, &path);
    g_assert_cmphex(px(rgb, w, 512 + 4, 3), ==, 0x102030);
    g_assert_cmphex(px(rgb, w, 4, 3), ==, 0);
    unlink(path);
    qtest_quit(qts);
}

/* A tile list entry that names memory nothing backs shows black, logged. */
static void scan_out_not_ram(void)
{
    QTestState *qts = start();
    g_autofree char *path = NULL;
    g_autofree uint8_t *rgb = NULL;
    uint16_t list[2 * 6] = { GUINT16_TO_LE(0x8000), GUINT16_TO_LE(0x300) };
    uint8_t pix = 7;
    unsigned w, h;

    console_setup(qts);
    wr(qts, 0x3000c, 0x1000000 | 1);
    wr(qts, 0x50000 + 4 * 7, 0x10203000);
    qtest_memwrite(qts, 0x1000000, list, sizeof(list));
    qtest_memwrite(qts, 0x3000000, &pix, 1);
    rgb = screendump(qts, &w, &h, &path);
    g_assert_cmphex(px(rgb, w, 0, 0), ==, 0);
    g_assert_cmphex(px(rgb, w, 512, 0), ==, 0x102030);
    g_assert_true(log_has("0x80000000 is not RAM"));
    unlink(path);
    qtest_quit(qts);
}

/* A 32 bit plane of 256 by 4 pixels, 0xRRGGBBxx, and a 640 by 480 tiled one. */
static void scan_out_depths(void)
{
    QTestState *qts = start();
    g_autofree char *path = NULL;
    g_autofree uint8_t *rgb = NULL;
    uint32_t pix = GUINT32_TO_LE(0x11223300);
    uint16_t list[2 * 4] = { GUINT16_TO_LE(0x300), GUINT16_TO_LE(0x301) };
    uint8_t idx = 5;
    unsigned w, h;

    console_setup(qts);
    wr(qts, 0x48000, 0x17 | 1 << 10);
    wr(qts, 0x30000, 0x40 | 2 << 13);
    wr(qts, 0x30004, 4 << 16);
    qtest_memwrite(qts, FB + 4 * 3, &pix, 4);
    rgb = screendump(qts, &w, &h, &path);
    g_assert_cmpuint(w, ==, 256);
    g_assert_cmpuint(h, ==, 4);
    g_assert_cmphex(px(rgb, w, 3, 0), ==, 0x112233);

    /* A partial second tile column: 1 column and 4 * 32 bytes is 640. */
    wr(qts, 0x48000, 3 | 1 << 10);
    wr(qts, 0x30000, 0x24);
    wr(qts, 0x30004, 480 << 16);
    wr(qts, 0x3000c, 0x1000000 | 1);
    wr(qts, 0x50000 + 4 * 5, 0x0a0b0c00);
    qtest_memwrite(qts, 0x1000000, list, sizeof(list));
    qtest_memwrite(qts, 0x3010000 + 7 * 512 + 100, &idx, 1);
    g_free(rgb);
    rgb = screendump(qts, &w, &h, &path);
    g_assert_cmpuint(w, ==, 640);
    g_assert_cmpuint(h, ==, 480);
    g_assert_cmphex(px(rgb, w, 512 + 100, 7), ==, 0x0a0b0c);
    unlink(path);
    qtest_quit(qts);
}

/* The retrace period follows the dot clock the guest programs. */
static void dot_clock_frame(void)
{
    QTestState *qts = start();

    qtest_irq_intercept_in(qts, COBALT);
    /* 27 MHz * 35 / 6 / 4 and 1312 by 800: 26.7 ms a frame. */
    wr(qts, 0x004, 0x00108522);
    wr(qts, 0x10004, 800 << 12 | 1312);
    qtest_clock_step(qts, 20 * MS);
    g_assert_cmphex(qtest_readl(qts, RETRACE) & 2, ==, 0);
    g_assert_false(qtest_get_irq(qts, 24));
    qtest_clock_step(qts, 8 * MS);
    g_assert_cmphex(qtest_readl(qts, RETRACE) & 2, ==, 2);
    g_assert_true(qtest_get_irq(qts, 24));
    qtest_quit(qts);
}

static void reset(void)
{
    QTestState *qts = start();

    wr(qts, 0x3000c, 3);
    wr(qts, 0x70000, 0x1234);
    qtest_outb(qts, 0xcf9, 0x06);
    qtest_qmp_eventwait(qts, "RESET");
    g_assert_cmphex(rd(qts, 0x3000c), ==, 0);
    g_assert_cmphex(rd(qts, 0x30008) & 1, ==, 0);
    g_assert_cmphex(rd(qts, 0x70000), ==, 0);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmp_dir = g_dir_make_tmp("sgi-arsenic-test-XXXXXX", NULL);
    g_assert_nonnull(tmp_dir);
    qtest_add_func("/sgi-arsenic/identification", identification);
    qtest_add_func("/sgi-arsenic/widths-and-extent", widths_and_extent);
    qtest_add_func("/sgi-arsenic/live-copies", live_copies);
    qtest_add_func("/sgi-arsenic/colour-map-fifo", colour_map_fifo);
    qtest_add_func("/sgi-arsenic/scan-line", scan_line);
    qtest_add_func("/sgi-arsenic/retrace", retrace);
    qtest_add_func("/sgi-arsenic/register-walk", register_walk);
    qtest_add_func("/sgi-arsenic/scan-out-linear", scan_out_linear);
    qtest_add_func("/sgi-arsenic/scan-out-cursor", scan_out_cursor);
    qtest_add_func("/sgi-arsenic/scan-out-tiled", scan_out_tiled);
    qtest_add_func("/sgi-arsenic/scan-out-not-ram", scan_out_not_ram);
    qtest_add_func("/sgi-arsenic/scan-out-depths", scan_out_depths);
    qtest_add_func("/sgi-arsenic/dot-clock-frame", dot_clock_frame);
    qtest_add_func("/sgi-arsenic/reset", reset);
    ret = g_test_run();
    for (unsigned i = 0; i < serial; i++) {
        g_autofree char *log = g_strdup_printf("%s/log-%u", tmp_dir, i);
        g_autofree char *shot = g_strdup_printf("%s/shot-%u.ppm", tmp_dir, i);

        unlink(log);
        unlink(shot);
    }
    rmdir(tmp_dir);
    return ret;
}
