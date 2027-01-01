/*
 * SPDX-License-Identifier: BSD-3-Clause
 * Register contract and scan-out of the Arsenic display back end, on
 * visws320.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "sgi-migrate.h"
#include "hw/core/registerfields.h"
#include "hw/i386/sgi/sgi-arsenic-regs.h"
#ifndef _WIN32
#include "display-shm-viewer.h"
#endif

/* Not in the generated register header: where the machine maps the block. */
#define BASE 0xd0000000ULL
#define RETRACE (0xca000000ULL + A_ARS_RETRACE_STATUS)
#define COBALT "/machine/cobalt"
#define MS 1000000LL
#define FB 0x2000000ULL
#define W 1024
#define H 768
#define REVISION ARS_CHIPID_REAL_320
#define ID_VALUE ARS_ID_VALUE
#define PARK_POS ARS_CURSOR_PARK_POS
#define FIXED (R_ARS_CTRLSTAT_BIT25_MASK | R_ARS_CTRLSTAT_CHIPID_MASK)

static char *tmp_dir;
static char *log_path;
static unsigned serial;

static QTestState *start_with(const char *extra)
{
    g_free(log_path);
    log_path = g_strdup_printf("%s/log-%u", tmp_dir, serial++);
    return qtest_initf("-machine visws320 -nic none -d unimp,guest_errors "
                       "-D %s %s", log_path, extra);
}

static QTestState *start(void)
{
    return start_with("");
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

    g_assert_cmphex(rd(qts, A_ARS_ID), ==, ID_VALUE);
    wr(qts, A_ARS_ID, 0);
    g_assert_true(log_has("write to the identification word"));
    g_assert_cmphex(rd(qts, A_ARS_ID), ==, ID_VALUE);
    /* Revision 2 in the low nibble, and bit 25, whatever is written. */
    g_assert_cmphex(rd(qts, A_ARS_CTRLSTAT) & FIXED, ==,
                    R_ARS_CTRLSTAT_BIT25_MASK | REVISION);
    wr(qts, A_ARS_CTRLSTAT, 2u << R_ARS_CTRLSTAT_PCLKSEL_SHIFT);
    g_assert_cmphex(rd(qts, A_ARS_CTRLSTAT) >> R_ARS_CTRLSTAT_PCLKSEL_SHIFT,
                    ==, 2);
    g_assert_cmphex(rd(qts, A_ARS_CTRLSTAT) & FIXED, ==,
                    R_ARS_CTRLSTAT_BIT25_MASK | REVISION);
    /* The built-in test finishes at once and passes. */
    wr(qts, A_ARS_BIST, 0);
    g_assert_cmphex(rd(qts, A_ARS_BIST) >> R_ARS_BIST_DONE_SHIFT, ==, 1);
    g_assert_cmphex(FIELD_EX32(rd(qts, A_ARS_BIST), ARS_BIST, FAIL), ==, 0);
    /* No device on either I2C bus. */
    wr(qts, A_ARS_I2C, R_ARS_I2C_SCL_MASK | R_ARS_I2C_SDA_MASK);
    wr(qts, A_ARS_I2CFP, R_ARS_I2CFP_SCL_MASK | R_ARS_I2CFP_SDA_MASK);
    g_assert_cmphex(rd(qts, A_ARS_I2C), ==, 0);
    g_assert_cmphex(rd(qts, A_ARS_I2CFP), ==, 0);
    qtest_quit(qts);
}

static void widths_and_extent(void)
{
    QTestState *qts = start();

    /* The byte loads that read a live bit or the freeze bit are answered. */
    wr(qts, A_ARS_FRM_CONTROL, 3);
    g_assert_cmphex(qtest_readb(qts, BASE + A_ARS_FRM_INHWCTRL), ==, 1);
    wr(qts, A_ARS_OVR_CONTROL, 1);
    g_assert_cmphex(qtest_readb(qts, BASE + A_ARS_OVR_INHWCTRL), ==, 1);
    wr(qts, A_ARS_DID_CONTROL, R_ARS_DID_CONTROL_DID_DMA_ENABLE_MASK);
    g_assert_cmphex(qtest_readb(qts, BASE + A_ARS_DID_INHWCTRL + 2), ==,
                    1);
    wr(qts, A_ARS_VT_XY, R_ARS_VT_XY_VT_FREEZE_MASK);
    g_assert_cmphex(qtest_readb(qts, BASE + A_ARS_VT_XY + 3), ==, 0x80);
    /* Other widths are logged and read 0, and the block ends at 0x81000. */
    g_assert_cmphex(qtest_readw(qts, BASE + A_ARS_FRM_SIZE_TILE), ==, 0);
    g_assert_true(log_has("read of 2 bytes at 0x30000"));
    g_assert_cmphex(qtest_readb(qts, BASE + A_ARS_FRM_SIZE_TILE + 1), ==,
                    0);
    g_assert_true(log_has("read of 1 bytes at 0x30001"));
    g_assert_cmphex(qtest_readl(qts, BASE + 0x80ffc), ==, 0);
    g_assert_cmphex(qtest_readl(qts, BASE + 0x81000), ==, 0xffffffff);
    qtest_quit(qts);
}

