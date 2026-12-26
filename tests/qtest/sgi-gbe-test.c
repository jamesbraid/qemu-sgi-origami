/* SPDX-License-Identifier: BSD-3-Clause */
/* Synthetic register, clock and framebuffer fixtures, not SGI captures. */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/units.h"
#include "libqtest.h"
#include "memtx.h"
#include "qobject/qdict.h"
#include "sgi-migrate.h"
#include "sgi-mips-emit.h"
#include "sgi-launch.h"
#include <glib/gstdio.h>

#define BASE 0x16000000u
#define PATH "/machine/peripheral/gbe"
#define VC(n) (0x80000 + (n) * 4)
#define VC_MASK 0x00ffffffu
#define VT(n) (0x10000 + (n) * 4)
#define WID(n) (0x48000 + (n) * 4)
#define CMAP(n) (0x50000 + (n) * 4)
#define GMAP(n) (0x60000 + (n) * 4)
#define LIST 0x40010000u
#define TILE 0x40020000u

static uint32_t rd(QTestState *q, unsigned a)
{
    return qtest_readl(q, BASE + a);
}

static void set_timing_output_link(QTestState *q, unsigned n,
                                   const char *link)
{
    g_autofree char *property = g_strdup_printf("timing[%u]", n);

    qtest_qmp_assert_success(q,
        "{'execute':'qom-set','arguments':{'path':%s,'property':%s,"
        "'value':%s}}", PATH, property, link);
}

static void wr(QTestState *q, unsigned a, uint32_t v)
{
    qtest_writel(q, BASE + a, v);
}

static QTestState *start_view(bool legacy, const char *memory,
                               const char *extra)
{
    QTestState *q = qtest_initf("-M none -cpu R10000 -m %s -display none "
        "-device sgi-o2-gbe,id=gbe,functional-display=on,dma-view=%s,"
        "ram=/objects/ram/ram[0] %s", memory,
        legacy ? "legacy-software" : "crime-1.5", extra);
    qtest_sysbus_mmio_map(q, PATH, 0, BASE);
    return q;
}

static QTestState *start(const char *extra)
{
    return start_view(false, "64M", extra);
}

/* 97 clocks x 67 lines at 10 MHz; visible 31 x 4, producer 31 x 4. */
static void mode(QTestState *q)
{
    wr(q, VT(1), 97 | 67 << 12);
    wr(q, VT(4), 4 | 5 << 12);
    wr(q, VT(15), 31 << 12);
    wr(q, VT(16), 4 << 12);
    wr(q, VT(13), 10 | 78 << 12);
    wr(q, VT(14), 4);
    wr(q, VT(17), 77 | (uint32_t)(-63 & 4095) << 12);
    wr(q, VT(18), 43 | (uint32_t)(-62 & 4095) << 12);
    wr(q, 0, 3u << 28);
    wr(q, 4, 3 | 3u << 14 | 1u << 20); /* VCO 80 MHz / 8. */
}

static void palette(QTestState *q)
{
    for (unsigned i = 0; i < 256; i++) {
        wr(q, GMAP(i), i << 24 | i << 16 | i << 8);
    }
    wr(q, WID(0), 3 | 5 << 2);
}

static void descriptor(QTestState *q, unsigned slot, uint16_t value)
{
    uint8_t b[2];
    stw_be_p(b, value);
    qtest_memwrite(q, LIST - 0x40000000 + slot * 2, b, 2);
}

static void pixel(QTestState *q, unsigned off, uint32_t value)
{
    uint8_t b[4];
    stl_be_p(b, value);
    qtest_memwrite(q, TILE - 0x40000000 + off, b, 4);
}

static uint32_t screen(QTestState *q, unsigned w, unsigned h,
                       unsigned x, unsigned y)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-gbe-screen-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "screen.ppm", NULL);
    g_autofree char *header = g_strdup_printf("P6\n%u %u\n255\n", w, h);
    g_autofree char *data = NULL;
    gsize size;
    const uint8_t *p;
    unsigned stride = QEMU_ALIGN_UP(w * 3, 4);
    qtest_qmp_assert_success(q,
        "{'execute':'screendump','arguments':{'filename':%s}}", path);
    g_assert_true(g_file_get_contents(path, &data, &size, NULL));
    g_assert_cmpuint(size, ==, strlen(header) + stride * h);
    g_assert_cmpmem(data, strlen(header), header, strlen(header));
    p = (uint8_t *)data + strlen(header) + y * stride + x * 3;
    uint32_t result = p[0] << 16 | p[1] << 8 | p[2];
    g_unlink(path);
    g_rmdir(dir);
    return result;
}

static void frame(QTestState *q)
{
    qtest_clock_step(q, 650000);
}

static void setup(QTestState *q)
{
    mode(q);
    palette(q);
    descriptor(q, 0, TILE >> 16);
    wr(q, 0x30000, 2 << 13 | 1 << 5);
    wr(q, 0x30004, 128 << 16);
    wr(q, 0x3000c, LIST | 1);
    wr(q, VT(0), 0);
    frame(q);
}

static void capture_values(QTestState *q, uint32_t horizontal,
                            uint32_t vertical)
{
    g_assert_cmphex(rd(q, VC(0)) & VC_MASK, ==, horizontal);
    g_assert_cmphex(rd(q, VC(1)) & VC_MASK, ==, vertical);
}

static void test_capture_registers(void)
{
    const uint32_t values[] = {
        0, 0x00000fff, 0x00fff000, 0x00ffffff,
        0x00555555, 0x00a5312c, 0x0012ca53, 0x003d7e46,
    };

    for (unsigned functional = 0; functional < 2; functional++) {
        QTestState *q;

        if (functional) {
            q = start("");
        } else {
            q = qtest_init("-M none -cpu R10000 -display none "
                           "-device sgi-o2-gbe,id=gbe");
            qtest_sysbus_mmio_map(q, PATH, 0, BASE);
        }
        capture_values(q, 0, 0);
        for (unsigned i = 0; i < ARRAY_SIZE(values); i++) {
            wr(q, VC(0), values[i]);
            wr(q, VC(1), values[ARRAY_SIZE(values) - 1 - i]);
            capture_values(q, values[i], values[ARRAY_SIZE(values) - 1 - i]);
        }
        for (unsigned word = 0; word < 2; word++) {
            wr(q, VC(word ^ 1), 0x00c87654);
            for (unsigned field = 0; field < 2; field++) {
                wr(q, VC(word), 0x987u << (12 * field));
                g_assert_cmphex(rd(q, VC(word)) & VC_MASK, ==,
                                0x987u << (12 * field));
                g_assert_cmphex(rd(q, VC(word ^ 1)) & VC_MASK, ==, 0x00c87654);
            }
            for (unsigned upper = 0; upper < 256; upper += 85) {
                wr(q, VC(word), (upper << 24) | 0x003d7e46);
                g_assert_cmphex(rd(q, VC(word)) & VC_MASK, ==, 0x003d7e46);
                /* Unused-bit zeros are model policy, not silicon data. */
                g_assert_cmphex(rd(q, VC(word)) & ~VC_MASK, ==, 0);
            }
            wr(q, VC(word), UINT32_MAX);
            g_assert_cmphex(rd(q, VC(word)) & VC_MASK, ==, VC_MASK);
        }
        wr(q, VC(0), 0x00a5312c);
        wr(q, VC(1), 0x003d7e46);
        qtest_system_reset(q);
        capture_values(q, 0, 0);
        qtest_quit(q);
    }
}

static void capture_control_reset(QTestState *q)
{
    g_assert_cmphex(rd(q, VC(2)), ==, 0x6);
    g_assert_cmphex(rd(q, VC(3)), ==, 0x10);
    for (unsigned word = 4; word < 8; word++) {
        g_assert_cmphex(rd(q, VC(word)), ==, 0);
    }
}

static void test_capture_control(void)
{
    g_autofree char *dir = g_dir_make_tmp("gbe-capture-ctl-XXXXXX", NULL);
    g_autofree char *log = g_build_filename(dir, "qemu.log", NULL);
    g_autofree char *extra = g_strdup_printf("-d guest_errors,unimp -D %s",
                                             log);
    g_autofree char *text = NULL;
    QTestState *q = qtest_initf("-M none -cpu R10000 -display none "
                                "-device sgi-o2-gbe,id=gbe %s", extra);

    qtest_sysbus_mmio_map(q, PATH, 0, BASE);
    capture_control_reset(q);

    /* VC_2 keeps bits 4:0. */
    wr(q, VC(2), 0xffffffe0 | 0x1a);
    g_assert_cmphex(rd(q, VC(2)), ==, 0x1a);
    wr(q, VC(2), 0);
    g_assert_cmphex(rd(q, VC(2)), ==, 0);

    /* VC_3 bit 4 is read-only; the pointer and bits 3:0 are kept. */
    wr(q, VC(3), 0xffffffe0 | 0xc);
    g_assert_cmphex(rd(q, VC(3)), ==, 0xffffffe0 | 0x1c);
    wr(q, VC(3), 0);
    g_assert_cmphex(rd(q, VC(3)), ==, 0x10);

    /* VC_4 to VC_7 keep all 32 bits, each on its own. */
    for (unsigned word = 4; word < 8; word++) {
        wr(q, VC(word), 0x01020304 * word);
    }
    for (unsigned word = 4; word < 8; word++) {
        g_assert_cmphex(rd(q, VC(word)), ==, 0x01020304 * word);
    }
    capture_values(q, 0, 0);

    /* VC_8 is write-only: a write is accepted and a read returns zero. */
    wr(q, VC(8), UINT32_MAX);
    g_assert_cmphex(rd(q, VC(8)), ==, 0);
    g_assert_cmphex(rd(q, VC(7)), ==, 0x01020304 * 7);

    wr(q, VC(2), 0x1f);
    wr(q, VC(3), 0xfffffe0f);
    qtest_system_reset(q);
    capture_control_reset(q);
    qtest_quit(q);

    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    g_assert_nonnull(strstr(text, "read of write-only VC_8"));
    g_assert_nonnull(strstr(text,
                            "unsupported video capture descriptor list DMA"));
    g_unlink(log);
    g_rmdir(dir);
}

/* Only the modes the capture model leaves out are logged. */
static void test_capture_dma_enable_log(void)
{
    static const struct {
        unsigned word;
        uint32_t value;
        const char *logged;
    } cases[] = {
        { 2, 0x1d, NULL },          /* the 2:1 reduction */
        { 2, 0x13, NULL },          /* the flicker filter */
        { 2, 0x05, NULL },          /* the converted format */
        { 3, 0x02, "descriptor list DMA" },
        { 2, 0x1e, NULL },          /* capture DMA off */
        { 2, 0x15, NULL },          /* a modelled capture */
        { 3, 0xfffffe0d, NULL },
    };
    g_autofree char *dir = g_dir_make_tmp("gbe-capture-unimp-XXXXXX", NULL);
    g_autofree char *log = g_build_filename(dir, "qemu.log", NULL);

    for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
        g_autofree char *text = NULL;
        QTestState *q = qtest_initf("-M none -cpu R10000 -display none "
                                    "-device sgi-o2-gbe,id=gbe -d unimp -D %s",
                                    log);

        qtest_sysbus_mmio_map(q, PATH, 0, BASE);
        wr(q, VC(cases[i].word), cases[i].value);
        qtest_quit(q);
        g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
        if (cases[i].logged) {
            g_assert_nonnull(strstr(text, cases[i].logged));
        } else {
            g_assert_null(strstr(text, "video capture"));
        }
        g_unlink(log);
    }
    g_rmdir(dir);
}

#define CAPTURE 0x00100000u             /* RAM offset of the first tile */
#define CAPTURE_ENTRY(n) (0x4010u + (n))    /* its CRIME address, >> 16 */

/* Screen pixel (x, y) of setup()'s mode, whose lines are 31 dots long. */
static void dot(QTestState *q, unsigned x, unsigned y, uint32_t rgb)
{
    pixel(q, (y * 31 + x) * 4, rgb << 8);
}

/* Run the beam until it next enters a raster line. */
static void seek_line(QTestState *q, unsigned line)
{
    while ((rd(q, VT(0)) >> 12 & 0xfff) == line) {
        qtest_clock_step(q, 4000);
    }
    while ((rd(q, VT(0)) >> 12 & 0xfff) != line) {
        qtest_clock_step(q, 4000);
    }
}

/* 4x4 at (2, 0) captured as two 4x2 fields, edges as IRIX programs them. */
static void capture_setup(QTestState *q)
{
    static const uint32_t rows[4][2] = {
        { 0xff0000, 0xffffff }, { 0x0000ff, 0x0000ff },
        { 0x000000, 0x0000ff }, { 0xffffff, 0xff0000 },
    };
    g_autofree uint8_t *fill = g_malloc(0x20000);

    setup(q);
    for (unsigned y = 0; y < 4; y++) {
        for (unsigned x = 0; x < 4; x++) {
            dot(q, 2 + x, y, rows[y][x & 1]);
        }
    }
    memset(fill, 0x69, 0x20000);
    qtest_memwrite(q, CAPTURE, fill, 0x20000);
    wr(q, VC(0), 2 | (2 + 4 + 1) << 12);
    wr(q, VC(1), 0 | (0 + 2 * 2) << 12);
    wr(q, VC(4), CAPTURE_ENTRY(0) << 16 | CAPTURE_ENTRY(1));
    /* A frame at a time from here keeps every write inside blanking. */
    seek_line(q, 9);
}

static void capture_expect(QTestState *q, const uint8_t *want, size_t len)
{
    g_autofree uint8_t *got = g_malloc(len + 1);

    qtest_memread(q, CAPTURE, got, len + 1);
    g_assert_cmpmem(got, len, want, len);
    g_assert_cmphex(got[len], ==, 0x69);
}

/* The two lines of a field, packed, as 1:5:5:5. */
static const uint8_t even_field[] = {
    0x7c, 0x00, 0x7f, 0xff, 0x7c, 0x00, 0x7f, 0xff,
    0x00, 0x00, 0x00, 0x1f, 0x00, 0x00, 0x00, 0x1f,
};
static const uint8_t odd_field[] = {
    0x00, 0x1f, 0x00, 0x1f, 0x00, 0x1f, 0x00, 0x1f,
    0x7f, 0xff, 0x7c, 0x00, 0x7f, 0xff, 0x7c, 0x00,
};

static void test_capture_field(void)
{
    QTestState *q = start("");

    capture_setup(q);
    frame(q);
    capture_expect(q, even_field, 0);
    wr(q, VC(3), 0);
    wr(q, VC(2), 0x11);
    frame(q);
    capture_expect(q, even_field, sizeof(even_field));
    g_assert_cmphex(rd(q, VC(3)), ==, 0x8);
    /* Software clears end of field; the next one sets it again. */
    wr(q, VC(3), 0);
    g_assert_cmphex(rd(q, VC(3)), ==, 0);
    frame(q);
    g_assert_cmphex(rd(q, VC(3)), ==, 0x8);
    wr(q, VC(3), 1);
    frame(q);
    capture_expect(q, odd_field, sizeof(odd_field));
    g_assert_cmphex(rd(q, VC(3)), ==, 0x19);
    qtest_quit(q);
}

/* Without the bypass a pixel is full-range Rec 601 V, Y, U, A. */
static void test_capture_converted(void)
{
    static const uint8_t want[] = {
        /* green, white, red, white */
        0x15, 0x96, 0x2b, 0x00, 0x80, 0xff, 0x80, 0x00,
        0xff, 0x4c, 0x54, 0x00, 0x80, 0xff, 0x80, 0x00,
        /* black, blue, black, blue */
        0x80, 0x00, 0x80, 0x00, 0x6b, 0x1d, 0xff, 0x00,
        0x80, 0x00, 0x80, 0x00, 0x6b, 0x1d, 0xff, 0x00,
    };
    QTestState *q = start("");

    capture_setup(q);
    dot(q, 2, 0, 0x00ff00);
    wr(q, VC(3), 0);
    wr(q, VC(2), 0x1);
    frame(q);
    capture_expect(q, want, sizeof(want));
    g_assert_cmphex(rd(q, VC(3)), ==, 0x8);
    qtest_quit(q);
}

/* Each VC_3 write picks the next field; automatic advance does the rest. */
static void test_capture_sequence(void)
{
    QTestState *q = start("");

    capture_setup(q);
    wr(q, VC(3), 1);
    wr(q, VC(2), 0x15);
    for (unsigned i = 0; i < 4; i++) {
        frame(q);
        g_assert_cmphex(rd(q, VC(3)), ==, i & 1 ? 0x9 : 0x19);
    }
    capture_expect(q, even_field, sizeof(even_field));
    wr(q, VC(3), 0);
    frame(q);
    g_assert_cmphex(rd(q, VC(3)), ==, 0x8);
    qtest_quit(q);
}

/* As IRIX does it: no automatic advance, VC_3 written with the field alone. */
static void test_capture_irix_fields(void)
{
    QTestState *q = start("");

    capture_setup(q);
    wr(q, VC(3), 0);
    wr(q, VC(2), 0x11);
    for (unsigned i = 0; i < 4; i++) {
        unsigned field = i & 1;

        wr(q, VC(3), field);
        frame(q);
        g_assert_cmphex(rd(q, VC(3)), ==, field << 4 | 0x8 | field);
        capture_expect(q, field ? odd_field : even_field,
                       sizeof(even_field));
    }
    /* Status bits are replaced by a write, not cleared by writing 1. */
    wr(q, VC(3), 0xc);
    g_assert_cmphex(rd(q, VC(3)) & 0xc, ==, 0xc);
    wr(q, VC(3), 0);
    g_assert_cmphex(rd(q, VC(3)) & 0xc, ==, 0);
    qtest_quit(q);
}

/* Tile words written once a field has started apply from the next one. */
static void test_capture_latch(void)
{
    QTestState *q = start("");

    capture_setup(q);
    wr(q, VC(3), 0);
    wr(q, VC(2), 0x11);
    /* Line 5 is the blank; line 0 is the first captured one. */
    seek_line(q, 9);
    seek_line(q, 1);
    wr(q, VC(4), CAPTURE_ENTRY(1) << 16);
    seek_line(q, 9);
    capture_expect(q, even_field, sizeof(even_field));
    g_assert_cmphex(qtest_readl(q, CAPTURE + 0x10000), ==, 0x69696969);
    seek_line(q, 9);
    g_assert_cmphex(qtest_readl(q, CAPTURE + 0x10000), ==, 0x7c007fff);
    /* A write after the blank and ahead of the first line is in time. */
    qtest_memset(q, CAPTURE, 0x69, sizeof(even_field) + 1);
    wr(q, VC(4), CAPTURE_ENTRY(0) << 16);
    seek_line(q, 9);
    capture_expect(q, even_field, sizeof(even_field));
    qtest_quit(q);
}

static void capture_one_field(QTestState *q, uint32_t mode, unsigned field,
                              const uint8_t *want, size_t len)
{
    wr(q, VC(3), field);
    wr(q, VC(2), mode);
    frame(q);
    capture_expect(q, want, len);
}

/* The same edges, W doubled by their reading: 2x2 screen pixels a pixel. */
static void test_capture_full_screen(void)
{
    static const uint8_t want[2][4] = {
        { 0x18, 0x50, 0x20, 0x97 }, { 0x45, 0x8e, 0x5d, 0x90 },
    };
    QTestState *q = start("");

    capture_setup(q);
    wr(q, VC(1), 2 << 12);
    for (unsigned f = 0; f < 2; f++) {
        capture_one_field(q, 0x19, f, want[f], sizeof(want[f]));
    }
    qtest_quit(q);
}

/* The specification's line weights, without and with the reduction. */
static void test_capture_flicker(void)
{
    static const uint8_t want[2][16] = {
        { 0x5c, 0x08, 0x5e, 0xff, 0x5c, 0x08, 0x5e, 0xff,
          0x21, 0x10, 0x20, 0x17, 0x21, 0x10, 0x20, 0x17 },
        { 0x20, 0x10, 0x21, 0x1f, 0x20, 0x10, 0x21, 0x1f,
          0x5e, 0xf7, 0x5c, 0x08, 0x5e, 0xf7, 0x5c, 0x08 },
    };
    static const uint8_t full[2][4] = {
        { 0x30, 0xad, 0x41, 0x13 }, { 0x3d, 0x4f, 0x4d, 0x51 },
    };
    QTestState *q = start("");

    capture_setup(q);
    for (unsigned f = 0; f < 2; f++) {
        capture_one_field(q, 0x13, f, want[f], sizeof(want[f]));
    }
    qtest_memset(q, CAPTURE, 0x69, sizeof(want[0]) + 1);
    wr(q, VC(1), 2 << 12);
    for (unsigned f = 0; f < 2; f++) {
        capture_one_field(q, 0x1b, f, full[f], sizeof(full[f]));
    }
    qtest_quit(q);
}

/* A zero first tile is the driver's "no buffer"; a bad one corrupts. */
static void test_capture_tiles(void)
{
    g_autofree char *dir = g_dir_make_tmp("gbe-capture-tiles-XXXXXX", NULL);
    g_autofree char *log = g_build_filename(dir, "qemu.log", NULL);
    g_autofree char *extra = g_strdup_printf("-d guest_errors -D %s", log);
    g_autofree char *text = NULL;
    QTestState *q = start(extra);
    uint32_t low;

    capture_setup(q);
    low = qtest_readl(q, 0);
    wr(q, VC(4), 0);
    wr(q, VC(3), 0);
    wr(q, VC(2), 0x11);
    frame(q);
    g_assert_cmphex(rd(q, VC(3)), ==, 0);
    g_assert_cmphex(qtest_readl(q, 0), ==, low);
    capture_expect(q, even_field, 0);
    wr(q, VC(4), 0x5000u << 16);
    frame(q);
    g_assert_cmphex(rd(q, VC(3)), ==, 0x4);
    wr(q, VC(3), 0);
    g_assert_cmphex(rd(q, VC(3)), ==, 0);
    qtest_quit(q);
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    g_assert_nonnull(strstr(text, "capture tile 1 outside linked RAM"));
    g_unlink(log);
    g_rmdir(dir);
}

/* A 640x480 region's field fills five tiles, named in VC_4 to VC_6. */
static void test_capture_tile_order(void)
{
    static const unsigned at[] = { 0x00100000, 0x00180000, 0x00120000,
                                   0x00160000, 0x00140000 };
    QTestState *q = start("");
    g_autofree uint8_t *fill = g_malloc(0x10000);

    memset(fill, 0x69, 0x10000);
    for (unsigned i = 0; i < ARRAY_SIZE(at); i++) {
        qtest_memwrite(q, at[i], fill, 0x10000);
    }
    wr(q, VT(1), 800 | 525 << 12);
    wr(q, VT(4), 500 | 481 << 12);
    wr(q, VT(15), 640 << 12);
    wr(q, VT(16), 480 << 12);
    wr(q, 0, 3u << 28);
    wr(q, 4, 3 | 3u << 14 | 1u << 20);
    wr(q, VC(0), 641 << 12);
    wr(q, VC(1), 480 << 12);
    for (unsigned i = 0; i < 3; i++) {
        uint32_t first = 0x4000 + (at[2 * i] >> 16);
        uint32_t second = 2 * i + 1 < 5 ? 0x4000 + (at[2 * i + 1] >> 16) : 0;

        wr(q, VC(4 + i), first << 16 | second);
    }
    wr(q, VC(2), 0x11);
    wr(q, VT(0), 0);
    qtest_clock_step(q, 50 * 1000 * 1000);
    g_assert_cmphex(rd(q, VC(3)) & 0xc, ==, 0x8);
    for (unsigned i = 0; i < ARRAY_SIZE(at); i++) {
        /* 240 lines of 1280 bytes: the last tile is partly filled. */
        unsigned end = i < 4 ? 0x10000 : 240 * 1280 - 4 * 0x10000;

        g_assert_cmphex(qtest_readl(q, at[i]), ==, 0);
        g_assert_cmphex(qtest_readl(q, at[i] + end - 4), ==, 0);
        if (i == 4) {
            g_assert_cmphex(qtest_readl(q, at[i] + end), ==, 0x69696969);
        }
    }
    qtest_quit(q);
}

/* A region with no pixel, or one off the screen, writes nothing. */
static void test_capture_refused_region(void)
{
    static const struct {
        uint32_t horizontal, vertical;
    } cases[] = {
        { 2 | 3 << 12, 4 << 12 },           /* no column */
        { 2 | 7 << 12, 1 << 12 },           /* no line */
        { 28 | 33 << 12, 4 << 12 },         /* past the right edge */
        { 2 | 7 << 12, 6 << 12 },           /* past the bottom */
    };
    g_autofree char *dir = g_dir_make_tmp("gbe-capture-region-XXXXXX", NULL);
    g_autofree char *log = g_build_filename(dir, "qemu.log", NULL);
    g_autofree char *extra = g_strdup_printf("-d unimp -D %s", log);
    g_autofree char *text = NULL;
    QTestState *q = start(extra);
    unsigned refused = 0;

    capture_setup(q);
    wr(q, VC(3), 0);
    wr(q, VC(2), 0x11);
    for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
        qtest_memset(q, CAPTURE, 0x69, 64);
        wr(q, VC(0), cases[i].horizontal);
        wr(q, VC(1), cases[i].vertical);
        wr(q, VC(3), 0);
        frame(q);
        capture_expect(q, even_field, 0);
        g_assert_cmphex(rd(q, VC(3)) & 0xc, ==, 0);
    }
    qtest_quit(q);
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    for (char *p = text; (p = strstr(p, "video capture region")); p++) {
        refused++;
    }
    g_assert_cmpuint(refused, >=, ARRAY_SIZE(cases));
    g_unlink(log);
    g_rmdir(dir);
}

/* Latch the first tile by rewriting it once the field has started. */
static void capture_latched(QTestState *q)
{
    capture_setup(q);
    wr(q, VC(3), 0);
    wr(q, VC(2), 0x11);
    seek_line(q, 1);
    wr(q, VC(4), CAPTURE_ENTRY(1) << 16);
}

#define SECOND (CAPTURE + 0x10000)

/* A stopped capture forgets the words the field began with. */
static void test_capture_stop_restart(void)
{
    QTestState *q = start("");

    capture_latched(q);
    wr(q, VC(2), 0);
    wr(q, VC(4), CAPTURE_ENTRY(1) << 16);
    wr(q, VC(2), 0x11);
    seek_line(q, 9);
    capture_expect(q, even_field, 0);
    g_assert_cmphex(qtest_readl(q, SECOND), ==, 0x7c007fff);
    qtest_quit(q);
}

/* A field bit written late goes with the tiles written late: next field. */
static void test_capture_late_field(void)
{
    QTestState *q = start("");

    capture_setup(q);
    wr(q, VC(3), 0);
    wr(q, VC(2), 0x11);
    seek_line(q, 1);
    wr(q, VC(3), 1);
    seek_line(q, 9);
    capture_expect(q, even_field, sizeof(even_field));
    g_assert_cmphex(rd(q, VC(3)), ==, 0x9);
    seek_line(q, 9);
    capture_expect(q, odd_field, sizeof(odd_field));
    g_assert_cmphex(rd(q, VC(3)), ==, 0x19);
    qtest_quit(q);
}

