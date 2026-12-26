/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The Indigo's Entry board through its GIO graphics window; drawing is checked
 * on the console's screendump, so the colour map and scan-out are covered.
 */
#include "qemu/osdep.h"
#include "libqtest.h"
#include "sgi-launch.h"
#include "sgi-migrate.h"
#include "sgi-mc-regs.h"
#ifndef _WIN32
#include "display-shm-viewer.h"
#endif

#define LG1         UINT64_C(0x1f3f0000)
#define LG1_HEAD1   UINT64_C(0x1f3f8000)
#define GR2_PROBE   UINT64_C(0x1f06a07c)
#define PROM_SIZE   524288
#define PROM_SIZE_R3000 262144
#define GO          0x800

#define COMMAND     0x00
#define AUX1        0x04
#define XSTATE      0x08
#define XSTARTI     0x0c
#define XSTART      0x14
#define XENDF       0x18
#define YSTARTI     0x1c
#define XYMOVE      0x34
#define XYWIN       0x47fc
#define COLORREDI   0x38
#define COLORRED    0x3c
#define ZPATTERN    0x60
#define RWAUX1      0x70
#define AUX2        0x47a8
#define LSPATTERN   0x64
#define RWMASK      0x78
#define SLOPERED    0x50
#define XENDI       0x84
#define YENDI       0x88
#define WCLOCK      0x47e4
#define RWDAC       0x47e8
#define CONFIGSEL   0x47ec
#define RWVC1       0x47f0
#define CONFIGMODE  0x47f8

#define FILL        0x30000329
#define COPY        0x30080329
#define POINT       0x30000001
#define GLYPH16     0x300005b9

#define WIDTH       1024
#define HEIGHT      768

static char *tmpdir;

static QTestState *start(const char *board, const char *extra)
{
    g_autofree char *prom = g_build_filename(tmpdir, "prom.bin", NULL);

    return qtest_initf("-M indigo -bios %s -accel tcg -S -display none "
                       "%s %s", prom, board, extra);
}

static void wr(QTestState *q, unsigned off, uint32_t v)
{
    qtest_writel(q, LG1 + off, v);
}

static uint32_t rd(QTestState *q, unsigned off)
{
    return qtest_readl(q, LG1 + off);
}

/* A port write the way the software does it: the plain offset, then GO. */
static void port(QTestState *q, unsigned off, unsigned sel, uint32_t v)
{
    wr(q, CONFIGSEL, sel);
    wr(q, off, v);
    wr(q, off + GO, v);
}

/* A port read the way the PROM does it: the GO alias, then the plain offset. */
static uint32_t port_read(QTestState *q, unsigned off, unsigned sel)
{
    wr(q, CONFIGSEL, sel);
    rd(q, off + GO);
    return rd(q, off);
}

/* Colour index @pixel gets @rgb, and the pixel mask lets every bit through. */
static void paint(QTestState *q, unsigned pixel, uint32_t rgb)
{
    port(q, RWDAC, 2, 0xff);
    port(q, RWDAC, 0, 0x82);
    port(q, RWDAC, 6, 0x0f);
    port(q, RWDAC, 0, pixel);
    port(q, RWDAC, 1, rgb >> 16);
    port(q, RWDAC, 1, (rgb >> 8) & 0xff);
    port(q, RWDAC, 1, rgb & 0xff);
}

/* Entry @index of colour-map @bank gets @rgb. */
static void paint_bank(QTestState *q, unsigned bank, unsigned index,
                       uint32_t rgb)
{
    port(q, RWDAC, 0, 0x82);
    port(q, RWDAC, 6, bank << 4 | 0x0f);
    port(q, RWDAC, 0, index);
    port(q, RWDAC, 1, rgb >> 16);
    port(q, RWDAC, 1, (rgb >> 8) & 0xff);
    port(q, RWDAC, 1, rgb & 0xff);
}

/* Store @n bytes in VC1 window @sel from address @addr on. */
static void vc1_put(QTestState *q, unsigned sel, unsigned addr,
                    const uint8_t *bytes, size_t n)
{
    port(q, RWVC1, 5, addr >> 8);
    port(q, RWVC1, 4, addr & 0xff);
    for (size_t i = 0; i < n; i++) {
        port(q, RWVC1, sel, bytes[i]);
    }
}

static void video(QTestState *q, bool on)
{
    port(q, RWVC1, 6, on ? 0xfc : 0xb9);
}

/* The PROM's solid fill of rows y0..y1, columns x0..x1. */
static void fill(QTestState *q, unsigned x0, unsigned y0, unsigned x1,
                 unsigned y1, unsigned colour)
{
    wr(q, COLORREDI, colour);
    wr(q, YSTARTI, y0);
    wr(q, XSTARTI, x0);
    wr(q, XENDI, x1);
    wr(q, YENDI, y1);
    wr(q, COMMAND + GO, FILL);
}

typedef struct Screen {
    char *file;
    const uint8_t *px;
} Screen;

static Screen screendump(QTestState *q)
{
    g_autofree char *path = g_build_filename(tmpdir, "screen.ppm", NULL);
    g_autofree char *header = g_strdup_printf("P6\n%u %u\n255\n", WIDTH,
                                              HEIGHT);
    Screen s;
    gsize size;

    qtest_qmp_assert_success(q,
        "{'execute':'screendump','arguments':{'filename':%s}}", path);
    g_assert_true(g_file_get_contents(path, &s.file, &size, NULL));
    g_assert_cmpuint(size, ==, strlen(header) + WIDTH * HEIGHT * 3);
    g_assert_cmpmem(s.file, strlen(header), header, strlen(header));
    s.px = (const uint8_t *)s.file + strlen(header);
    g_unlink(path);
    return s;
}

static uint32_t pixel(const Screen *s, unsigned x, unsigned row)
{
    const uint8_t *p = s->px + (row * WIDTH + x) * 3;

    return p[0] << 16 | p[1] << 8 | p[2];
}

static void screen_free(Screen *s)
{
    g_free(s->file);
}

static unsigned count_pixels(const Screen *s, uint32_t rgb)
{
    unsigned n = 0;

    for (unsigned i = 0; i < WIDTH * HEIGHT; i++) {
        n += pixel(s, i % WIDTH, i / WIDTH) == rgb;
    }
    return n;
}

static void test_probe_and_windows(void)
{
    QTestState *q = start("-device sgi-lg1", "");

    /* The PROM's sequence: XSTARTI, a no-op command, its GO alias, XSTART. */
    wr(q, XSTARTI, 0x12345678);
    wr(q, COMMAND, 0);
    rd(q, COMMAND + GO);
    g_assert_cmphex(rd(q, XSTART), ==, 0x033c0000);
    /* A second head answers where no board is: zero, and it takes writes. */
    qtest_writel(q, LG1_HEAD1 + XSTARTI, 0x12345678);
    qtest_writel(q, LG1_HEAD1 + COMMAND, 0);
    qtest_readl(q, LG1_HEAD1 + COMMAND + GO);
    g_assert_cmphex(qtest_readl(q, LG1_HEAD1 + XSTART), ==, 0);
    g_assert_cmphex(qtest_readl(q, GR2_PROBE), ==, 0);
    qtest_quit(q);

    q = start("-device sgi-lg1 -device sgi-lg1", "");
    qtest_writel(q, LG1_HEAD1 + XSTARTI, 0x12345678);
    g_assert_cmphex(qtest_readl(q, LG1_HEAD1 + XSTART), ==, 0x033c0000);
    qtest_quit(q);
}