/* A live copy of a control bit follows its shadow both ways. */
static void live_copies(void)
{
    static const struct { uint32_t live, shadow; unsigned bit; } pairs[] = {
        { A_ARS_FRM_INHWCTRL, A_ARS_FRM_CONTROL,
          R_ARS_FRM_CONTROL_FRM_DMA_ENABLE_SHIFT },
        { A_ARS_OVR_INHWCTRL, A_ARS_OVR_CONTROL,
          R_ARS_OVR_CONTROL_OVR_DMA_ENABLE_SHIFT },
        { A_ARS_DID_INHWCTRL, A_ARS_DID_CONTROL,
          R_ARS_DID_CONTROL_DID_DMA_ENABLE_SHIFT },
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

    g_assert_cmpuint(FIELD_EX32(rd(qts, A_ARS_CM_FIFO), ARS_CM_FIFO,
                                FREE_ENTRIES), >,
                     0x30);
    wr(qts, A_ARS_CMAP, 0xff000000);
    g_assert_cmphex(rd(qts, A_ARS_CMAP), ==, 0xff000000);
    g_assert_cmpuint(FIELD_EX32(rd(qts, A_ARS_CM_FIFO), ARS_CM_FIFO,
                                FREE_ENTRIES), >,
                     0x30);
    qtest_quit(qts);
}

static void scan_line(void)
{
    QTestState *qts = start();
    unsigned seen = 0;
    uint32_t line, frozen;

    wr(qts, A_ARS_VT_XYMAX,
       100 << R_ARS_VT_XYMAX_VT_MAXY_SHIFT |
           1000 << R_ARS_VT_XYMAX_VT_MAXX_SHIFT);
    for (unsigned i = 0; i < 20; i++) {
        line = FIELD_EX32(rd(qts, A_ARS_VT_XY), ARS_VT_XY, Y);
        g_assert_cmpuint(line, <, 100);
        seen |= line > 50 ? 2 : 1;
        qtest_clock_step(qts, 7 * 16667);
    }
    g_assert_cmpuint(seen, ==, 3);
    /* The freeze bit holds the line and reads back until written clear. */
    qtest_clock_step(qts, 37 * 16667 + 5000);
    line = FIELD_EX32(rd(qts, A_ARS_VT_XY), ARS_VT_XY, Y);
    g_assert_cmpuint(line, >, 0);
    wr(qts, A_ARS_VT_XY, R_ARS_VT_XY_VT_FREEZE_MASK);
    frozen = rd(qts, A_ARS_VT_XY);
    g_assert_cmphex(frozen >> R_ARS_VT_XY_VT_FREEZE_SHIFT, ==, 1);
    g_assert_cmphex(FIELD_EX32(frozen, ARS_VT_XY, Y), ==, line);
    qtest_clock_step(qts, 10 * MS);
    g_assert_cmphex(rd(qts, A_ARS_VT_XY), ==, frozen);
    wr(qts, A_ARS_VT_XY, 0);
    g_assert_cmphex(rd(qts, A_ARS_VT_XY) >> R_ARS_VT_XY_VT_FREEZE_SHIFT, ==,
                    0);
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
    g_assert_cmphex(seen & R_ARS_RETRACE_STATUS_FRAME_END_MASK, ==,
                    R_ARS_RETRACE_STATUS_FRAME_END_MASK);
    g_assert_true(qtest_get_irq(qts, 24));
    qtest_clock_step(qts, 30 * MS);
    g_assert_true(qtest_get_irq(qts, 24));
    /* The handler writes back the complement of what it read. */
    qtest_writel(qts, RETRACE, ~seen);
    g_assert_cmphex(qtest_readl(qts, RETRACE) &
                    R_ARS_RETRACE_STATUS_FRAME_END_MASK, ==, 0);
    g_assert_false(qtest_get_irq(qts, 24));
    qtest_clock_step(qts, 14 * MS);
    g_assert_true(qtest_get_irq(qts, 24));
    qtest_quit(qts);
}

/* Bit n of the retrace word latches at scan-line interrupt n's line. */
static void scan_line_interrupts(void)
{
    QTestState *qts = start();
    const int64_t line = 16667;

    qtest_irq_intercept_in(qts, COBALT);
    /* 100 lines; interrupt 0 at line 40, interrupt 1 parked. */
    wr(qts, A_ARS_VT_XYMAX,
       100 << R_ARS_VT_XYMAX_VT_MAXY_SHIFT |
           1000 << R_ARS_VT_XYMAX_VT_MAXX_SHIFT);
    wr(qts, A_ARS_VT_INTR01, 40 << R_ARS_VT_INTR01_INTR0_Y_SHIFT | 0xfff);
    qtest_clock_step(qts, 39 * line);
    g_assert_cmphex(qtest_readl(qts, RETRACE), ==, 0);
    qtest_clock_step(qts, 2 * line);
    g_assert_cmphex(qtest_readl(qts, RETRACE), ==, 1);
    g_assert_true(qtest_get_irq(qts, 24));
    /* Parked, interrupt 1 latches at the frame end; armed, at its line. */
    qtest_clock_step(qts, 60 * line);
    g_assert_cmphex(qtest_readl(qts, RETRACE), ==, 3);
    qtest_writel(qts, RETRACE, 0);
    wr(qts, A_ARS_VT_INTR01, 0xfff000 | 70);
    qtest_clock_step(qts, 60 * line);
    g_assert_cmphex(qtest_readl(qts, RETRACE), ==, 0);
    qtest_clock_step(qts, 10 * line);
    g_assert_cmphex(qtest_readl(qts, RETRACE), ==, 2);
    qtest_quit(qts);
}

/* A second newly latched bit is a second edge on line 24. */
static unsigned log_count(const char *path, const char *needle)
{
    g_autofree char *contents = NULL;
    unsigned n = 0;
    const char *p;

    g_assert_true(g_file_get_contents(path, &contents, NULL, NULL));
    for (p = contents; (p = strstr(p, needle)); p++) {
        n++;
    }
    return n;
}

static void scan_line_edges(void)
{
    g_autofree char *qlog = g_strdup_printf("%s/qlog-edges", tmp_dir);
    QTestState *qts = qtest_initf("-machine visws320 -nic none -qtest-log %s",
                                  qlog);
    const int64_t line = 16667;

    qtest_irq_intercept_in(qts, COBALT);
    wr(qts, A_ARS_VT_XYMAX,
       100 << R_ARS_VT_XYMAX_VT_MAXY_SHIFT |
           1000 << R_ARS_VT_XYMAX_VT_MAXX_SHIFT);
    wr(qts, A_ARS_VT_INTR01, 40 << R_ARS_VT_INTR01_INTR0_Y_SHIFT |
                             70 << R_ARS_VT_INTR01_INTR1_Y_SHIFT);
    qtest_clock_step(qts, 41 * line);
    g_assert_cmphex(qtest_readl(qts, RETRACE), ==, 1);
    qtest_clock_step(qts, 30 * line);
    g_assert_cmphex(qtest_readl(qts, RETRACE), ==, 3);
    g_assert_true(qtest_get_irq(qts, 24));
    /* A frame later both bits are already set: no new edge. */
    qtest_clock_step(qts, 100 * line);
    g_assert_cmphex(qtest_readl(qts, RETRACE), ==, 3);
    qtest_quit(qts);
    /* The log is flushed at exit. */
    g_assert_cmpuint(log_count(qlog, "IRQ raise 24"), ==, 2);
    g_assert_cmpuint(log_count(qlog, "IRQ lower 24"), ==, 1);
}

/* The PROM's walk of 40 registers: set, clear and two patterns under a mask. */
static void register_walk(void)
{
    static const struct { uint32_t off, mask; } walk[] = {
        { A_ARS_CONFIG, 0xef }, { A_ARS_VT_FLAGS, 0x7f },
        { A_ARS_OVR_WIDTH_TILE, 0x3fff },
        { A_ARS_OVR_INHWCTRL, 0xffffffe3 },
        { A_ARS_OVR_CONTROL, 0xffffffe3 },
        { A_ARS_FRM_SIZE_TILE, 0xffff },
        { A_ARS_FRM_SIZE_PIXEL, 0xffff0000 },
        { A_ARS_FRM_INHWCTRL, 0xfffffe03 },
        { A_ARS_FRM_CONTROL, 0xfffffe03 },
        { A_ARS_DID_INHWCTRL, 0xffffffff },
        { A_ARS_DID_CONTROL, 0xffffffff },
        { A_ARS_CRS_POS, 0xffffffff }, { A_ARS_CRS_CTL, 0x3 },
        { A_ARS_CRS_CMAP, 0xffffff00 },
        { A_ARS_CRS_CMAP + ARS_CRS_CMAP_STRIDE, 0xffffff00 },
        { A_ARS_VC_0, 0x00ffffff }, { A_ARS_VC_1, 0x00ffffff },
        { A_ARS_VC_2, 0x1f }, { A_ARS_VC_4, 0xffffffff },
        { A_ARS_VC_5, 0xffffffff }, { A_ARS_VC_6, 0xffffffff },
        { A_ARS_VC_8, 0xffffffff },
    };
    static const uint32_t patterns[] = {
        0xffffffff, 0, 0x55555555, 0xaaaaaaaa,
    };
    QTestState *qts = start();

    for (unsigned i = 0; i < ARRAY_SIZE(walk) + 19; i++) {
        /* vt_xymax to vc_start_xy, except vt_flags, which is listed above. */
        uint32_t off = i < ARRAY_SIZE(walk) ? walk[i].off :
                       A_ARS_VT_XYMAX + 4 * (i - ARRAY_SIZE(walk));
        uint32_t mask = i < ARRAY_SIZE(walk) ? walk[i].mask : 0x00ffffff;
        uint32_t orig;

        if (off == A_ARS_VT_FLAGS) {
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
    g_assert_cmphex(rd(qts, A_ARS_VT_F2RF_LOCK), ==, 0);
    g_assert_cmphex(rd(qts, A_ARS_VC_3), ==, 0);
    qtest_quit(qts);
}

/*
 * The pixel-enable windows as the drivers program them: ON near the end of
 * the 1312 by 800 totals so that the horizontal OFF wraps.
 */
static void window(QTestState *qts, unsigned w, unsigned h)
{
    wr(qts, A_ARS_VT_XYMAX, 800 << R_ARS_VT_XYMAX_VT_MAXY_SHIFT | 1312);
    wr(qts, A_ARS_VT_HPIXEN, 1300 << R_ARS_VT_HPIXEN_VT_HPIXEN_ON_SHIFT |
                             (1300 + w - 2) % 1312);
    wr(qts, A_ARS_VT_VPIXEN, 30 << R_ARS_VT_VPIXEN_VT_VPIXEN_ON_SHIFT |
                             (30 + h));
}

/* The PROM's setup of a 1024 by 768 linear console, with a gamma ramp. */
static void console_setup(QTestState *qts)
{
    for (unsigned i = 0; i < ARS_MODE_REGS_COUNT; i++) {
        wr(qts, A_ARS_MODE_REGS + ARS_MODE_REGS_STRIDE * i, 3);
    }
    for (unsigned i = 0; i < ARS_GMAP_COUNT; i++) {
        wr(qts, A_ARS_GMAP + ARS_GMAP_STRIDE * i, i * 0x01010100);
    }
    wr(qts, A_ARS_FRM_SIZE_TILE, 0x40);
    wr(qts, A_ARS_FRM_SIZE_PIXEL, 0x03000000);
    window(qts, W, H);
    wr(qts, A_ARS_FRM_CONTROL, FB | 3);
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
    wr(qts, A_ARS_CMAP + ARS_CMAP_STRIDE * 7, 0x10203000);
    wr(qts, A_ARS_CMAP + ARS_CMAP_STRIDE * 10, 0xff000000);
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
    wr(qts, A_ARS_CMAP + ARS_CMAP_STRIDE * 7, 0x01020300);
    wr(qts, A_ARS_GMAP + ARS_GMAP_STRIDE * 1, 0x80000000);
    g_free(rgb);
    rgb = screendump(qts, &w, &h, &path);
    g_assert_cmphex(px(rgb, w, 0, 5), ==, 0x800203);

    /* Turning the plane off blanks the console. */
    wr(qts, A_ARS_FRM_CONTROL, 0);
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
    uint32_t pos;

    console_setup(qts);
    wr(qts, A_ARS_CMAP + ARS_CMAP_STRIDE * 7, 0x10203000);
    wr(qts, A_ARS_CRS_CMAP, 0xff000000);
    wr(qts, A_ARS_CRS_CMAP + ARS_CRS_CMAP_STRIDE, 0x00ff0000);
    wr(qts, A_ARS_CRS_CMAP + 2 * ARS_CRS_CMAP_STRIDE, 0x0000ff00);
    /* Row 0 of the glyph: colours 1, 2, 3 then transparent. */
    wr(qts, A_ARS_CRS_GLYPH, 0x6c000000);
    wr(qts, A_ARS_CRS_POS,
       20 << R_ARS_CRS_POS_Y_SHIFT | 100 << R_ARS_CRS_POS_X_SHIFT);
    wr(qts, A_ARS_CRS_CTL, R_ARS_CRS_CTL_SHOW_MASK);
    rgb = screendump(qts, &w, &h, &path);
    g_assert_cmphex(px(rgb, w, 100, 20), ==, 0xff0000);
    g_assert_cmphex(px(rgb, w, 101, 20), ==, 0x00ff00);
    g_assert_cmphex(px(rgb, w, 102, 20), ==, 0x0000ff);
    g_assert_cmphex(px(rgb, w, 103, 20), ==, 0);
    g_assert_cmphex(px(rgb, w, 100, 21), ==, 0);
    /* The cursor off. */
    wr(qts, A_ARS_CRS_CTL, 0);
    g_free(rgb);
    rgb = screendump(qts, &w, &h, &path);
    g_assert_cmphex(px(rgb, w, 100, 20), ==, 0);
    /* Both fields are 12-bit signed: -2, -1 puts glyph row 1 pixel 2 at 0,0. */
    wr(qts, A_ARS_CRS_GLYPH + 2 * ARS_CRS_GLYPH_STRIDE, 0x6c000000);
    pos = FIELD_DP32(0, ARS_CRS_POS, Y, -1);
    pos = FIELD_DP32(pos, ARS_CRS_POS, X, -2);
    wr(qts, A_ARS_CRS_POS, pos);
    wr(qts, A_ARS_CRS_CTL, R_ARS_CRS_CTL_SHOW_MASK);
    g_free(rgb);
    rgb = screendump(qts, &w, &h, &path);
    g_assert_cmphex(px(rgb, w, 0, 0), ==, 0x0000ff);
    g_assert_cmphex(px(rgb, w, 1, 0), ==, 0);
    /* The parked value is -32 in each field and shows nothing. */
    wr(qts, A_ARS_CRS_POS, PARK_POS);
    g_free(rgb);
    rgb = screendump(qts, &w, &h, &path);
    g_assert_cmphex(px(rgb, w, 0, 0), ==, 0);
    unlink(path);
    qtest_quit(qts);
}

#ifndef _WIN32
/*
 * A steered viewer's pointer is taken to the guest's cursor glyph while it
 * is shown. The drivers write the position and the control in either order.
 */
static void cursor_is_reported(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-arsenic-cursor-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "d.sock", NULL);
    g_autofree char *extra = g_strdup_printf(
        "-device display-shm,path=%s,x-test=on", sock);
    QTestState *qts = start_with(extra);
    Viewer *v = v_open(sock, (VOpts) { .credit = 1, .test = true,
                                       .steer = true,
                                       .features = DSHM_FEAT_INPUT });
    const uint8_t *blk = v->state + v->steer_block_off + 32;
    uint32_t pos;

    /* The test head is head 0; the board's follows it. */
    g_assert_true(v->head[1].present);
    g_assert_cmpuint(v->head[1].pointer_mode, ==, DSHM_POINTER_STEERED);

    /* Hidden: a position alone reports nothing. */
    wr(qts, A_ARS_CRS_POS,
       20 << R_ARS_CRS_POS_Y_SHIFT | 100 << R_ARS_CRS_POS_X_SHIFT);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 0);

    wr(qts, A_ARS_CRS_CTL, R_ARS_CRS_CTL_SHOW_MASK);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 2);
    g_assert_cmpint((int32_t)le32(blk + 8), ==, 100);
    g_assert_cmpint((int32_t)le32(blk + 12), ==, 20);

    /* Both fields are 12-bit signed. */
    pos = FIELD_DP32(0, ARS_CRS_POS, Y, -1);
    pos = FIELD_DP32(pos, ARS_CRS_POS, X, -2);
    wr(qts, A_ARS_CRS_POS, pos);
    v_stats(v);
    g_assert_cmpint((int32_t)le32(blk + 8), ==, -2);
    g_assert_cmpint((int32_t)le32(blk + 12), ==, -1);

    /* The driver parks a cursor by clearing the show bit. */
    wr(qts, A_ARS_CRS_CTL, 0);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 0);

    /* A reset clears the registers, and the viewer is told. */
    wr(qts, A_ARS_CRS_CTL, R_ARS_CRS_CTL_SHOW_MASK);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 2);
    qtest_system_reset(qts);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 0);
    v_close(v);
    qtest_quit(qts);
    unlink(sock);
    rmdir(dir);
}
#endif