static void test_capture_reset_latched(void)
{
    QTestState *q = start("");

    capture_latched(q);
    qtest_system_reset(q);
    capture_setup(q);
    wr(q, VC(4), CAPTURE_ENTRY(1) << 16);
    wr(q, VC(3), 0);
    wr(q, VC(2), 0x11);
    seek_line(q, 9);
    capture_expect(q, even_field, 0);
    g_assert_cmphex(qtest_readl(q, SECOND), ==, 0x7c007fff);
    qtest_quit(q);
}

static void test_capture_migration_latched(void)
{
    g_autofree char *dir = g_dir_make_tmp("gbe-capture-latched-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", sock);
    QTestState *from = start("");
    QTestState *to = start("-incoming defer");

    capture_latched(from);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    rd(to, VC(3));
    seek_line(to, 9);
    capture_expect(to, even_field, sizeof(even_field));
    g_assert_cmphex(qtest_readl(to, SECOND), ==, 0x69696969);
    qtest_quit(from);
    qtest_quit(to);
    g_unlink(sock);
    g_rmdir(dir);
}

/* A W by H field of a 1024x768 screen with every tile listed. */
static void capture_sized(QTestState *q, unsigned w, unsigned h,
                          uint32_t control)
{
    qtest_memset(q, CAPTURE, 0x69, 11 * 0x10000);
    wr(q, VT(1), 1200 | 800 << 12);
    wr(q, VT(4), 780 | 781 << 12);
    wr(q, VT(15), 1024 << 12);
    wr(q, VT(16), 768 << 12);
    wr(q, 0, 3u << 28);
    wr(q, 4, 3 | 3u << 14 | 1u << 20);
    wr(q, VC(0), (w + 1) << 12);
    wr(q, VC(1), 2 * h << 12);
    for (unsigned i = 0; i < 5; i++) {
        wr(q, VC(4 + i), CAPTURE_ENTRY(2 * i) << 16 |
           CAPTURE_ENTRY(2 * i + 1));
    }
    wr(q, VC(2), control);
    wr(q, VT(0), 0);
    qtest_clock_step(q, 150 * 1000 * 1000);
}

/* Ten tiles are all the registers name; the rest of a field is dropped. */
static void test_capture_tile_overflow(void)
{
    g_autofree char *dir = g_dir_make_tmp("gbe-capture-over-XXXXXX", NULL);
    g_autofree char *log = g_build_filename(dir, "qemu.log", NULL);
    g_autofree char *extra = g_strdup_printf("-d guest_errors,unimp -D %s",
                                             log);
    g_autofree char *text = NULL;
    QTestState *q = start(extra);
    const char *said;

    /* 1024 by 384 at 16 bits is 786,432 bytes. */
    capture_sized(q, 1024, 384, 0x11);
    g_assert_cmphex(rd(q, VC(3)) & 0xc, ==, 0x8);
    g_assert_cmphex(qtest_readl(q, CAPTURE + 10 * 0x10000 - 4), ==, 0);
    g_assert_cmphex(qtest_readl(q, CAPTURE + 10 * 0x10000), ==, 0x69696969);
    qtest_clock_step(q, 150 * 1000 * 1000);
    g_assert_cmphex(rd(q, VC(3)) & 0xc, ==, 0x8);
    qtest_quit(q);
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    said = strstr(text, "capture field cut at ten tiles");
    g_assert_nonnull(said);
    g_assert_null(strstr(said + 1, "capture field cut at ten tiles"));
    g_unlink(log);
    g_rmdir(dir);
}

/* 32-bit fields IRIX asks for: 14 tiles of PAL square, 10 of NTSC. */
static void test_capture_field_pal(void)
{
    QTestState *q = start("");

    capture_sized(q, 768, 288, 0x1);
    g_assert_cmphex(rd(q, VC(3)) & 0xc, ==, 0x8);
    g_assert_cmphex(qtest_readl(q, CAPTURE + 10 * 0x10000 - 4), ==,
                    0x80008000);
    g_assert_cmphex(qtest_readl(q, CAPTURE + 10 * 0x10000), ==, 0x69696969);
    qtest_quit(q);
}

static void test_capture_field_ntsc(void)
{
    const unsigned bytes = 640 * 4 * 240;
    QTestState *q = start("");

    capture_sized(q, 640, 240, 0x1);
    g_assert_cmphex(rd(q, VC(3)) & 0xc, ==, 0x8);
    g_assert_cmphex(qtest_readl(q, CAPTURE + bytes - 4), ==, 0x80008000);
    g_assert_cmphex(qtest_readl(q, CAPTURE + bytes), ==, 0x69696969);
    qtest_quit(q);
}

static void test_capture_access(void)
{
    g_autofree char *dir = g_dir_make_tmp("gbe-capture-access-XXXXXX", NULL);
    g_autofree char *log = g_build_filename(dir, "qemu.log", NULL);
    g_autofree char *extra = g_strdup_printf(MEMTX_TEST_DEVICE
                                             " -d guest_errors -D %s", log);
    g_autofree char *text = NULL;
    QTestState *q = start(extra);
    uint64_t value;

    wr(q, VC(0), 0x00a5312c);
    wr(q, VC(1), 0x003d7e46);
    for (unsigned word = 0; word < 2; word++) {
        for (unsigned width = 1; width <= 8; width *= 2) {
            if (width == 4) {
                continue;
            }
            g_assert_cmpint(memtx_store(q, BASE + VC(word), UINT64_MAX, width),
                            !=, MEMTX_OK);
            g_assert_cmpint(memtx_load(q, BASE + VC(word), &value, width),
                            !=, MEMTX_OK);
            capture_values(q, 0x00a5312c, 0x003d7e46);
        }
        for (unsigned delta = 1; delta < 4; delta++) {
            g_assert_cmpint(memtx_store(q, BASE + VC(word) + delta,
                                        UINT32_MAX, 4), !=, MEMTX_OK);
            g_assert_cmpint(memtx_load(q, BASE + VC(word) + delta, &value, 4),
                            !=, MEMTX_OK);
            capture_values(q, 0x00a5312c, 0x003d7e46);
        }
    }
    wr(q, VC(2), 0x16);
    wr(q, VC(3), 0xfffffe0c);
    for (unsigned word = 2; word < 9; word++) {
        for (unsigned width = 1; width <= 8; width *= 2) {
            if (width == 4) {
                continue;
            }
            g_assert_cmpint(memtx_store(q, BASE + VC(word), UINT64_MAX, width),
                            !=, MEMTX_OK);
            g_assert_cmpint(memtx_load(q, BASE + VC(word), &value, width),
                            !=, MEMTX_OK);
        }
        g_assert_cmpint(memtx_store(q, BASE + VC(word) + 2, UINT32_MAX, 4),
                        !=, MEMTX_OK);
    }
    g_assert_cmphex(rd(q, VC(2)), ==, 0x16);
    g_assert_cmphex(rd(q, VC(3)), ==, 0xfffffe1c);
    capture_values(q, 0x00a5312c, 0x003d7e46);
    qtest_quit(q);
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    g_assert_nonnull(strstr(text,
                            "unsupported access write at 0x080000 (8 bytes)"));
    g_assert_nonnull(strstr(text,
                            "unsupported access write at 0x080020 (8 bytes)"));
    g_assert_nonnull(strstr(text,
                            "unsupported access read at 0x080001 (4 bytes)"));
    g_unlink(log);
    g_rmdir(dir);
}

static void capture_unsupported(QTestState *q)
{
    const unsigned addresses[] = { 0x80024, 0x800fc, 0x88000 };

    for (unsigned i = 0; i < ARRAY_SIZE(addresses); i++) {
        wr(q, addresses[i], UINT32_MAX);
        g_assert_cmphex(rd(q, addresses[i]), ==, UINT32_MAX);
    }
}

static void test_capture_no_effects(void)
{
    g_autofree char *dir = g_dir_make_tmp("gbe-capture-effects-XXXXXX", NULL);
    g_autofree char *log = g_build_filename(dir, "qemu.log", NULL);
    g_autofree char *extra = g_strdup_printf("-d guest_errors,unimp -D %s",
                                             log);
    g_autofree char *text = NULL;
    QTestState *q = start(extra);
    uint8_t before[64], after[64];
    uint32_t counter, active, shadow;

    memset(before, 0x69, sizeof(before));
    qtest_memwrite(q, 0x90000, before, sizeof(before));
    setup(q);
    pixel(q, 0, 0x123456ab);
    wr(q, VT(0), rd(q, VT(0)) | 0x80000000u);
    counter = rd(q, VT(0));
    active = rd(q, 0x30008);
    shadow = rd(q, 0x3000c);
    qtest_irq_intercept_out_named(q, PATH, "sysbus-irq");
    capture_unsupported(q);
    capture_values(q, 0, 0);
    wr(q, VC(0), 0x00a5312c);
    wr(q, VC(1), 0x003d7e46);
    /* Both DMA enables set with a descriptor list over the watched bytes. */
    wr(q, VC(3), 0x00090002);
    wr(q, VC(2), 0x1f);
    g_assert_cmphex(rd(q, VC(2)), ==, 0x1f);
    g_assert_cmphex(rd(q, VC(3)), ==, 0x00090012);
    capture_unsupported(q);
    capture_values(q, 0x00a5312c, 0x003d7e46);
    for (unsigned i = 0; i < 3; i++) {
        capture_values(q, 0x00a5312c, 0x003d7e46);
        wr(q, VC(0), 0xffa5312c);
        wr(q, VC(1), 0x003d7e46);
    }
    g_assert_cmphex(rd(q, VT(0)), ==, counter);
    g_assert_cmphex(rd(q, 0x30008), ==, active);
    g_assert_cmphex(rd(q, 0x3000c), ==, shadow);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x123456);
    qtest_memread(q, 0x90000, after, sizeof(after));
    g_assert_cmpmem(after, sizeof(after), before, sizeof(before));
    for (unsigned i = 0; i < 4; i++) {
        g_assert_cmpuint(qtest_get_irq_raise_count(q, i), ==, 0);
    }
    qtest_quit(q);
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    g_assert_nonnull(strstr(text,
                            "unsupported video capture descriptor list DMA"));
    g_assert_nonnull(strstr(text, "unsupported access write at 0x080024"));
    g_assert_nonnull(strstr(text, "unsupported access write at 0x088000"));
    g_unlink(log);
    g_rmdir(dir);
}

static void test_capture_migration(void)
{
    g_autofree char *dir = g_dir_make_tmp("gbe-capture-migrate-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", sock);
    QTestState *from = start("");
    QTestState *to = start("-incoming defer");
    uint8_t before[64], after[64];
    uint32_t counter;

    memset(before, 0x96, sizeof(before));
    qtest_memwrite(from, 0x90000, before, sizeof(before));
    setup(from);
    pixel(from, 0, 0x123456ab);
    wr(from, VT(0), rd(from, VT(0)) | 0x80000000u);
    counter = rd(from, VT(0));
    wr(from, VC(0), 0x0012ca53);
    wr(from, VC(1), 0x003d7e46);
    wr(from, VC(2), 0x19);
    wr(from, VC(3), 0x12345600 | 0xc);
    for (unsigned word = 4; word < 8; word++) {
        wr(from, VC(word), 0xa5000000 | word * 0x111);
    }
    wr(to, VC(0), 0x00ffffff);
    wr(to, VC(1), 0x00555555);
    wr(to, VC(2), 0);
    wr(to, VC(3), 0xffffffe0);
    qtest_irq_intercept_out_named(to, PATH, "sysbus-irq");
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    wr(from, VC(0), 0);
    wr(from, VC(1), 0);
    g_assert_cmphex(rd(to, VC(2)), ==, 0x19);
    g_assert_cmphex(rd(to, VC(3)), ==, 0x1234561c);
    for (unsigned word = 4; word < 8; word++) {
        g_assert_cmphex(rd(to, VC(word)), ==, 0xa5000000 | word * 0x111);
    }
    capture_values(to, 0x0012ca53, 0x003d7e46);
    g_assert_cmphex(rd(to, VT(0)), ==, counter);
    g_assert_cmphex(rd(to, 0x30008), ==, LIST | 1);
    g_assert_cmphex(rd(to, 0x3000c), ==, LIST | 1);
    g_assert_cmphex(screen(to, 31, 4, 0, 0), ==, 0x123456);
    qtest_memread(to, 0x90000, after, sizeof(after));
    g_assert_cmpmem(after, sizeof(after), before, sizeof(before));
    capture_unsupported(to);
    capture_values(to, 0x0012ca53, 0x003d7e46);
    for (unsigned i = 0; i < 4; i++) {
        g_assert_cmpuint(qtest_get_irq_raise_count(to, i), ==, 0);
    }
    qtest_system_reset(to);
    capture_values(to, 0, 0);
    capture_control_reset(to);
    qtest_quit(from);
    qtest_quit(to);
    g_unlink(sock);
    g_rmdir(dir);
}

static void test_reset(void)
{
    QTestState *q = start("");
    g_assert_cmphex(rd(q, 0) & 0x3ffffc1, ==, 0x3ffffc1);
    g_assert_cmphex(rd(q, 0x14), ==, 0x666);
    g_assert_cmphex(rd(q, 8), ==, 3);
    g_assert_cmphex(rd(q, 0x10), ==, 3);
    g_assert_cmphex(rd(q, 0xc), ==, 8);
    g_assert_cmphex(rd(q, VT(0)), ==, 0x80000000);
    for (unsigned i = 1; i < 20; i++) {
        g_assert_cmphex(rd(q, VT(i)), ==, 0);
    }
    mode(q);
    wr(q, 0x3000c, LIST | 1);
    wr(q, 0x78000, 0x98765432);
    wr(q, 0x70004, 3);
    qtest_system_reset(q);
    g_assert_cmphex(rd(q, VT(0)), ==, 0x80000000);
    g_assert_cmphex(rd(q, 0x3000c), ==, 0);
    g_assert_cmphex(rd(q, 0x70004), ==, 0);
    qtest_quit(q);
}


static void reset_planes(QTestState *q)
{
    const uint8_t overlay[] = { 7, 0, 9 };

    setup(q);
    pixel(q, 0, 0x123456fe);
    pixel(q, 4, 0xabcdefa7);
    pixel(q, 65536, 0x987654ab);
    pixel(q, 65540, 0x334455ab);
    descriptor(q, 16, 0x4007);
    qtest_memwrite(q, 0x70000, overlay, sizeof(overlay));
    wr(q, CMAP(4359), 0x89abcd00);
    wr(q, CMAP(4361), 0x76543200);
    wr(q, 0x20000, 1 << 5);
    wr(q, 0x20008, (LIST + 32) | 1);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x89abcd);
    g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0xabcdef);
}

static void test_dma_reset_registers(void)
{
    QTestState *q = start("");
    const unsigned regs[] = { 0x30000, 0x20000 };
    const uint32_t bits[] = { 1u << 15, 1u << 13 };

    mode(q);
    wr(q, VT(0), 0);
    qtest_clock_step(q, 155);
    for (unsigned i = 0; i < 2; i++) {
        uint32_t shape = 1 << 5 | (i ? 0 : 1 << 13);
        uint32_t counter = rd(q, VT(0));

        g_assert_cmphex(rd(q, regs[i]), ==, 0);
        wr(q, regs[i], shape | bits[i] | 0xffff0000u);
        g_assert_cmphex(rd(q, regs[i]), ==, shape | bits[i]);
        qtest_writeb(q, BASE + regs[i], 0);
        qtest_writew(q, BASE + regs[i], 0);
        qtest_writeq(q, BASE + regs[i], 0);
        qtest_writel(q, BASE + regs[i] + 1, 0);
        g_assert_cmphex(rd(q, regs[i]), ==, shape | bits[i]);
        g_assert_cmphex(rd(q, VT(0)), ==, counter);
        wr(q, regs[i], bits[i] | shape | 1);
        g_assert_cmphex(rd(q, regs[i]), ==, bits[i] | shape | 1);
        wr(q, regs[i], shape | 2);
        g_assert_cmphex(rd(q, regs[i]), ==, shape | 2);
        wr(q, regs[i], bits[i]);
    }
    qtest_clock_step(q, 45);
    g_assert_cmphex(rd(q, VT(0)), ==, 2);
    qtest_system_reset(q);
    g_assert_cmphex(rd(q, 0x30000), ==, 0);
    g_assert_cmphex(rd(q, 0x20000), ==, 0);
    g_assert_cmphex(rd(q, 0x30008), ==, 0);
    g_assert_cmphex(rd(q, 0x20004), ==, 0);
    qtest_quit(q);

    q = qtest_init("-M none -cpu R10000 -display none "
                   "-device sgi-o2-gbe,id=gbe");
    qtest_sysbus_mmio_map(q, PATH, 0, BASE);
    for (unsigned i = 0; i < 2; i++) {
        wr(q, regs[i], 0x1234);
        wr(q, regs[i], bits[i] | 1);
        g_assert_cmphex(rd(q, regs[i]), ==, 0x1234);
    }
    qtest_quit(q);
}

static void test_dma_reset_planes(void)
{
    for (unsigned plane = 0; plane < 2; plane++) {
        QTestState *q = start("");
        unsigned reg = plane ? 0x20000 : 0x30000;
        uint32_t shape = 1 << 5 | (plane ? 0 : 2 << 13);
        uint32_t bit = 1u << (plane ? 13 : 15);
        uint8_t saved[2], actual[2];

        reset_planes(q);
        wr(q, VT(0), 17 | 2 << 12);
        qtest_memread(q, 0x10000, saved, sizeof(saved));
        wr(q, reg, shape | bit);
        g_assert_cmphex(rd(q, reg), ==, shape | bit);
        g_assert_cmphex(rd(q, VT(0)), ==, 17 | 2 << 12);
        g_assert_cmphex(rd(q, 0x30008), ==, LIST | 1);
        g_assert_cmphex(rd(q, 0x3000c), ==, LIST | 1);
        g_assert_cmphex(rd(q, 0x20004), ==, (LIST + 32) | 1);
        g_assert_cmphex(rd(q, 0x20008), ==, (LIST + 32) | 1);
        g_assert_cmphex(rd(q, 0x30004), ==, 128 << 16);
        g_assert_cmphex(rd(q, 0x40000), ==, 0);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==,
                        plane ? 0x123456 : 0x89abcd);
        g_assert_cmphex(screen(q, 31, 4, 1, 0), ==,
                        plane ? 0xabcdef : 0);
        qtest_memread(q, 0x10000, actual, sizeof(actual));
        g_assert_cmpmem(actual, sizeof(actual), saved, sizeof(saved));
        /* Zero normal input still passes through the WID/color pipeline. */
        if (!plane) {
            wr(q, WID(0), 3);
            wr(q, CMAP(0), 0x31415900);
            g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0x314159);
            wr(q, WID(0), 3 | 5 << 2);
        }
        descriptor(q, plane ? 16 : 0, plane ? 0x4008 : 0x4003);
        pixel(q, 0, 0x55667700);
        const uint8_t replacement[] = { 9, 0, 7 };
        qtest_memwrite(q, 0x80000, replacement, sizeof(replacement));
        wr(q, reg, shape | bit); /* Repeated assertion keeps the hold. */
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==,
                        plane ? 0x556677 : 0x89abcd);
        wr(q, reg, shape);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==,
                        plane ? 0x556677 : 0x89abcd);
        g_assert_cmphex(screen(q, 31, 4, 1, 0), ==,
                        plane ? 0xabcdef : 0);
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==,
                        plane ? 0x765432 : 0x89abcd);
        if (!plane) {
            const uint8_t transparent = 0;
            qtest_memwrite(q, 0x70000, &transparent, 1);
            frame(q);
            g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x987654);
        }
        qtest_quit(q);
    }
}

static void test_dma_reset_recovery(void)
{
    for (unsigned plane = 0; plane < 2; plane++) {
        QTestState *q = start("");
        unsigned reg = plane ? 0x20000 : 0x30000;
        unsigned active = plane ? 0x20004 : 0x30008;
        unsigned shadow = active + 4;
        unsigned slot = plane ? 16 : 0;
        uint32_t bit = 1u << (plane ? 13 : 15);
        uint32_t shape = 1 << 5 | (plane ? 0 : 2 << 13);

        reset_planes(q);
        descriptor(q, slot, 0x4400); /* Outside the linked RAM. */
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, plane ? 0 : 1, 0), ==,
                        plane ? 0x123456 : 0);
        wr(q, reg, shape | bit);
        descriptor(q, slot, plane ? 0x4007 : 0x4002);
        descriptor(q, 32, plane ? 0x4007 : 0x4002);
        wr(q, shadow, (LIST + 64) | 1);
        frame(q);
        g_assert_cmphex(rd(q, active), ==, (LIST + 64) | 1);
        wr(q, VT(0), 0x80000000u | 11 | 2 << 12);
        wr(q, reg, shape);
        frame(q);
        g_assert_cmphex(rd(q, VT(0)), ==, 0x80000000u | 11 | 2 << 12);
        g_assert_cmphex(screen(q, 31, 4, plane ? 0 : 1, 0), ==,
                        plane ? 0x123456 : 0);
        wr(q, VT(0), 11 | 2 << 12);
        qtest_clock_step(q, 100);
        g_assert_cmphex(screen(q, 31, 4, plane ? 0 : 1, 0), ==,
                        plane ? 0x123456 : 0);
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, plane ? 0 : 1, 0), ==,
                        plane ? 0x89abcd : 0xabcdef);
        wr(q, 4, 0); /* PLL stopped; a pulse cannot invent blanking. */
        wr(q, reg, shape | bit);
        wr(q, reg, shape);
        frame(q);
        /* No pixel clock shows no picture (approximation). */
        g_assert_cmphex(screen(q, 31, 4, plane ? 0 : 1, 0), ==, 0);
        wr(q, 4, 3 | 3u << 14 | 1u << 20);
        g_assert_cmphex(screen(q, 31, 4, plane ? 0 : 1, 0), ==,
                        plane ? 0x123456 : 0);
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, plane ? 0 : 1, 0), ==,
                        plane ? 0x89abcd : 0xabcdef);
        qtest_quit(q);
    }
}

static void test_dma_reset_migration(void)
{
    for (unsigned plane = 0; plane < 2; plane++) {
        for (unsigned released = 0; released < 2; released++) {
            g_autofree char *dir = g_dir_make_tmp("gbe-reset-migrate-XXXXXX",
                                                 NULL);
            g_autofree char *sock = g_build_filename(dir, "migration.sock",
                                                    NULL);
            g_autofree char *uri = g_strdup_printf("unix:%s", sock);
            QTestState *from = start("");
            QTestState *to = start("-incoming defer");
            unsigned reg = plane ? 0x20000 : 0x30000;
            uint32_t bit = 1u << (plane ? 13 : 15);
            uint32_t shape = 1 << 5 | (plane ? 0 : 2 << 13);

            reset_planes(from);
            qtest_irq_intercept_out_named(from, PATH, "sysbus-irq");
            qtest_irq_intercept_out_named(to, PATH, "sysbus-irq");
            wr(from, VT(8), 7 | 6 << 12);
            wr(from, reg, shape | bit);
            descriptor(from, plane ? 16 : 0, plane ? 0x4007 : 0x4003);
            if (released) {
                wr(from, reg, shape);
            }
            uint32_t counter = rd(from, VT(0));
            qtest_qmp_assert_success(to,
                "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
            sgi_migrate_stopped(from, uri);
            sgi_wait_migration(to, "completed");
            g_assert_cmphex(rd(to, VT(0)), ==, counter);
            g_assert_cmphex(rd(to, reg), ==, shape | (released ? 0 : bit));
            g_assert_cmphex(screen(to, 31, 4, plane ? 0 : 1, 0), ==,
                            plane ? 0x123456 : 0);
            g_assert_cmpuint(qtest_get_irq_raise_count(to, 0), ==, 0);
            if (!released) {
                wr(from, reg, shape);
                wr(to, reg, shape);
            }
            frame(from);
            frame(to);
            g_assert_cmphex(rd(to, VT(0)), ==, rd(from, VT(0)));
            g_assert_cmphex(screen(to, 31, 4, plane ? 0 : 1, 0), ==,
                            screen(from, 31, 4, plane ? 0 : 1, 0));
            g_assert_cmphex(screen(to, 31, 4, plane ? 0 : 1, 0), ==,
                            plane ? 0x89abcd : 0x334455);
            g_assert_cmpuint(qtest_get_irq_raise_count(to, 0), ==, 1);
            qtest_quit(from);
            qtest_quit(to);
            g_unlink(sock);
            g_rmdir(dir);
        }
    }
}


static unsigned dma_faults(const char *path)
{
    g_autofree char *data = NULL;
    const char *p;
    unsigned count = 0;

    g_assert_true(g_file_get_contents(path, &data, NULL, NULL));
    p = data;
    while ((p = strstr(p, "sgi-o2-gbe: DMA outside linked RAM"))) {
        count++;
        p++;
    }
    return count;
}

static void test_dma_reset_active_controls(void)
{
    for (unsigned plane = 0; plane < 2; plane++) {
        QTestState *q = start("");
        unsigned reg = plane ? 0x20000 : 0x30000;
        unsigned active = plane ? 0x20004 : 0x30008;
        uint32_t shape = 1 << 5 | (plane ? 0 : 2 << 13);
        uint32_t bit = 1u << (plane ? 13 : 15);
        uint32_t original = (LIST + (plane ? 32 : 0)) | 1;

        reset_planes(q);
        uint32_t counter = rd(q, VT(0));
        qtest_writeb(q, BASE + reg, 0xff);
        qtest_writew(q, BASE + reg, UINT16_MAX);
        qtest_writeq(q, BASE + reg, UINT64_MAX);
        qtest_writel(q, BASE + reg + 1, UINT32_MAX);
        g_assert_cmphex(rd(q, reg), ==, shape);
        g_assert_cmphex(rd(q, VT(0)), ==, counter);
        wr(q, WID(0), 3 | 5 << 2);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x89abcd);
        g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0xabcdef);
        wr(q, reg, shape | bit);
        wr(q, active, LIST + 64);
        g_assert_cmphex(rd(q, active), ==, LIST + 64);
        g_assert_cmphex(rd(q, active + 4), ==, original);
        wr(q, active, (LIST + 64) | 1);
        g_assert_cmphex(rd(q, active), ==, (LIST + 64) | 1);
        g_assert_cmphex(screen(q, 31, 4, plane ? 0 : 1, 0), ==,
                        plane ? 0x123456 : 0);
        descriptor(q, 48, plane ? 0x4007 : 0x4003);
        wr(q, active + 4, (LIST + 96) | 1);
        g_assert_cmphex(rd(q, active), ==, (LIST + 64) | 1);
        frame(q);
        g_assert_cmphex(rd(q, active), ==, (LIST + 96) | 1);
        g_assert_cmphex(rd(q, active + 4), ==, (LIST + 96) | 1);
        wr(q, reg, shape);
        g_assert_cmphex(screen(q, 31, 4, plane ? 0 : 1, 0), ==,
                        plane ? 0x123456 : 0);
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, plane ? 0 : 1, 0), ==,
                        plane ? 0x89abcd : 0x334455);
        qtest_quit(q);
    }
}