static void test_registers(void)
{
    QTestState *q = start("-device sgi-lg1", "");

    wr(q, XENDI, 0xf234);
    g_assert_cmphex(rd(q, XENDF), ==, 0x234 << 11);
    wr(q, COLORREDI, 0x1ab);
    g_assert_cmphex(rd(q, COLORRED), ==, 0xab << 11);
    wr(q, SLOPERED, 0x80000);
    g_assert_cmphex(rd(q, SLOPERED), ==, 0x180000);
    wr(q, CONFIGSEL, 5);
    g_assert_cmphex(rd(q, CONFIGSEL), ==, 5);
    wr(q, CONFIGSEL, 8);
    g_assert_cmphex(rd(q, CONFIGSEL), ==, 0);
    /* Busy reads 0 whatever was stored; bit 31 reads inverted. */
    wr(q, CONFIGMODE, 0x807fe001);
    g_assert_cmphex(rd(q, CONFIGMODE), ==, 0x007fe000);
    /* The SRAM loader reads this offset after every byte. */
    g_assert_cmphex(rd(q, 0x7fc), ==, 0);
    qtest_quit(q);
}

/* The memory controller's graphics reset line clears every board. */
static void test_graphics_reset(void)
{
    const uint64_t cpuctrl0 = UINT64_C(0x1fa00004);
    QTestState *q = start("-device sgi-lg1 -device sgi-lg1", "");

    qtest_writel(q, cpuctrl0, 0x100412);
    wr(q, XENDI, 0xf234);
    qtest_writel(q, LG1_HEAD1 + XENDI, 0xf234);
    /* Deasserting the line leaves the boards alone. */
    qtest_writel(q, cpuctrl0, 0x100412);
    g_assert_cmphex(rd(q, XENDF), ==, 0x234 << 11);
    qtest_writel(q, cpuctrl0, 0x100012);
    g_assert_cmphex(rd(q, XENDF), ==, 0);
    g_assert_cmphex(qtest_readl(q, LG1_HEAD1 + XENDF), ==, 0);
    qtest_quit(q);
}

static void test_ports(void)
{
    QTestState *q = start("-device sgi-lg1,board-rev=1,monitor-type=5,"
                          "vc1-rev=3", "");

    /* Bit 6 reads set with no property: no video option is modelled. */
    g_assert_cmphex(port_read(q, WCLOCK, 4), ==, 1 | 5 << 3 | 0x40);
    port(q, RWVC1, 5, 0);
    port(q, RWVC1, 4, 5);
    g_assert_cmphex(port_read(q, RWVC1, 3), ==, 3);
    /* The address counter steps once per data byte. */
    port(q, RWVC1, 5, 0x12);
    port(q, RWVC1, 4, 0x34);
    for (unsigned i = 1; i <= 3; i++) {
        port(q, RWVC1, 2, i);
    }
    g_assert_cmphex(port_read(q, RWVC1, 4), ==, 0x37);
    /* A run of bytes: one discarded GO read, then a GO read for each. */
    port(q, RWVC1, 4, 0x34);
    wr(q, CONFIGSEL, 2);
    rd(q, RWVC1 + GO);
    for (unsigned i = 1; i <= 3; i++) {
        g_assert_cmphex(rd(q, RWVC1 + GO), ==, i);
    }
    /* Register 0x80 reads the last byte a data window moved. */
    port(q, RWVC1, 5, 0x30);
    port(q, RWVC1, 2, 0x5a);
    port(q, RWVC1, 5, 0);
    port(q, RWVC1, 4, 0x80);
    g_assert_cmphex(port_read(q, RWVC1, 0), ==, 0x5a);
    port(q, RWVC1, 5, 0x12);
    port(q, RWVC1, 4, 0x34);
    for (unsigned i = 1; i <= 3; i++) {
        g_assert_cmphex(port_read(q, RWVC1, 2), ==, i);
    }
    qtest_quit(q);
}

static void test_drawing_on_screen(void)
{
    QTestState *q = start("-device sgi-lg1", "");
    Screen s;

    paint(q, 5, 0x102030);
    paint(q, 6, 0xa0b0c0);
    paint(q, 9, 0x405060);
    fill(q, 0, 0, WIDTH - 1, HEIGHT - 1, 0);
    s = screendump(q);
    g_assert_cmphex(pixel(&s, 3, 3), ==, 0);
    screen_free(&s);

    /* Video is off until SYS_CTL bit 2 is set, whatever is in the buffer. */
    fill(q, 10, 100, 19, 102, 5);
    s = screendump(q);
    g_assert_cmpuint(count_pixels(&s, 0x102030), ==, 0);
    screen_free(&s);
    video(q, true);
    s = screendump(q);
    /* Inclusive on both ends, and y is the display line from the top. */
    g_assert_cmpuint(count_pixels(&s, 0x102030), ==, 30);
    g_assert_cmphex(pixel(&s, 10, 100), ==, 0x102030);
    g_assert_cmphex(pixel(&s, 19, 102), ==, 0x102030);
    g_assert_cmphex(pixel(&s, 9, 100), ==, 0);
    g_assert_cmphex(pixel(&s, 20, 101), ==, 0);
    g_assert_cmphex(pixel(&s, 10, 99), ==, 0);
    g_assert_cmphex(pixel(&s, 10, 103), ==, 0);
    screen_free(&s);

    /* A point, run by reading the GO alias of its command. */
    wr(q, COLORREDI, 6);
    wr(q, XSTARTI, 30);
    wr(q, YSTARTI, 40);
    wr(q, COMMAND, POINT);
    rd(q, COMMAND + GO);
    /* A copy, moving the fill 5 columns right and 10 rows down. */
    wr(q, YSTARTI, 110);
    wr(q, XSTARTI, 15);
    wr(q, XENDI, 24);
    wr(q, YENDI, 112);
    wr(q, COMMAND, COPY);
    wr(q, XYMOVE + GO, (0x7fb << 16) | 0x7f6);
    s = screendump(q);
    g_assert_cmphex(pixel(&s, 30, 40), ==, 0xa0b0c0);
    g_assert_cmpuint(count_pixels(&s, 0xa0b0c0), ==, 1);
    g_assert_cmpuint(count_pixels(&s, 0x102030), ==, 60);
    g_assert_cmphex(pixel(&s, 15, 110), ==, 0x102030);
    g_assert_cmphex(pixel(&s, 24, 112), ==, 0x102030);
    g_assert_cmphex(pixel(&s, 14, 110), ==, 0);
    screen_free(&s);

    /* A glyph: each row is one y lower; zero bits leave pixels alone. */
    wr(q, COLORREDI, 9);
    wr(q, XSTARTI, 200);
    wr(q, YSTARTI, 300);
    wr(q, XENDI, 204);
    wr(q, YENDI, 0);
    wr(q, COMMAND + GO, 0);
    wr(q, COMMAND, GLYPH16);
    wr(q, ZPATTERN + GO, 0xa8000000);
    wr(q, ZPATTERN + GO, 0xf8000000);
    s = screendump(q);
    g_assert_cmpuint(count_pixels(&s, 0x405060), ==, 8);
    g_assert_cmphex(pixel(&s, 200, 300), ==, 0x405060);
    g_assert_cmphex(pixel(&s, 201, 300), ==, 0);
    g_assert_cmphex(pixel(&s, 204, 299), ==, 0x405060);
    g_assert_cmphex(pixel(&s, 205, 299), ==, 0);
    screen_free(&s);
    qtest_quit(q);
}