#ifndef _WIN32
/* Plain requests (no SAMPLE_NOW) must follow stores to guest RAM. */
enum { PLAIN_W = 256, PLAIN_H = 64 };

static bool plain_frame(QTestState *qts, Viewer *v, VFrame *f, uint64_t seen)
{
    v_request(v, 0, DSHM_REQ_FRAME, seen, 0, 0);
    for (unsigned i = 0; i < 10; i++) {
        qtest_clock_step(qts, 25 * MS);
        if (v_frame(v, f, 200)) {
            return true;
        }
    }
    return false;
}

static void plain_requests_refresh(void)
{
    g_autofree char *sock = g_build_filename(tmp_dir, "plain-req.sock", NULL);
    g_autofree char *extra = g_strdup_printf("-device display-shm,path=%s",
                                             sock);
    g_autofree uint32_t *pixels = g_new(uint32_t, PLAIN_W * PLAIN_H);
    uint32_t pix;
    QTestState *qts;
    Viewer *v;
    VFrame f1, f2, f3, quiet;
    bool got;

    /* Nonfatal failures record one TAP failure and still run the other 32. */
    for (unsigned i = 0; i < PLAIN_W * PLAIN_H; i++) {
        pixels[i] = GUINT32_TO_LE(0x11223300);
    }
    qts = start_with(extra);
    qtest_memwrite(qts, FB, pixels, PLAIN_W * PLAIN_H * sizeof(uint32_t));
    wr(qts, A_ARS_MODE_REGS, 0x17 | 1 << 10);
    wr(qts, A_ARS_FRM_SIZE_TILE, 0x40 | 2 << 13);
    wr(qts, A_ARS_FRM_SIZE_PIXEL, PLAIN_H << 16);
    window(qts, PLAIN_W, PLAIN_H);
    wr(qts, A_ARS_FRM_CONTROL, FB | 3);
    /* Let the 10 ms mode settle run before the viewer attaches. */
    g_usleep(20 * 1000);

    v = v_open(sock, (VOpts) { .credit = 1 });
    if (!v->head[0].present) {
        g_test_fail();
        goto out;
    }
    if (!plain_frame(qts, v, &f1, 0)) {
        g_test_fail();
        goto out;
    }
    if (v->head[0].width != PLAIN_W || v->head[0].height != PLAIN_H ||
        v_px(v, &f1, 10, 10) != 0x112233 ||
        v_px(v, &f1, 200, 50) != 0x112233) {
        g_test_fail();
        goto out;
    }
    v_release(v, &f1);

    /* An unchanged screen answers a plain request with no new frame. */
    v_request(v, 0, DSHM_REQ_FRAME, f1.serial, 0, 0);
    qtest_clock_step(qts, 50 * MS);
    if (v_frame(v, &quiet, V_QUIET_MS)) {
        g_test_fail();
        goto out;
    }

    /* A guest RAM store alone (no MMIO write, no screendump) shows up. */
    pix = GUINT32_TO_LE(0xa1b2c300);
    qtest_memwrite(qts, FB + ((size_t)10 * PLAIN_W + 10) * 4, &pix, 4);
    if (!plain_frame(qts, v, &f2, f1.serial)) {
        g_test_fail();
        goto out;
    }
    if (v_px(v, &f2, 10, 10) != 0xa1b2c3 ||
        v_px(v, &f2, 200, 50) != 0x112233) {
        g_test_fail();
        goto out;
    }
    v_release(v, &f2);

    /* A plain request already outstanding when RAM changes is served too. */
    v_request(v, 0, DSHM_REQ_FRAME, f2.serial, 0, 0);
    pix = GUINT32_TO_LE(0x4d5e6f00);
    qtest_memwrite(qts, FB + ((size_t)50 * PLAIN_W + 200) * 4, &pix, 4);
    got = false;
    for (unsigned i = 0; i < 10 && !got; i++) {
        qtest_clock_step(qts, 25 * MS);
        got = v_frame(v, &f3, 200);
    }
    if (!got || v_px(v, &f3, 200, 50) != 0x4d5e6f ||
        v_px(v, &f3, 10, 10) != 0xa1b2c3) {
        g_test_fail();
        goto out;
    }
    v_release(v, &f3);

out:
    v_close(v);
    qtest_quit(qts);
    unlink(sock);
}
#endif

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
    wr(qts, A_ARS_FRM_CONTROL, 0x1000000 | 1);
    wr(qts, A_ARS_CMAP + ARS_CMAP_STRIDE * 7, 0x10203000);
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