static void test_dma_reset_dma_sentinels(void)
{
    for (unsigned plane = 0; plane < 2; plane++) {
        for (unsigned released = 0; released < 2; released++) {
            g_autofree char *dir = g_dir_make_tmp("gbe-dma-sentinel-XXXXXX",
                                                 NULL);
            g_autofree char *log = g_build_filename(dir, "source.txt", NULL);
            g_autofree char *target = g_build_filename(dir, "target.txt", NULL);
            g_autofree char *args = g_strdup_printf("-d guest_errors -D %s",
                                                   log);
            g_autofree char *incoming = g_strdup_printf(
                "-incoming defer -d guest_errors -D %s", target);
            g_autofree char *sock = g_build_filename(dir, "migration.sock",
                                                    NULL);
            g_autofree char *uri = g_strdup_printf("unix:%s", sock);
            QTestState *from = start(args);
            QTestState *to = start(incoming);
            QTestState *both[] = { from, to };
            unsigned reg = plane ? 0x20000 : 0x30000;
            unsigned active = plane ? 0x20004 : 0x30008;
            unsigned slot = plane ? 16 : 0;
            uint32_t shape = 1 << 5 | (plane ? 0 : 2 << 13);
            uint32_t bit = 1u << (plane ? 13 : 15);
            uint32_t original = (LIST + slot * 2) | 1;

            reset_planes(from);
            wr(from, reg, shape | bit);
            /* A descriptor read here would emit an observable DMA failure. */
            wr(from, active, 0x44000001);
            wr(from, active + 4, 0x44000001);
            frame(from);
            g_assert_cmpuint(dma_faults(log), ==, 0);
            if (released) {
                wr(from, reg, shape);
            }
            qtest_qmp_assert_success(to,
                "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
            sgi_migrate_stopped(from, uri);
            sgi_wait_migration(to, "completed");
            g_assert_cmpuint(dma_faults(log), ==, 0);
            g_assert_cmpuint(dma_faults(target), ==, 0);
            for (unsigned i = 0; i < 2; i++) {
                QTestState *q = both[i];
                const char *path = i ? target : log;

                g_assert_cmphex(rd(q, reg), ==,
                                shape | (released ? 0 : bit));
                g_assert_cmphex(screen(q, 31, 4, plane ? 0 : 1, 0), ==,
                                plane ? 0x123456 : 0);
                g_assert_cmpuint(dma_faults(path), ==, 0);
                if (!released) {
                    frame(q);
                    rd(q, VT(0));
                    g_assert_cmpuint(dma_faults(path), ==, 0);
                    wr(q, reg, shape);
                }
                g_assert_cmpuint(dma_faults(path), ==, 0);
                frame(q);
                rd(q, VT(0));
                g_assert_cmpuint(dma_faults(path), ==, 1);
                /* A valid list with a bad tile distinguishes pixel DMA. */
                wr(q, reg, shape | bit);
                wr(q, active, original);
                wr(q, active + 4, original);
                descriptor(q, slot, 0x4400);
                frame(q);
                rd(q, VT(0));
                g_assert_cmphex(screen(q, 31, 4, plane ? 0 : 1, 0), ==,
                                plane ? 0x123456 : 0);
                g_assert_cmpuint(dma_faults(path), ==, 1);
                wr(q, reg, shape);
                g_assert_cmphex(screen(q, 31, 4, plane ? 0 : 1, 0), ==,
                                plane ? 0x123456 : 0);
                g_assert_cmpuint(dma_faults(path), ==, 1);
                frame(q);
                rd(q, VT(0));
                g_assert_cmphex(screen(q, 31, 4, plane ? 0 : 1, 0), ==,
                                plane ? 0x123456 : 0);
                g_assert_cmpuint(dma_faults(path), ==, 2);
                wr(q, reg, shape | bit);
                descriptor(q, slot, plane ? 0x4007 : 0x4002);
                wr(q, reg, shape);
                g_assert_cmphex(screen(q, 31, 4, plane ? 0 : 1, 0), ==,
                                plane ? 0x123456 : 0);
                frame(q);
                rd(q, VT(0));
                g_assert_cmphex(screen(q, 31, 4, plane ? 0 : 1, 0), ==,
                                plane ? 0x89abcd : 0xabcdef);
                g_assert_cmpuint(dma_faults(path), ==, 2);
            }
            qtest_quit(from);
            qtest_quit(to);
            g_unlink(log);
            g_unlink(target);
            g_unlink(sock);
            g_rmdir(dir);
        }
    }
}

static void test_dma_reset_did_cursor(void)
{
    QTestState *q = start("");
    uint8_t table[514] = { 0 };

    reset_planes(q);
    stl_be_p(table, 2047 | 1 << 19);
    stw_be_p(table + 512, 2047 | 1 << 11);
    qtest_memwrite(q, 0x60000, table, sizeof(table));
    wr(q, WID(0), 3);
    wr(q, WID(1), 3 | 1 << 5);
    wr(q, WID(2), 3 | 2 << 5);
    wr(q, CMAP(0), 0x10203000);
    wr(q, CMAP(256), 0x24681300);
    wr(q, CMAP(512), 0x13579b00);
    wr(q, 0x40004, 0x14006);
    frame(q);
    wr(q, 0x70000, 0);
    wr(q, 0x70008, 0x10293800);
    wr(q, 0x78000, 1u << 30);
    wr(q, 0x70004, 1);
    wr(q, 0x30000, 1u << 15 | 2 << 13 | 1 << 5);
    wr(q, 0x20000, 1u << 13 | 1 << 5);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x102938);
    g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0x246813);
    stw_be_p(table + 512, 2047 | 2 << 11);
    qtest_memwrite(q, 0x90000, table, sizeof(table));
    wr(q, 0x40004, 0x14009);
    frame(q);
    g_assert_cmphex(rd(q, 0x40000), ==, 0x14009);
    g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0x13579b);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x102938);
    wr(q, 0x70008, 0xa1b2c300);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0xa1b2c3);
    g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0x13579b);
    wr(q, 0x78000, 1u << 28);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x13579b);
    g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0xa1b2c3);
    qtest_quit(q);
}

static unsigned timing_reports(const char *path)
{
    g_autofree char *data = NULL;
    const char *p;
    unsigned count = 0;

    g_assert_true(g_file_get_contents(path, &data, NULL, NULL));
    p = data;
    while ((p = strstr(p, "sgi-o2-gbe: unsupported timing interval"))) {
        count++;
        p++;
    }
    return count;
}

static void test_invalid_timing_reports(void)
{
    g_autofree char *dir = g_dir_make_tmp("gbe-timing-reports-XXXXXX", NULL);
    g_autofree char *log = g_build_filename(dir, "timing.txt", NULL);
    g_autofree char *args = g_strdup_printf("-d unimp -D %s", log);
    QTestState *q = start(args);
    unsigned count;

    mode(q);
    count = timing_reports(log);
    wr(q, VT(2), 68 << 12);
    g_assert_cmpuint(timing_reports(log), ==, ++count);
    wr(q, VT(0), 0);
    qtest_clock_step(q, 1100);
    for (unsigned i = 0; i < 20; i++) {
        g_assert_cmphex(rd(q, VT(0)), ==, 11);
    }
    wr(q, VT(2), (68 << 12) | 0xff000000u);
    wr(q, VT(7), 3);
    g_assert_cmpuint(timing_reports(log), ==, count);

    /* Each interval reports independently, and changes rearm only its axis. */
    wr(q, VT(3), 98 << 12);
    g_assert_cmpuint(timing_reports(log), ==, ++count);
    wr(q, VT(2), 69 << 12);
    g_assert_cmpuint(timing_reports(log), ==, ++count);
    wr(q, VT(1), 96 | 67 << 12);
    g_assert_cmpuint(timing_reports(log), ==, ++count);
    wr(q, VT(1), 96 | 66 << 12);
    g_assert_cmpuint(timing_reports(log), ==, ++count);
    wr(q, VT(2), 0);
    g_assert_cmpuint(timing_reports(log), ==, count);
    wr(q, VT(2), 69 << 12);
    g_assert_cmpuint(timing_reports(log), ==, ++count);

    qtest_system_reset(q);
    mode(q);
    count = timing_reports(log);
    wr(q, VT(2), 69 << 12);
    g_assert_cmpuint(timing_reports(log), ==, count + 1);
    qtest_quit(q);
    g_unlink(log);
    g_rmdir(dir);
}

static void test_clock(void)
{
    QTestState *q = start("");
    mode(q);
    wr(q, VT(0), 0);
    qtest_clock_step(q, 1100);
    g_assert_cmphex(rd(q, VT(0)), ==, 11);
    for (unsigned i = 0; i < 20; i++) {
        g_assert_cmphex(rd(q, VT(0)), ==, 11);
    }
    wr(q, VT(0), 0x8000000b);
    qtest_clock_step(q, 12345);
    g_assert_cmphex(rd(q, VT(0)), ==, 0x8000000b);
    wr(q, VT(0), 11);
    qtest_clock_step(q, 8600);
    g_assert_cmphex(rd(q, VT(0)), ==, 1 << 12);
    wr(q, 4, 1u << 20); /* 20 MHz VCO: invalid. */
    g_assert_cmphex(rd(q, 4) & (3 << 22), ==, 3 << 22);
    qtest_clock_step(q, 10000);
    g_assert_cmphex(rd(q, VT(0)), ==, 1 << 12);
    qtest_quit(q);
}

/*
 * The IRIX 6.5.30 kernel programs DOTCLOCK as (M - 1) | (N - 1) << 8 |
 * P << 14 | 1 << 20, first with run bit 20 clear, then set, then waits
 * 11 ms. Counters stop while the PLL is not running and then advance at
 * reference * M / (N * 2^P).
 */
static void test_dotclock_run(void)
{
    QTestState *q = start("");

    mode(q);
    wr(q, 4, 3 | 3u << 14); /* M 4, N 1, P 3: 10 MHz, not running. */
    g_assert_cmphex(rd(q, 4) & (3u << 22), ==, 1u << 23);
    wr(q, VT(0), 0);
    qtest_clock_step(q, 5000);
    g_assert_cmphex(rd(q, VT(0)), ==, 0);
    wr(q, 4, 3 | 3u << 14 | 1u << 20);
    g_assert_cmphex(rd(q, 4) & (3u << 22), ==, 0);
    qtest_clock_step(q, 11000000);
    wr(q, VT(0), 0);
    qtest_clock_step(q, 1100);
    g_assert_cmphex(rd(q, VT(0)), ==, 11);
    qtest_quit(q);
}

/*
 * IRIX 6.5.30 blanks by writing CTRLSTAT 0x000aa000, which selects the
 * external TTL clock that is absent here, and unblanks with 0x300aa000.
 * With no pixel clock the console shows no picture (an approximation; what
 * a monitor shows is not established) and the counters hold. Unblanking
 * restores the same mode without any other GBE write.
 */
static void test_blank_without_clock(void)
{
    QTestState *q = start("");
    uint32_t counter;

    setup(q);
    pixel(q, 0, 0x123456fe);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x123456);
    wr(q, 0, 0x000aa000);
    counter = rd(q, VT(0));
    frame(q);
    g_assert_cmphex(rd(q, VT(0)), ==, counter);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0);
    g_assert_cmphex(screen(q, 31, 4, 30, 3), ==, 0);
    wr(q, 0, 0x300aa000);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x123456);
    frame(q);
    g_assert_cmphex(rd(q, VT(0)), !=, counter);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x123456);
    qtest_quit(q);
}

static void test_rgb8_geometry(void)
{
    QTestState *q = start("");
    setup(q);
    pixel(q, 0, 0x123456fe);
    pixel(q, 29 * 4, 0x987654ab);
    pixel(q, 30 * 4, 0xabcdef01);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x123456);
    g_assert_cmphex(screen(q, 31, 4, 29, 0), ==, 0x987654);
    g_assert_cmphex(screen(q, 31, 4, 30, 0), ==, 0xabcdef);
    /* PIXEN shifts producer without changing surface geometry. */
    wr(q, VT(13), 10 | 79 << 12);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0);
    g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0x123456);
    /* Cursor remains available outside producer. */
    wr(q, 0x70000, 0);
    wr(q, 0x70008, 0x10203000);
    wr(q, 0x78000, 1u << 30);
    wr(q, 0x70004, 1);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x102030);
    qtest_quit(q);
}

static void test_formats(void)
{
    static const struct {
        uint32_t input, expected;
        unsigned mode;
    } cases[] = {
        { 0x000000a7, 0x112233, 0 },
        { 0x00000abc, 0x445566, 1 },
        { 0x000000a7, 0xb624ff, 2 },
        { 0x0000a5c0, 0xaa55cc, 3 },
        { 0x00007c1f, 0xff00ff, 4 },
        { 0x123456fe, 0x123456, 5 },
    };
    QTestState *q = start("");
    setup(q);
    wr(q, CMAP(0xa7), 0x11223300);
    wr(q, CMAP(0xabc), 0x44556600);
    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        wr(q, WID(0), 3 | cases[i].mode << 2);
        pixel(q, 0, cases[i].input);
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, cases[i].expected);
    }
    /* Independent component lookup and gamma channels. */
    wr(q, WID(0), 3 | 5 << 2 | 1 << 5);
    wr(q, CMAP(0x112), 0xa1000000);
    wr(q, CMAP(0x134), 0x00b20000);
    wr(q, CMAP(0x156), 0x0000c300);
    wr(q, GMAP(0xa1), 0x44000000);
    wr(q, GMAP(0xb2), 0x00550000);
    wr(q, GMAP(0xc3), 0x00006600);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x445566);
    g_assert_cmphex(rd(q, 0x58000), ==, 0);
    qtest_quit(q);
}

static void test_shadow_and_bounds(void)
{
    QTestState *q = start("");
    mode(q);
    wr(q, 0x3000c, LIST | 1);
    qtest_clock_step(q, 1000000);
    g_assert_cmphex(rd(q, 0x30008), ==, 0);
    wr(q, VT(0), 0);
    frame(q);
    g_assert_cmphex(rd(q, 0x30008), ==, LIST | 1);
    qtest_system_reset(q);
    setup(q);
    descriptor(q, 0, 0x4400); /* First byte beyond 64 MiB RAM. */
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0);
    qtest_quit(q);
}

/*
 * Both revisions count free entries of the 64-entry FIFO in six bits; when
 * it is empty revision 1 wraps to 0 and revision 2 saturates at 63. Writes
 * drain synchronously, so every read sees that empty value and each write
 * has already reached its CMAP entry. The IRIX 6.5.30 X server waits for at
 * least 48 free there and accepts zero only below revision 2 (a
 * software expectation; see docs/system/mips/sgi/hardware/gbe.rst).
 */
static void test_cmfifo_revision(void)
{
    static const struct {
        const char *extra;
        uint32_t revision, count;
    } cases[] = {
        { "", 1, 0 },
        { "-global sgi-o2-gbe.revision=1", 1, 0 },
        { "-global sgi-o2-gbe.revision=2", 2, 63 },
    };

    for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
        QTestState *q = start(cases[i].extra);

        g_assert_cmphex(rd(q, 0) & 15, ==, cases[i].revision);
        g_assert_cmphex(rd(q, 0x58000), ==, cases[i].count);
        for (unsigned n = 0; n < 80; n++) {
            wr(q, CMAP(n), n << 24);
            g_assert_cmphex(rd(q, 0x58000), ==, cases[i].count);
            g_assert_cmphex(rd(q, CMAP(n)), ==, n << 24);
        }
        /* The revision field is read-only. */
        wr(q, 0, 0x300aa00f);
        g_assert_cmphex(rd(q, 0) & 15, ==, cases[i].revision);
        qtest_system_reset(q);
        g_assert_cmphex(rd(q, 0) & 0x3ffffcf, ==,
                        0x3ffffc0 | cases[i].revision);
        g_assert_cmphex(rd(q, 0x58000), ==, cases[i].count);
        qtest_quit(q);
    }
}

/*
 * The X server waits for 48 or more free entries (0 too below revision 2);
 * crime repo renderer-poll-sites page, df07f9a. Bursts exceed the FIFO depth.
 */
static void test_cmfifo_poll_predicate(void)
{
    for (unsigned revision = 1; revision <= 2; revision++) {
        g_autofree char *extra = g_strdup_printf(
            "-global sgi-o2-gbe.revision=%u", revision);
        QTestState *q = start(extra);

        g_assert_cmphex(rd(q, 0) & 15, ==, revision);
        for (unsigned burst = 0; burst < 3; burst++) {
            bool ready = false;

            for (unsigned n = 0; n < 130; n++) {
                wr(q, CMAP(n), burst << 24 | n << 8);
            }
            for (unsigned i = 0; i < 100 && !ready; i++) {
                uint32_t free_entries = rd(q, 0x58000) & 0x3f;

                ready = free_entries >= 48 ||
                        (revision < 2 && free_entries == 0);
                if (!ready) {
                    qtest_clock_step(q, 1000000);
                }
            }
            g_assert_true(ready);
        }
        qtest_quit(q);
    }
}

/* Reset alone restores the revision field; nothing reads CTRLSTAT before. */
static void test_revision_reset(void)
{
    for (uint32_t revision = 1; revision <= 2; revision++) {
        g_autofree char *extra = g_strdup_printf(
            "-global sgi-o2-gbe.revision=%u", revision);
        QTestState *q = start(extra);

        wr(q, 0, 0);
        qtest_system_reset(q);
        g_assert_cmphex(rd(q, 0) & 0x3ffffcf, ==, 0x3ffffc0 | revision);
        qtest_quit(q);
    }
}

static void test_revision_rejected(void)
{
    static const unsigned revisions[] = { 0, 3 };

    for (unsigned i = 0; i < ARRAY_SIZE(revisions); i++) {
        g_autofree char *command = g_strdup_printf(
            "timeout 5 %s -nodefaults -display none -accel qtest -M none "
            "-device sgi-o2-gbe,revision=%u", qtest_qemu_binary(NULL),
            revisions[i]);
        g_auto(GStrv) argv = NULL;
        g_autofree char *errors = NULL;
        int status;

        g_assert_true(g_shell_parse_argv(command, NULL, &argv, NULL));
        g_assert_true(sgi_spawn_refused(argv, G_SPAWN_SEARCH_PATH, NULL,
                                        &errors, &status, NULL));
        g_assert_true(WIFEXITED(status));
        g_assert_cmpint(WEXITSTATUS(status), !=, 0);
        g_assert_cmpint(WEXITSTATUS(status), !=, 124);
        g_assert_nonnull(errors);
        g_assert_nonnull(strstr(errors, "GBE revision must be 1 or 2"));
    }
}

/* The destination must refuse a stream from the other revision. */
static void test_revision_migration(void)
{
    for (uint32_t revision = 1; revision <= 2; revision++) {
        g_autofree char *dir = g_dir_make_tmp("gbe-rev-migrate-XXXXXX", NULL);
        g_autofree char *sock = g_build_filename(dir, "migration.sock", NULL);
        g_autofree char *uri = g_strdup_printf("unix:%s", sock);
        g_autofree char *from_extra = g_strdup_printf(
            "-global sgi-o2-gbe.revision=%u", revision);
        g_autofree char *to_extra = g_strdup_printf(
            "-global sgi-o2-gbe.revision=%u -incoming defer", 3 - revision);
        QTestState *from = start(from_extra);
        QTestState *to = start(to_extra);
        int64_t deadline = g_get_monotonic_time() +
                           SGI_MIGRATION_WAIT_MIN_S * G_TIME_SPAN_SECOND;
        g_autofree char *seen = NULL;

        qtest_qmp_assert_success(to,
            "{'execute':'migrate-incoming','arguments':{'uri':%s,"
            "'exit-on-error':false}}", uri);
        qtest_qmp_assert_success(from,
            "{'execute':'migrate','arguments':{'uri':%s}}", uri);
        for (;;) {
            QDict *ret = qtest_qmp_assert_success_ref(to,
                "{'execute':'query-migrate'}");

            g_free(seen);
            seen = g_strdup(qdict_get_try_str(ret, "status") ?: "");
            qobject_unref(ret);
            if (g_str_equal(seen, "failed") ||
                g_str_equal(seen, "completed")) {
                break;
            }
            g_assert_cmpint(g_get_monotonic_time(), <, deadline);
            g_usleep(1000);
        }
        g_assert_cmpstr(seen, ==, "failed");
        g_assert_cmphex(rd(to, 0) & 15, ==, 3 - revision);
        qtest_quit(from);
        qtest_quit(to);
        g_unlink(sock);
        g_rmdir(dir);
    }
}

static void test_i2c_idle(void)
{
    QTestState *q = start("");
    wr(q, 8, 0); /* Release both lines. */
    g_assert_cmphex(rd(q, 8), ==, 0);
    wr(q, 8, 1); /* START: SDA low with clock high. */
    g_assert_cmphex(rd(q, 8), ==, 1);
    g_assert_cmphex(rd(q, 0x10), ==, 3);
    qtest_system_reset(q);
    g_assert_cmphex(rd(q, 8), ==, 3);
    qtest_quit(q);
}


static void test_multitile(void)
{
    QTestState *q = start("");
    mode(q);
    palette(q);
    wr(q, VT(1), 257 | 200 << 12);
    wr(q, VT(4), 129 | 130 << 12);
    wr(q, VT(15), 136 << 12);
    wr(q, VT(16), 129 << 12);
    wr(q, VT(13), 115 | 238 << 12);
    wr(q, VT(14), 129);
    wr(q, 0x30000, 2 << 13 | 1 << 5 | 1);
    wr(q, 0x30004, 129 << 16);
    wr(q, 0x3000c, LIST | 1);
    for (unsigned i = 0; i < 4; i++) {
        descriptor(q, i, (TILE >> 16) + i);
    }
    pixel(q, 0, 0x11223300);
    pixel(q, 65536, 0x44556600);
    pixel(q, 2 * 65536, 0x77889900);
    pixel(q, 3 * 65536 + 7 * 4, 0xaabbcc00);
    wr(q, VT(0), 0);
    qtest_clock_step(q, 5200000);
    g_assert_cmphex(screen(q, 136, 129, 0, 0), ==, 0x112233);
    g_assert_cmphex(screen(q, 136, 129, 128, 0), ==, 0x445566);
    g_assert_cmphex(screen(q, 136, 129, 0, 128), ==, 0x778899);
    g_assert_cmphex(screen(q, 136, 129, 135, 128), ==, 0xaabbcc);
    qtest_quit(q);
}

static void i2c_lines(QTestState *q, unsigned reg, unsigned levels)
{
    wr(q, reg, ~levels & 3);
}

static void i2c_start(QTestState *q, unsigned reg)
{
    i2c_lines(q, reg, 3);
    i2c_lines(q, reg, 2);
}

static void i2c_stop(QTestState *q, unsigned reg)
{
    i2c_lines(q, reg, 0);
    i2c_lines(q, reg, 2);
    i2c_lines(q, reg, 3);
}

static bool i2c_send_byte(QTestState *q, unsigned reg, uint8_t byte)
{
    for (int i = 7; i >= 0; i--) {
        unsigned data = byte >> i & 1;
        i2c_lines(q, reg, data);
        i2c_lines(q, reg, data | 2);
    }
    i2c_lines(q, reg, 1);
    i2c_lines(q, reg, 3);
    bool ack = rd(q, reg) & 1;
    i2c_lines(q, reg, 1);
    return ack;
}

static uint8_t i2c_recv_byte(QTestState *q, unsigned reg, bool ack)
{
    unsigned byte = 0;
    for (unsigned i = 0; i < 8; i++) {
        i2c_lines(q, reg, 1);
        i2c_lines(q, reg, 3);
        byte = byte << 1 | !(rd(q, reg) & 1);
    }
    i2c_lines(q, reg, ack ? 0 : 1);
    i2c_lines(q, reg, ack ? 2 : 3);
    i2c_lines(q, reg, 1);
    return byte;
}

static void test_i2c_slaves(void)
{
    QTestState *q = start("-device at24c-eeprom,bus=/gbe/i2c,"
                         "address=80,rom-size=256 "
                         "-device at24c-eeprom,bus=/gbe/i2cfp,address=80,rom-size=256");
    unsigned regs[] = { 8, 0x10 };
    for (unsigned i = 0; i < 2; i++) {
        unsigned reg = regs[i];
        i2c_start(q, reg);
        g_assert_true(i2c_send_byte(q, reg, 0xa0));
        g_assert_true(i2c_send_byte(q, reg, 7));
        g_assert_true(i2c_send_byte(q, reg, 0x31 + i * 0x42));
        i2c_stop(q, reg);
    }
    for (unsigned i = 0; i < 2; i++) {
        unsigned reg = regs[i];
        i2c_start(q, reg);
        g_assert_true(i2c_send_byte(q, reg, 0xa0));
        g_assert_true(i2c_send_byte(q, reg, 7));
        i2c_start(q, reg);
        g_assert_true(i2c_send_byte(q, reg, 0xa1));
        g_assert_cmphex(i2c_recv_byte(q, reg, false), ==, 0x31 + i * 0x42);
        i2c_stop(q, reg);
        i2c_start(q, reg);
        g_assert_false(i2c_send_byte(q, reg, 0xb0));
        i2c_stop(q, reg);
    }
    qtest_quit(q);
}

static void test_migration_clock(bool ttl)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-gbe-migration-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", sock);
    QTestState *from = start(ttl ?
        "-global sgi-o2-gbe.external-ttl-hz=23000000" : "");
    QTestState *to = start(ttl ?
        "-global sgi-o2-gbe.external-ttl-hz=23000000 -incoming defer" :
        "-incoming defer");
    setup(from);
    if (ttl) {
        wr(from, 0, 0);
        qtest_clock_step(from, 44);
    }
    pixel(from, 0, 0x123456ab);
    descriptor(from, 16, (TILE >> 16) + 1);
    pixel(from, 65536, 0xabcdef00);
    wr(from, 0x3000c, (LIST + 32) | 1);
    wr(from, VT(8), 7 | 6 << 12);
    qtest_irq_intercept_out_named(from, PATH, "sysbus-irq");
    qtest_irq_intercept_out_named(to, PATH, "sysbus-irq");
    uint32_t counter = rd(from, VT(0));
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    g_assert_cmphex(rd(to, VT(0)), ==, counter);
    g_assert_cmphex(rd(to, 0x30008), ==, LIST | 1);
    g_assert_cmphex(rd(to, 0x3000c), ==, (LIST + 32) | 1);
    g_assert_cmphex(screen(to, 31, 4, 0, 0), ==, 0x123456);
    g_assert_cmpuint(qtest_get_irq_raise_count(to, 0), ==, 0);
    if (ttl) {
        /* The retained 0.012 dot makes the next dot arrive after 43 ns. */
        qtest_clock_step(from, 42);
        qtest_clock_step(to, 42);
        g_assert_cmphex(rd(to, VT(0)), ==, counter);
        g_assert_cmphex(rd(from, VT(0)), ==, counter);
        qtest_clock_step(from, 1);
        qtest_clock_step(to, 1);
        g_assert_cmphex(rd(to, VT(0)), ==, counter + 1);
        g_assert_cmphex(rd(from, VT(0)), ==, counter + 1);
        qtest_clock_step(from, 282566);
        qtest_clock_step(to, 282566);
    } else {
        frame(from);
        frame(to);
    }
    g_assert_cmphex(rd(to, VT(0)), ==, rd(from, VT(0)));
    g_assert_cmphex(rd(to, 0x30008), ==, (LIST + 32) | 1);
    g_assert_cmphex(screen(to, 31, 4, 0, 0), ==,
                    screen(from, 31, 4, 0, 0));
    g_assert_cmphex(screen(to, 31, 4, 0, 0), ==, 0xabcdef);
    g_assert_cmpuint(qtest_get_irq_raise_count(to, 0), ==, 1);
    g_assert_cmpuint(qtest_get_irq_raise_count(to, 0), ==,
                     qtest_get_irq_raise_count(from, 0));
    qtest_quit(from);
    qtest_quit(to);
    g_unlink(sock);
    g_rmdir(dir);
}