/* A scroll as the PROM does it: XYMOVE is source minus destination. */
static void test_scroll(void)
{
    QTestState *q = start("-device sgi-lg1", "");
    Screen s;

    paint(q, 5, 0x102030);
    fill(q, 0, 0, WIDTH - 1, HEIGHT - 1, 0);
    video(q, true);
    fill(q, 0, 200, 99, 204, 5);
    /* Rows 180 to 184 take what lies 20 lines further down. */
    wr(q, XSTARTI, 0);
    wr(q, XENDI, 99);
    wr(q, YSTARTI, 180);
    wr(q, YENDI, 184);
    wr(q, COMMAND, COPY);
    wr(q, XYMOVE + GO, 20);
    s = screendump(q);
    g_assert_cmpuint(count_pixels(&s, 0x102030), ==, 1000);
    g_assert_cmphex(pixel(&s, 0, 180), ==, 0x102030);
    g_assert_cmphex(pixel(&s, 99, 184), ==, 0x102030);
    g_assert_cmphex(pixel(&s, 0, 185), ==, 0);
    g_assert_cmphex(pixel(&s, 0, 179), ==, 0);
    g_assert_cmphex(pixel(&s, 0, 200), ==, 0x102030);
    screen_free(&s);

    /* A negative y reads from higher up: rows 220-224 take rows 200-204. */
    wr(q, YSTARTI, 220);
    wr(q, YENDI, 224);
    wr(q, XYMOVE + GO, 0x7ec);
    s = screendump(q);
    g_assert_cmpuint(count_pixels(&s, 0x102030), ==, 1500);
    g_assert_cmphex(pixel(&s, 0, 220), ==, 0x102030);
    g_assert_cmphex(pixel(&s, 99, 224), ==, 0x102030);
    g_assert_cmphex(pixel(&s, 0, 225), ==, 0);
    screen_free(&s);

    /*
     * The X server's bracket for a copy to the left edge: XYWIN's origin four
     * lower, the coordinates four higher. Columns 2 to 5 take columns 0 to 3.
     */
    fill(q, 0, 300, 3, 300, 5);
    wr(q, XYWIN, 0x07fc0800);
    wr(q, XSTARTI, 9);
    wr(q, XENDI, 6);
    wr(q, YSTARTI, 300);
    wr(q, YENDI, 300);
    wr(q, COMMAND, COPY);
    wr(q, XYMOVE + GO, 0x7fe << 16);
    wr(q, XYWIN, 0x08000800);
    s = screendump(q);
    g_assert_cmphex(pixel(&s, 5, 300), ==, 0x102030);
    g_assert_cmphex(pixel(&s, 6, 300), ==, 0);
    screen_free(&s);

    /* A span ending past the right edge is clipped after the origin. */
    fill(q, 0, 400, 3, 400, 5);
    wr(q, XYWIN, 0x07fc0800);
    wr(q, XSTARTI, 1020);
    wr(q, XENDI, 1027);
    wr(q, YSTARTI, 400);
    wr(q, YENDI, 400);
    wr(q, COMMAND, 0x30000121);
    wr(q, YENDI + GO, 400);
    wr(q, XYWIN, 0x08000800);
    s = screendump(q);
    g_assert_cmphex(pixel(&s, 1016, 400), ==, 0x102030);
    g_assert_cmphex(pixel(&s, 1023, 400), ==, 0x102030);
    g_assert_cmphex(pixel(&s, 1015, 400), ==, 0);
    screen_free(&s);
    qtest_quit(q);
}

/* An L: a full bottom row under two one-pixel rows, drawn row by row. */
static void l_rows(QTestState *q, unsigned x0, const uint32_t rows[3])
{
    wr(q, XSTARTI, x0);
    wr(q, XENDI, x0 + 4);
    wr(q, COMMAND + GO, 0);
    wr(q, COMMAND, GLYPH16);
    for (unsigned i = 0; i < 3; i++) {
        wr(q, ZPATTERN + GO, rows[i]);
    }
}

/*
 * Rows advance from YSTARTI toward YENDI: the PROM sends a glyph bottom row
 * first, NetBSD top row first. Both must come out upright.
 */
static void test_glyph_directions(void)
{
    const uint32_t bottom_first[3] = { 0xf8000000, 0x80000000, 0x80000000 };
    const uint32_t top_first[3] = { 0x80000000, 0x80000000, 0xf8000000 };
    QTestState *q = start("-device sgi-lg1", "");
    Screen s;

    paint(q, 5, 0x102030);
    fill(q, 0, 0, WIDTH - 1, HEIGHT - 1, 0);
    video(q, true);
    wr(q, COLORREDI, 5);
    wr(q, YSTARTI, 300);
    wr(q, YENDI, 0);
    l_rows(q, 200, bottom_first);
    wr(q, YSTARTI, 400);
    wr(q, YENDI, 402);
    l_rows(q, 300, top_first);
    s = screendump(q);
    g_assert_cmpuint(count_pixels(&s, 0x102030), ==, 14);
    for (unsigned x0 = 200; x0 <= 300; x0 += 100) {
        unsigned top = x0 == 200 ? 298 : 400;

        g_assert_cmphex(pixel(&s, x0, top), ==, 0x102030);
        g_assert_cmphex(pixel(&s, x0 + 1, top), ==, 0);
        g_assert_cmphex(pixel(&s, x0, top + 1), ==, 0x102030);
        g_assert_cmphex(pixel(&s, x0 + 4, top + 2), ==, 0x102030);
        g_assert_cmphex(pixel(&s, x0, top + 3), ==, 0);
        g_assert_cmphex(pixel(&s, x0, top - 1), ==, 0);
    }
    screen_free(&s);
    qtest_quit(q);
}

/*
 * The PROM's board-info probe at reset; a command the model still refuses
 * is the positive control for the log.
 */