/* The top of the arrow Windows 2000 left in the overlay; . is index 0. */
static const char *const ARROW[] = {
    "k.............",
    "kk............",
    "kwkbb.........",
    "kwwkbb........",
    "kwwwkab.......",
};
#define ARROW_X 420
#define ARROW_Y 400
#define OVERLAY_PALETTE 0x1100

/* Overlay pixel (x, y) is line y % 128 of tile 2 * (y / 128) + x / 512. */
static void overlay_put(QTestState *qts, unsigned x, unsigned y, uint8_t v)
{
    unsigned tile = 2 * (y / 128) + x / 512;

    qtest_memwrite(qts, 0x3000000 + tile * 0x10000 + y % 128 * 512 + x % 512,
                   &v, 1);
}

static void overlay_arrow(QTestState *qts)
{
    static const char names[] = ".kwab";
    static const uint8_t index[] = { 0, 0x20, 0xff, 0x29, 0x2a };

    for (unsigned y = 0; y < ARRAY_SIZE(ARROW); y++) {
        for (unsigned x = 0; ARROW[y][x]; x++) {
            overlay_put(qts, ARROW_X + x, ARROW_Y + y,
                        index[strchr(names, ARROW[y][x]) - names]);
        }
    }
}

static void overlay_palette(QTestState *qts, unsigned index, uint32_t rgb)
{
    wr(qts, A_ARS_CMAP + ARS_CMAP_STRIDE * (OVERLAY_PALETTE + index),
       rgb << 8);
}