static void test_migration(void)
{
    test_migration_clock(false);
}

static void test_ttl_migration(void)
{
    test_migration_clock(true);
}

static void test_did_overlay(void)
{
    QTestState *q = start("");
    uint8_t table[1024] = { 0 };
    uint8_t tile[65536];
    setup(q);
    for (unsigned i = 0; i < sizeof(tile); i += 4) {
        stl_be_p(tile + i, 1);
    }
    qtest_memwrite(q, TILE - 0x40000000, tile, sizeof(tile));
    /* Inclusive Y=0 uses block 1. Later rows use block 2. */
    stl_be_p(table, 1 << 19);
    stl_be_p(table + 4, 2047 | 2 << 19);
    stw_be_p(table + 512, 1 << 11);
    stw_be_p(table + 514, 2047 | 2 << 11);
    qtest_memwrite(q, 0x60000, table, sizeof(table));
    stw_be_p(table, 2047 | 3 << 11);
    qtest_memwrite(q, 0x60400, table, 2);
    for (unsigned i = 1; i <= 3; i++) {
        wr(q, WID(i), 3 | i << 5);
    }
    wr(q, CMAP(257), 0xff000000);
    wr(q, CMAP(513), 0x00ff0000);
    wr(q, CMAP(769), 0x0000ff00);
    wr(q, 0x40004, 0x14006);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0xff0000);
    g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0x00ff00);
    g_assert_cmphex(screen(q, 31, 4, 0, 1), ==, 0x0000ff);
    /* Changing the DID vertical alignment advances the selected run. */
    wr(q, VT(17), 77 | (uint32_t)(-62 & 4095) << 12);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x0000ff);
    /* An overlay index overrides normal pixels, but zero stays transparent. */
    descriptor(q, 16, 0x4007);
    uint8_t overlay[] = { 7, 0 };
    qtest_memwrite(q, 0x70000, overlay, sizeof(overlay));
    wr(q, CMAP(4359), 0x89abcd00);
    wr(q, 0x20000, 1 << 5);
    wr(q, 0x20008, (LIST + 32) | 1);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x89abcd);
    g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0x0000ff);
    qtest_writeb(q, 0x70000, 255);
    wr(q, CMAP(4607), 0xa1b2c300);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0xa1b2c3);
    wr(q, CMAP(4607), 0x89abcd00);
    g_assert_cmphex(rd(q, 0x58000), ==, 0);
    wr(q, GMAP(0x89), 0x05000000);
    wr(q, GMAP(0xab), 0x00060000);
    wr(q, GMAP(0xcd), 0x00000700);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x050607);
    wr(q, GMAP(0x10), 0xff000000);
    wr(q, GMAP(0x20), 0x00ee0000);
    wr(q, GMAP(0x30), 0x0000dd00);
    wr(q, 0x70000, 0);
    wr(q, 0x70008, 0x10203000);
    wr(q, 0x78000, 1u << 30);
    wr(q, 0x70004, 1);
    /* Cursor wins over nonzero overlay and bypasses the nonidentity gamma. */
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x102030);
    qtest_quit(q);
}

static void assert_blocked(QTestState *q)
{
    g_autoptr(QDict) reply = qtest_qmp(q,
        "{'execute':'migrate','arguments':{'uri':'unix:/nonexistent'}}");
    g_assert_nonnull(strstr(qdict_get_str(qdict_get_qdict(reply, "error"),
                                        "desc"), "GBE I2C transfer is active"));
}

static void test_i2c_reset_blocker(void)
{
    QTestState *q = start("-device at24c-eeprom,bus=/gbe/i2c,"
                         "address=80,rom-size=256");
    i2c_start(q, 8);
    assert_blocked(q);
    qtest_system_reset(q);
    i2c_start(q, 8);
    g_assert_true(i2c_send_byte(q, 8, 0xa0));
    assert_blocked(q);
    qtest_system_reset(q);
    i2c_start(q, 8);
    g_assert_true(i2c_send_byte(q, 8, 0xa1));
    i2c_lines(q, 8, 1);
    i2c_lines(q, 8, 3);
    assert_blocked(q);
    qtest_system_reset(q);
    i2c_start(q, 8);
    g_assert_true(i2c_send_byte(q, 8, 0xa0));
    i2c_stop(q, 8);
    /* An idle bus reaches URI validation instead of the transfer blocker. */
    g_autoptr(QDict) reply = qtest_qmp(q,
        "{'execute':'migrate','arguments':{'uri':'invalid:unsupported'}}");
    g_assert_null(strstr(qdict_get_str(qdict_get_qdict(reply, "error"), "desc"),
                         "GBE I2C transfer is active"));
    qtest_quit(q);
}


static void test_events(void)
{
    QTestState *q = start("");
    mode(q);
    qtest_irq_intercept_out_named(q, PATH, "sysbus-irq");
    wr(q, VT(8), 2 | 1 << 12);
    wr(q, VT(9), 67 | 2 << 12);
    wr(q, VT(0), 0);
    qtest_clock_step(q, 9700);
    g_assert_cmpuint(qtest_get_irq_raise_count(q, 0), ==, 1);
    g_assert_cmpuint(qtest_get_irq_raise_count(q, 1), ==, 0);
    g_assert_false(qtest_get_irq(q, 0));
    qtest_clock_step(q, 9700);
    g_assert_cmpuint(qtest_get_irq_raise_count(q, 1), ==, 1);
    g_assert_cmpuint(qtest_get_irq_raise_count(q, 2), ==, 1);
    wr(q, VT(8), 2 | 2 << 12);
    g_assert_cmpuint(qtest_get_irq_raise_count(q, 0), ==, 1);
    qtest_clock_step(q, 630500);
    g_assert_cmpuint(qtest_get_irq_raise_count(q, 3), ==, 1);
    qtest_clock_step(q, 19400);
    g_assert_cmpuint(qtest_get_irq_raise_count(q, 0), ==, 2);
    g_assert_cmpuint(qtest_get_irq_raise_count(q, 1), ==, 2);
    g_assert_cmpuint(qtest_get_irq_raise_count(q, 2), ==, 2);
    qtest_quit(q);
}

static void test_depth_and_halves(void)
{
    QTestState *q = start("");
    setup(q);
    pixel(q, 0, 0x12ab3c4d);
    wr(q, WID(0), 1 | 3 << 2);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x33cc44);
    wr(q, WID(0), 2 | 3 << 2);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x1122aa);
    wr(q, 0x30000, 1 << 13 | 1 << 5);
    wr(q, WID(0), 3 | 3 << 2);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x1122aa);
    g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0x33cc44);
    wr(q, 0x30000, 1 << 5);
    wr(q, WID(0), 3);
    wr(q, CMAP(0x12), 0x12345600);
    wr(q, CMAP(0xab), 0xabcdef00);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x123456);
    g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0xabcdef);
    /* RGB8 cannot fit a half-word: reject only normal pixels. */
    wr(q, WID(0), 1 | 5 << 2);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0);
    qtest_quit(q);
}


static void test_access_and_unsupported(void)
{
    QTestState *q = start("");
    wr(q, 0x30000, 0x1234);
    qtest_writeb(q, BASE + 0x30000, 0xff);
    qtest_writew(q, BASE + 0x30000, 0xffff);
    qtest_writel(q, BASE + 0x30001, 0xffffffff);
    qtest_writeq(q, BASE + 0x30000, UINT64_MAX);
    g_assert_cmphex(rd(q, 0x30000), ==, 0x1234);
    wr(q, 0x30000, 0x8000);
    g_assert_cmphex(rd(q, 0x30000), ==, 0x8000);
    wr(q, 0x20000, 0x1234);
    wr(q, 0x20000, 0x2000);
    g_assert_cmphex(rd(q, 0x20000), ==, 0x2000);
    wr(q, 4, 1 << 24);
    g_assert_cmphex(rd(q, 4) & 0x10ffff, ==, 0);
    wr(q, 0xc, 0);
    g_assert_cmphex(rd(q, 0xc), ==, 8);
    wr(q, VT(19), 123);
    g_assert_cmphex(rd(q, VT(19)), ==, 123);
    qtest_quit(q);
}

static void test_frame_lock_outputs(void)
{
    QTestState *q = start("");
    mode(q);
    qtest_irq_intercept_out_named(q, PATH, "timing");
    wr(q, VT(3), 20 | 10 << 12);
    wr(q, VT(7), 3 | 4 << 12);
    wr(q, VT(0), 0);
    qtest_clock_step(q, 1000);
    g_assert_true(qtest_get_irq(q, 1));
    qtest_clock_step(q, 1000);
    g_assert_false(qtest_get_irq(q, 1));
    qtest_set_irq_in(q, PATH, NULL, 11, 1);
    qtest_clock_step(q, 7700);
    g_assert_cmphex(rd(q, VT(0)), ==, 4 << 12);
    /* A held frame-lock input is consumed once, then counting continues. */
    qtest_clock_step(q, 9700);
    g_assert_cmphex(rd(q, VT(0)), ==, 5 << 12);
    qtest_quit(q);
}

static void test_freeze_phase(void)
{
    QTestState *q = start("");

    mode(q);
    qtest_irq_intercept_out_named(q, PATH, "sysbus-irq");
    wr(q, VT(8), 0); /* Events 0 and 1 match line 0. */
    wr(q, VT(0), 0);
    qtest_clock_step(q, 150); /* One dot and half of the next. */
    g_assert_cmphex(rd(q, VT(0)), ==, 1);
    wr(q, VT(0), 1u << 31 | 1);
    qtest_clock_step(q, 1000000);
    g_assert_cmphex(rd(q, VT(0)), ==, 1u << 31 | 1);
    wr(q, VT(0), 1);
    g_assert_cmpuint(qtest_get_irq_raise_count(q, 0), ==, 0);
    /* The half dot is kept and the frozen second is not credited. */
    qtest_clock_step(q, 49);
    g_assert_cmphex(rd(q, VT(0)), ==, 1);
    qtest_clock_step(q, 1);
    g_assert_cmphex(rd(q, VT(0)), ==, 2);
    g_assert_cmpuint(qtest_get_irq_raise_count(q, 0), ==, 0);
    /* The first event comes when the counters wrap to line 0. */
    qtest_clock_step(q, 650000);
    g_assert_cmpuint(qtest_get_irq_raise_count(q, 0), ==, 1);
    qtest_quit(q);
}

static void test_frame_lock_period(void)
{
    /* A preset equal to vt_maxy selects line 0; a larger one is ignored. */
    for (unsigned preset = 67; preset <= 68; preset++) {
        QTestState *q = start("");

        mode(q);
        wr(q, VT(7), 3 | preset << 12);
        /* Line 5, so the natural next line (6) differs from 68 % 67. */
        wr(q, VT(0), 5 << 12);
        qtest_clock_step(q, 2000);
        qtest_set_irq_in(q, PATH, NULL, 11, 1);
        qtest_clock_step(q, 7700);
        g_assert_cmphex(rd(q, VT(0)), ==, preset == 67 ? 0 : 6 << 12);
        qtest_quit(q);
    }
}

static void test_timing_output_connect_midline(void)
{
    QTestState *q = start("");

    mode(q);
    wr(q, VT(3), 20 | 10 << 12);
    wr(q, VT(0), 0);
    qtest_clock_step(q, 500);
    g_assert_cmphex(rd(q, VT(0)), ==, 5);

    qtest_irq_intercept_out_named(q, PATH, "timing");
    g_assert_false(qtest_get_irq(q, 1));
    qtest_clock_step(q, 500);
    g_assert_true(qtest_get_irq(q, 1));
    qtest_clock_step(q, 1000);
    g_assert_false(qtest_get_irq(q, 1));
    g_assert_cmphex(rd(q, VT(0)), ==, 20);
    qtest_quit(q);
}

static void test_timing_output_connect_does_not_drive_level(void)
{
    QTestState *q = start("");

    mode(q);
    wr(q, VT(3), 20 | 10 << 12);
    wr(q, VT(0), 0);
    qtest_clock_step(q, 1500);
    g_assert_cmphex(rd(q, VT(0)), ==, 15);

    qtest_irq_intercept_out_named(q, PATH, "timing");
    /* A new sink keeps its prior level until the next output update. */
    g_assert_false(qtest_get_irq(q, 1));
    qtest_clock_step(q, 500);
    g_assert_false(qtest_get_irq(q, 1));
    g_assert_cmphex(rd(q, VT(0)), ==, 20);
    qtest_quit(q);
}

static void test_timing_output_reconnect_unsynchronized(void)
{
    static const char *sink = "/machine/peripheral/sink";
    static const char *sink_input =
        "/machine/peripheral/sink/unnamed-gpio-in[10]";
    static const uint32_t sink_base = 0x17000000;
    QTestState *q = start("-device sgi-o2-gbe,id=sink");

    mode(q);
    wr(q, 4, 12 | 2 << 8 | 3u << 14 | 1u << 20);
    wr(q, VT(3), 30 | 20 << 12);
    wr(q, VT(8), 2 | 1 << 12);
    wr(q, VT(9), 67 | 2 << 12);
    wr(q, VT(0), 0);
    qtest_sysbus_mmio_map(q, sink, 0, sink_base);
    qtest_set_irq_in(q, sink, NULL, 10, 0);
    qtest_irq_intercept_out_named(q, PATH, "sysbus-irq");
    qtest_clock_step(q, 46);
    set_timing_output_link(q, 1, sink_input);
    g_assert_false(qtest_readl(q, sink_base) & (1u << 4));

    set_timing_output_link(q, 1, "");
    qtest_clock_step(q, 10293);
    g_assert_cmpuint(qtest_get_irq_raise_count(q, 0), ==, 1);

    qtest_clock_step(q, 277);
    set_timing_output_link(q, 1, sink_input);
    g_assert_false(qtest_readl(q, sink_base) & (1u << 4));
    qtest_clock_step(q, 184);
    g_assert_true(qtest_readl(q, sink_base) & (1u << 4));
    qtest_clock_step(q, 923);
    g_assert_true(qtest_readl(q, sink_base) & (1u << 4));
    qtest_clock_step(q, 1);
    g_assert_false(qtest_readl(q, sink_base) & (1u << 4));
    qtest_quit(q);
}

static void test_timing_output_reconnect_after_edge(void)
{
    static const char *sink = "/machine/peripheral/sink";
    static const char *sink_input =
        "/machine/peripheral/sink/unnamed-gpio-in[10]";
    static const uint32_t sink_base = 0x17000000;
    QTestState *q = start("-device sgi-o2-gbe,id=sink");

    mode(q);
    wr(q, 4, 12 | 2 << 8 | 3u << 14 | 1u << 20);
    wr(q, VT(3), 30 | 20 << 12);
    wr(q, VT(0), 0);
    qtest_sysbus_mmio_map(q, sink, 0, sink_base);
    qtest_set_irq_in(q, sink, NULL, 10, 0);

    set_timing_output_link(q, 1, sink_input);
    set_timing_output_link(q, 1, "");
    qtest_clock_step(q, 2308);
    set_timing_output_link(q, 1, sink_input);

    /* Reconnect at x=25 after the x=20 edge, without a source read. */
    g_assert_false(qtest_readl(q, sink_base) & (1u << 4));
    qtest_quit(q);
}


static void test_did_overlapping_cache(void)
{
    QTestState *q = start("");
    uint8_t table[8], terminator[2];
    setup(q);
    pixel(q, 0, 1);
    pixel(q, 31 * 4, 1);
    wr(q, WID(0), 3);
    wr(q, WID(1), 3 | 1 << 5);
    wr(q, CMAP(1), 0x12345600);
    wr(q, CMAP(257), 0xabcdef00);
    /* Frame[0] selects a line table overlapping frame[1]'s first half. */
    stl_be_p(table, 0x00001000);
    stl_be_p(table + 4, 0x07ff1001);
    stw_be_p(terminator, 2047 | 1 << 11);
    qtest_memwrite(q, 0x60000, table, sizeof(table));
    qtest_memwrite(q, 0x60000 + 65476, terminator, sizeof(terminator));
    wr(q, 0x40004, 0x14006);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x123456);
    g_assert_cmphex(screen(q, 31, 4, 0, 1), ==, 0xabcdef);
    qtest_quit(q);
}


static void test_clock_pin_phase(void)
{
    QTestState *q = start("");
    mode(q);
    wr(q, VT(0), 0);
    qtest_clock_step(q, 1);
    wr(q, 0, 3u << 28 | 64); /* Auxiliary output latch, same clock. */
    qtest_clock_step(q, 99);
    g_assert_cmphex(rd(q, VT(0)), ==, 1);
    qtest_clock_step(q, 1);
    wr(q, 4, 3 | 3u << 14 | 1u << 20); /* Same PLL encoding. */
    qtest_clock_step(q, 99);
    g_assert_cmphex(rd(q, VT(0)), ==, 2);
    qtest_clock_step(q, 1);
    /* Equivalent M/N encoding retains the same 10 MHz dot frequency. */
    wr(q, 4, 7 | 1 << 8 | 3u << 14 | 1u << 20);
    qtest_clock_step(q, 99);
    g_assert_cmphex(rd(q, VT(0)), ==, 3);
    qtest_quit(q);
}

static void test_descriptor_cache(void)
{
    QTestState *q = start("");
    setup(q);
    pixel(q, 0, 0x12345600);
    pixel(q, 65536, 0xabcdef00);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x123456);
    descriptor(q, 0, (TILE >> 16) + 1);
    wr(q, WID(0), 3 | 5 << 2);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x123456);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0xabcdef);
    descriptor(q, 16, TILE >> 16);
    wr(q, 0x30008, (LIST + 32) | 1);
    g_assert_cmphex(rd(q, 0x30008), ==, (LIST + 32) | 1);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0xabcdef);
    frame(q);
    g_assert_cmphex(rd(q, 0x30008), ==, LIST | 1);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0xabcdef);
    wr(q, 0x3000c, (LIST + 32) | 1);
    g_assert_cmphex(rd(q, 0x30008), ==, LIST | 1);
    frame(q);
    g_assert_cmphex(rd(q, 0x30008), ==, (LIST + 32) | 1);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x123456);
    qtest_quit(q);
}

static void test_did_prefix(void)
{
    const unsigned x[] = { 16, 31, 32, 63, 64 };
    const uint32_t expected[][5] = {
        { 0xabcdef, 0xabcdef, 0x123456, 0x123456, 0x123456 },
        { 0xabcdef, 0xabcdef, 0x765432, 0x765432, 0x123456 },
    };
    QTestState *q = start("");
    uint8_t table[518] = { 0 };

    mode(q);
    palette(q);
    wr(q, WID(0), 3);
    wr(q, WID(1), 3 | 1 << 5);
    wr(q, WID(2), 3 | 2 << 5);
    wr(q, CMAP(0), 0x12345600);
    wr(q, CMAP(256), 0xabcdef00);
    wr(q, CMAP(512), 0x76543200);
    wr(q, VT(16), 1 << 12);
    stl_be_p(table, 2047 | 1 << 19);
    stw_be_p(table + 512, 31 | 1 << 11);
    wr(q, 0x40004, 0x14006);
    wr(q, VT(0), 0);
    for (unsigned tail = 0; tail < ARRAY_SIZE(expected); tail++) {
        /* Neither tail has a terminator; the first also fails to advance. */
        stw_be_p(table + 514, (tail ? 63 : 31) | 2 << 11);
        qtest_memwrite(q, 0x60000, table, sizeof(table));
        for (unsigned i = 0; i < ARRAY_SIZE(x); i++) {
            wr(q, VT(15), x[i] | (x[i] + 1) << 12);
            frame(q);
            g_assert_cmphex(screen(q, 1, 1, 0, 0), ==, expected[tail][i]);
        }
    }
    qtest_quit(q);
}

static void test_did_prefix_final_halfword(void)
{
    g_autofree char *dir = g_dir_make_tmp("gbe-did-prefix-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "reads.trace", NULL);
    g_autofree char *trace = NULL;
    g_auto(GStrv) lines = NULL;
    QTestState *q = qtest_initf(
        "-M none -cpu R10000 -display none "
        "-device memory-transaction-test,id=memtx,fault-memory=on "
        "-device sgi-o2-gbe,id=gbe,functional-display=on,"
        "ram=/machine/peripheral/memtx/test-memory[0] "
        "-trace enable=memory_region_ops_read,file=%s", path);
    uint8_t entry[4];
    unsigned reads = 0;

    qtest_sysbus_mmio_map(q, PATH, 0, BASE);
    mode(q);
    palette(q);
    wr(q, WID(0), 3);
    wr(q, WID(1), 3 | 1 << 5);
    wr(q, CMAP(0), 0x12345600);
    wr(q, CMAP(256), 0xabcdef00);
    wr(q, VT(15), 16 | 17 << 12);
    wr(q, VT(16), 1 << 12);
    stl_be_p(entry, 2047 | 255 << 11 | 1 << 19);
    qtest_memwrite(q, 0x100000000ULL, entry, 4);
    stw_be_p(entry, 31 | 1 << 11);
    qtest_memwrite(q, 0x1000003feULL, entry, 2);
    /* A reader crossing the block would find a different valid DID. */
    stw_be_p(entry, 2047 | 2 << 11);
    qtest_memwrite(q, 0x100000400ULL, entry, 2);
    wr(q, 0x40004, 0x14000);
    wr(q, VT(0), 0);
    frame(q);
    g_assert_cmphex(screen(q, 1, 1, 0, 0), ==, 0xabcdef);
    qtest_quit(q);
    g_assert_true(g_file_get_contents(path, &trace, NULL, NULL));
    lines = g_strsplit(trace, "\n", -1);
    for (unsigned i = 0; lines[i]; i++) {
        uint64_t address, value;
        unsigned size;
        const char *fields;

        if (!strstr(lines[i], "name 'fault-memory-io'")) {
            continue;
        }
        fields = strstr(lines[i], "addr 0x");
        g_assert_nonnull(fields);
        g_assert_cmpint(sscanf(fields, "addr 0x%" SCNx64 " value 0x%" SCNx64
                              " size %u", &address, &value, &size), ==, 3);
        g_assert_cmpuint(reads, <, 2);
        g_assert_cmphex(address, ==, reads ? 0x1000003feULL : 0x100000000ULL);
        g_assert_cmpuint(size, ==, reads ? 2 : 4);
        reads++;
    }
    g_assert_cmpuint(reads, ==, 2);
    g_unlink(path);
    g_rmdir(dir);
}

static void test_did_boundary_malformed(void)
{
    QTestState *q = start("");
    uint8_t entry[4];
    setup(q);
    pixel(q, 0, 1);
    pixel(q, 11 * 4, 1);
    wr(q, WID(0), 3);
    wr(q, WID(1), 3 | 1 << 5);
    wr(q, CMAP(1), 0x12345600);
    wr(q, CMAP(257), 0xabcdef00);
    stl_be_p(entry, 2047 | 255 << 11 | 127 << 19);
    qtest_memwrite(q, 0x60000, entry, 4);
    stw_be_p(entry, 2047 | 1 << 11);
    qtest_memwrite(q, 0x6fffe, entry, 2);
    wr(q, 0x40004, 0x14006);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0xabcdef);
    /* A matching prefix survives; an unmatched X still exhausts the block. */
    stw_be_p(entry, 10 | 1 << 11);
    qtest_memwrite(q, 0x6fffe, entry, 2);
    wr(q, VT(15), 1 << 12);
    wr(q, VT(16), 1 << 12);
    frame(q);
    g_assert_cmphex(screen(q, 1, 1, 0, 0), ==, 0xabcdef);
    wr(q, VT(15), 11 | 12 << 12);
    frame(q);
    g_assert_cmphex(screen(q, 1, 1, 0, 0), ==, 0x123456);
    /* The next frame retries an invalid physical DID base without wrapping. */
    wr(q, 0x40004, 0x14400);
    frame(q);
    g_assert_cmphex(screen(q, 1, 1, 0, 0), ==, 0x123456);
    qtest_quit(q);
}

static void test_wrapped_producer(void)
{
    QTestState *q = start("");
    setup(q);
    pixel(q, 0, 0x12345600);
    pixel(q, 4, 0xabcdef00);
    pixel(q, 30 * 4, 0x11223300);
    pixel(q, 31 * 4, 0x44556600);
    wr(q, VT(15), 90 | 24 << 12);
    wr(q, VT(16), 65 | 2 << 12);
    wr(q, VT(13), 3 | 71 << 12);
    wr(q, VT(14), 2 | 65 << 12);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x123456);
    g_assert_cmphex(screen(q, 31, 4, 30, 0), ==, 0x112233);
    wr(q, VT(13), 2 | 71 << 12);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 29, 0), ==, 0);
    g_assert_cmphex(screen(q, 31, 4, 30, 0), ==, 0);
    wr(q, VT(13), 3 | 70 << 12); /* Source begins one pixel before crop. */
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0xabcdef);
    g_assert_cmphex(screen(q, 31, 4, 30, 0), ==, 0x445566);
    wr(q, VT(13), 71 | 71 << 12);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0);
    wr(q, VT(13), 98 | 71 << 12);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0);
    /* Zero plane input still passes through an indexed color lookup. */
    wr(q, WID(0), 3);
    wr(q, CMAP(0), 0x10203000);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x102030);
    wr(q, VT(15), 98 | 24 << 12);
    /* Empty geometry uses the existing scanout placeholder, not DMA width. */
    (void)screen(q, 640, 480, 0, 0);
    uint32_t before = rd(q, VT(0));
    qtest_clock_step(q, 100);
    g_assert_cmphex(rd(q, VT(0)), !=, before);
    wr(q, VT(15), 97 | 31 << 12); /* Endpoint equal to period aliases zero. */
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x102030);
    qtest_quit(q);
}