static void test_board_info_probe(void)
{
    g_autofree char *log = g_build_filename(tmpdir, "probe.log", NULL);
    g_autofree char *extra = g_strdup_printf("-d unimp -D %s", log);
    QTestState *q = start("-device sgi-lg1", extra);
    g_autofree char *text = NULL;

    wr(q, RWMASK, 0xff);
    wr(q, COMMAND, 0x30200021);
    wr(q, XSTARTI, 0);
    wr(q, YSTARTI, 0);
    wr(q, XENDI, 3);
    wr(q, YENDI, 0);
    wr(q, RWAUX1 + GO, 0x01081020);
    wr(q, COMMAND, 0x30210021);
    wr(q, AUX1, 0x100);
    wr(q, RWAUX1 + GO, 0x09090909);
    wr(q, COMMAND, 0x30200023);
    rd(q, RWAUX1 + GO);
    g_assert_cmphex(rd(q, RWAUX1 + GO), ==, 0x01080909);
    /* The PROM's next store is a GO alias with the read still latched. */
    wr(q, CONFIGSEL + GO, 2);
    wr(q, COMMAND + GO, 0x30000007);
    qtest_quit(q);
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    g_assert_nonnull(strstr(text, "sgi-lg1: write: Command(30000007)"));
    g_assert_null(strstr(text, "Command(302"));
    g_unlink(log);
}

/* The X server's fill: an empty operation nibble, so XSTATE gives the XOR. */
static void test_xstate(void)
{
    QTestState *q = start("-device sgi-lg1", "");
    Screen s;

    paint(q, 0x0a, 0x102030);
    paint(q, 0x0c, 0x405060);
    paint(q, 0x06, 0x708090);
    video(q, true);
    fill(q, 0, 0, WIDTH - 1, HEIGHT - 1, 0x0a);
    wr(q, XSTATE, 6 << 24 | 0xff << 16 | 0x0c);
    wr(q, XSTARTI, 10);
    wr(q, YSTARTI, 20);
    wr(q, XENDI, 19);
    wr(q, COMMAND, 0x329);
    wr(q, YENDI + GO, 20);
    s = screendump(q);
    g_assert_cmphex(pixel(&s, 10, 20), ==, 0x708090);
    g_assert_cmphex(pixel(&s, 19, 20), ==, 0x708090);
    g_assert_cmphex(pixel(&s, 20, 20), ==, 0x102030);
    g_assert_cmphex(pixel(&s, 10, 21), ==, 0x102030);
    screen_free(&s);
    qtest_quit(q);
}

/* A PutImage with its operation in the command, then GetImage of it back. */
static void test_x_image_commands(void)
{
    QTestState *q = start("-device sgi-lg1", "");
    Screen s;

    paint(q, 1, 0x102030);
    paint(q, 2, 0x405060);
    video(q, true);
    fill(q, 0, 0, WIDTH - 1, HEIGHT - 1, 0);
    wr(q, RWMASK, 0xff);
    wr(q, XSTARTI, 10);
    wr(q, YSTARTI, 20);
    wr(q, XENDI, 14);
    wr(q, YENDI, 21);
    wr(q, COMMAND, 0x302000a9);
    wr(q, RWAUX1 + GO, 0x01020102);
    wr(q, RWAUX1 + GO, 0x01000000);
    wr(q, RWAUX1 + GO, 0x02010201);
    wr(q, RWAUX1 + GO, 0x02000000);
    s = screendump(q);
    g_assert_cmphex(pixel(&s, 10, 20), ==, 0x102030);
    g_assert_cmphex(pixel(&s, 11, 20), ==, 0x405060);
    g_assert_cmphex(pixel(&s, 14, 20), ==, 0x102030);
    g_assert_cmphex(pixel(&s, 15, 20), ==, 0);
    g_assert_cmphex(pixel(&s, 10, 21), ==, 0x405060);
    screen_free(&s);
    wr(q, YENDI, 21);
    wr(q, YSTARTI, 20);
    wr(q, XSTARTI, 10);
    wr(q, COMMAND, 0x002000ab);
    rd(q, RWAUX1 + GO); /* the first read is thrown away */
    g_assert_cmphex(rd(q, RWAUX1 + GO), ==, 0x01020102);
    g_assert_cmphex(rd(q, RWAUX1 + GO), ==, 0x01000000);
    g_assert_cmphex(rd(q, RWAUX1 + GO), ==, 0x02010201);
    qtest_quit(q);
}

/* Fill in the overlay planes, plane group 2, and go back to the pixel planes. */
static void overlay_fill(QTestState *q, unsigned x0, unsigned y0, unsigned x1,
                         unsigned y1, unsigned colour)
{
    wr(q, AUX2, 0x40000000);
    fill(q, x0, y0, x1, y1, colour);
    wr(q, AUX2, 0x20000000);
}

/* A menu: overlay pixels show over the picture, and 0 shows the picture. */
static void test_overlay_planes(void)
{
    QTestState *q = start("-device sgi-lg1", "");
    Screen s;

    paint(q, 7, 0x112233);
    paint_bank(q, 3, 0x11, 0xaa0001);
    paint_bank(q, 3, 0x12, 0xaa0002);
    paint_bank(q, 3, 0x13, 0xaa0003);
    video(q, true);
    fill(q, 0, 0, 299, 299, 7);
    s = screendump(q);
    g_assert_cmpuint(count_pixels(&s, 0x112233), ==, 300 * 300);
    screen_free(&s);

    overlay_fill(q, 100, 100, 109, 109, 1);
    overlay_fill(q, 110, 100, 119, 109, 2);
    overlay_fill(q, 120, 100, 129, 109, 3);
    s = screendump(q);
    g_assert_cmpuint(count_pixels(&s, 0xaa0001), ==, 100);
    g_assert_cmphex(pixel(&s, 109, 109), ==, 0xaa0001);
    g_assert_cmphex(pixel(&s, 110, 100), ==, 0xaa0002);
    g_assert_cmphex(pixel(&s, 129, 109), ==, 0xaa0003);
    g_assert_cmphex(pixel(&s, 130, 109), ==, 0x112233);
    screen_free(&s);

    /* GetImage in the overlay planes: the first read is thrown away. */
    wr(q, AUX2, 0x40000000);
    wr(q, YENDI, 100);
    wr(q, YSTARTI, 100);
    wr(q, XENDI, 111);
    wr(q, XSTARTI, 108);
    wr(q, COMMAND, 0x002000ab);
    rd(q, RWAUX1 + GO);
    g_assert_cmphex(rd(q, RWAUX1 + GO), ==, 0x01010202);
    wr(q, AUX2, 0x20000000);

    /* The picture can change under the menu. */
    paint(q, 8, 0x445566);
    fill(q, 100, 100, 104, 109, 8);
    overlay_fill(q, 100, 100, 129, 109, 0);
    s = screendump(q);
    g_assert_cmpuint(count_pixels(&s, 0x445566), ==, 50);
    g_assert_cmpuint(count_pixels(&s, 0x112233), ==, 300 * 300 - 50);
    screen_free(&s);
    qtest_quit(q);
}