/* Overlay: colour map from 0x1100 through gamma, 0 clear, cursor above. */
static void scan_out_overlay(void)
{
    QTestState *qts = start();
    g_autofree char *path = NULL;
    g_autofree uint8_t *rgb = NULL;
    uint16_t list[2 * 6];
    unsigned w, h;

    console_setup(qts);
    for (unsigned i = 0; i < ARRAY_SIZE(list); i++) {
        list[i] = GUINT16_TO_LE(0x300 + i);
    }
    qtest_memwrite(qts, 0x1000000, list, sizeof(list));
    wr(qts, A_ARS_OVR_WIDTH_TILE, 0x40);
    wr(qts, A_ARS_OVR_CONTROL,
       0x1000000 | R_ARS_OVR_CONTROL_OVR_DMA_ENABLE_MASK);
    wr(qts, A_ARS_GMAP + ARS_GMAP_STRIDE * 0x0a, 0x80000000);
    overlay_palette(qts, 0x20, 0x0a0b0c);
    overlay_palette(qts, 0xff, 0xfffefd);
    overlay_palette(qts, 0x29, 0x404142);
    overlay_palette(qts, 0x2a, 0x606162);
    /* A pixel of the plane under a clear pixel of the arrow. */
    wr(qts, A_ARS_CMAP + ARS_CMAP_STRIDE * 7, 0x10203000);
    qtest_memwrite(qts, FB + 401 * W + 428, &(uint8_t){ 7 }, 1);
    overlay_arrow(qts);

    rgb = screendump(qts, &w, &h, &path);
    /* The colour map entry passes the gamma map, 0x0a to 0x80 in red. */
    g_assert_cmphex(px(rgb, w, 420, 400), ==, 0x800b0c);
    g_assert_cmphex(px(rgb, w, 421, 402), ==, 0xfffefd);
    g_assert_cmphex(px(rgb, w, 425, 404), ==, 0x404142);
    g_assert_cmphex(px(rgb, w, 423, 402), ==, 0x606162);
    g_assert_cmphex(px(rgb, w, 428, 401), ==, 0x102030);
    g_assert_cmphex(px(rgb, w, 428, 402), ==, 0);
    g_assert_cmphex(px(rgb, w, 419, 400), ==, 0);

    /* The cursor is above a non-zero overlay pixel. */
    wr(qts, A_ARS_CRS_CMAP, 0xff000000);
    wr(qts, A_ARS_CRS_GLYPH, 0x40000000);
    wr(qts, A_ARS_CRS_POS, ARROW_Y << R_ARS_CRS_POS_Y_SHIFT | ARROW_X);
    wr(qts, A_ARS_CRS_CTL, R_ARS_CRS_CTL_SHOW_MASK);
    g_free(rgb);
    rgb = screendump(qts, &w, &h, &path);
    g_assert_cmphex(px(rgb, w, 420, 400), ==, 0xff0000);
    g_assert_cmphex(px(rgb, w, 421, 402), ==, 0xfffefd);

    /* With the fetch off the overlay is not drawn. */
    wr(qts, A_ARS_CRS_CTL, 0);
    wr(qts, A_ARS_OVR_CONTROL, 0x1000000);
    g_free(rgb);
    rgb = screendump(qts, &w, &h, &path);
    g_assert_cmphex(px(rgb, w, 420, 400), ==, 0);
    g_assert_cmphex(px(rgb, w, 428, 401), ==, 0x102030);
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
    wr(qts, A_ARS_FRM_CONTROL, 0x1000000 | 1);
    wr(qts, A_ARS_CMAP + ARS_CMAP_STRIDE * 7, 0x10203000);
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
    wr(qts, A_ARS_MODE_REGS, 0x17 | 1 << 10);
    wr(qts, A_ARS_FRM_SIZE_TILE, 0x40 | 2 << 13);
    wr(qts, A_ARS_FRM_SIZE_PIXEL, 4 << 16);
    window(qts, 256, 4);
    qtest_memwrite(qts, FB + 4 * 3, &pix, 4);
    rgb = screendump(qts, &w, &h, &path);
    g_assert_cmpuint(w, ==, 256);
    g_assert_cmpuint(h, ==, 4);
    g_assert_cmphex(px(rgb, w, 3, 0), ==, 0x112233);

    /* A partial second tile column: 1 column and 4 * 32 bytes is 640. */
    wr(qts, A_ARS_MODE_REGS, 3 | 1 << 10);
    wr(qts, A_ARS_FRM_SIZE_TILE, 0x24);
    wr(qts, A_ARS_FRM_SIZE_PIXEL, 480 << 16);
    window(qts, 640, 480);
    wr(qts, A_ARS_FRM_CONTROL, 0x1000000 | 1);
    wr(qts, A_ARS_CMAP + ARS_CMAP_STRIDE * 5, 0x0a0b0c00);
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

/*
 * Linux's 640 by 480 console: two whole columns, height 480, linear at
 * 0x7800000. A rounded width register packs the lines at the shown width.
 */
static void scan_out_narrow(void)
{
    QTestState *qts = start();
    g_autofree char *path = NULL;
    g_autofree uint8_t *rgb = NULL;
    uint8_t pix[3] = { 1, 2, 3 };
    unsigned w, h;

    console_setup(qts);
    wr(qts, A_ARS_FRM_SIZE_TILE, 0x40);
    wr(qts, A_ARS_FRM_SIZE_PIXEL, 0x01e00000);
    window(qts, 640, 480);
    wr(qts, A_ARS_FRM_CONTROL, 0x07800003);
    wr(qts, A_ARS_CMAP + ARS_CMAP_STRIDE * 1, 0x10000000);
    wr(qts, A_ARS_CMAP + ARS_CMAP_STRIDE * 2, 0x20000000);
    wr(qts, A_ARS_CMAP + ARS_CMAP_STRIDE * 3, 0x30000000);
    qtest_memwrite(qts, 0x7800000 + 639, &pix[0], 1);
    qtest_memwrite(qts, 0x7800000 + 640, &pix[1], 1);
    qtest_memwrite(qts, 0x7800000 + 1024, &pix[2], 1);
    rgb = screendump(qts, &w, &h, &path);
    g_assert_cmpuint(w, ==, 640);
    g_assert_cmpuint(h, ==, 480);
    g_assert_cmphex(px(rgb, w, 639, 0), ==, 0x100000);
    g_assert_cmphex(px(rgb, w, 0, 1), ==, 0x200000);
    g_assert_cmphex(px(rgb, w, 1024 - 640, 1), ==, 0x300000);
    /* The exact width register keeps the column pitch: row 1 is at 1024. */
    wr(qts, A_ARS_FRM_SIZE_TILE, 0x24);
    g_free(rgb);
    rgb = screendump(qts, &w, &h, &path);
    g_assert_cmphex(px(rgb, w, 0, 1), ==, 0x300000);
    unlink(path);
    qtest_quit(qts);
}

/* A mode set writes the totals as 0 first: that is not a pixel format. */
static void scan_out_totals_not_set(void)
{
    QTestState *qts = start();
    g_autofree char *path = NULL;
    g_autofree char *contents = NULL;
    unsigned w, h;

    console_setup(qts);
    wr(qts, A_ARS_VT_XYMAX, 0);
    g_free(screendump(qts, &w, &h, &path));
    /* A bad mode word, which is a format, logs; the log is in order. */
    window(qts, W, H);
    wr(qts, A_ARS_MODE_REGS, 0);
    g_free(screendump(qts, &w, &h, &path));
    g_assert_true(log_has("pixel format that is not scanned out (3)"));
    g_assert_true(g_file_get_contents(log_path, &contents, NULL, NULL));
    g_assert_null(strstr(contents, "scanned out (4)"));
    unlink(path);
    qtest_quit(qts);
}

/* The retrace period follows the dot clock the guest programs. */
static void dot_clock_frame(void)
{
    QTestState *qts = start();

    qtest_irq_intercept_in(qts, COBALT);
    /* 27 MHz * 35 / 6 / 4 and 1312 by 800: 26.7 ms a frame. */
    wr(qts, A_ARS_DOTCLOCK, 0x00108522);
    wr(qts, A_ARS_VT_XYMAX,
       800 << R_ARS_VT_XYMAX_VT_MAXY_SHIFT |
           1312 << R_ARS_VT_XYMAX_VT_MAXX_SHIFT);
    qtest_clock_step(qts, 20 * MS);
    g_assert_cmphex(qtest_readl(qts, RETRACE) &
                    R_ARS_RETRACE_STATUS_FRAME_END_MASK, ==, 0);
    g_assert_false(qtest_get_irq(qts, 24));
    qtest_clock_step(qts, 8 * MS);
    g_assert_cmphex(qtest_readl(qts, RETRACE) &
                    R_ARS_RETRACE_STATUS_FRAME_END_MASK, ==,
                    R_ARS_RETRACE_STATUS_FRAME_END_MASK);
    g_assert_true(qtest_get_irq(qts, 24));
    qtest_quit(qts);
}

/* The flat-panel bus as the PROM and the NT miniport drive it. */
#define PANEL_ADDR_WRITE 0x70
#define PANEL_ADDR_READ 0x71
#define PANEL_POWER 0x04

static bool sda_high(QTestState *qts)
{
    return !(rd(qts, A_ARS_I2CFP) & R_ARS_I2CFP_SDA_MASK);
}

/* Both lines are set from the master's side; 1 pulls the line low. */
static void lines(QTestState *qts, unsigned scl_low, unsigned sda_low)
{
    wr(qts, A_ARS_I2CFP, (scl_low << R_ARS_I2CFP_SCL_SHIFT) |
                         (sda_low << R_ARS_I2CFP_SDA_SHIFT));
}

static void i2c_start(QTestState *qts)
{
    lines(qts, 1, 0);
    lines(qts, 0, 0);
    lines(qts, 0, 1);
    lines(qts, 1, 1);
}

static void i2c_stop(QTestState *qts)
{
    lines(qts, 1, 1);
    lines(qts, 0, 1);
    lines(qts, 0, 0);
}

static void i2c_bit_out(QTestState *qts, bool bit)
{
    lines(qts, 1, !bit);
    lines(qts, 0, !bit);
    lines(qts, 1, !bit);
}

static bool i2c_bit_in(QTestState *qts)
{
    bool bit;

    lines(qts, 1, 0);
    lines(qts, 0, 0);
    bit = sda_high(qts);
    lines(qts, 1, 0);
    return bit;
}

static bool i2c_write_byte(QTestState *qts, uint8_t byte)
{
    for (int i = 7; i >= 0; i--) {
        i2c_bit_out(qts, (byte >> i) & 1);
    }
    return !i2c_bit_in(qts);
}

static uint8_t i2c_read_byte(QTestState *qts, bool ack)
{
    uint8_t v = 0;

    for (int i = 0; i < 8; i++) {
        v = (v << 1) | i2c_bit_in(qts);
    }
    i2c_bit_out(qts, !ack);
    return v;
}

/* The status read: -1 when the address is not acknowledged. */
static int panel_status(QTestState *qts)
{
    int v = -1;

    i2c_start(qts);
    if (i2c_write_byte(qts, PANEL_ADDR_READ)) {
        v = i2c_read_byte(qts, false);
    }
    i2c_stop(qts);
    return v;
}

static bool panel_set(QTestState *qts, uint8_t status)
{
    bool ok;

    i2c_start(qts);
    ok = i2c_write_byte(qts, PANEL_ADDR_WRITE) && i2c_write_byte(qts, status);
    i2c_stop(qts);
    return ok;
}

/* The PROM and NT read bits 7:5 as the panel id; 5 is the 1600SW. */
static void panel_status_byte(void)
{
    QTestState *qts = start_with("-global sgi-arsenic.x-panel-id=5");

    g_assert_cmphex(panel_status(qts), ==, 0xa0);
    qtest_quit(qts);

    qts = start();
    g_assert_cmpint(panel_status(qts), ==, -1);
    qtest_quit(qts);
}

/* Only bit 2 is written, and a reset clears it. The id stays. */
static void panel_power_bit(void)
{
    QTestState *qts = start_with("-global sgi-arsenic.x-panel-id=5");

    g_assert_true(panel_set(qts, 0xff));
    g_assert_cmphex(panel_status(qts), ==, 0xa4);
    qtest_outb(qts, 0xcf9, 0x06);
    qtest_qmp_eventwait(qts, "RESET");
    g_assert_cmphex(panel_status(qts), ==, 0xa0);
    qtest_quit(qts);
}

/*
 * Devices no record puts on the bus do not answer; a panel without a product
 * has no EDID store.
 */
static void panel_other_addresses(void)
{
    static const uint8_t addrs[] = { 0x72, 0xa4, 0xa8, 0x30, 0x31 };
    static const uint8_t edid_addrs[] = { 0xa0, 0xa2, 0xa6 };
    QTestState *qts = start_with("-global sgi-arsenic.x-panel-id=5");

    for (unsigned i = 0; i < ARRAY_SIZE(addrs); i++) {
        i2c_start(qts);
        g_assert_false(i2c_write_byte(qts, addrs[i]));
        i2c_stop(qts);
    }
    qtest_quit(qts);

    qts = start_with("-global sgi-arsenic.x-panel-id=3");
    for (unsigned i = 0; i < ARRAY_SIZE(edid_addrs); i++) {
        i2c_start(qts);
        g_assert_false(i2c_write_byte(qts, edid_addrs[i]));
        i2c_stop(qts);
    }
    qtest_quit(qts);
}

/*
 * The miniport's EDID read: the offset, then a repeated start and the read
 * address. False where the device does not acknowledge.
 */
static bool edid_read(QTestState *qts, uint8_t addr, uint8_t off,
                      uint8_t *buf, size_t len)
{
    bool ok;

    i2c_start(qts);
    ok = i2c_write_byte(qts, addr) && i2c_write_byte(qts, off);
    if (ok) {
        i2c_start(qts);
        ok = i2c_write_byte(qts, addr | 1);
    }
    for (size_t i = 0; ok && i < len; i++) {
        buf[i] = i2c_read_byte(qts, i + 1 < len);
    }
    i2c_stop(qts);
    return ok;
}

static unsigned byte_sum(const uint8_t *buf, size_t len)
{
    unsigned sum = 0;

    for (size_t i = 0; i < len; i++) {
        sum += buf[i];
    }
    return sum & 0xff;
}

/* What both programs test, and the geometry the 1600SW has. */
static void panel_edid(void)
{
    static const uint8_t addrs[] = { 0xa2, 0xa6, 0xa0 };
    static const uint8_t header[] = {
        0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0
    };
    QTestState *qts = start_with("-global sgi-arsenic.x-panel-id=5");
    uint8_t e[256], again[128];

    for (unsigned i = 0; i < ARRAY_SIZE(addrs); i++) {
        g_assert_true(edid_read(qts, addrs[i], 0, e, 256));
        g_assert_cmpmem(e, 8, header, 8);
        g_assert_cmpuint(byte_sum(e, 128), ==, 0);
        g_assert_cmpuint(byte_sum(e, 256), ==, 0);
        g_assert_cmpuint(e[0x12], ==, 1);
        g_assert_cmpuint(e[0x13], ==, 3);
        g_assert_cmpuint(e[8], ==, 0x4c);
        g_assert_cmpuint(e[9], ==, 0xe9);
        g_assert_cmpuint(e[0x15], ==, 37);
        g_assert_cmpuint(e[0x16], ==, 24);
        g_assert_cmpuint(e[56] | ((e[58] >> 4) << 8), ==, 1600);
        g_assert_cmpuint(e[59] | ((e[61] >> 4) << 8), ==, 1024);
    }
    /* The offset byte moves the read, as ColorLock's read of block 1 needs. */
    g_assert_true(edid_read(qts, 0xa2, 0x80, again, 128));
    g_assert_cmpmem(again, 128, e + 128, 128);
    g_assert_true(edid_read(qts, 0xa2, 0x12, again, 2));
    g_assert_cmpuint(again[0], ==, 1);
    g_assert_cmpuint(again[1], ==, 3);
    qtest_quit(qts);
}

/* The write path is not modelled: the data byte is refused and logged. */
static void panel_edid_write_refused(void)
{
    QTestState *qts = start_with("-global sgi-arsenic.x-panel-id=5");
    uint8_t b;

    i2c_start(qts);
    g_assert_true(i2c_write_byte(qts, 0xa2));
    g_assert_true(i2c_write_byte(qts, 0x12));
    g_assert_false(i2c_write_byte(qts, 0x55));
    i2c_stop(qts);
    g_assert_true(log_has("flat-panel bus byte 0x55 refused"));
    g_assert_true(edid_read(qts, 0xa2, 0x12, &b, 1));
    g_assert_cmpuint(b, ==, 1);
    qtest_quit(qts);
}

#define PANEL_MACHINE "-machine visws320 -nic none " \
                      "-global sgi-arsenic.x-panel-id=5"

/* Moves a running guest to a new instance; the caller quits both. */
static QTestState *panel_move(QTestState *from, const char *dir,
                              const char *extra)
{
    g_autofree char *uri = g_strdup_printf("unix:%s/migration.sock", dir);
    QTestState *to = qtest_initf("%s %s -incoming defer", PANEL_MACHINE, extra);

    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    return to;
}

static unsigned i2c_bits_in(QTestState *qts, unsigned n)
{
    unsigned v = 0;

    while (n--) {
        v = (v << 1) | i2c_bit_in(qts);
    }
    return v;
}

/* A transfer cut in two by a migration carries on at the destination. */
static void panel_migrate_mid_transfer(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-arsenic-xfer-XXXXXX", NULL);
    QTestState *from = qtest_initf("%s", PANEL_MACHINE);
    QTestState *to;
    unsigned hi, lo;

    /* After the offset byte, a second data byte is still refused. */
    i2c_start(from);
    g_assert_true(i2c_write_byte(from, 0xa2));
    g_assert_true(i2c_write_byte(from, 0x12));
    to = panel_move(from, dir, "");
    g_assert_false(i2c_write_byte(to, 0x55));
    i2c_stop(to);
    qtest_quit(from);
    qtest_quit(to);

    /* Halfway through the second byte of a read, then on to the third. */
    from = qtest_initf("%s", PANEL_MACHINE);
    i2c_start(from);
    g_assert_true(i2c_write_byte(from, 0xa2));
    g_assert_true(i2c_write_byte(from, 0x12));
    i2c_start(from);
    g_assert_true(i2c_write_byte(from, 0xa3));
    g_assert_cmphex(i2c_read_byte(from, true), ==, 0x01);
    hi = i2c_bits_in(from, 4);
    to = panel_move(from, dir, "");
    lo = i2c_bits_in(to, 4);
    g_assert_cmphex((hi << 4) | lo, ==, 0x03);
    i2c_bit_out(to, false);
    g_assert_cmphex(i2c_read_byte(to, false), ==, 0x80);
    i2c_stop(to);
    qtest_quit(from);
    qtest_quit(to);
    g_rmdir(dir);
}

/* The brightness part as the panel library drives it. */
#define POT_ADDR 0x50

static bool pot_write(QTestState *qts, unsigned channel, uint8_t level)
{
    bool ok;

    i2c_start(qts);
    ok = i2c_write_byte(qts, POT_ADDR) &&
         i2c_write_byte(qts, (channel | 0x28) << 2) &&
         i2c_write_byte(qts, level);
    i2c_stop(qts);
    return ok;
}

static bool pot_store(QTestState *qts, unsigned channel)
{
    bool ok;

    i2c_start(qts);
    ok = i2c_write_byte(qts, POT_ADDR) &&
         i2c_write_byte(qts, ((channel | 0xf8) << 2) & 0xff);
    i2c_stop(qts);
    return ok;
}

/* A read with no repeated start, the byte acknowledged; -1 if refused. */
static int pot_get(QTestState *qts, unsigned channel)
{
    int v = -1;

    i2c_start(qts);
    if (i2c_write_byte(qts, POT_ADDR) &&
        i2c_write_byte(qts, (channel | 0x24) << 2)) {
        v = i2c_read_byte(qts, true);
    }
    i2c_stop(qts);
    return v;
}

/* Two wipers, kept apart; a reset reloads what was stored, not what was set. */
static void panel_brightness(void)
{
    QTestState *qts = start_with("-global sgi-arsenic.x-panel-id=5");

    g_assert_cmpint(pot_get(qts, 1), ==, 0);
    g_assert_true(pot_write(qts, 1, 0x2a));
    g_assert_true(pot_store(qts, 1));
    g_assert_true(pot_write(qts, 0, 0x15));
    g_assert_cmpint(pot_get(qts, 1), ==, 0x2a);
    g_assert_cmpint(pot_get(qts, 0), ==, 0x15);
    g_assert_cmphex(panel_status(qts), ==, 0xa0);
    qtest_outb(qts, 0xcf9, 0x06);
    qtest_qmp_eventwait(qts, "RESET");
    g_assert_cmpint(pot_get(qts, 1), ==, 0x2a);
    g_assert_cmpint(pot_get(qts, 0), ==, 0);
    qtest_quit(qts);
}

/* Only 0x50, only on the 1600SW, and only what the library sends. */
static void panel_brightness_refusals(void)
{
    QTestState *qts = start_with("-global sgi-arsenic.x-panel-id=5");

    i2c_start(qts);
    g_assert_false(i2c_write_byte(qts, 0x51));
    i2c_stop(qts);
    /* The O2 kernel's data-register read, a level above 0x3f. */
    i2c_start(qts);
    g_assert_true(i2c_write_byte(qts, POT_ADDR));
    g_assert_false(i2c_write_byte(qts, 0xb0));
    i2c_stop(qts);
    g_assert_true(log_has("flat-panel bus byte 0xb0 refused"));
    i2c_start(qts);
    g_assert_true(i2c_write_byte(qts, POT_ADDR));
    g_assert_true(i2c_write_byte(qts, 0xa0));
    g_assert_false(i2c_write_byte(qts, 0x40));
    i2c_stop(qts);
    g_assert_true(log_has("flat-panel bus byte 0x40 refused"));
    g_assert_cmpint(pot_get(qts, 0), ==, 0);
    qtest_quit(qts);

    qts = start_with("-global sgi-arsenic.x-panel-id=3");
    i2c_start(qts);
    g_assert_false(i2c_write_byte(qts, POT_ADDR));
    i2c_stop(qts);
    qtest_quit(qts);
}

/* A sensor read cut in half by a migration carries on at the fourth byte. */
static void panel_migrate_sensor_read(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-arsenic-sns-XXXXXX", NULL);
    QTestState *from = qtest_initf("%s -global sgi-arsenic.x-panel-sensor=on",
                                   PANEL_MACHINE);
    QTestState *to;
    unsigned first[2];

    i2c_start(from);
    g_assert_true(i2c_write_byte(from, 0x30));
    g_assert_true(i2c_write_byte(from, 0x0a));
    i2c_stop(from);
    i2c_start(from);
    g_assert_true(i2c_write_byte(from, 0x31));
    first[0] = i2c_read_byte(from, true);
    first[1] = i2c_read_byte(from, true);
    to = panel_move(from, dir, "-global sgi-arsenic.x-panel-sensor=on");
    g_assert_cmphex(first[0] | first[1], ==, 0);
    g_assert_cmphex(i2c_read_byte(to, true), ==, 0x01);
    g_assert_cmphex(i2c_read_byte(to, true), ==, 0x00);
    i2c_stop(to);
    g_assert_cmphex(panel_status(to), ==, 0xa0);
    qtest_quit(from);
    qtest_quit(to);
    g_rmdir(dir);
}

/*
 * A read instruction cut off before its acknowledge still sends the wiper of
 * the channel it named.
 */
static void panel_migrate_pot_read(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-arsenic-pot-XXXXXX", NULL);
    QTestState *from = qtest_initf("%s", PANEL_MACHINE);
    QTestState *to;

    g_assert_true(pot_write(from, 1, 0x2a));
    g_assert_true(pot_write(from, 0, 0x15));
    i2c_start(from);
    g_assert_true(i2c_write_byte(from, POT_ADDR));
    for (int i = 7; i >= 0; i--) {
        i2c_bit_out(from, (((1 | 0x24) << 2) >> i) & 1);
    }
    to = panel_move(from, dir, "");
    g_assert_false(i2c_bit_in(to));
    g_assert_cmphex(i2c_read_byte(to, true), ==, 0x2a);
    i2c_stop(to);
    qtest_quit(from);
    qtest_quit(to);
    g_rmdir(dir);
}

/* ColorLock's exchange: one command, then four bytes, if one is clipped on. */
static void panel_sensor(void)
{
    QTestState *qts = start_with("-global sgi-arsenic.x-panel-id=5 "
                                 "-global sgi-arsenic.x-panel-sensor=on");
    static const uint8_t cmds[] = { 0x00, 0x0a };
    uint32_t reading = 0;

    for (unsigned i = 0; i < ARRAY_SIZE(cmds); i++) {
        i2c_start(qts);
        g_assert_true(i2c_write_byte(qts, 0x30));
        g_assert_true(i2c_write_byte(qts, cmds[i]));
        i2c_stop(qts);
        i2c_start(qts);
        g_assert_true(i2c_write_byte(qts, 0x31));
        reading = 0;
        for (unsigned n = 0; n < 4; n++) {
            reading = (reading << 8) | i2c_read_byte(qts, true);
        }
        i2c_stop(qts);
        /* A zero would be a division by zero in the application. */
        g_assert_cmphex(reading, ==, 0x100);
    }
    g_assert_cmphex(panel_status(qts), ==, 0xa0);
    i2c_start(qts);
    g_assert_true(i2c_write_byte(qts, 0x30));
    g_assert_false(i2c_write_byte(qts, 0x05));
    i2c_stop(qts);
    g_assert_true(log_has("flat-panel bus byte 0x05 refused"));
    qtest_quit(qts);
}

/* The sensor port exists on the 1600SW alone, so the property needs id 5. */
static void panel_sensor_needs_the_1600sw(void)
{
    if (!g_test_subprocess()) {
        g_test_trap_subprocess(NULL, 0, 0);
        g_test_trap_assert_failed();
        g_test_trap_assert_stderr("*x-panel-sensor needs x-panel-id 5*");
        return;
    }
    qtest_quit(start_with("-global sgi-arsenic.x-panel-id=3 "
                          "-global sgi-arsenic.x-panel-sensor=on"));
}

/* Bit 2, the EDID pointer and the wipers survive a migration. */
static void panel_migrate(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-arsenic-panel-XXXXXX", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s/migration.sock", dir);
    const char *machine = "-machine visws320 -nic none "
                          "-global sgi-arsenic.x-panel-id=5";
    QTestState *from = qtest_initf("%s", machine);
    QTestState *to = qtest_initf("%s -incoming defer", machine);

    uint8_t e[2], now;

    g_assert_true(panel_set(from, PANEL_POWER));
    /* The EDID pointer is left at 0x14 for a read that names no offset. */
    g_assert_true(edid_read(from, 0xa2, 0x12, e, 2));
    g_assert_true(pot_write(from, 1, 0x2a));
    g_assert_true(pot_write(from, 0, 0x15));
    g_assert_true(pot_store(from, 0));
    g_assert_true(pot_write(from, 0, 0x16));
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    g_assert_cmphex(panel_status(to), ==, 0xa4);
    i2c_start(to);
    g_assert_true(i2c_write_byte(to, 0xa3));
    now = i2c_read_byte(to, false);
    i2c_stop(to);
    g_assert_cmphex(now, ==, 0x80);
    g_assert_cmpint(pot_get(to, 1), ==, 0x2a);
    g_assert_cmpint(pot_get(to, 0), ==, 0x16);
    qtest_outb(to, 0xcf9, 0x06);
    qtest_qmp_eventwait(to, "RESET");
    g_assert_cmpint(pot_get(to, 0), ==, 0x15);
    qtest_quit(from);
    qtest_quit(to);
    g_rmdir(dir);
}