static void test_netbsd_vertical_phase(void)
{
    QTestState *q = start("");
    uint8_t table[1026] = { 0 }, tile[65536];
    setup(q);
    for (unsigned i = 0; i < sizeof(tile); i += 4) {
        stl_be_p(tile + i, 1);
    }
    qtest_memwrite(q, TILE - 0x40000000, tile, sizeof(tile));
    stl_be_p(table, 1 | 1 << 19);
    stl_be_p(table + 4, 2047 | 2 << 19);
    stw_be_p(table + 512, 2047 | 1 << 11);
    stw_be_p(table + 1024, 2047 | 2 << 11);
    qtest_memwrite(q, 0x60000, table, sizeof(table));
    wr(q, WID(1), 3 | 1 << 5);
    wr(q, WID(2), 3 | 2 << 5);
    wr(q, CMAP(257), 0x12345600);
    wr(q, CMAP(513), 0xabcdef00);
    wr(q, 0x40004, 0x14006);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x123456);
    wr(q, VT(17), 77 | (uint32_t)(-61 & 4095) << 12);
    wr(q, VT(18), 43 | (uint32_t)(-60 & 4095) << 12);
    wr(q, 0x70000, 0);
    wr(q, 0x70008, 0x10203000);
    wr(q, 0x78000, 1u << 30);
    wr(q, 0x70004, 1);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0xabcdef);
    g_assert_cmphex(screen(q, 31, 4, 0, 2), ==, 0x102030);
    qtest_quit(q);
}

static void test_cursor_boundaries(void)
{
    QTestState *q = start("");
    setup(q);
    wr(q, VT(4), 32 | 33 << 12);
    wr(q, VT(15), 32 << 12);
    wr(q, VT(16), 32 << 12);
    wr(q, VT(13), 11 | 78 << 12);
    wr(q, VT(14), 32);
    wr(q, VT(18), 43 | (uint32_t)(-34 & 4095) << 12);
    wr(q, 0x70000, 0);
    wr(q, 0x70008, 0x10203000);
    wr(q, 0x7000c, 0x40506000);
    wr(q, 0x70010, 0x70809000);
    wr(q, 0x78000, 1u << 30 | 2u << 28);
    wr(q, 0x78004, 3u << 30);
    wr(q, 0x780fc, 3);
    wr(q, 0x70004, 1);
    frame(q);
    g_assert_cmphex(screen(q, 32, 32, 16, 0), ==, 0x708090);
    g_assert_cmphex(screen(q, 32, 32, 31, 31), ==, 0x708090);
    wr(q, 0x70000, 0xffff);
    g_assert_cmphex(screen(q, 32, 32, 0, 0), ==, 0x405060);
    wr(q, 0x70000, 0xffe0); /* Entire glyph is left of picture. */
    g_assert_cmphex(screen(q, 32, 32, 0, 0), ==, 0);
    wr(q, 0x70000, 5 | 6 << 16);
    wr(q, 0x70004, 3);
    g_assert_cmphex(screen(q, 32, 32, 5, 0), ==, 0x102030);
    g_assert_cmphex(screen(q, 32, 32, 0, 6), ==, 0x102030);
    g_assert_cmphex(screen(q, 32, 32, 0, 0), ==, 0);
    qtest_quit(q);
}

static const uint32_t projection_colors[] = { 0x123456, 0x789abc, 0xde4f80 };
static const struct {
    unsigned x, y, color;
} projection_markers[] = {
    { 0, 0, 1 }, { 31, 0, 2 }, { 0, 31, 2 }, { 31, 31, 3 },
    { 3, 5, 2 }, { 15, 17, 3 }, { 16, 18, 1 }, { 23, 7, 3 },
};

static void projection_mode(QTestState *q, unsigned w, unsigned h,
                             unsigned xp, unsigned yp)
{
    mode(q);
    wr(q, VT(0), 0x80000000);
    wr(q, VT(1), xp | yp << 12);
    wr(q, VT(4), h << 12);
    wr(q, VT(15), w << 12);
    wr(q, VT(16), h << 12);
    wr(q, VT(13), (w - 21) | (xp - 19) << 12);
    wr(q, VT(14), h);
    wr(q, VT(18), (xp - 54) | (-(yp - h) & 4095) << 12);
    wr(q, WID(0), 3 | 5 << 2);
    /* A cursor must bypass gamma; disabled plane inputs remain black. */
    for (unsigned i = 0; i < 256; i++) {
        wr(q, GMAP(i), 0);
    }
}

static void projection_glyph(QTestState *q)
{
    uint32_t words[64] = { 0 };

    for (unsigned i = 0; i < ARRAY_SIZE(projection_markers); i++) {
        unsigned x = projection_markers[i].x;
        unsigned y = projection_markers[i].y;

        words[y * 2 + x / 16] |= projection_markers[i].color <<
                                (30 - 2 * (x % 16));
    }
    for (unsigned i = 0; i < ARRAY_SIZE(words); i++) {
        wr(q, 0x78000 + 4 * i, words[i]);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(projection_colors); i++) {
        wr(q, 0x70008 + 4 * i, projection_colors[i] << 8);
    }
}

static uint32_t projection_position(int x, int y)
{
    return (uint16_t)x | (uint32_t)(uint16_t)y << 16;
}

static void projection_check(QTestState *q, unsigned w, unsigned h,
                              int ox, int oy, bool on, bool crosshair)
{
    g_autofree char *dir = g_dir_make_tmp("gbe-projection-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "frame.ppm", NULL);
    g_autofree char *header = g_strdup_printf("P6\n%u %u\n255\n", w, h);
    g_autofree char *data = NULL;
    gsize size;
    unsigned stride = QEMU_ALIGN_UP(w * 3, 4);

    qtest_qmp_assert_success(q,
        "{'execute':'screendump','arguments':{'filename':%s}}", path);
    g_assert_true(g_file_get_contents(path, &data, &size, NULL));
    g_assert_cmpuint(size, ==, strlen(header) + stride * h);
    g_assert_cmpmem(data, strlen(header), header, strlen(header));
    for (unsigned y = 0; y < h; y++) {
        for (unsigned x = 0; x < w; x++) {
            const uint8_t *pixel = (uint8_t *)data + strlen(header) +
                                   y * stride + x * 3;
            uint32_t actual = pixel[0] << 16 | pixel[1] << 8 | pixel[2];
            uint32_t expected = 0;

            if (on && crosshair && ((int)x == ox || (int)y == oy)) {
                expected = projection_colors[0];
            } else if (on && !crosshair) {
                for (unsigned i = 0; i < ARRAY_SIZE(projection_markers); i++) {
                    if ((int)x == ox + (int)projection_markers[i].x &&
                        (int)y == oy + (int)projection_markers[i].y) {
                        expected = projection_colors[
                            projection_markers[i].color - 1];
                    }
                }
            }
            if (actual != expected) {
                g_test_message("cursor origin (%d,%d), pixel (%u,%u)",
                               ox, oy, x, y);
            }
            g_assert_cmphex(actual, ==, expected);
        }
    }
    g_unlink(path);
    g_rmdir(dir);
}

static void projection_delta(QTestState *q, unsigned xp, unsigned yp,
                              unsigned h, int dx, int dy)
{
    wr(q, VT(18), (xp - 54 - dx) |
        ((uint32_t)(-(int)(yp - h) + dy) & 4095) << 12);
}

static void test_cursor_projection(void)
{
    const struct { unsigned w, h, xp, yp; } modes[] = {
        { 96, 96, 137, 113 }, { 128, 104, 181, 127 },
    };
    const int positions[][2] = {
        { 0, 0 }, { 31, 31 }, { 64, 80 }, { -31, -31 },
        { -5, 7 }, { 11, -3 }, { -31, 11 }, { 8, -31 },
        { -32, 3 }, { 3, -32 }, { 2047, 2047 },
        { -2048, 0 }, { 0, -2048 }, { -2048, -2048 },
    };
    const unsigned hotspots[][2] = { { 0, 0 }, { 3, 5 }, { 31, 31 } };
    const int deltas[][2] = { { -3, 0 }, { 5, 0 }, { 0, -4 }, { 0, 6 } };
    QTestState *q = start("");

    for (unsigned m = 0; m < ARRAY_SIZE(modes); m++) {
        unsigned w = modes[m].w, h = modes[m].h;
        unsigned xp = modes[m].xp, yp = modes[m].yp;

        projection_mode(q, w, h, xp, yp);
        if (m) {
            /* Endpoints equal to the period retain their zero aliases. */
            wr(q, VT(15), xp | w << 12);
            wr(q, VT(16), yp | h << 12);
        }
        projection_glyph(q);
        wr(q, 0x70004, 1);
        for (unsigned i = 0; i < ARRAY_SIZE(positions); i++) {
            uint32_t value = projection_position(positions[i][0],
                                                  positions[i][1]);
            wr(q, 0x70000, value);
            projection_check(q, w, h, positions[i][0], positions[i][1],
                             true, false);
            g_assert_cmphex(rd(q, 0x70000), ==, value);
        }
        wr(q, 0x70000, projection_position(w - 1, h - 1));
        projection_check(q, w, h, w - 1, h - 1, true, false);
        wr(q, 0x70000, projection_position(w, h));
        projection_check(q, w, h, w, h, true, false);
        for (unsigned hot = 0; hot < ARRAY_SIZE(hotspots); hot++) {
            for (unsigned p = 0; p < 3; p++) {
                int px = p == 0 ? 4 : p == 1 ? 48 : w - 2;
                int py = p == 0 ? 6 : p == 1 ? 52 : h - 2;
                int x = px - (int)hotspots[hot][0];
                int y = py - (int)hotspots[hot][1];

                wr(q, 0x70000, projection_position(x, y));
                projection_check(q, w, h, x, y, true, false);
                g_assert_cmphex(screen(q, w, h, px, py), ==,
                               projection_colors[hot]);
            }
        }
        wr(q, 0x70000, projection_position(31, 31));
        for (unsigned d = 0; d < ARRAY_SIZE(deltas); d++) {
            projection_delta(q, xp, yp, h, deltas[d][0], deltas[d][1]);
            projection_check(q, w, h, 31 + deltas[d][0], 31 + deltas[d][1],
                             true, false);
        }
        projection_delta(q, xp, yp, h, 3, -2);
        wr(q, 0x70000, projection_position(7, 9));
        wr(q, 0x70004, 0);
        projection_check(q, w, h, 10, 7, false, false);
        wr(q, 0x70004, 1);
        projection_check(q, w, h, 10, 7, true, false);
        wr(q, 0x70004, 3);
        projection_check(q, w, h, 10, 7, true, true);
        wr(q, 0x70000, projection_position(-5, 9));
        projection_check(q, w, h, -2, 7, true, true);
        wr(q, 0x70004, 2);
        projection_check(q, w, h, -2, 7, false, true);
        projection_delta(q, xp, yp, h, 0, 0);
        wr(q, 0x70000, projection_position(31, 31));
        wr(q, VT(1), 54 | yp << 12);
        wr(q, VT(15), 32 << 12);
        wr(q, 0x70004, 1);
        projection_check(q, 32, h, 0, 0, false, false);
    }
    qtest_quit(q);
}

/* A hide waiting at the snapshot is worked out again on the other side. */
static void test_cursor_hide_migration(void)
{
    g_autofree char *dir = g_dir_make_tmp("gbe-cursor-hide-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", sock);
    QTestState *from = start("");
    QTestState *to = start("-incoming defer");

    wr(from, 0x70004, 1);
    wr(from, 0x70004, 0);
    g_assert_true(qtest_qom_get_bool(from, PATH, "x-test-cursor-hide-pending"));
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    g_assert_true(qtest_qom_get_bool(to, PATH, "x-test-cursor-hide-pending"));
    qtest_quit(from);
    qtest_quit(to);
    g_unlink(sock);
    g_rmdir(dir);
}

static void test_cursor_projection_migration(void)
{
    for (unsigned crosshair = 0; crosshair < 2; crosshair++) {
        g_autofree char *dir =
            g_dir_make_tmp("gbe-cursor-restore-XXXXXX", NULL);
        g_autofree char *sock = g_build_filename(dir, "migration.sock", NULL);
        g_autofree char *uri = g_strdup_printf("unix:%s", sock);
        QTestState *from = start("");
        QTestState *to = start("-incoming defer");
        QTestState *control = start("");
        QTestState *program[] = { from, control };
        const unsigned regs[] = { VT(1), VT(4), VT(15), VT(16), VT(18),
                                  0x70000, 0x70004, 0x70008, 0x7000c,
                                  0x70010 };

        qtest_irq_intercept_out_named(to, PATH, "sysbus-irq");
        for (unsigned i = 0; i < ARRAY_SIZE(program); i++) {
            projection_mode(program[i], 96, 96, 137, 113);
            projection_glyph(program[i]);
            projection_delta(program[i], 137, 113, 96, -3, 11);
            wr(program[i], 0x70000, projection_position(27, -7));
            wr(program[i], 0x70004, crosshair ? 3 : 1);
        }
        qtest_qmp_assert_success(to,
            "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
        sgi_migrate_stopped(from, uri);
        sgi_wait_migration(to, "completed");
        for (unsigned i = 0; i < ARRAY_SIZE(regs); i++) {
            g_assert_cmphex(rd(to, regs[i]), ==, rd(control, regs[i]));
        }
        for (unsigned i = 0; i < 64; i++) {
            g_assert_cmphex(rd(to, 0x78000 + 4 * i), ==,
                            rd(control, 0x78000 + 4 * i));
        }
        projection_check(to, 96, 96, 24, 4, true, crosshair);
        projection_check(control, 96, 96, 24, 4, true, crosshair);
        for (unsigned i = 0; i < 4; i++) {
            g_assert_cmpuint(qtest_get_irq_raise_count(to, i), ==, 0);
        }
        qtest_system_reset(to);
        g_assert_cmphex(rd(to, 0x70000), ==, 0);
        g_assert_cmphex(rd(to, 0x70004), ==, 0);
        projection_mode(to, 96, 96, 137, 113);
        projection_check(to, 96, 96, 0, 0, false, false);
        for (unsigned i = 0; i < 4; i++) {
            g_assert_cmpuint(qtest_get_irq_raise_count(to, i), ==, 0);
        }
        qtest_quit(from);
        qtest_quit(to);
        qtest_quit(control);
        g_unlink(sock);
        g_rmdir(dir);
    }
}

static void test_fractional_and_changed_clock(void)
{
    QTestState *q = start("");
    mode(q);
    wr(q, 4, 12 | 2 << 8 | 3u << 14 | 1u << 20);
    wr(q, VT(0), 0);
    qtest_clock_step(q, 1199);
    g_assert_cmphex(rd(q, VT(0)), ==, 12);
    qtest_clock_step(q, 1);
    g_assert_cmphex(rd(q, VT(0)), ==, 13);
    qtest_clock_step(q, 1);
    wr(q, 4, 7 | 3u << 14 | 1u << 20); /* Change to 20 MHz. */
    qtest_clock_step(q, 49);
    g_assert_cmphex(rd(q, VT(0)), ==, 13);
    qtest_clock_step(q, 1);
    g_assert_cmphex(rd(q, VT(0)), ==, 14);
    qtest_quit(q);
}


static void dma_address_setup(QTestState *q, bool legacy)
{
    uint32_t base = legacy ? 0 : 0x40000000u;

    mode(q);
    palette(q);
    qtest_writew(q, 0xd50020, (base + 0xd60000) >> 16);
    qtest_writew(q, 0xd50080, (base + 0xd70000) >> 16);
    qtest_writel(q, 0xd60000, 0x123456a7);
    qtest_writel(q, 0xd60004, 0xabcdefa7);
    qtest_writel(q, 0xd70000, 0x987654a7);
    qtest_writel(q, 0xd70004, 0x334455a7);
    wr(q, 0x30000, 2 << 13 | 1 << 5);
    wr(q, 0x30004, 128 << 16);
    wr(q, 0x3000c, (base + 0xd50020) | 1);
    wr(q, VT(0), 0);
    frame(q);
}

static void test_dma_address_fields(void)
{
    for (unsigned legacy = 0; legacy < 2; legacy++) {
        g_autofree char *dir = g_dir_make_tmp("gbe-address-log-XXXXXX", NULL);
        g_autofree char *log = g_build_filename(dir, "dma.txt", NULL);
        g_autofree char *args = g_strdup_printf("-d guest_errors -D %s", log);
        QTestState *q = start_view(legacy, "64M", args);
        unsigned faults = 0;
        uint32_t base = legacy ? 0 : 0x40000000u;
        /* Past the RAM in the legacy view, no window in the other. */
        uint32_t refused = legacy ? 0x20000000u : 0;
        uint32_t reserved = legacy ? 0x90000000u : 0x80000000u;
        uint32_t first = base + 0xd50020, second = base + 0xd50080;
        uint16_t entry = (base + 0xd60000) >> 16;
        uint8_t table[514] = { 0 };
        const uint32_t invalid_lists[] = {
            refused + 0xd50020, reserved + 0x20, 0xffffffe0,
            legacy ? 0x10000020 : 0x80000020,
        };
        const uint16_t invalid_tiles[] = {
            bswap16(entry), (refused + 0xd60000) >> 16, reserved >> 16, 0xffff,
            legacy ? 0x1000 : 0x8000,
        };

        dma_address_setup(q, legacy);
        g_assert_cmphex(rd(q, 0x30008), ==, first | 1);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x123456);
        wr(q, 0x3000c, second | 1);
        g_assert_cmphex(rd(q, 0x30008), ==, first | 1);
        frame(q);
        g_assert_cmphex(rd(q, 0x30008), ==, second | 1);
        g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0x334455);
        wr(q, 0x3000c, first | 1);
        frame(q);
        for (unsigned i = 0; i < ARRAY_SIZE(invalid_lists); i++) {
            wr(q, 0x3000c, invalid_lists[i] | 1);
            frame(q);
            g_assert_cmphex(rd(q, 0x30008), ==, invalid_lists[i] | 1);
            g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0);
            g_assert_cmpuint(dma_faults(log), ==, ++faults);
        }
        wr(q, 0x3000c, first | 1);
        for (unsigned i = 0; i < ARRAY_SIZE(invalid_tiles); i++) {
            qtest_writew(q, 0xd50020, invalid_tiles[i]);
            frame(q);
            g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0);
            g_assert_cmpuint(dma_faults(log), ==, ++faults);
        }
        qtest_writew(q, 0xd50020, 0);
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0);
        g_assert_cmpuint(dma_faults(log), ==, faults);
        qtest_writew(q, 0xd50020, entry);
        qtest_writew(q, 0xd50100, (base + 0xd80000) >> 16);
        qtest_writel(q, 0xd80000, 0x07000900);
        wr(q, CMAP(4359), 0x89abcd00);
        wr(q, CMAP(4361), 0x76543200);
        wr(q, 0x20000, 1 << 5);
        wr(q, 0x20008, (base + 0xd50100) | 1);
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x89abcd);
        g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0xabcdef);
        wr(q, 0x3000c, (refused + 0xd50020) | 1);
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x89abcd);
        g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0);
        wr(q, 0x3000c, first | 1);
        frame(q);
        qtest_writew(q, 0xd50100, (refused + 0xd80000) >> 16);
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x123456);
        qtest_writew(q, 0xd50100, 0);
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x123456);
        wr(q, 0x20008, (refused + 0xd50100) | 1);
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x123456);
        wr(q, 0x20008, 0);
        stl_be_p(table, 2047 | 1 << 19);
        stw_be_p(table + 512, 2047 | 1 << 11);
        qtest_memwrite(q, 0xd90000, table, sizeof(table));
        wr(q, WID(0), 3);
        wr(q, WID(1), 3 | 1 << 5);
        wr(q, CMAP(0xa7), 0x13579b00);
        wr(q, CMAP(0x1a7), 0x24681300);
        wr(q, 0x40004, (base + 0xd90000) >> 16 | 1 << 16);
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x246813);
        const uint32_t invalid_did[] = {
            (refused + 0xd90000) >> 16,
            reserved >> 16, 0xffff, legacy ? 0x1000 : 0x8000,
        };
        for (unsigned i = 0; i < ARRAY_SIZE(invalid_did); i++) {
            wr(q, 0x40004, invalid_did[i] | 1 << 16);
            frame(q);
            g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x13579b);
        }
        qtest_system_reset(q);
        g_autoptr(QDict) view = qtest_qmp(q,
            "{'execute':'qom-get','arguments':{'path':%s,"
            "'property':'dma-view'}}", PATH);
        g_assert_cmpstr(qdict_get_str(view, "return"), ==,
                        legacy ? "legacy-software" : "crime-1.5");
        g_autoptr(QDict) immutable = qtest_qmp(q,
            "{'execute':'qom-set','arguments':{'path':%s,"
            "'property':'dma-view','value':%s}}", PATH,
            legacy ? "crime-1.5" : "legacy-software");
        g_assert_true(qdict_haskey(immutable, "error"));
        qtest_quit(q);
        g_unlink(log);
        g_rmdir(dir);
    }
}

/* The legacy view takes the CRIME window as well as the low one. */
static void test_dma_address_legacy_crime_window(void)
{
    g_autofree char *dir = g_dir_make_tmp("gbe-crime-window-XXXXXX", NULL);
    g_autofree char *log = g_build_filename(dir, "dma.txt", NULL);
    g_autofree char *args = g_strdup_printf("-d guest_errors -D %s", log);
    QTestState *q = start_view(true, "64M", args);
    const uint32_t base = 0x40000000u;
    const uint32_t refused[] = { 0x20000020, 0x90000020, 0xffffffe0 };
    uint8_t table[514] = { 0 };
    unsigned faults = 0;

    dma_address_setup(q, false);
    g_assert_cmphex(rd(q, 0x30008), ==, (base + 0xd50020) | 1);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x123456);
    g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0xabcdef);
    g_assert_cmpuint(dma_faults(log), ==, 0);
    /* The low-form tile entry names the same RAM. */
    qtest_writew(q, 0xd50020, 0xd7);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x987654);
    qtest_writew(q, 0xd50020, (base + 0xd60000) >> 16);
    wr(q, 0x3000c, 0xd50020 | 1);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x123456);
    wr(q, 0x3000c, (base + 0xd50020) | 1);
    frame(q);
    for (unsigned i = 0; i < ARRAY_SIZE(refused); i++) {
        wr(q, 0x3000c, refused[i] | 1);
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0);
        g_assert_cmpuint(dma_faults(log), ==, ++faults);
    }
    wr(q, 0x3000c, (base + 0xd50020) | 1);
    qtest_writew(q, 0xd50100, (base + 0xd80000) >> 16);
    qtest_writel(q, 0xd80000, 0x07000900);
    wr(q, CMAP(4359), 0x89abcd00);
    wr(q, 0x20000, 1 << 5);
    wr(q, 0x20008, (base + 0xd50100) | 1);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x89abcd);
    wr(q, 0x20008, 0);
    stl_be_p(table, 2047 | 1 << 19);
    stw_be_p(table + 512, 2047 | 1 << 11);
    qtest_memwrite(q, 0xd90000, table, sizeof(table));
    wr(q, WID(0), 3);
    wr(q, WID(1), 3 | 1 << 5);
    wr(q, CMAP(0xa7), 0x13579b00);
    wr(q, CMAP(0x1a7), 0x24681300);
    wr(q, 0x40004, (base + 0xd90000) >> 16 | 1 << 16);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x246813);
    qtest_quit(q);
    g_unlink(log);
    g_rmdir(dir);
}

static void test_dma_address_boundaries(void)
{
    /*
     * Form 0 is the legacy view's low window, 2 its CRIME window. Past the end
     * of either, that view reads the same RAM again from its start.
     */
    for (unsigned form = 0; form < 3; form++) {
        bool legacy = form != 1;
        QTestState *q = start_view(legacy, "1G", "");
        uint32_t base = form ? 0x40000000u : 0;
        uint32_t end = form ? 0x80000000u : 0x40000000u;
        uint32_t past = legacy ? 0x123456 : 0;

        mode(q);
        palette(q);
        wr(q, WID(0), 3);
        wr(q, CMAP(0xa7), 0x12345600);
        wr(q, VT(1), 1024 | 200 << 12);
        wr(q, VT(4), 128 | 129 << 12);
        wr(q, VT(15), 511 | 512 << 12);
        wr(q, VT(16), 127 | 128 << 12);
        wr(q, VT(13), 491 | 1005 << 12);
        wr(q, VT(14), 128);
        qtest_writew(q, 0x10020, (end - 65536) >> 16);
        qtest_writeb(q, end - base - 1, 0xa7);
        /* A refused address must differ from a wrapped RAM read. */
        qtest_writeb(q, 0xffff, 0xa7);
        qtest_writeb(q, 0xd6ffff, 0xa7);
        qtest_writew(q, 0x20, (base + 0xd60000) >> 16);
        qtest_writew(q, end - base - 32, (base + 0xd60000) >> 16);
        wr(q, 0x30000, 1 << 5);
        wr(q, 0x30004, 128 << 16);
        wr(q, 0x3000c, (base + 0x10020) | 1);
        wr(q, VT(0), 0);
        qtest_clock_step(q, 20500000);
        g_assert_cmphex(screen(q, 1, 1, 0, 0), ==, 0x123456);
        qtest_writew(q, 0x10020, end >> 16);
        qtest_clock_step(q, 20500000);
        g_assert_cmphex(screen(q, 1, 1, 0, 0), ==, past);
        wr(q, 0x3000c, (end + 32) | 1);
        qtest_clock_step(q, 20500000);
        g_assert_cmphex(screen(q, 1, 1, 0, 0), ==, past);
        wr(q, 0x3000c, 0x80000021);
        qtest_clock_step(q, 20500000);
        g_assert_cmphex(screen(q, 1, 1, 0, 0), ==, past);
        wr(q, 0x3000c, 0xffffffe1);
        qtest_clock_step(q, 20500000);
        g_assert_cmphex(screen(q, 1, 1, 0, 0), ==, past);
        /* Crossing spans also fail the independent 8 KiB list-page bound. */
        wr(q, 0x30000, 17 << 5);
        wr(q, 0x3000c, (end - 32) | 1);
        qtest_clock_step(q, 20500000);
        g_assert_cmphex(screen(q, 1, 1, 0, 0), ==, 0);
        wr(q, 0x3000c, 0xffffffe1);
        qtest_clock_step(q, 20500000);
        g_assert_cmphex(screen(q, 1, 1, 0, 0), ==, 0);
        g_assert_cmphex(qtest_readb(q, end - base - 1), ==, 0xa7);
        qtest_quit(q);
    }
}

/* IRIX's three entries for the tile at 0x50050000, and 0x9005. */
static void test_dma_address_high_tile(void)
{
    const uint16_t entries[] = { 0x5005, 0x1005, 0xd005, 0x9005 };
    QTestState *q = start_view(true, "1G", "");

    dma_address_setup(q, true);
    qtest_writel(q, 0x10050000, 0x13579ba7);
    for (unsigned i = 0; i < ARRAY_SIZE(entries); i++) {
        qtest_writew(q, 0xd50020, 0);
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0);
        qtest_writew(q, 0xd50020, entries[i]);
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x13579b);
    }
    qtest_quit(q);
}