/* The hardware cursor: a 32 by 32 glyph of two bit planes in the VC1's SRAM. */
static void test_cursor(void)
{
    QTestState *q = start("-device sgi-lg1", "");
    const uint8_t regs[] = { 0x07, 0x00, 0x00, 0xf0, 0x00, 0x59 };
    const uint8_t plane0[] = { 0x80, 0, 0, 1 };
    const uint8_t plane1[] = { 0x40, 0, 0, 1 };
    Screen s;

    paint(q, 5, 0x010101);
    paint_bank(q, 3, 0x21, 0x102030);
    paint_bank(q, 3, 0x22, 0x405060);
    paint_bank(q, 3, 0x23, 0x708090);
    fill(q, 0, 50, 299, 51, 5);
    vc1_put(q, 0, 0x20, regs, sizeof(regs));
    vc1_put(q, 2, 0x700, plane0, sizeof(plane0));
    vc1_put(q, 2, 0x780, plane1, sizeof(plane1));
    video(q, true);
    s = screendump(q);
    g_assert_cmphex(pixel(&s, 99, 50), ==, 0x010101);
    g_assert_cmphex(pixel(&s, 100, 50), ==, 0x102030);
    g_assert_cmphex(pixel(&s, 101, 50), ==, 0x405060);
    g_assert_cmphex(pixel(&s, 102, 50), ==, 0x010101);
    g_assert_cmphex(pixel(&s, 131, 50), ==, 0x708090);
    g_assert_cmphex(pixel(&s, 100, 51), ==, 0x010101);
    screen_free(&s);
    /* The cursor needs both of SYS_CTL's bits 5 and 4. */
    port(q, RWVC1, 6, 0xdc);
    s = screendump(q);
    g_assert_cmphex(pixel(&s, 100, 50), ==, 0x010101);
    screen_free(&s);
    qtest_quit(q);
}

#ifndef _WIN32
/*
 * A steered viewer's pointer is taken to the guest's cursor: the glyph's
 * corner, while the cursor is shown.
 */
static void test_cursor_is_reported(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-lg1-cursor-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "d.sock", NULL);
    g_autofree char *extra = g_strdup_printf(
        "-device display-shm,path=%s,x-test=on", sock);
    QTestState *q = start("-device sgi-lg1", extra);
    const uint8_t regs[] = { 0x07, 0x00, 0x00, 0xf0, 0x00, 0x59 };
    const uint8_t x_right[] = { 0x00, 0xf1 };
    Viewer *v;
    const uint8_t *blk;

    v = v_open(sock, (VOpts) { .credit = 1, .test = true, .steer = true,
                               .features = DSHM_FEAT_INPUT });
    /* The test head is head 0; the board's follows it. */
    g_assert_true(v->head[1].present);
    g_assert_cmpuint(v->head[1].pointer_mode, ==, DSHM_POINTER_STEERED);
    blk = v->state + v->steer_block_off + 32;

    /* SYS_CTL bit 5 clear: the cursor is off, wherever its position is. */
    port(q, RWVC1, 6, 0xdc);
    vc1_put(q, 0, 0x20, regs, sizeof(regs));
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 0);

    video(q, true);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 2);
    g_assert_cmpint((int32_t)le32(blk + 8), ==, 100);
    g_assert_cmpint((int32_t)le32(blk + 12), ==, 50);

    vc1_put(q, 0, 0x22, x_right, sizeof(x_right));
    v_stats(v);
    g_assert_cmpint((int32_t)le32(blk + 8), ==, 101);
    g_assert_cmpint((int32_t)le32(blk + 12), ==, 50);

    /* Clearing the enable tells the viewer there is no cursor. */
    port(q, RWVC1, 6, 0xdc);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 0);
    v_close(v);
    qtest_quit(q);
    unlink(sock);
    rmdir(dir);
}
#endif

/* The X server's stippled rectangle: a row for each LSPATTERN GO store. */
static void test_stippled_fill(void)
{
    QTestState *q = start("-device sgi-lg1", "");
    Screen s;

    paint(q, 1, 0x102030);
    paint(q, 2, 0x405060);
    video(q, true);
    fill(q, 0, 0, WIDTH - 1, HEIGHT - 1, 0);
    wr(q, XSTATE, 0x00ff0201);
    wr(q, XSTARTI, 10);
    wr(q, YSTARTI, 30);
    wr(q, XENDI, 13);
    wr(q, YENDI, 31);
    wr(q, COMMAND + GO, 0);
    wr(q, COMMAND, 0x304009a9);
    wr(q, XENDI + GO, 13);
    wr(q, LSPATTERN + GO, 0xa0000000);
    wr(q, LSPATTERN + GO, 0x50000000);
    s = screendump(q);
    g_assert_cmphex(pixel(&s, 10, 30), ==, 0x102030);
    g_assert_cmphex(pixel(&s, 11, 30), ==, 0x405060);
    g_assert_cmphex(pixel(&s, 11, 31), ==, 0x102030);
    g_assert_cmphex(pixel(&s, 14, 30), ==, 0);
    screen_free(&s);
    qtest_quit(q);
}

/* The X server waits for CONFIGMODE bits 12:8 to fall as the guest runs. */
static void test_fifo_count(void)
{
    QTestState *q = start("-device sgi-lg1", "-icount shift=0");
    unsigned tries = 0;

    wr(q, CONFIGMODE, 0xc018e000);
    g_assert_cmphex(rd(q, CONFIGMODE) >> 8 & 0x1f, ==, 0);
    for (unsigned i = 0; i < 10; i++) {
        fill(q, 0, 0, 0, 0, 1);
    }
    /* Stopped, so the virtual clock has not moved. */
    g_assert_cmphex(rd(q, CONFIGMODE) >> 8 & 0x1f, ==, 10);
    qtest_qmp_assert_success(q, "{'execute': 'cont'}");
    while ((rd(q, CONFIGMODE) >> 8 & 0x1f) && ++tries < 1000) {
        g_usleep(1000);
    }
    g_assert_cmphex(rd(q, CONFIGMODE), ==, 0x4018e000);
    qtest_quit(q);
}

/*
 * A full FIFO holds the board's FIFO interrupt up until the guest runs on
 * and it drains.
 */
static void test_fifo_interrupt(void)
{
    QTestState *q = start("-device sgi-lg1,id=lg1", "-icount shift=0");
    unsigned tries = 0;

    qtest_irq_intercept_out_named(q, "/machine/peripheral/lg1", "sysbus-irq");
    for (unsigned i = 0; i < 30; i++) {
        fill(q, 0, 0, 0, 0, 1);
    }
    g_assert_false(qtest_get_irq(q, 0));
    for (unsigned i = 0; i < 5; i++) {
        fill(q, 0, 0, 0, 0, 1);
    }
    g_assert_true(qtest_get_irq(q, 0));
    qtest_qmp_assert_success(q, "{'execute': 'cont'}");
    while (qtest_get_irq(q, 0) && ++tries < 1000) {
        g_usleep(1000);
    }
    g_assert_false(qtest_get_irq(q, 0));
    qtest_quit(q);
}