static void reset(void)
{
    QTestState *qts = start();

    wr(qts, A_ARS_FRM_CONTROL, 3);
    wr(qts, A_ARS_CRS_POS, 0x1234);
    qtest_outb(qts, 0xcf9, 0x06);
    qtest_qmp_eventwait(qts, "RESET");
    g_assert_cmphex(rd(qts, A_ARS_FRM_CONTROL), ==, 0);
    g_assert_cmphex(rd(qts, A_ARS_FRM_INHWCTRL) &
                    R_ARS_FRM_INHWCTRL_FRM_DMA_ENABLE_MASK, ==, 0);
    g_assert_cmphex(rd(qts, A_ARS_CRS_POS), ==, 0);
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
    qtest_add_func("/sgi-arsenic/scan-line-interrupts",
                   scan_line_interrupts);
    qtest_add_func("/sgi-arsenic/scan-line-edges", scan_line_edges);
    qtest_add_func("/sgi-arsenic/register-walk", register_walk);
    qtest_add_func("/sgi-arsenic/scan-out-linear", scan_out_linear);
    qtest_add_func("/sgi-arsenic/scan-out-cursor", scan_out_cursor);
#ifndef _WIN32
    qtest_add_func("/sgi-arsenic/cursor-is-reported", cursor_is_reported);
    qtest_add_func("/sgi-arsenic/plain-requests-refresh",
                   plain_requests_refresh);
#endif
    qtest_add_func("/sgi-arsenic/scan-out-tiled", scan_out_tiled);
    qtest_add_func("/sgi-arsenic/scan-out-overlay", scan_out_overlay);
    qtest_add_func("/sgi-arsenic/scan-out-not-ram", scan_out_not_ram);
    qtest_add_func("/sgi-arsenic/scan-out-depths", scan_out_depths);
    qtest_add_func("/sgi-arsenic/scan-out-narrow", scan_out_narrow);
    qtest_add_func("/sgi-arsenic/scan-out-totals-not-set",
                   scan_out_totals_not_set);
    qtest_add_func("/sgi-arsenic/dot-clock-frame", dot_clock_frame);
    qtest_add_func("/sgi-arsenic/reset", reset);
    qtest_add_func("/sgi-arsenic/panel-status-byte", panel_status_byte);
    qtest_add_func("/sgi-arsenic/panel-power-bit", panel_power_bit);
    qtest_add_func("/sgi-arsenic/panel-other-addresses",
                   panel_other_addresses);
    qtest_add_func("/sgi-arsenic/panel-edid", panel_edid);
    qtest_add_func("/sgi-arsenic/panel-edid-write-refused",
                   panel_edid_write_refused);
    qtest_add_func("/sgi-arsenic/panel-brightness", panel_brightness);
    qtest_add_func("/sgi-arsenic/panel-brightness-refusals",
                   panel_brightness_refusals);
    qtest_add_func("/sgi-arsenic/panel-sensor", panel_sensor);
    qtest_add_func("/sgi-arsenic/panel-migrate", panel_migrate);
    qtest_add_func("/sgi-arsenic/panel-migrate-pot-read",
                   panel_migrate_pot_read);
    qtest_add_func("/sgi-arsenic/panel-migrate-sensor-read",
                   panel_migrate_sensor_read);
    qtest_add_func("/sgi-arsenic/panel-sensor-needs-the-1600sw",
                   panel_sensor_needs_the_1600sw);
    qtest_add_func("/sgi-arsenic/panel-migrate-mid-transfer",
                   panel_migrate_mid_transfer);
    ret = g_test_run();
    for (unsigned i = 0; i < serial; i++) {
        g_autofree char *log = g_strdup_printf("%s/log-%u", tmp_dir, i);
        g_autofree char *shot = g_strdup_printf("%s/shot-%u.ppm", tmp_dir, i);

        unlink(log);
        unlink(shot);
    }
    g_autofree char *qlog = g_strdup_printf("%s/qlog-edges", tmp_dir);

    unlink(qlog);
    rmdir(tmp_dir);
    return ret;
}