static void test_dma_address_migration(void)
{
    for (unsigned legacy = 0; legacy < 2; legacy++) {
        for (unsigned mismatch = 0; mismatch < 2; mismatch++) {
            g_autofree char *dir = g_dir_make_tmp("gbe-view-migrate-XXXXXX",
                                                 NULL);
            g_autofree char *sock = g_build_filename(dir, "migration.sock",
                                                    NULL);
            g_autofree char *uri = g_strdup_printf("unix:%s", sock);
            QTestState *from = start_view(legacy, "64M", "");
            QTestState *to = start_view(legacy ^ mismatch, "64M",
                                       "-incoming defer");
            uint32_t base = legacy ? 0 : 0x40000000u;
            QTestState *control = mismatch ? NULL :
                                  start_view(legacy, "64M", "");

            if (control) {
                dma_address_setup(control, legacy);
                qtest_writew(control, 0xd50020, (base + 0xd70000) >> 16);
                qtest_irq_intercept_out_named(control, PATH, "sysbus-irq");
            }
            dma_address_setup(from, legacy);
            qtest_writew(from, 0xd50020, (base + 0xd70000) >> 16);
            qtest_irq_intercept_out_named(to, PATH, "sysbus-irq");
            qtest_qmp_assert_success(to,
                "{'execute':'migrate-incoming','arguments':{'uri':%s,"
                "'exit-on-error':false}}", uri);
            qtest_qmp_assert_success(from,
                "{'execute':'migrate','arguments':{'uri':%s}}", uri);
            sgi_wait_migration(to, mismatch ? "failed" : "completed");
            if (mismatch) {
                g_assert_cmphex(rd(to, 0x30008), ==, 0);
                g_assert_cmphex(rd(to, 0x3000c), ==, 0);
                g_assert_cmphex(rd(to, VT(0)), ==, 0x80000000u);
            } else {
                g_assert_cmphex(rd(to, 0x30008), ==, (base + 0xd50020) | 1);
                g_assert_cmphex(screen(to, 31, 4, 0, 0), ==, 0x123456);
                g_assert_cmpuint(qtest_get_irq_raise_count(to, 0), ==, 0);
                wr(to, WID(0), 3 | 5 << 2);
                g_assert_cmphex(screen(to, 31, 4, 0, 0), ==, 0x123456);
                frame(to);
                frame(control);
                g_assert_cmphex(rd(to, VT(0)), ==, rd(control, VT(0)));
                g_assert_cmphex(screen(to, 31, 4, 0, 0), ==, 0x987654);
                g_assert_cmphex(screen(to, 31, 4, 0, 0), ==,
                                screen(control, 31, 4, 0, 0));
                g_assert_cmpuint(qtest_get_irq_raise_count(to, 0), ==,
                                 qtest_get_irq_raise_count(control, 0));
                qtest_quit(control);
            }
            qtest_quit(from);
            qtest_quit(to);
            g_unlink(sock);
            g_rmdir(dir);
        }
    }
}

#define CRIME_BASE 0x14000000u
#define MTE_BASE 0x15003000u
#define MTE_TLB 0x15001700u

static QTestState *start_board_with(const char *image, bool legacy,
                                    const char *extra)
{
    QTestState *q = qtest_initf(
        "-M o2,register-test-profile=on,bank-profile=8x128m-synthetic,"
        "crime-profile=%s,reset-low-ram-approx=on,"
        "functional-memory-transfer=on,prom-private-window=on,"
        "prom-sb64-reset=on,gbe11-registers=on,prom-id-word=on,"
        "password-clear-input=0,rom-image=%s,rom-size=524288,"
        "rom-offset=0,rom-pad-byte=238 -cpu R10000 -m 1G -nodefaults %s",
        legacy ? "legacy-software" : "1.5", image, extra);

    for (unsigned bank = 0; bank < 8; bank++) {
        qtest_writeq(q, CRIME_BASE + 0x208 + bank * 8,
                     0x100 | bank << 2);
    }
    return q;
}

static QTestState *start_board(const char *image, bool legacy)
{
    return start_board_with(image, legacy, "");
}

static void test_dma_address_board_domains(void)
{
    g_autofree char *dir = g_dir_make_tmp("gbe-address-domain-XXXXXX", NULL);
    g_autofree char *image = g_build_filename(dir, "synthetic.bin", NULL);

    g_assert_true(g_file_set_contents(image, "\0", 1, NULL));
    for (int legacy = 1; legacy >= 0; legacy--) {
        QTestState *q = start_board(image, legacy);
        uint32_t base = legacy ? 0 : 0x40000000u;
        uint32_t list = base + 0xd50020;
        uint32_t tile = base + 0xd60000;

        mode(q);
        palette(q);
        qtest_writew(q, 0x40d50020, tile >> 16);
        qtest_writel(q, 0x40d60000, 0x123456ab);
        qtest_writel(q, 0x40d60004, 0xabcdef01);
        wr(q, 0x30000, 2 << 13 | 1 << 5);
        wr(q, 0x30004, 128 << 16);
        wr(q, 0x3000c, list | 1);
        wr(q, VT(0), 0);
        frame(q);
        g_assert_cmphex(rd(q, 0x30008), ==, list | 1);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x123456);
        g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0xabcdef);
        /* An address in no window of the view must not alias RAM. */
        wr(q, 0x3000c, ((legacy ? 0x20000000u : 0) + 0xd50020) | 1);
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0);
        if (legacy) {
            /* The CRIME window reaches the same RAM. */
            wr(q, 0x3000c, (0x40000000u + 0xd50020) | 1);
            frame(q);
            g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x123456);
        }
        wr(q, 0x3000c, list | 1);
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x123456);
        qtest_quit(q);
    }
    g_unlink(image);
    g_rmdir(dir);
}


static void dma_board_copy(QTestState *q, bool legacy, uint32_t source,
                           uint32_t destination, unsigned sx, unsigned dx)
{
    uint32_t mode = 1u << 11 | (legacy ? 1 << 2 : 4 << 5 | 5 << 2);

    if (legacy) {
        qtest_writeq(q, 0x15001000,
                     (uint64_t)(0x8000 | source >> 16) << 48);
        qtest_writeq(q, 0x15001200,
                     (uint64_t)(0x8000 | destination >> 16) << 48);
    } else {
        qtest_writeq(q, MTE_TLB,
                     (uint64_t)(0x80000000u | source >> 12) << 32);
        qtest_writeq(q, MTE_TLB + 128,
                     (uint64_t)(0x80000000u | destination >> 12) << 32);
    }
    qtest_writel(q, MTE_BASE + 8, UINT32_MAX);
    qtest_writel(q, MTE_BASE + 0x20, legacy ? sx << 16 : sx);
    qtest_writel(q, MTE_BASE + 0x28, legacy ? (sx + 7) << 16 : sx + 7);
    qtest_writel(q, MTE_BASE + 0x30, legacy ? dx << 16 : dx);
    qtest_writel(q, MTE_BASE + 0x38, legacy ? (dx + 7) << 16 : dx + 7);
    qtest_writel(q, MTE_BASE + 0x40, 1);
    qtest_writel(q, MTE_BASE + 0x48, 1);
    qtest_writel(q, MTE_BASE + 0x800, mode);
}

static void test_dma_address_mte_banks(void)
{
    g_autofree char *dir = g_dir_make_tmp("gbe-dma-banks-XXXXXX", NULL);
    g_autofree char *image = g_build_filename(dir, "synthetic.bin", NULL);
    const uint8_t source[] = {
        0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17,
        0xa7, 0xa7, 0xa7, 0xa7, 0xa7, 0xa7, 0xa7, 0xa7,
        0x5b, 0x5b, 0x5b, 0x5b, 0x5b, 0x5b, 0x5b, 0x5b,
    };

    g_assert_true(g_file_set_contents(image, "\0", 1, NULL));
    /* Form 0 is the legacy view's low window, 2 its CRIME window. */
    for (unsigned form = 0; form < 3; form++) {
        bool legacy = form != 1;
        QTestState *q = start_board(image, legacy);
        uint32_t base = form ? 0x40000000u : 0;
        uint8_t actual[24];

        mode(q);
        palette(q);
        wr(q, WID(0), 3);
        wr(q, CMAP(0), 0);
        wr(q, CMAP(0x17), 0x12345600);
        wr(q, CMAP(0xa7), 0xabcdef00);
        wr(q, CMAP(0x5b), 0x76543200);
        wr(q, CMAP(4359), 0x89abcd00);
        qtest_memwrite(q, 0x40030000, source, sizeof(source));
        qtest_writel(q, 0x40040000, 0x07000000);
        qtest_writew(q, LIST + 32, (base + 0x08020000) >> 16);
        qtest_writew(q, LIST + 128, (base + 0x40000) >> 16);
        wr(q, 0x30000, 1 << 5);
        wr(q, 0x30004, 128 << 16);
        wr(q, 0x3000c, (base + 0x10020) | 1);
        wr(q, 0x20000, 1 << 5);
        wr(q, 0x20008, (base + 0x10080) | 1);
        /* Only admitted MTE operations populate either destination tile. */
        dma_board_copy(q, legacy, 0x40030000, 0x48020000, 0, 0);
        dma_board_copy(q, legacy, 0x40030000, 0x48020000, 8, 16);
        dma_board_copy(q, legacy, 0x40030000, 0x50020000, 8, 0);
        dma_board_copy(q, legacy, 0x40030000, 0x50020000, 0, 16);
        /* A wrong fallback into bank zero must produce a nonzero pixel. */
        dma_board_copy(q, legacy, 0x40030000, 0x40020000, 16, 0);
        dma_board_copy(q, legacy, 0x40030000, 0x40020000, 16, 16);
        qtest_memread(q, 0x40020000, actual, sizeof(actual));
        g_assert_cmpmem(actual, 8, source + 16, 8);
        g_assert_cmpmem(actual + 16, 8, source + 16, 8);
        qtest_memread(q, 0x48020000, actual, sizeof(actual));
        g_assert_cmpmem(actual, 8, source, 8);
        g_assert_cmpmem(actual + 16, 8, source + 8, 8);
        wr(q, VT(0), 0);
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x89abcd);
        g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0x123456);
        g_assert_cmphex(screen(q, 31, 4, 7, 0), ==, 0x123456);
        g_assert_cmphex(screen(q, 31, 4, 8, 0), ==, 0);
        g_assert_cmphex(screen(q, 31, 4, 16, 0), ==, 0xabcdef);
        g_assert_cmphex(screen(q, 31, 4, 23, 0), ==, 0xabcdef);
        /* Overlap keeps the lower numbered bank, then remapping selects 2. */
        qtest_writeq(q, CRIME_BASE + 0x208 + 2 * 8, 0x104);
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0x123456);
        qtest_writeq(q, CRIME_BASE + 0x208 + 1 * 8, 0x108);
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0xabcdef);
        g_assert_cmphex(screen(q, 31, 4, 16, 0), ==, 0x123456);
        qtest_writeq(q, CRIME_BASE + 0x208 + 2 * 8, 0x108);
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x89abcd);
        qtest_writeq(q, CRIME_BASE + 0x208 + 1 * 8, 4);
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x89abcd);
        qtest_writeq(q, CRIME_BASE + 0x208 + 1 * 8, 0x104);
        qtest_writeq(q, CRIME_BASE + 0x208 + 2 * 8, 0x108);
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0x123456);
        g_assert_cmphex(screen(q, 31, 4, 16, 0), ==, 0xabcdef);
        qtest_memread(q, 0x40030000, actual, sizeof(source));
        g_assert_cmpmem(actual, sizeof(source), source, sizeof(source));
        qtest_quit(q);
    }
    g_unlink(image);
    g_rmdir(dir);
}

static void assert_cpu_route(QTestState *q, bool legacy, bool active)
{
    for (unsigned ip = 0; ip < 5; ip++) {
        g_assert_cmpint(qtest_get_irq(q, ip), ==,
                        active && ip == (legacy ? 0 : 1));
    }
}

static void test_board_interrupts(void)
{
    g_autofree char *dir = g_dir_make_tmp("gbe-board-events-XXXXXX", NULL);
    g_autofree char *image = g_build_filename(dir, "synthetic.bin", NULL);
    const uint64_t first = 1u << 16, second = 1u << 17;

    /* Padding a test-owned byte does not supply or execute SGI firmware. */
    g_assert_true(g_file_set_contents(image, "\0", 1, NULL));
    for (unsigned legacy = 0; legacy < 2; legacy++) {
        QTestState *q = start_board(image, legacy);
        qtest_irq_intercept_out_named(q, "/machine/crime", "cpu-ip");
        mode(q);
        wr(q, VT(8), 2 | 1 << 12);
        wr(q, VT(9), 4095 | 4095 << 12);
        wr(q, VT(0), 0);
        qtest_clock_step(q, 19400);
        g_assert_cmphex(qtest_readq(q, CRIME_BASE + 0x28) &
                        (first | second), ==, first | second);
        assert_cpu_route(q, legacy, false);
        qtest_writeq(q, CRIME_BASE + 0x18, first);
        assert_cpu_route(q, legacy, true);
        qtest_writeq(q, CRIME_BASE + 0x18, first | second);
        qtest_writeq(q, CRIME_BASE + 0x28, (uint32_t)~first);
        g_assert_cmphex(qtest_readq(q, CRIME_BASE + 0x28) &
                        (first | second), ==, second);
        assert_cpu_route(q, legacy, true);
        qtest_writeq(q, CRIME_BASE + 0x18, first);
        assert_cpu_route(q, legacy, false);
        qtest_writeq(q, CRIME_BASE + 0x18, second);
        assert_cpu_route(q, legacy, true);
        qtest_writeq(q, CRIME_BASE + 0x28, (uint32_t)~second);
        g_assert_cmphex(qtest_readq(q, CRIME_BASE + 0x28) &
                        (first | second), ==, 0);
        assert_cpu_route(q, legacy, false);
        /* Fresh events in the next frame relatch both causes. */
        frame(q);
        g_assert_cmphex(qtest_readq(q, CRIME_BASE + 0x28) &
                        (first | second), ==, first | second);
        assert_cpu_route(q, legacy, true);
        qtest_writeq(q, CRIME_BASE + 0x28, (uint32_t)~(first | second));
        g_assert_cmphex(qtest_readq(q, CRIME_BASE + 0x28) &
                        (first | second), ==, 0);
        assert_cpu_route(q, legacy, false);
        qtest_quit(q);
    }
    g_unlink(image);
    g_rmdir(dir);
}


static void test_board_dma_reset(void)
{
    g_autofree char *dir = g_dir_make_tmp("gbe-board-reset-XXXXXX", NULL);
    g_autofree char *image = g_build_filename(dir, "synthetic.bin", NULL);
    const uint64_t causes = 3u << 16;
    const uint32_t normal = 0x48020000u, overlay = 0x50030000u;
    const uint32_t replacement = 0x58040000u;
    uint8_t saved[8], actual[8];

    g_assert_true(g_file_set_contents(image, "\0", 1, NULL));
    QTestState *q = start_board(image, false);
    qtest_irq_intercept_out_named(q, "/machine/crime", "cpu-ip");
    mode(q);
    palette(q);
    qtest_writew(q, LIST, normal >> 16);
    qtest_writew(q, LIST + 32, overlay >> 16);
    qtest_writel(q, normal, 0x123456fe);
    qtest_writel(q, normal + 4, 0xabcdefa7);
    qtest_writel(q, replacement, 0x987654ab);
    qtest_writel(q, replacement + 4, 0x334455cd);
    qtest_writel(q, overlay, 0x07000900);
    wr(q, CMAP(4359), 0x89abcd00);
    wr(q, CMAP(4361), 0x76543200);
    wr(q, 0x30000, 2 << 13 | 1 << 5);
    wr(q, 0x30004, 128 << 16);
    wr(q, 0x3000c, LIST | 1);
    wr(q, 0x20000, 1 << 5);
    wr(q, 0x20008, (LIST + 32) | 1);
    wr(q, VT(8), 2 | 1 << 12);
    wr(q, VT(0), 0);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x89abcd);
    g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0xabcdef);
    g_assert_cmphex(qtest_readq(q, CRIME_BASE + 0x28) & causes, ==, causes);
    qtest_writeq(q, CRIME_BASE + 0x18, causes);
    assert_cpu_route(q, false, true);
    qtest_memread(q, normal, saved, sizeof(saved));
    wr(q, 0x30000, 1u << 15 | 2 << 13 | 1 << 5);
    g_assert_cmphex(qtest_readq(q, CRIME_BASE + 0x28) & causes, ==, causes);
    assert_cpu_route(q, false, true);
    g_assert_cmphex(rd(q, 0x30008), ==, LIST | 1);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x89abcd);
    g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0);
    qtest_memread(q, normal, actual, sizeof(actual));
    g_assert_cmpmem(saved, sizeof(saved), actual, sizeof(actual));
    qtest_writew(q, LIST, replacement >> 16);
    qtest_writel(q, normal + 4, 0x55667700);
    wr(q, 0x20000, 1u << 13 | 1 << 5);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0);
    wr(q, 0x30000, 2 << 13 | 1 << 5);
    g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x987654);
    g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0x334455);
    wr(q, 0x20000, 1 << 5);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x987654);
    qtest_writeq(q, CRIME_BASE + 0x28, (uint32_t)~causes);
    g_assert_cmphex(qtest_readq(q, CRIME_BASE + 0x28) & causes, ==, 0);
    assert_cpu_route(q, false, false);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x89abcd);
    g_assert_cmphex(screen(q, 31, 4, 1, 0), ==, 0x334455);
    g_assert_cmphex(qtest_readq(q, CRIME_BASE + 0x28) & causes, ==, causes);
    assert_cpu_route(q, false, true);
    qtest_quit(q);
    g_unlink(image);
    g_rmdir(dir);
}

static void test_board_mte_scanout(void)
{
    static const struct {
        unsigned mode;
        uint32_t input[3], output[3];
    } formats[] = {
        { 2, { 0xa7, 0x1c, 0xe0 }, { 0xb624ff, 0x00ff00, 0xff0000 } },
        { 3, { 0xa5c0, 0x1230, 0x7890 },
             { 0xaa55cc, 0x112233, 0x778899 } },
        { 5, { 0x123456fe, 0x987654ab, 0xabcdef01 },
             { 0x123456, 0x987654, 0xabcdef } },
    };
    g_autofree char *dir = g_dir_make_tmp("gbe-board-mte-XXXXXX", NULL);
    g_autofree char *image = g_build_filename(dir, "synthetic.bin", NULL);
    const uint32_t source = 0x40030000u, destination = 0x48020000u;
    uint8_t input[124], copied[124];

    g_assert_true(g_file_set_contents(image, "\0", 1, NULL));
    QTestState *q = start_board(image, false);
    g_autoptr(QDict) link = qtest_qmp(q,
        "{'execute':'qom-get','arguments':{'path':'/machine/gbe',"
        "'property':'ram'}}");
    g_autoptr(QDict) decoded = qtest_qmp(q,
        "{'execute':'qom-get','arguments':{'path':'/machine/crime',"
        "'property':'sgi-crime.decoded-ram[0]'}}");
    g_assert_cmpstr(qdict_get_str(link, "return"), ==,
                    qdict_get_str(decoded, "return"));
    mode(q);
    palette(q);
    qtest_writew(q, LIST, destination >> 16);
    wr(q, 0x30004, 128 << 16);
    wr(q, 0x3000c, LIST | 1);
    /* Existing linear MTE A/B page translations point into distinct banks. */
    qtest_writeq(q, MTE_TLB,
                 (uint64_t)(0x80000000u | source >> 12) << 32);
    qtest_writeq(q, MTE_TLB + 128,
                 (uint64_t)(0x80000000u | destination >> 12) << 32);
    wr(q, VT(0), 0);
    for (unsigned depth = 0; depth < 3; depth++) {
        unsigned bytes = 1u << depth;
        unsigned positions[] = { 0, 29, 30 };
        memset(input, 0, sizeof(input));
        for (unsigned i = 0; i < 3; i++) {
            uint8_t *p = input + positions[i] * bytes;
            if (bytes == 1) {
                p[0] = formats[depth].input[i];
            } else if (bytes == 2) {
                stw_be_p(p, formats[depth].input[i]);
            } else {
                stl_be_p(p, formats[depth].input[i]);
            }
        }
        qtest_memwrite(q, source, input, 31 * bytes);
        wr(q, 0x30000, depth << 13 | 1 << 5);
        wr(q, WID(0), 3 | formats[depth].mode << 2);
        qtest_writel(q, MTE_BASE + 8, UINT32_MAX);
        qtest_writel(q, MTE_BASE + 0x20, 0);
        qtest_writel(q, MTE_BASE + 0x28, 31 * bytes - 1);
        qtest_writel(q, MTE_BASE + 0x30, 0);
        qtest_writel(q, MTE_BASE + 0x38, 31 * bytes - 1);
        qtest_writel(q, MTE_BASE + 0x800, 1u << 11 | 4u << 5 | 5u << 2);
        qtest_memread(q, destination, copied, 31 * bytes);
        g_assert_cmpmem(copied, 31 * bytes, input, 31 * bytes);
        frame(q);
        for (unsigned i = 0; i < 3; i++) {
            g_assert_cmphex(screen(q, 31, 4, positions[i], 0), ==,
                            formats[depth].output[i]);
        }
        qtest_writel(q, MTE_BASE + 0x18, 0);
        qtest_writel(q, MTE_BASE + 0x800, 5u << 2);
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0);
        g_assert_cmphex(screen(q, 31, 4, 30, 0), ==, 0);
        qtest_memread(q, source, copied, 31 * bytes);
        g_assert_cmpmem(copied, 31 * bytes, input, 31 * bytes);
    }
    /* DMA follows live bank decoding rather than a saved RAM pointer. */
    qtest_writel(q, destination, 0x123456aa);
    qtest_writel(q, 0x50020000, 0xabcdef01);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x123456);
    qtest_writeq(q, CRIME_BASE + 0x208 + 8, 0x100 | 2 << 2);
    qtest_writeq(q, CRIME_BASE + 0x208 + 16, 0x100 | 1 << 2);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0xabcdef);
    qtest_writeq(q, CRIME_BASE + 0x208 + 8, 0x100 | 1 << 2);
    qtest_writeq(q, CRIME_BASE + 0x208 + 16, 0x100 | 2 << 2);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x123456);
    /* Reject invalid geometry, holes, no-ECC aliases and low aliases. */
    qtest_writeq(q, CRIME_BASE + 0x208 + 7 * 8, 0x1c);
    const uint16_t invalid_tiles[] = { 0x7802, 0x7a02, 0x8002, 0x0002 };
    for (unsigned i = 0; i < ARRAY_SIZE(invalid_tiles); i++) {
        qtest_writew(q, LIST, invalid_tiles[i]);
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0);
    }
    qtest_writew(q, LIST, destination >> 16);
    frame(q);
    g_assert_cmphex(screen(q, 31, 4, 0, 0), ==, 0x123456);
    qtest_quit(q);
    g_unlink(image);
    g_rmdir(dir);
}

static const struct {
    unsigned first, count;
    uint32_t mask;
} indexed_tables[] = {
    { 0x48000, 32, 0x1fff }, { 0x50000, 4608, 0xffffff00 },
    { 0x60000, 256, 0xffffff00 }, { 0x70008, 3, 0xffffff00 },
    { 0x78000, 64, UINT32_MAX },
};

static uint32_t table_pattern(unsigned address)
{
    return 0x795b3d1f ^ (address * 0x1020305u);
}

static void indexed_values(QTestState *q, bool write, bool zero)
{
    for (unsigned t = 0; t < ARRAY_SIZE(indexed_tables); t++) {
        for (unsigned i = 0; i < indexed_tables[t].count; i++) {
            unsigned address = indexed_tables[t].first + 4 * i;
            uint32_t value = zero ? 0 : table_pattern(address);

            if (write) {
                wr(q, address, value);
            } else {
                g_assert_cmphex(rd(q, address) & indexed_tables[t].mask, ==,
                                value & indexed_tables[t].mask);
            }
        }
    }
}

static void test_indexed_coverage(void)
{
    QTestState *q = start(MEMTX_TEST_DEVICE);
    const unsigned holes[] = { 0x48080, 0x54800, 0x60400, 0x70014,
                               0x78100, 0x80024, 0x90000, 0x10050 };

    qtest_irq_intercept_out_named(q, PATH, "sysbus-irq");
    indexed_values(q, true, false);
    indexed_values(q, false, false);
    for (unsigned t = 0; t < ARRAY_SIZE(indexed_tables); t++) {
        unsigned address = indexed_tables[t].first +
                           4 * (indexed_tables[t].count - 1);
        uint8_t bytes[4];
        uint64_t value;

        qtest_memread(q, BASE + address, bytes, sizeof(bytes));
        g_assert_cmphex((uint32_t)ldl_be_p(bytes), ==,
                        table_pattern(address) & indexed_tables[t].mask);
        for (unsigned width = 1; width <= 8; width *= 2) {
            if (width == 4) {
                continue;
            }
            g_assert_cmpint(memtx_store(q, BASE + address, 0, width),
                            !=, MEMTX_OK);
            g_assert_cmpint(memtx_load(q, BASE + address, &value, width),
                            !=, MEMTX_OK);
        }
        for (unsigned delta = 1; delta < 4; delta++) {
            g_assert_cmpint(memtx_store(q, BASE + address + delta, 0, 4),
                            !=, MEMTX_OK);
            g_assert_cmpint(memtx_load(q, BASE + address + delta, &value, 4),
                            !=, MEMTX_OK);
        }
    }
    for (unsigned i = 0; i < ARRAY_SIZE(holes); i++) {
        wr(q, holes[i], 0x12345678);
        g_assert_cmphex(rd(q, holes[i]), ==, UINT32_MAX);
    }
    indexed_values(q, false, false);
    g_assert_cmphex(rd(q, 0x58000), ==, 0);
    for (unsigned i = 0; i < 4; i++) {
        g_assert_cmpuint(qtest_get_irq_raise_count(q, i), ==, 0);
    }
    qtest_system_reset(q);
    indexed_values(q, false, true);
    qtest_quit(q);
}

static void test_scalar_coverage(void)
{
    const struct {
        unsigned address;
        uint32_t mask;
    } controls[] = {
        { 0x20000, 0x1fff }, { 0x20004, 0xffffffe1 },
        { 0x20008, 0xffffffe1 }, { 0x30000, 0x7fff },
        { 0x30004, 0xffff0000 }, { 0x30008, 0xffffffe1 },
        { 0x3000c, 0xffffffe1 }, { 0x40000, 0x1ffff },
        { 0x40004, 0x1ffff }, { 0x70000, UINT32_MAX }, { 0x70004, 3 },
    };
    QTestState *q = start(MEMTX_TEST_DEVICE);

    for (unsigned i = 0; i < ARRAY_SIZE(controls); i++) {
        unsigned address = controls[i].address;
        uint32_t raw = table_pattern(address);
        uint64_t value;

        /* FIFO reset has its own tests and is not ordinary storage. */
        if (address == 0x20000) {
            raw &= ~(1U << 13);
        } else if (address == 0x30000) {
            raw &= ~(1U << 15);
        }
        uint32_t pattern = raw & controls[i].mask;

        wr(q, address, raw);
        g_assert_cmphex(rd(q, address), ==, pattern);
        for (unsigned width = 1; width <= 8; width *= 2) {
            if (width != 4) {
                g_assert_cmpint(memtx_store(q, BASE + address, 0, width),
                                !=, MEMTX_OK);
                g_assert_cmpint(memtx_load(q, BASE + address, &value, width),
                                !=, MEMTX_OK);
            }
        }
        for (unsigned delta = 1; delta < 4; delta++) {
            g_assert_cmpint(memtx_store(q, BASE + address + delta, 0, 4),
                            !=, MEMTX_OK);
        }
        g_assert_cmphex(rd(q, address), ==, pattern);
    }
    qtest_system_reset(q);
    for (unsigned i = 0; i < ARRAY_SIZE(controls); i++) {
        g_assert_cmphex(rd(q, controls[i].address), ==, 0);
    }
    qtest_quit(q);
}