#define MC_BASE     UINT64_C(0x1fa00000)
#define INT2_BASE   UINT64_C(0x1fb801c0)
#define RAM_BASE    UINT64_C(0x08000000)

/* The board's two interrupts reach INT2 through the GIO line gates. */
static void test_gio_interrupts(void)
{
    QTestState *q = start("-device sgi-lg1", "-icount shift=0");
    unsigned tries = 0;

    /* Line 0 is the FIFO: local 0 bit 0, a level that status does not show. */
    qtest_irq_intercept_out_named(q, "/machine/int2", "sysbus-irq");
    qtest_writeb(q, INT2_BASE + 0x07, 0x01);
    g_assert_false(qtest_get_irq(q, 0));
    for (unsigned i = 0; i < 35; i++) {
        fill(q, 0, 0, 0, 0, 1);
    }
    g_assert_true(qtest_get_irq(q, 0));
    g_assert_cmphex(qtest_readb(q, INT2_BASE + 0x03) & 1, ==, 0);
    qtest_qmp_assert_success(q, "{'execute': 'cont'}");
    while (qtest_get_irq(q, 0) && ++tries < 1000) {
        g_usleep(1000);
    }
    g_assert_false(qtest_get_irq(q, 0));
    qtest_writeb(q, INT2_BASE + 0x07, 0);
    /* Line 2 is the retrace: local 1 bit 7, a latch that port bit 3 arms. */
    qtest_writeb(q, INT2_BASE + 0x1f, 0x08);
    video(q, true);
    for (tries = 0; !(qtest_readb(q, INT2_BASE + 0x0b) & 0x80); tries++) {
        g_assert_cmpuint(tries, <, 2000);
        g_usleep(1000);
    }
    /* The kernel's acknowledge: clear and set the bit; the frame relatches. */
    qtest_writeb(q, INT2_BASE + 0x1f, 0);
    g_assert_cmphex(qtest_readb(q, INT2_BASE + 0x0b) & 0x80, ==, 0);
    qtest_writeb(q, INT2_BASE + 0x1f, 0x08);
    for (tries = 0; !(qtest_readb(q, INT2_BASE + 0x0b) & 0x80); tries++) {
        g_assert_cmpuint(tries, <, 2000);
        g_usleep(1000);
    }
    qtest_quit(q);
}

/* One graphics DMA line the way the kernel programs it, run to the end. */
static void gdma_run(QTestState *q, unsigned mode, uint32_t mem, uint32_t gio,
                     unsigned bytes)
{
    qtest_writel(q, MC_BASE + MC_DMA_CAUSE_OFFSET, 0);
    qtest_writel(q, MC_BASE + MC_DMA_CTL_OFFSET, 0);
    qtest_writel(q, MC_BASE + MC_DMA_MEMADR_OFFSET, mem);
    qtest_writel(q, MC_BASE + MC_DMA_MODE_OFFSET, mode);
    qtest_writel(q, MC_BASE + MC_DMA_SIZE_OFFSET, 1 << 16 | bytes);
    qtest_writel(q, MC_BASE + MC_DMA_STRIDE_OFFSET, 1 << 16);
    qtest_writel(q, MC_BASE + MC_DMA_GIO_ADRS_OFFSET, gio);
    for (int i = 0; i < 100; i++) {
        uint32_t run = qtest_readl(q, MC_BASE + MC_DMA_RUN_OFFSET);

        if (!(run & MC_DMA_RUN_RUNNING_INPLACE)) {
            break;
        }
        qtest_clock_step(q, 1000000);
    }
}