static void test_timing_coverage(void)
{
    QTestState *q = start(MEMTX_TEST_DEVICE);

    for (unsigned i = 0; i < 20; i++) {
        uint32_t mask = i == 0 ? 0x80ffffff : i == 6 ? 127 : 0xffffff;
        uint32_t pattern = table_pattern(VT(i)) | 0x80000000;
        uint64_t value;

        wr(q, VT(i), pattern);
        g_assert_cmphex(rd(q, VT(i)), ==, pattern & mask);
        for (unsigned width = 1; width <= 8; width *= 2) {
            if (width == 4) {
                continue;
            }
            g_assert_cmpint(memtx_store(q, BASE + VT(i), 0, width),
                            !=, MEMTX_OK);
            g_assert_cmpint(memtx_load(q, BASE + VT(i), &value, width),
                            !=, MEMTX_OK);
        }
        for (unsigned delta = 1; delta < 4; delta++) {
            g_assert_cmpint(memtx_store(q, BASE + VT(i) + delta, 0, 4),
                            !=, MEMTX_OK);
            g_assert_cmpint(memtx_load(q, BASE + VT(i) + delta, &value, 4),
                            !=, MEMTX_OK);
        }
        g_assert_cmphex(rd(q, VT(i)), ==, pattern & mask);
    }
    qtest_quit(q);
}

static void test_indexed_migration(void)
{
    g_autofree char *dir = g_dir_make_tmp("gbe-indexed-migrate-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", sock);
    QTestState *from = start("");
    QTestState *to = start("-incoming defer");

    indexed_values(from, true, false);
    for (unsigned i = 0; i < 20; i++) {
        wr(from, VT(i), table_pattern(VT(i)) | 0x80000000);
    }
    wr(from, 0x30008, 0x12345661);
    wr(from, 0x3000c, 0x87654321);
    qtest_irq_intercept_out_named(to, PATH, "sysbus-irq");
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    indexed_values(to, false, false);
    for (unsigned i = 0; i < 20; i++) {
        g_assert_cmphex(rd(to, VT(i)), ==, rd(from, VT(i)));
    }
    g_assert_cmphex(rd(to, 0x30008), ==, 0x12345661);
    g_assert_cmphex(rd(to, 0x3000c), ==, 0x87654321);
    g_assert_cmphex(rd(to, 0x58000), ==, 0);
    for (unsigned i = 0; i < 4; i++) {
        g_assert_cmpuint(qtest_get_irq_raise_count(to, i), ==, 0);
    }
    qtest_system_reset(to);
    indexed_values(to, false, true);
    qtest_quit(from);
    qtest_quit(to);
    g_unlink(sock);
    g_rmdir(dir);
}

/* Closed form: after the freeze, t ns make t * M / ((N << P) * 50) dots. */
typedef struct {
    const char *name;
    unsigned xp, yp, vblank, m, n, p;
} LineMode;

static const LineMode line_modes[] = {
    { "10MHz 97x67", 97, 67, 5, 4, 1, 3 },
    { "odd 101x59", 101, 59, 7, 4, 1, 3 },
    { "27.5MHz 858x525", 858, 525, 20, 11, 2, 2 },
    { "fractional 31.7MHz 1000x37", 1000, 37, 9, 19, 3, 2 },
    { "VESA 65MHz 1344x806", 1344, 806, 3, 13, 2, 1 },
};

static uint64_t dot_time(const LineMode *m, uint64_t dots)
{
    return DIV_ROUND_UP(dots * (m->n << m->p) * 50, m->m);
}

static uint64_t dots_by(const LineMode *m, uint64_t ns)
{
    return ns * m->m / ((m->n << m->p) * 50);
}

static uint32_t counter_at(const LineMode *m, uint64_t ns)
{
    uint64_t dots = dots_by(m, ns);

    return (dots / m->xp % m->yp) << 12 | dots % m->xp;
}

/* The GBE's QOM path: the board tests move it. */
static const char *gbe_node = PATH;

static uint64_t gbe_prop(QTestState *q, const char *name)
{
    g_autoptr(QDict) r = qtest_qmp(q,
        "{'execute':'qom-get','arguments':{'path':%s,'property':%s}}",
        gbe_node, name);

    g_assert_true(qdict_haskey(r, "return"));
    return qdict_get_int(r, "return");
}

/* Frames a late pass drops still advance the field sequence. */
static void test_capture_late_pass(void)
{
    QTestState *q = start("");

    capture_setup(q);
    wr(q, VC(2), 0x15);
    for (unsigned lag = 2; lag < 6; lag++) {
        uint64_t before, ran;
        unsigned field;

        frame(q);
        field = rd(q, VC(3)) >> 4 & 1;
        before = gbe_prop(q, "x-test-frame-count");
        qtest_qmp_assert_success(q,
            "{'execute':'qom-set','arguments':{'path':%s,"
            "'property':'x-test-last-ns','value':%" PRId64 "}}", gbe_node,
            qtest_clock_step(q, 1) - lag * 649900);
        ran = rd(q, VC(3)) >> 4 & 1;
        ran ^= field;
        g_assert_cmpuint(gbe_prop(q, "x-test-frame-count") - before, >=, lag);
        g_assert_cmpuint(ran, ==,
                         (gbe_prop(q, "x-test-frame-count") - before) & 1);
    }
    qtest_quit(q);
}

/* A blank that is due when the state is saved is the destination's. */
static void test_capture_migration_pending(void)
{
    g_autofree char *dir = g_dir_make_tmp("gbe-capture-pending-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", sock);
    QTestState *from = start("");
    QTestState *to = start("-incoming defer");
    int64_t now;

    capture_setup(from);
    wr(from, VC(3), 0);
    wr(from, VC(2), 0x11);
    frame(from);
    qtest_memset(from, CAPTURE, 0x69, sizeof(even_field) + 1);
    now = qtest_clock_step(from, 1);
    qtest_qmp_assert_success(from,
        "{'execute':'qom-set','arguments':{'path':%s,"
        "'property':'x-test-last-ns','value':%" PRId64 "}}", gbe_node,
        now - 650000);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    /* RAM has been sent by now, so nothing may be written after it. */
    capture_expect(from, even_field, 0);
    qtest_clock_set(to, now);
    rd(to, VC(3));
    capture_expect(to, even_field, sizeof(even_field));
    qtest_quit(from);
    qtest_quit(to);
    g_unlink(sock);
    g_rmdir(dir);
}

/* A source resumed after saving its state takes the due field, once. */
static void test_capture_migration_resume(void)
{
    QTestState *q = start("");

    capture_setup(q);
    wr(q, VC(3), 0);
    wr(q, VC(2), 0x11);
    frame(q);
    qtest_memset(q, CAPTURE, 0x69, sizeof(even_field) + 1);
    qtest_qmp_assert_success(q,
        "{'execute':'qom-set','arguments':{'path':%s,"
        "'property':'x-test-last-ns','value':%" PRId64 "}}", gbe_node,
        qtest_clock_step(q, 1) - 650000);
    sgi_migrate_stopped(q, "exec:cat > /dev/null");
    capture_expect(q, even_field, 0);
    qtest_qmp_assert_success(q, "{'execute':'cont'}");
    rd(q, VC(3));
    capture_expect(q, even_field, sizeof(even_field));
    qtest_memset(q, CAPTURE, 0x69, sizeof(even_field) + 1);
    qtest_clock_step(q, 1000);
    g_assert_cmphex(rd(q, VC(3)), ==, 0x8);
    capture_expect(q, even_field, 0);
    qtest_quit(q);
}

/* A load replaces a field load the destination had pending. */
static void test_capture_migration_stale(void)
{
    g_autofree char *dir = g_dir_make_tmp("gbe-capture-stale-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", sock);
    QTestState *from = start("");
    QTestState *to = start("-incoming defer");
    int64_t now;

    capture_setup(from);
    wr(from, VC(3), 0);
    wr(from, VC(2), 0x15);
    frame(from);
    g_assert_cmphex(rd(from, VC(3)), ==, 0x8);
    now = qtest_clock_step(from, 1);
    wr(to, VC(3), 0);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    qtest_clock_set(to, now);
    frame(to);
    g_assert_cmphex(rd(to, VC(3)), ==, 0x18);
    capture_expect(to, odd_field, sizeof(odd_field));
    qtest_quit(from);
    qtest_quit(to);
    g_unlink(sock);
    g_rmdir(dir);
}

/* A reset drops a field that is due but not yet written. */
static void test_capture_reset_pending(void)
{
    QTestState *q = start("");

    capture_setup(q);
    wr(q, VC(3), 0);
    wr(q, VC(2), 0x11);
    frame(q);
    qtest_memset(q, CAPTURE, 0x69, sizeof(even_field) + 1);
    qtest_qmp_assert_success(q,
        "{'execute':'qom-set','arguments':{'path':%s,"
        "'property':'x-test-last-ns','value':%" PRId64 "}}", gbe_node,
        qtest_clock_step(q, 1) - 650000);
    qtest_system_reset(q);
    frame(q);
    rd(q, VC(3));
    capture_expect(q, even_field, 0);
    qtest_quit(q);
}

/* Frozen, programmed and with every compare event pointed past the frame. */
static void program_line_mode(QTestState *q, const LineMode *m)
{
    wr(q, VT(0), 1u << 31);
    wr(q, VT(1), m->xp | m->yp << 12);
    wr(q, VT(4), 4 | m->vblank << 12);
    wr(q, VT(8), 0xfff | 0xfffu << 12);
    wr(q, VT(9), 0xfff | 0xfffu << 12);
    wr(q, VT(15), 64 << 12);
    wr(q, VT(16), 8 << 12);
    wr(q, 0, 3u << 28);
    wr(q, 4, (m->m - 1) | (m->n - 1) << 8 | m->p << 14 | 1u << 20);
}

/* Returns the virtual time of the write; the clock cannot be read in place. */
static uint64_t unfreeze(QTestState *q)
{
    wr(q, VT(0), 0);
    return qtest_clock_step(q, 1) - 1;
}

static void test_line_counter_sweep(void)
{
    for (unsigned i = 0; i < ARRAY_SIZE(line_modes); i++) {
        const LineMode *m = &line_modes[i];
        QTestState *q = start("");
        uint64_t t0, now, seed = 12345 + i;
        unsigned probe[] = { 1, 2, m->yp - 1, m->yp, m->yp + 1, 2 * m->yp + 3 };

        program_line_mode(q, m);
        t0 = unfreeze(q);
        now = t0 + 1;
        g_assert_cmphex(rd(q, VT(0)), ==, 0);
        /* Arbitrary instants, from a nanosecond up to several lines. */
        for (unsigned n = 0; n < 200; n++) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            now = qtest_clock_step(q, 1 + (seed >> 33) % (n % 3 ? 4000 : 300));
            g_assert_cmphex(rd(q, VT(0)), ==, counter_at(m, now - t0));
        }
        /* Both sides of line starts, including the frame wrap. */
        for (unsigned n = 0; n < ARRAY_SIZE(probe); n++) {
            uint64_t start_ns = t0 + dot_time(m, (uint64_t)probe[n] * m->xp);

            if (start_ns - 1 > now) {
                now = qtest_clock_step(q, start_ns - 1 - now);
                g_assert_cmphex(rd(q, VT(0)), ==, counter_at(m, now - t0));
                g_assert_cmpuint(rd(q, VT(0)) & 0xfff, ==, m->xp - 1);
            }
            if (start_ns > now) {
                now = qtest_clock_step(q, start_ns - now);
                g_assert_cmphex(rd(q, VT(0)), ==, counter_at(m, now - t0));
                g_assert_cmpuint(rd(q, VT(0)) & 0xfff, ==, 0);
            }
        }
        qtest_quit(q);
    }
}

enum { EV_VBLANK = 4, EV_COUNT };

typedef struct {
    uint64_t when;
    unsigned kind;
} LineEvent;

static int event_order(const void *a, const void *b)
{
    const LineEvent *x = a, *y = b;

    return (x->when > y->when) - (x->when < y->when);
}

/* Events on lines 2, yp - 1 and 0 (VT_9 high = yp); the fourth is off. */
static void test_line_event_times(void)
{
    for (unsigned i = 0; i < ARRAY_SIZE(line_modes); i++) {
        const LineMode *m = &line_modes[i];
        QTestState *q = start("");
        LineEvent ev[16];
        unsigned count = 0, seen[EV_COUNT] = { 0 };
        unsigned lines[EV_COUNT] = { 2, m->yp - 1, m->yp, 0xfff, m->vblank };
        uint64_t t0, now;

        program_line_mode(q, m);
        wr(q, VT(8), lines[0] << 12 | lines[1]);
        wr(q, VT(9), lines[2] << 12 | lines[3]);
        qtest_irq_intercept_out_named(q, PATH, "sysbus-irq");
        t0 = unfreeze(q);
        now = t0 + 1;
        for (unsigned f = 0; f < 3; f++) {
            for (unsigned k = 0; k < EV_COUNT; k++) {
                uint64_t line = f * m->yp + lines[k] % m->yp;

                if (lines[k] != 0xfff && line) {
                    ev[count].when = t0 + dot_time(m, line * m->xp);
                    ev[count++].kind = k;
                }
            }
        }
        qsort(ev, count, sizeof(ev[0]), event_order);
        for (unsigned n = 0; n < count; n++) {
            now = qtest_clock_step(q, ev[n].when - 1 - now);
            for (unsigned k = 0; k < 4; k++) {
                g_assert_cmpuint(qtest_get_irq_raise_count(q, k), ==, seen[k]);
            }
            g_assert_cmpuint(gbe_prop(q, "x-test-frame-count"), ==,
                             seen[EV_VBLANK]);
            now = qtest_clock_step(q, 1);
            seen[ev[n].kind]++;
            for (unsigned k = 0; k < 4; k++) {
                g_assert_cmpuint(qtest_get_irq_raise_count(q, k), ==, seen[k]);
            }
            g_assert_cmpuint(gbe_prop(q, "x-test-frame-count"), ==,
                             seen[EV_VBLANK]);
        }
        qtest_quit(q);
    }
}

/* Dots at 100 ns, so a read never leaves a fractional phase behind. */
static void test_line_mode_change_midframe(void)
{
    QTestState *q = start("");
    uint64_t x, y, pos;

    program_line_mode(q, &line_modes[0]);
    unfreeze(q);
    qtest_clock_step(q, 4399);
    g_assert_cmphex(rd(q, VT(0)), ==, 44);

    /* New periods reduce the counters; the vertical blank moves to line 9. */
    wr(q, VT(1), 41 | 13 << 12);
    wr(q, VT(4), 4 | 9 << 12);
    g_assert_cmphex(rd(q, VT(0)), ==, 44 % 41);
    qtest_clock_step(q, 150000);
    pos = 44 % 41 + 1500;
    g_assert_cmphex(rd(q, VT(0)), ==, (pos / 41 % 13) << 12 | pos % 41);
    /* Lines 9, 22 and 35 of the 36 started are vertical blank. */
    g_assert_cmpuint(gbe_prop(q, "x-test-frame-count"), ==, 3);

    /* A faster dot clock restarts the sub-dot phase at the write. */
    x = rd(q, VT(0)) & 0xfff;
    y = rd(q, VT(0)) >> 12;
    wr(q, 4, 7 | 3u << 14 | 1u << 20); /* 160 MHz VCO / 8 = 20 MHz */
    qtest_clock_step(q, 1000);
    pos = y * 41 + x + 20;
    g_assert_cmphex(rd(q, VT(0)), ==, (pos / 41 % 13) << 12 | pos % 41);
    qtest_quit(q);
}

static void test_line_counter_idle(void)
{
    const LineMode *m = &line_modes[4];
    QTestState *q = start("");
    uint64_t t0, now, pos;

    /* Frozen: the counter holds and nothing wakes. */
    program_line_mode(q, m);
    wr(q, VT(0), 1u << 31 | 0x123);
    qtest_clock_step(q, 1000000000);
    g_assert_cmphex(rd(q, VT(0)), ==, 1u << 31 | 0x123);
    g_assert_cmpuint(gbe_prop(q, "x-test-timer-ticks"), ==, 0);

    /* Dot clock not running: the same, and no credit once it starts. */
    wr(q, VT(0), 0x45);
    wr(q, 4, (m->m - 1) | (m->n - 1) << 8 | m->p << 14);
    qtest_clock_step(q, 1000000000);
    g_assert_cmphex(rd(q, VT(0)), ==, 0x45);
    g_assert_cmpuint(gbe_prop(q, "x-test-timer-ticks"), ==, 0);
    wr(q, 4, (m->m - 1) | (m->n - 1) << 8 | m->p << 14 | 1u << 20);
    t0 = qtest_clock_step(q, 1) - 1;
    now = qtest_clock_step(q, 123456);
    pos = 0x45 + dots_by(m, now - t0);
    g_assert_cmphex(rd(q, VT(0)), ==,
                    (pos / m->xp % m->yp) << 12 | pos % m->xp);
    qtest_quit(q);
}

/* Wakes over one virtual second are the events crossed, not the lines. */
static void wakes_for(const LineMode *m, bool compare)
{
    QTestState *q = start("");
    uint64_t t0, now, wakes = 0, vblanks = 0;

    program_line_mode(q, m);
    if (compare) {
        wr(q, VT(8), 2 << 12 | (m->yp - 1));
    }
    t0 = unfreeze(q);
    for (unsigned n = 0; n < 100; n++) {
        now = qtest_clock_step(q, 10000000);
        /* Reads at arbitrary instants add no wakes. */
        g_assert_cmphex(rd(q, VT(0)), ==, counter_at(m, now - t0));
    }
    for (uint64_t line = 1; t0 + dot_time(m, line * m->xp) <= now; line++) {
        unsigned y = line % m->yp;
        bool vb = y == m->vblank;

        wakes += vb || (compare && (y == 2 || y == m->yp - 1));
        vblanks += vb;
    }
    g_assert_cmpuint(gbe_prop(q, "x-test-timer-ticks"), ==, wakes);
    g_assert_cmpuint(gbe_prop(q, "x-test-frame-count"), ==, vblanks);
    g_assert_cmpuint(vblanks, >=, 14);
    qtest_quit(q);
}

static void test_line_wakes(void)
{
    for (unsigned i = 0; i < ARRAY_SIZE(line_modes); i++) {
        wakes_for(&line_modes[i], false);
        if (i == 0 || i == 4) {
            wakes_for(&line_modes[i], true);
        }
    }
}

/* An NT-style driver: program, load colours, never observe a line. */
static void test_line_unobserved_driver(void)
{
    const LineMode *m = &line_modes[4];

    for (unsigned revision = 1; revision <= 2; revision++) {
        g_autofree char *extra = g_strdup_printf(
            "-global sgi-o2-gbe.revision=%u", revision);
        QTestState *q = start(extra);
        uint32_t free_entries = revision == 1 ? 0 : 63;
        uint64_t t0, now, vblanks = 0;

        program_line_mode(q, m);
        for (unsigned i = 0; i < 256; i++) {
            g_assert_cmphex(rd(q, 0x58000), ==, free_entries);
            wr(q, CMAP(i), i << 24 | i << 16 | i << 8);
        }
        wr(q, WID(0), 3 | 5 << 2);
        wr(q, 0x30000, 2 << 13 | 1 << 5);
        wr(q, 0x30004, 768 << 16);
        wr(q, 0x3000c, LIST);
        wr(q, 0x40000, 0);
        qtest_irq_intercept_out_named(q, PATH, "sysbus-irq");
        t0 = unfreeze(q);
        rd(q, 0);
        now = qtest_clock_step(q, 1000000000);
        g_assert_cmpuint(qtest_get_irq_raise_count(q, 0) +
                         qtest_get_irq_raise_count(q, 1) +
                         qtest_get_irq_raise_count(q, 2) +
                         qtest_get_irq_raise_count(q, 3), ==, 0);
        for (uint64_t line = 1; t0 + dot_time(m, line * m->xp) <= now; line++) {
            vblanks += line % m->yp == m->vblank;
        }
        g_assert_cmpuint(gbe_prop(q, "x-test-timer-ticks"), ==, vblanks);
        now = qtest_clock_step(q, 777);
        g_assert_cmphex(rd(q, VT(0)), ==, counter_at(m, now - t0));
        g_assert_cmphex(rd(q, 0x58000), ==, free_entries);
        qtest_quit(q);
    }
}

/* The stereo line's parity survives frames nothing was woken for. */
static void test_line_stereo_parity(void)
{
    const LineMode *m = &line_modes[0];

    for (unsigned toggles = 3; toggles <= 4; toggles++) {
        QTestState *q = start("");
        uint64_t ticks;

        program_line_mode(q, m);
        wr(q, VT(7), 6);
        unfreeze(q);
        /* Line 6 starts once a frame; stop 7 lines in. */
        qtest_clock_step(q, dot_time(m, ((toggles - 1) * m->yp + 7) * m->xp));
        qtest_irq_intercept_out_named(q, PATH, "timing");
        rd(q, VT(0));
        g_assert_cmpint(qtest_get_irq(q, 7), ==, toggles & 1);
        /* A connected output still sees every line edge. */
        ticks = gbe_prop(q, "x-test-timer-ticks");
        qtest_clock_step(q, dot_time(m, 100 * m->xp));
        g_assert_cmpuint(gbe_prop(q, "x-test-timer-ticks") - ticks, >=, 100);
        qtest_quit(q);
    }
}

static void to_line(QTestState *q, const LineMode *m, uint64_t t0,
                    uint64_t *now, uint64_t line, int offset_ns)
{
    uint64_t when = t0 + dot_time(m, line * m->xp) + offset_ns;

    if (when > *now) {
        *now = qtest_clock_step(q, when - *now);
    }
}

/* A compare fires on entering its line; an earlier line waits a frame. */
static void test_line_compare_reprogram(void)
{
    const LineMode *m = &line_modes[0];
    QTestState *q = start("");
    uint64_t t0, now;

    program_line_mode(q, m);
    wr(q, VT(8), 40 << 12 | 0xfff);
    qtest_irq_intercept_out_named(q, PATH, "sysbus-irq");
    t0 = unfreeze(q);
    now = t0 + 1;
    to_line(q, m, t0, &now, 45, 0);
    g_assert_cmpuint(qtest_get_irq_raise_count(q, 0), ==, 1);
    wr(q, VT(8), 20 << 12 | 0xfff);
    to_line(q, m, t0, &now, m->yp + 20, -1);
    g_assert_cmpuint(qtest_get_irq_raise_count(q, 0), ==, 1);
    to_line(q, m, t0, &now, m->yp + 20, 0);
    g_assert_cmpuint(qtest_get_irq_raise_count(q, 0), ==, 2);
    /* Moving it onto the line already running does not fire it. */
    to_line(q, m, t0, &now, m->yp + 30, 0);
    wr(q, VT(8), 30 << 12 | 0xfff);
    to_line(q, m, t0, &now, 2 * m->yp + 30, -1);
    g_assert_cmpuint(qtest_get_irq_raise_count(q, 0), ==, 2);
    to_line(q, m, t0, &now, 2 * m->yp + 30, 0);
    g_assert_cmpuint(qtest_get_irq_raise_count(q, 0), ==, 3);
    qtest_quit(q);
}

/* The pending pointers become current once a frame, on entering VT_4's line. */
static void test_line_shadow_copy(void)
{
    const LineMode *m = &line_modes[0];
    QTestState *q = start("");
    uint64_t t0, now;

    program_line_mode(q, m);
    wr(q, 0x3000c, 0x40010020);
    t0 = unfreeze(q);
    now = t0 + 1;
    to_line(q, m, t0, &now, m->vblank, -1);
    g_assert_cmphex(rd(q, 0x30008), ==, 0);
    to_line(q, m, t0, &now, m->vblank, 0);
    g_assert_cmphex(rd(q, 0x30008), ==, 0x40010020);
    wr(q, 0x3000c, 0x40010040);
    to_line(q, m, t0, &now, m->yp + m->vblank, -1);
    g_assert_cmphex(rd(q, 0x30008), ==, 0x40010020);
    to_line(q, m, t0, &now, m->yp + m->vblank, 0);
    g_assert_cmphex(rd(q, 0x30008), ==, 0x40010040);
    g_assert_cmpuint(gbe_prop(q, "x-test-frame-count"), ==, 2);
    qtest_quit(q);
}

/* Row 0 of the display-ID table is DID Y = VT_17 + 63. */
static void test_line_did_start_line(void)
{
    QTestState *q = start("");
    uint8_t table[1026] = { 0 }, tile[65536];

    setup(q);
    for (unsigned i = 0; i < sizeof(tile); i += 4) {
        stl_be_p(tile + i, 1);
    }
    qtest_memwrite(q, TILE - 0x40000000, tile, sizeof(tile));
    stl_be_p(table, 1 | 1 << 19);
    stl_be_p(table + 4, 2047 | 2 << 19);
    stw_be_p(table + 512, 2047 | 1 << 11);
    stw_be_p(table + 1024, 2047 | 2 << 11);
    qtest_memwrite(q, 0x60000, table, sizeof(table));
    wr(q, WID(1), 3 | 1 << 5);
    wr(q, WID(2), 3 | 2 << 5);
    wr(q, CMAP(257), 0x12345600);
    wr(q, CMAP(513), 0xabcdef00);
    wr(q, 0x40004, 0x14006);
    /* Entry 0 covers Y 0 and 1: VT_17 -62 puts row 0 on Y 1, -61 on Y 2. */
    for (int y17 = -62; y17 <= -60; y17++) {
        wr(q, VT(17), 77 | (uint32_t)(y17 & 4095) << 12);
        rd(q, VT(0));
        frame(q);
        g_assert_cmphex(screen(q, 31, 4, 0, 0), ==,
                        y17 == -62 ? 0x123456 : 0xabcdef);
        g_assert_cmphex(screen(q, 31, 4, 0, 1), ==, 0xabcdef);
    }
    qtest_quit(q);
}

/* 256x16 over two 128-dot tiles: display row y is storage line y. */
#define DAMAGE_FRAME_NS 2100000

static void damage_setup(QTestState *q)
{
    mode(q);
    palette(q);
    wr(q, VT(1), 300 | 67 << 12);
    wr(q, VT(13), 235 | 281 << 12);
    wr(q, VT(14), 16);
    wr(q, VT(15), 256 << 12);
    wr(q, VT(16), 16 << 12);
    descriptor(q, 0, TILE >> 16);
    descriptor(q, 1, (TILE >> 16) + 1);
    wr(q, 0x30000, 2 << 13 | 2 << 5);
    wr(q, 0x30004, 128 << 16);
    wr(q, 0x3000c, LIST | 1);
    wr(q, VT(0), 0);
}

static uint64_t rows_resolved(QTestState *q)
{
    return gbe_prop(q, "x-test-rows-resolved");
}

static void test_damage_unchanged_write(void)
{
    QTestState *q = start("");
    uint64_t before;

    damage_setup(q);
    qtest_clock_step(q, DAMAGE_FRAME_NS);
    screen(q, 256, 16, 0, 0);
    before = rows_resolved(q);

    /* Writes that store what the registers already hold repaint nothing. */
    wr(q, GMAP(5), 5 << 24 | 5 << 16 | 5 << 8);
    wr(q, WID(0), 3 | 5 << 2);
    wr(q, VT(1), 300 | 67 << 12);
    wr(q, VT(13), 235 | 281 << 12);
    wr(q, 0x3000c, LIST | 1);
    screen(q, 256, 16, 0, 0);
    g_assert_cmpuint(rows_resolved(q), ==, before);

    wr(q, GMAP(5), 0x70u << 24);
    screen(q, 256, 16, 0, 0);
    g_assert_cmpuint(rows_resolved(q), ==, before + 16);
    qtest_quit(q);
}

/* Resolved rows when a viewer takes one more frame. */
static uint64_t repaint(QTestState *q)
{
    uint64_t before = rows_resolved(q);

    qtest_clock_step(q, DAMAGE_FRAME_NS);
    screen(q, 256, 16, 0, 0);
    return rows_resolved(q) - before;
}

/* The first frames repaint everything; then a still picture costs nothing. */
static void damage_settle(QTestState *q)
{
    unsigned i = 0;

    while (repaint(q) && ++i < 4) {
    }
    g_assert_cmpuint(repaint(q), ==, 0);
}

static void test_damage_idle(void)
{
    QTestState *q = start("");

    damage_setup(q);
    g_assert_cmpuint(repaint(q), ==, 16);
    damage_settle(q);
    for (unsigned i = 0; i < 3; i++) {
        uint64_t blanks = gbe_prop(q, "x-test-frame-count");

        g_assert_cmpuint(repaint(q), ==, 0);
        g_assert_cmpuint(gbe_prop(q, "x-test-frame-count"), >, blanks);
    }
    qtest_quit(q);
}

static void test_damage_ram_write(void)
{
    QTestState *q = start("");

    damage_setup(q);
    damage_settle(q);
    /* A write repaints the 8 rows of the 4 KiB page it lands in, no others. */
    pixel(q, 3 * 512, 0x11223300);
    g_assert_cmpuint(repaint(q), ==, 8);
    g_assert_cmphex(screen(q, 256, 16, 0, 3), ==, 0x112233);
    pixel(q, 65536 + 10 * 512, 0x44556600);
    g_assert_cmpuint(repaint(q), ==, 8);
    g_assert_cmphex(screen(q, 256, 16, 128, 10), ==, 0x445566);
    /* Line 20 is below the 16 rows shown. */
    pixel(q, 20 * 512, 0x77889900);
    g_assert_cmpuint(repaint(q), ==, 0);
    /*
     * Both tiles share one dirty-bitmap span, which a snapshot clears whole:
     * writes to each in one frame must both show.
     */
    pixel(q, 5 * 512 + 4, 0xaabbcc00);
    pixel(q, 65536 + 12 * 512, 0xddeeff00);
    g_assert_cmpuint(repaint(q), ==, 16);
    g_assert_cmphex(screen(q, 256, 16, 1, 5), ==, 0xaabbcc);
    g_assert_cmphex(screen(q, 256, 16, 128, 12), ==, 0xddeeff);
    qtest_quit(q);
}

static void test_damage_changes_repaint_all(void)
{
    QTestState *q = start("");

    damage_setup(q);
    pixel(q, 3 * 512, 0x11223300);
    pixel(q, 2 * 65536 + 3 * 512, 0x66778800);
    damage_settle(q);

    wr(q, GMAP(0x11), 0x55u << 24);
    g_assert_cmpuint(repaint(q), ==, 16);
    g_assert_cmphex(screen(q, 256, 16, 0, 3), ==, 0x552233);
    damage_settle(q);

    /* A new tile list moves the picture though no tile was written. */
    descriptor(q, 0, (TILE >> 16) + 2);
    g_assert_cmpuint(repaint(q), ==, 16);
    g_assert_cmphex(screen(q, 256, 16, 0, 3), ==, 0x667788);
    damage_settle(q);
    descriptor(q, 0, TILE >> 16);
    g_assert_cmpuint(repaint(q), ==, 16);
    g_assert_cmphex(screen(q, 256, 16, 0, 3), ==, 0x552233);
    qtest_quit(q);
}

static void pass_intervene(QTestState *q, int mode)
{
    qtest_qmp_assert_success(q,
        "{'execute':'qom-set','arguments':{'path':%s,"
        "'property':'x-test-pass-intervene','value':%d}}", gbe_node, mode);
}

/*
 * A real pass can wait without the BQL while a vCPU invalidates the damage
 * state: the pass in flight is stale, and so is the next until it is redone.
 */
static void test_damage_invalidate_in_pass(void)
{
    QTestState *q = start("");

    damage_setup(q);
    pixel(q, 3 * 512, 0x11223300);
    damage_settle(q);
    pass_intervene(q, 1);
    g_assert_cmpuint(repaint(q), ==, 16);
    g_assert_cmpuint(repaint(q), ==, 16);
    damage_settle(q);
    g_assert_cmphex(screen(q, 256, 16, 0, 3), ==, 0x112233);
    qtest_quit(q);
}

/* Timing rewritten to zero lines mid-pass must not reach the row walk. */
static void test_damage_timing_zeroed_in_pass(void)
{
    QTestState *q = start("");

    damage_setup(q);
    pixel(q, 3 * 512, 0x11223300);
    damage_settle(q);
    pass_intervene(q, 3);
    qtest_clock_step(q, DAMAGE_FRAME_NS);
    g_assert_cmpuint(gbe_prop(q, "x-test-frame-count"), >, 0);
    qtest_quit(q);
}

/* The same from a late timer. Its start leaves whole lines after the blank. */
static void test_damage_timing_zeroed_in_late_pass(void)
{
    QTestState *q = start("");

    damage_setup(q);
    pixel(q, 3 * 512, 0x11223300);
    damage_settle(q);
    pass_intervene(q, 3);
    qtest_qmp_assert_success(q,
        "{'execute':'qom-set','arguments':{'path':%s,"
        "'property':'x-test-last-ns','value':1000000}}", gbe_node);
    qtest_clock_step(q, DAMAGE_FRAME_NS);
    g_assert_cmpuint(gbe_prop(q, "x-test-frame-count"), >, 0);
    qtest_quit(q);
}

/* One pass over tiles far apart in a region takes one snapshot of it. */
static void test_damage_one_snapshot(void)
{
    QTestState *q = start("");
    uint64_t snapshots, blanks;

    damage_setup(q);
    descriptor(q, 1, (TILE >> 16) + 0x20);
    damage_settle(q);
    snapshots = gbe_prop(q, "x-test-snapshots");
    blanks = gbe_prop(q, "x-test-frame-count");
    g_assert_cmpuint(repaint(q), ==, 0);
    g_assert_cmpuint(gbe_prop(q, "x-test-snapshots") - snapshots, ==,
                     gbe_prop(q, "x-test-frame-count") - blanks);
    pixel(q, 3 * 512, 0x11223300);
    pixel(q, 0x20 * 65536 + 10 * 512, 0x44556600);
    g_assert_cmpuint(repaint(q), ==, 16);
    g_assert_cmphex(screen(q, 256, 16, 0, 3), ==, 0x112233);
    g_assert_cmphex(screen(q, 256, 16, 128, 10), ==, 0x445566);
    qtest_quit(q);
}

/* A pass many frames late counts them all but reads memory for the last. */
static void test_damage_late_pass_skips_frames(void)
{
    QTestState *q = start("");
    uint64_t snapshots, blanks;

    damage_setup(q);
    damage_settle(q);
    qtest_clock_step(q, 100 * DAMAGE_FRAME_NS);
    pixel(q, 3 * 512, 0x11223300);
    snapshots = gbe_prop(q, "x-test-snapshots");
    blanks = gbe_prop(q, "x-test-frame-count");
    qtest_qmp_assert_success(q,
        "{'execute':'qom-set','arguments':{'path':%s,"
        "'property':'x-test-last-ns','value':0}}", gbe_node);
    qtest_clock_step(q, DAMAGE_FRAME_NS);
    g_assert_cmpuint(gbe_prop(q, "x-test-frame-count") - blanks, >=, 100);
    g_assert_cmpuint(gbe_prop(q, "x-test-snapshots") - snapshots, <=, 4);
    g_assert_cmphex(screen(q, 256, 16, 0, 3), ==, 0x112233);
    qtest_quit(q);
}

/* A list refetched longer mid-pass must not outrun the pass's buffers. */
static void test_damage_list_grows_in_pass(void)
{
    QTestState *q = start("");

    damage_setup(q);
    pixel(q, 3 * 512, 0x11223300);
    damage_settle(q);
    pass_intervene(q, 2);
    g_assert_cmpuint(repaint(q), ==, 16);
    damage_settle(q);
    qtest_quit(q);
}

/* A one-byte image: the board needs a ROM file but no test reads it. */
static QTestState *start_board_tmp(const char *extra)
{
    g_autofree char *dir = g_dir_make_tmp("gbe-damage-XXXXXX", NULL);
    g_autofree char *image = g_build_filename(dir, "synthetic.bin", NULL);
    QTestState *q;

    g_assert_true(g_file_set_contents(image, "\0", 1, NULL));
    q = start_board_with(image, false, extra);
    gbe_node = "/machine/gbe";
    g_unlink(image);
    g_rmdir(dir);
    return q;
}

/* Two banks hold the same list but different tiles; bank 0 is mapped. */
static QTestState *bank_swap_setup(void)
{
    const uint32_t bank1 = 0x8000000, tile1 = bank1 + 0x20000;
    uint8_t second[4] = { 0x44, 0x55, 0x66, 0x00 }, lists[4];
    QTestState *q = start_board_tmp("");

    damage_setup(q);
    pixel(q, 3 * 512, 0x11223300);
    damage_settle(q);
    g_assert_cmphex(screen(q, 256, 16, 0, 3), ==, 0x112233);
    qtest_memwrite(q, tile1 + 3 * 512, second, sizeof(second));
    stw_be_p(lists, 0x4802);
    stw_be_p(lists + 2, 0x4803);
    qtest_memwrite(q, bank1 + 0x10000, lists, sizeof(lists));
    qtest_memwrite(q, 0x10000, lists, sizeof(lists));
    damage_settle(q);
    g_assert_cmphex(screen(q, 256, 16, 0, 3), ==, 0x445566);
    return q;
}

static void bank_select(QTestState *q, unsigned first, unsigned second)
{
    qtest_writeq(q, CRIME_BASE + 0x208, 0x100 | first << 2);
    qtest_writeq(q, CRIME_BASE + 0x210, 0x100 | second << 2);
}

/* Bank registers move a tile's RAM with no RAM write and no list change. */
static void test_damage_bank_swap(void)
{
    QTestState *q = bank_swap_setup();

    bank_select(q, 1, 0);
    g_assert_cmpuint(repaint(q), ==, 16);
    g_assert_cmphex(screen(q, 256, 16, 0, 3), ==, 0x112233);
    qtest_quit(q);
    gbe_node = PATH;
}

/* The same, back again before a blank, with the other mapping on screen. */
static void test_damage_bank_swap_back(void)
{
    QTestState *q = bank_swap_setup();

    bank_select(q, 1, 0);
    wr(q, GMAP(200), 0x123456);
    g_assert_cmphex(screen(q, 256, 16, 0, 3), ==, 0x112233);
    bank_select(q, 0, 1);
    repaint(q);
    g_assert_cmphex(screen(q, 256, 16, 0, 3), ==, 0x445566);
    qtest_quit(q);
    gbe_node = PATH;
}

/*
 * A guest store through a TLB entry that was writable before a pass cleared
 * the page's dirty bit must still mark the page.
 */
static void test_damage_cpu_store(void)
{
    QTestState *q = start_board_tmp("-accel tcg,thread=single -S "
        "-device loader,addr=0xffffffffa0001000,cpu-num=0");
    uint32_t v;

    qtest_writel(q, 0x1000, mips_lui(8, 0x8002));
    qtest_writel(q, 0x1004, mips_addiu(9, 0, 0));
    qtest_writel(q, 0x1008, mips_addiu(9, 9, 0x100));
    qtest_writel(q, 0x100c, mips_sw(9, 8, 0x1000));
    qtest_writel(q, 0x1010, mips_branch(MIPS_OPC_BEQ, 0, 0, -3));
    qtest_writel(q, 0x1014, 0);
    damage_setup(q);
    qtest_qmp_assert_success(q, "{'execute':'cont'}");
    /* Real time: the blanks fire by themselves while the loop stores. */
    for (unsigned i = 0; i < 3; i++) {
        g_usleep(100000);
        screen(q, 256, 16, 0, 0);
    }
    g_usleep(300000);
    qtest_qmp_assert_success(q, "{'execute':'stop'}");
    v = qtest_readl(q, 0x21000);
    g_assert_cmphex(v, !=, 0);
    g_assert_cmphex(screen(q, 256, 16, 0, 8), ==, v >> 8);
    qtest_quit(q);
    gbe_node = PATH;
}

/* A store outside the scanned tiles, even in their dirty span, is no damage. */
static void test_damage_store_outside(void)
{
    const uint64_t outside[] = { 0x8000, 0x1f600, 0x40000 + 3 * 512, 0x70000 };
    uint8_t b[4] = { 0x11, 0x22, 0x33, 0 };
    QTestState *q = start("");

    damage_setup(q);
    damage_settle(q);
    for (unsigned i = 0; i < ARRAY_SIZE(outside); i++) {
        qtest_memwrite(q, outside[i], b, sizeof(b));
        g_assert_cmpuint(repaint(q), ==, 0);
    }
    qtest_quit(q);
}

/* The system reset invalidates the damage state, so the next pass repaints. */
static void test_damage_reset(void)
{
    QTestState *q = start("");

    damage_setup(q);
    pixel(q, 3 * 512, 0x11223300);
    damage_settle(q);
    qtest_system_reset(q);
    damage_setup(q);
    /* The first blank finds every row marked; the second has only reset. */
    g_assert_cmpuint(repaint(q), ==, 16);
    g_assert_cmpuint(repaint(q), ==, 16);
    damage_settle(q);
    g_assert_cmphex(screen(q, 256, 16, 0, 3), ==, 0x112233);
    qtest_quit(q);
}

/* The display-ID table is read from RAM each frame: a store there repaints. */
static void test_damage_did_table(void)
{
    const uint64_t table = 0x60000;
    uint8_t b[4];
    uint32_t before;
    QTestState *q = start("");

    damage_setup(q);
    pixel(q, 3 * 512, 0x11223300);
    wr(q, WID(1), 3 | 7 << 2);
    stl_be_p(b, 2047 | 1 << 19);
    qtest_memwrite(q, table, b, 4);
    stw_be_p(b, 2047);
    qtest_memwrite(q, table + 512, b, 2);
    wr(q, 0x40004, 1 << 16 | 0x4006);
    damage_settle(q);
    before = screen(q, 256, 16, 0, 3);

    /* DID 1 selects a window type that shows the pixel differently. */
    stw_be_p(b, 2047 | 1 << 11);
    qtest_memwrite(q, table + 512, b, 2);
    g_assert_cmpuint(repaint(q), ==, 16);
    g_assert_cmphex(screen(q, 256, 16, 0, 3), !=, before);
    damage_settle(q);
    /* Any page of the table's 64 KiB counts, used or not. */
    qtest_memwrite(q, table + 0xf000, b, 2);
    g_assert_cmpuint(repaint(q), ==, 16);
    damage_settle(q);
    qtest_quit(q);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/sgi-gbe/coverage/indexed", test_indexed_coverage);
    qtest_add_func("/sgi-gbe/coverage/timing", test_timing_coverage);
    qtest_add_func("/sgi-gbe/coverage/scalars", test_scalar_coverage);
    qtest_add_func("/sgi-gbe/coverage/migration", test_indexed_migration);
    qtest_add_func("/sgi-gbe/capture/registers", test_capture_registers);
    qtest_add_func("/sgi-gbe/capture/control", test_capture_control);
    qtest_add_func("/sgi-gbe/capture/dma-enable-log",
                   test_capture_dma_enable_log);
    qtest_add_func("/sgi-gbe/capture/refused-region",
                   test_capture_refused_region);
    qtest_add_func("/sgi-gbe/capture/tile-overflow",
                   test_capture_tile_overflow);
    qtest_add_func("/sgi-gbe/capture/access", test_capture_access);
    qtest_add_func("/sgi-gbe/capture/no-effects", test_capture_no_effects);
    qtest_add_func("/sgi-gbe/capture/migration", test_capture_migration);
    qtest_add_func("/sgi-gbe/capture/field", test_capture_field);
    qtest_add_func("/sgi-gbe/capture/converted", test_capture_converted);
    qtest_add_func("/sgi-gbe/capture/sequence", test_capture_sequence);
    qtest_add_func("/sgi-gbe/capture/irix-fields", test_capture_irix_fields);
    qtest_add_func("/sgi-gbe/capture/latch", test_capture_latch);
    qtest_add_func("/sgi-gbe/capture/stop-restart",
                   test_capture_stop_restart);
    qtest_add_func("/sgi-gbe/capture/late-field", test_capture_late_field);
    qtest_add_func("/sgi-gbe/capture/reset-latched",
                   test_capture_reset_latched);
    qtest_add_func("/sgi-gbe/capture/migration-latched",
                   test_capture_migration_latched);
    qtest_add_func("/sgi-gbe/capture/full-screen", test_capture_full_screen);
    qtest_add_func("/sgi-gbe/capture/flicker", test_capture_flicker);
    qtest_add_func("/sgi-gbe/capture/late-pass", test_capture_late_pass);
    qtest_add_func("/sgi-gbe/capture/reset-pending",
                   test_capture_reset_pending);
    qtest_add_func("/sgi-gbe/capture/migration-pending",
                   test_capture_migration_pending);
    qtest_add_func("/sgi-gbe/capture/migration-resume",
                   test_capture_migration_resume);
    qtest_add_func("/sgi-gbe/capture/migration-stale",
                   test_capture_migration_stale);
    qtest_add_func("/sgi-gbe/capture/field-pal", test_capture_field_pal);
    qtest_add_func("/sgi-gbe/capture/field-ntsc", test_capture_field_ntsc);
    qtest_add_func("/sgi-gbe/capture/tiles", test_capture_tiles);
    qtest_add_func("/sgi-gbe/capture/tile-order", test_capture_tile_order);
    qtest_add_func("/sgi-gbe/reset", test_reset);
    qtest_add_func("/sgi-gbe/dma-reset/registers", test_dma_reset_registers);
    qtest_add_func("/sgi-gbe/dma-reset/planes", test_dma_reset_planes);
    qtest_add_func("/sgi-gbe/dma-reset/recovery", test_dma_reset_recovery);
    qtest_add_func("/sgi-gbe/dma-reset/migration", test_dma_reset_migration);
    qtest_add_func("/sgi-gbe/dma-reset/active-controls",
                   test_dma_reset_active_controls);
    qtest_add_func("/sgi-gbe/dma-reset/dma-sentinels",
                   test_dma_reset_dma_sentinels);
    qtest_add_func("/sgi-gbe/dma-reset/did-cursor", test_dma_reset_did_cursor);
    qtest_add_func("/sgi-gbe/clock", test_clock);
    qtest_add_func("/sgi-gbe/dotclock-run", test_dotclock_run);
    qtest_add_func("/sgi-gbe/blank-without-clock", test_blank_without_clock);
    qtest_add_func("/sgi-gbe/invalid-timing-reports",
                   test_invalid_timing_reports);
    qtest_add_func("/sgi-gbe/rgb8-geometry-cursor", test_rgb8_geometry);
    qtest_add_func("/sgi-gbe/formats", test_formats);
    qtest_add_func("/sgi-gbe/shadow-bounds", test_shadow_and_bounds);
    qtest_add_func("/sgi-gbe/cmfifo-revision", test_cmfifo_revision);
    qtest_add_func("/sgi-gbe/cmfifo-poll-predicate",
                   test_cmfifo_poll_predicate);
    qtest_add_func("/sgi-gbe/revision-reset", test_revision_reset);
    qtest_add_func("/sgi-gbe/revision-rejected", test_revision_rejected);
    qtest_add_func("/sgi-gbe/revision-migration", test_revision_migration);
    qtest_add_func("/sgi-gbe/i2c-idle", test_i2c_idle);
    qtest_add_func("/sgi-gbe/multitile", test_multitile);
    qtest_add_func("/sgi-gbe/i2c-slaves", test_i2c_slaves);
    qtest_add_func("/sgi-gbe/migration", test_migration);
    qtest_add_func("/sgi-gbe/ttl-migration", test_ttl_migration);
    qtest_add_func("/sgi-gbe/did-overlay", test_did_overlay);
    qtest_add_func("/sgi-gbe/i2c-reset-blocker", test_i2c_reset_blocker);
    qtest_add_func("/sgi-gbe/events", test_events);
    qtest_add_func("/sgi-gbe/depth-halves", test_depth_and_halves);
    qtest_add_func("/sgi-gbe/access-unsupported", test_access_and_unsupported);
    qtest_add_func("/sgi-gbe/frame-lock-outputs", test_frame_lock_outputs);
    qtest_add_func("/sgi-gbe/freeze-phase", test_freeze_phase);
    qtest_add_func("/sgi-gbe/frame-lock-period", test_frame_lock_period);
    qtest_add_func("/sgi-gbe/timing-output-connect-midline",
                   test_timing_output_connect_midline);
    qtest_add_func("/sgi-gbe/timing-output-connect-level",
                   test_timing_output_connect_does_not_drive_level);
    qtest_add_func("/sgi-gbe/timing-output-reconnect-unsynchronized",
                   test_timing_output_reconnect_unsynchronized);
    qtest_add_func("/sgi-gbe/timing-output-reconnect-after-edge",
                   test_timing_output_reconnect_after_edge);
    qtest_add_func("/sgi-gbe/did-overlapping-cache",
                   test_did_overlapping_cache);
    qtest_add_func("/sgi-gbe/clock-pin-phase", test_clock_pin_phase);
    qtest_add_func("/sgi-gbe/descriptor-cache", test_descriptor_cache);
    qtest_add_func("/sgi-gbe/did-prefix", test_did_prefix);
    qtest_add_func("/sgi-gbe/did-prefix-final-halfword",
                   test_did_prefix_final_halfword);
    qtest_add_func("/sgi-gbe/did-boundary-malformed",
                   test_did_boundary_malformed);
    qtest_add_func("/sgi-gbe/wrapped-producer", test_wrapped_producer);
    qtest_add_func("/sgi-gbe/netbsd-vertical-phase",
                   test_netbsd_vertical_phase);
    qtest_add_func("/sgi-gbe/cursor-boundaries", test_cursor_boundaries);
    qtest_add_func("/sgi-gbe/cursor-projection", test_cursor_projection);
    qtest_add_func("/sgi-gbe/cursor-hide-migration",
                   test_cursor_hide_migration);
    qtest_add_func("/sgi-gbe/cursor-projection-migration",
                   test_cursor_projection_migration);
    qtest_add_func("/sgi-gbe/fractional-clock",
                   test_fractional_and_changed_clock);
    qtest_add_func("/sgi-gbe/dma-address/fields", test_dma_address_fields);
    qtest_add_func("/sgi-gbe/dma-address/legacy-crime-window",
                   test_dma_address_legacy_crime_window);
    qtest_add_func("/sgi-gbe/dma-address/boundaries",
                   test_dma_address_boundaries);
    qtest_add_func("/sgi-gbe/dma-address/high-tile",
                   test_dma_address_high_tile);
    qtest_add_func("/sgi-gbe/dma-address/migration",
                   test_dma_address_migration);
    qtest_add_func("/sgi-gbe/dma-address/mte-banks",
                   test_dma_address_mte_banks);
    qtest_add_func("/sgi-gbe/dma-address/board-domains",
                   test_dma_address_board_domains);
    qtest_add_func("/sgi-gbe/board-interrupts", test_board_interrupts);
    qtest_add_func("/sgi-gbe/dma-reset/board", test_board_dma_reset);
    qtest_add_func("/sgi-gbe/board-mte-scanout", test_board_mte_scanout);
    qtest_add_func("/sgi-gbe/line/counter-sweep", test_line_counter_sweep);
    qtest_add_func("/sgi-gbe/line/event-times", test_line_event_times);
    qtest_add_func("/sgi-gbe/line/mode-change-midframe",
                   test_line_mode_change_midframe);
    qtest_add_func("/sgi-gbe/line/idle", test_line_counter_idle);
    qtest_add_func("/sgi-gbe/line/wakes", test_line_wakes);
    qtest_add_func("/sgi-gbe/line/unobserved-driver",
                   test_line_unobserved_driver);
    qtest_add_func("/sgi-gbe/line/stereo-parity", test_line_stereo_parity);
    qtest_add_func("/sgi-gbe/line/compare-reprogram",
                   test_line_compare_reprogram);
    qtest_add_func("/sgi-gbe/line/shadow-copy", test_line_shadow_copy);
    qtest_add_func("/sgi-gbe/line/did-start-line", test_line_did_start_line);
    qtest_add_func("/sgi-gbe/damage/unchanged-write",
                   test_damage_unchanged_write);
    qtest_add_func("/sgi-gbe/damage/idle", test_damage_idle);
    qtest_add_func("/sgi-gbe/damage/ram-write", test_damage_ram_write);
    qtest_add_func("/sgi-gbe/damage/changes-repaint-all",
                   test_damage_changes_repaint_all);
    qtest_add_func("/sgi-gbe/damage/invalidate-in-pass",
                   test_damage_invalidate_in_pass);
    qtest_add_func("/sgi-gbe/damage/list-grows-in-pass",
                   test_damage_list_grows_in_pass);
    qtest_add_func("/sgi-gbe/damage/timing-zeroed-in-pass",
                   test_damage_timing_zeroed_in_pass);
    qtest_add_func("/sgi-gbe/damage/timing-zeroed-in-late-pass",
                   test_damage_timing_zeroed_in_late_pass);
    qtest_add_func("/sgi-gbe/damage/one-snapshot", test_damage_one_snapshot);
    qtest_add_func("/sgi-gbe/damage/late-pass-skips-frames",
                   test_damage_late_pass_skips_frames);
    qtest_add_func("/sgi-gbe/damage/bank-swap", test_damage_bank_swap);
    qtest_add_func("/sgi-gbe/damage/bank-swap-back",
                   test_damage_bank_swap_back);
    qtest_add_func("/sgi-gbe/damage/cpu-store", test_damage_cpu_store);
    qtest_add_func("/sgi-gbe/damage/store-outside", test_damage_store_outside);
    qtest_add_func("/sgi-gbe/damage/reset", test_damage_reset);
    qtest_add_func("/sgi-gbe/damage/did-table", test_damage_did_table);
    return g_test_run();
}