/* The X server's pixel DMA: the MC's engine feeds the host-data port. */
static void test_pixel_dma(void)
{
    static const uint8_t pixels[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    g_autofree char *prom = g_build_filename(tmpdir, "prom.bin", NULL);
    /* The qtest accelerator alone, so that the clock can be stepped. */
    QTestState *q = qtest_initf("-M indigo -bios %s -S -display none "
                                "-device sgi-lg1", prom);
    uint8_t row[12];
    Screen s;

    qtest_clock_timers(q, true);
    qtest_writel(q, MC_BASE + MC_MEMCFG0_OFFSET, 0x67200000);
    paint(q, 3, 0x102030);
    video(q, true);
    wr(q, RWMASK, 0xff);
    wr(q, XSTARTI, 10);
    wr(q, YSTARTI, 20);
    wr(q, XENDI, 17);
    wr(q, YENDI, 20);
    wr(q, COMMAND, 0x302000a9);
    qtest_memwrite(q, RAM_BASE + 0x2000, pixels, sizeof(pixels));
    /* Host to board: mode 0x50, GIO address 0x870. */
    gdma_run(q, 0x50, RAM_BASE + 0x2000, LG1 + 0x870, 8);
    g_assert_cmphex(qtest_readl(q, MC_BASE + MC_DMA_CAUSE_OFFSET), ==,
                    MC_DMA_CAUSE_COMPLETE_INPLACE);
    s = screendump(q);
    g_assert_cmphex(pixel(&s, 10, 20), ==, 0);
    g_assert_cmphex(pixel(&s, 12, 20), ==, 0x102030);
    screen_free(&s);
    /* GetImage the same pixels back: the run's first word is thrown away. */
    wr(q, COMMAND, 0x002000ab);
    wr(q, XSTARTI, 10);
    gdma_run(q, 0x52, RAM_BASE + 0x4000, LG1 + 0x870, 12);
    qtest_memread(q, RAM_BASE + 0x4000, row, sizeof(row));
    g_assert_cmpmem(row + 4, sizeof(pixels), pixels, sizeof(pixels));
    qtest_quit(q);
}

/* The R3000 Indigo's PIC1 feeds the same port from a descriptor chain. */
static void test_pixel_dma_pic1(void)
{
    static const uint8_t pixels[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    g_autofree char *prom = g_build_filename(tmpdir, "prom-r3000.bin", NULL);
    QTestState *q = qtest_initf("-M indigo -cpu R3000A -m 32M -bios %s -S "
                                "-display none -device sgi-lg1", prom);
    const uint64_t pic1 = 0x1fa00000;
    uint8_t row[12];
    Screen s;

    qtest_clock_timers(q, true);
    paint(q, 3, 0x102030);
    video(q, true);
    wr(q, RWMASK, 0xff);
    wr(q, XSTARTI, 10);
    wr(q, YSTARTI, 20);
    wr(q, XENDI, 17);
    wr(q, YENDI, 20);
    wr(q, COMMAND, 0x302000a9);
    qtest_memwrite(q, 0x2000, pixels, sizeof(pixels));
    /* Host to board: one descriptor, the last, at the host-data port. */
    qtest_writel(q, 0x1000, 0x2000);
    qtest_writel(q, 0x1004, 0x8000 | sizeof(pixels));
    qtest_writel(q, 0x1008, LG1 + 0x870);
    qtest_writel(q, 0x100c, 0);
    qtest_writel(q, 0x1010, 0);
    qtest_writel(q, pic1 + 0xa0000, 0x1000);
    qtest_writel(q, pic1 + 0xa0100, 0);
    g_assert_cmphex(qtest_readl(q, pic1 + 0x8) & 0xc, ==, 0x8);
    s = screendump(q);
    g_assert_cmphex(pixel(&s, 10, 20), ==, 0);
    g_assert_cmphex(pixel(&s, 12, 20), ==, 0x102030);
    screen_free(&s);
    /* GetImage the same pixels back: the run's first word is thrown away. */
    wr(q, COMMAND, 0x002000ab);
    wr(q, XSTARTI, 10);
    qtest_writel(q, 0x1000, 0x4000);
    qtest_writel(q, 0x1004, 0xa000 | sizeof(row));
    qtest_writel(q, pic1 + 0xa0100, 0);
    g_assert_cmphex(qtest_readl(q, pic1 + 0x8) & 0xc, ==, 0x8);
    qtest_memread(q, 0x4000, row, sizeof(row));
    g_assert_cmpmem(row + 4, sizeof(pixels), pixels, sizeof(pixels));
    qtest_quit(q);
}

/* A line at another offset, or of part of a word, is refused and logged. */
static void test_pixel_dma_refusals(void)
{
    g_autofree char *prom = g_build_filename(tmpdir, "prom.bin", NULL);
    g_autofree char *log = g_build_filename(tmpdir, "dma.log", NULL);
    QTestState *q = qtest_initf("-M indigo -bios %s -S -display none "
                                "-d guest_errors -D %s -device sgi-lg1",
                                prom, log);
    g_autofree char *text = NULL;

    qtest_clock_timers(q, true);
    qtest_writel(q, MC_BASE + MC_MEMCFG0_OFFSET, 0x67200000);
    gdma_run(q, 0x50, RAM_BASE + 0x2000, LG1 + 0x874, 8);
    gdma_run(q, 0x50, RAM_BASE + 0x2000, LG1 + 0x870, 6);
    qtest_quit(q);
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    g_assert_nonnull(strstr(text, "graphics DMA of 8 bytes at 0x874 refused"));
    g_assert_nonnull(strstr(text, "graphics DMA of 6 bytes at 0x870 refused"));
    g_unlink(log);
}

static void test_colour_map_variants(void)
{
    QTestState *q = start("-device sgi-lg1", "");
    Screen s;

    /* The pixel mask is written before the palette and gates the index. */
    paint(q, 4, 0x0a0b0c);
    fill(q, 0, 0, 7, 0, 4);
    video(q, true);
    s = screendump(q);
    g_assert_cmphex(pixel(&s, 0, 0), ==, 0x0a0b0c);
    screen_free(&s);
    port(q, RWDAC, 2, 0x00);
    s = screendump(q);
    g_assert_cmphex(pixel(&s, 0, 0), ==, 0);
    screen_free(&s);
    port(q, RWDAC, 2, 0xff);
    /* Reading back goes through the read address. */
    port(q, RWDAC, 3, 4);
    g_assert_cmphex(port_read(q, RWDAC, 1), ==, 0x0a);
    g_assert_cmphex(port_read(q, RWDAC, 1), ==, 0x0b);
    g_assert_cmphex(port_read(q, RWDAC, 1), ==, 0x0c);
    /* A write to another bank is kept and not shown. */
    port(q, RWDAC, 0, 0x82);
    port(q, RWDAC, 6, 0x10);
    port(q, RWDAC, 0, 4);
    port(q, RWDAC, 1, 0xff);
    s = screendump(q);
    g_assert_cmphex(pixel(&s, 0, 0), ==, 0x0a0b0c);
    screen_free(&s);
    /* Selector 6 reads the control register at the address, then steps it. */
    port(q, RWDAC, 0, 0x82);
    g_assert_cmphex(port_read(q, RWDAC, 6), ==, 0x10);
    g_assert_cmphex(port_read(q, RWDAC, 6), ==, 0);
    qtest_quit(q);

    /* From board revision 2 the map is a LUT1 and selector 6 picks the bank. */
    q = start("-device sgi-lg1,board-rev=2", "");
    port(q, RWDAC, 6, 0x42);
    port(q, RWDAC, 0, 4);
    port(q, RWDAC, 1, 0x11);
    port(q, RWDAC, 6, 0x02);
    g_assert_cmphex(port_read(q, RWDAC, 6), ==, 0x02);
    port(q, RWDAC, 3, 4);
    g_assert_cmphex(port_read(q, RWDAC, 1), ==, 0);
    port(q, RWDAC, 6, 0x42);
    port(q, RWDAC, 3, 4);
    g_assert_cmphex(port_read(q, RWDAC, 1), ==, 0x11);
    qtest_quit(q);
}

/* The X server's tables: a display ID picks its pixels' colour-map bank. */
static void test_display_ids(void)
{
    QTestState *q = start("-device sgi-lg1", "");
    const uint8_t frame[] = { 0x20, 0x00 };
    const uint8_t line[] = { 0, 3, 0, 0, 0x0c, 0x84, 0x19, 0x07 };
    const uint8_t modes[] = { 0x03, 0x00, 0, 0, 0, 0, 0, 0, 0x03, 0x04 };
    const uint8_t did_ep[] = { 0x09, 0x00 };
    Screen s;

    paint(q, 5, 0x010101);
    paint_bank(q, 1, 5, 0x020202);
    paint_bank(q, 3, 0x35, 0x030303);
    video(q, true);
    fill(q, 0, 0, 299, 0, 5);
    s = screendump(q);
    g_assert_cmphex(pixel(&s, 150, 0), ==, 0x010101);
    screen_free(&s);
    vc1_put(q, 0, 0x40, did_ep, sizeof(did_ep));
    vc1_put(q, 2, 0x900, frame, sizeof(frame));
    vc1_put(q, 2, 0x2000, line, sizeof(line));
    vc1_put(q, 1, 0, modes, sizeof(modes));
    vc1_put(q, 1, 14, (const uint8_t[]){ 0x03, 0x3d }, 2);
    s = screendump(q);
    g_assert_cmphex(pixel(&s, 99, 0), ==, 0x010101);
    g_assert_cmphex(pixel(&s, 100, 0), ==, 0x020202);
    g_assert_cmphex(pixel(&s, 250, 0), ==, 0x030303);
    screen_free(&s);
    qtest_quit(q);
}

static void test_refusals(void)
{
    g_autofree char *prom = g_build_filename(tmpdir, "prom.bin", NULL);
    const char *vc1[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-bios", prom, "-device",
        "sgi-lg1,vc1-rev=1", "-display", "none", "-S", "-qmp", "stdio", NULL,
    };
    const char *rev[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-bios", prom, "-device",
        "sgi-lg1,board-rev=8", "-display", "none", "-S", "-qmp", "stdio", NULL,
    };
    const char *monitor[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-bios", prom, "-device",
        "sgi-lg1,monitor-type=8", "-display", "none", "-S", "-qmp", "stdio",
        NULL,
    };

    assert_qtest_launch_rejected(vc1, "vc1-rev must be 2 to 7");
    assert_qtest_launch_rejected(rev, "board-rev must be 0 to 7");
    assert_qtest_launch_rejected(monitor, "monitor-type must be 0 to 7");
}

/* Every shipped access is a 32-bit word; another width is refused. */
static void test_narrow_accesses(void)
{
    QTestState *q = start("-device sgi-lg1", "");

    wr(q, ZPATTERN, 0x12345678);
    qtest_writeb(q, LG1 + ZPATTERN, 0xff);
    qtest_writew(q, LG1 + ZPATTERN, 0xffff);
    g_assert_cmphex(rd(q, ZPATTERN), ==, 0x12345678);
    g_assert_cmphex(qtest_readb(q, LG1 + ZPATTERN), !=, 0x12);
    g_assert_cmphex(qtest_readw(q, LG1 + ZPATTERN), !=, 0x1234);
    qtest_quit(q);
}

/* The catalogue's head slots place a board; anything else is refused. */
static void test_slots(void)
{
    g_autofree char *prom = g_build_filename(tmpdir, "prom.bin", NULL);
    QTestState *q = start("-device sgi-lg1,slot=head-1,product=entry", "");
    const char *head2[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-bios", prom,
        "-device", "sgi-lg1,slot=head-2", "-display", "none", "-S",
        "-qmp", "stdio", NULL,
    };
    const char *product[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-bios", prom,
        "-device", "sgi-lg1,product=other", "-display", "none", "-S",
        "-qmp", "stdio", NULL,
    };
    const char *twice[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-bios", prom,
        "-device", "sgi-lg1,slot=head-1", "-device", "sgi-lg1,slot=head-1",
        "-display", "none", "-S", "-qmp", "stdio", NULL,
    };

    /* A board in head-1 alone answers at the second head. */
    qtest_writel(q, LG1_HEAD1 + XSTARTI, 0x12345678);
    g_assert_cmphex(qtest_readl(q, LG1_HEAD1 + XSTART), ==, 0x033c0000);
    qtest_quit(q);

    assert_qtest_launch_rejected(head2, "has no graphics slot head-2");
    assert_qtest_launch_rejected(product,
                                 "does not offer sgi-lg1 product=other");
    assert_qtest_launch_rejected(twice, "already holds");
}

static void migrate_board(bool menu)
{
    g_autofree char *socket = g_build_filename(tmpdir, "lg1.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    QTestState *from = start("-device sgi-lg1", "");
    QTestState *to = start("-device sgi-lg1", "-incoming defer");
    Screen s;

    paint(from, 7, 0x112233);
    video(from, true);
    fill(from, 100, 200, 109, 209, 7);
    paint_bank(from, 3, 0x11, 0xaa0001);
    if (menu) {
        overlay_fill(from, 100, 200, 104, 209, 1);
    }
    /* What the target held goes, whether or not the source had a menu. */
    overlay_fill(to, 500, 500, 509, 509, 1);
    wr(from, CONFIGSEL, 6);
    qtest_qmp_assert_success(to,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");

    s = screendump(to);
    g_assert_cmpuint(count_pixels(&s, 0x112233), ==, menu ? 50 : 100);
    g_assert_cmpuint(count_pixels(&s, 0xaa0001), ==, menu ? 50 : 0);
    g_assert_cmphex(pixel(&s, 109, 200), ==, 0x112233);
    screen_free(&s);
    g_assert_cmphex(rd(to, CONFIGSEL), ==, 6);
    g_assert_cmphex(port_read(to, RWVC1, 6), ==, 0xfc);
    qtest_quit(to);
    qtest_quit(from);
    unlink(socket);
}

static void test_migration(void)
{
    migrate_board(false);
    migrate_board(true);
}

int main(int argc, char **argv)
{
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree uint8_t *image3 = g_malloc0(PROM_SIZE_R3000);
    g_autofree char *prom = NULL;
    g_autofree char *prom3 = NULL;
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmpdir = g_dir_make_tmp("sgi-lg1-XXXXXX", NULL);
    prom = g_build_filename(tmpdir, "prom.bin", NULL);
    g_assert_true(g_file_set_contents(prom, (char *)image, PROM_SIZE, NULL));
    prom3 = g_build_filename(tmpdir, "prom-r3000.bin", NULL);
    g_assert_true(g_file_set_contents(prom3, (char *)image3, PROM_SIZE_R3000,
                                      NULL));
    qtest_add_func("/sgi-lg1/probe-and-windows", test_probe_and_windows);
    qtest_add_func("/sgi-lg1/registers", test_registers);
    qtest_add_func("/sgi-lg1/graphics-reset", test_graphics_reset);
    qtest_add_func("/sgi-lg1/ports", test_ports);
    qtest_add_func("/sgi-lg1/drawing-on-screen", test_drawing_on_screen);
    qtest_add_func("/sgi-lg1/scroll", test_scroll);
    qtest_add_func("/sgi-lg1/xstate", test_xstate);
    qtest_add_func("/sgi-lg1/x-image-commands", test_x_image_commands);
    qtest_add_func("/sgi-lg1/overlay-planes", test_overlay_planes);
    qtest_add_func("/sgi-lg1/cursor", test_cursor);
#ifndef _WIN32
    qtest_add_func("/sgi-lg1/cursor-is-reported", test_cursor_is_reported);
#endif
    qtest_add_func("/sgi-lg1/stippled-fill", test_stippled_fill);
    qtest_add_func("/sgi-lg1/fifo-count", test_fifo_count);
    qtest_add_func("/sgi-lg1/fifo-interrupt", test_fifo_interrupt);
    qtest_add_func("/sgi-lg1/gio-interrupts", test_gio_interrupts);
    qtest_add_func("/sgi-lg1/pixel-dma", test_pixel_dma);
    qtest_add_func("/sgi-lg1/pixel-dma-pic1", test_pixel_dma_pic1);
    qtest_add_func("/sgi-lg1/pixel-dma-refusals", test_pixel_dma_refusals);
    qtest_add_func("/sgi-lg1/glyph-directions", test_glyph_directions);
    qtest_add_func("/sgi-lg1/board-info-probe", test_board_info_probe);
    qtest_add_func("/sgi-lg1/colour-map-variants", test_colour_map_variants);
    qtest_add_func("/sgi-lg1/display-ids", test_display_ids);
    qtest_add_func("/sgi-lg1/refusals", test_refusals);
    qtest_add_func("/sgi-lg1/narrow-accesses", test_narrow_accesses);
    qtest_add_func("/sgi-lg1/slots", test_slots);
    qtest_add_func("/sgi-lg1/migration", test_migration);
    ret = g_test_run();
    unlink(prom);
    unlink(prom3);
    rmdir(tmpdir);
    return ret;
}
