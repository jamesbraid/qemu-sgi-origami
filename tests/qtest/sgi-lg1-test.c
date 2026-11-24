/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The Indigo's Entry board through its GIO graphics window; drawing is checked
 * on the console's screendump, so the colour map and scan-out are covered.
 */
#include "qemu/osdep.h"
#include "libqtest.h"
#include "sgi-launch.h"
#include "sgi-migrate.h"

#define LG1         UINT64_C(0x1f3f0000)
#define LG1_HEAD1   UINT64_C(0x1f3f8000)
#define GR2_PROBE   UINT64_C(0x1f06a07c)
#define PROM_SIZE   524288
#define GO          0x800

#define COMMAND     0x00
#define XSTARTI     0x0c
#define XSTART      0x14
#define XENDF       0x18
#define YSTARTI     0x1c
#define XYMOVE      0x34
#define COLORREDI   0x38
#define COLORRED    0x3c
#define ZPATTERN    0x60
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

    return qtest_initf("-M indigo-r4000 -bios %s -accel tcg -S -display none "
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

    g_assert_cmphex(port_read(q, WCLOCK, 4), ==, 1 | 5 << 3);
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
    port(q, RWVC1, 4, 0x34);
    for (unsigned i = 1; i <= 3; i++) {
        g_assert_cmphex(port_read(q, RWVC1, 2), ==, i);
    }
    qtest_quit(q);

    q = start("-device sgi-lg1,video-board=off", "");
    g_assert_cmphex(port_read(q, WCLOCK, 4), ==, 1 | 0x40);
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

/*
 * A scroll the way the PROM's console does it, pinning the model's current
 * Y direction: y is the display line from the top, XYMOVE is a screen offset
 * that is added to the destination to find the source, and a copy up moves
 * the picture to lower y. The reviewed page puts the origin at the bottom
 * left (YSTARTI = 767 - y), which would mirror every y here; which is right
 * is open (lg1.rst, "Y direction").
 */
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
    qtest_quit(q);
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

static void test_refusals(void)
{
    g_autofree char *prom = g_build_filename(tmpdir, "prom.bin", NULL);
    const char *vc1[] = {
        qtest_qemu_binary(NULL), "-M", "indigo-r4000", "-bios", prom, "-device",
        "sgi-lg1,vc1-rev=1", "-display", "none", "-S", "-qmp", "stdio", NULL,
    };

    assert_qtest_launch_rejected(vc1, "vc1-rev must be 2 to 7");
}

static void test_migration(void)
{
    g_autofree char *socket = g_build_filename(tmpdir, "lg1.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    QTestState *from = start("-device sgi-lg1", "");
    QTestState *to = start("-device sgi-lg1", "-incoming defer");
    Screen s;

    paint(from, 7, 0x112233);
    video(from, true);
    fill(from, 100, 200, 109, 209, 7);
    wr(from, CONFIGSEL, 6);
    qtest_qmp_assert_success(to,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");

    s = screendump(to);
    g_assert_cmpuint(count_pixels(&s, 0x112233), ==, 100);
    g_assert_cmphex(pixel(&s, 100, 200), ==, 0x112233);
    screen_free(&s);
    g_assert_cmphex(rd(to, CONFIGSEL), ==, 6);
    g_assert_cmphex(port_read(to, RWVC1, 6), ==, 0xfc);
    qtest_quit(to);
    qtest_quit(from);
    unlink(socket);
}

int main(int argc, char **argv)
{
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree char *prom = NULL;
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmpdir = g_dir_make_tmp("sgi-lg1-XXXXXX", NULL);
    prom = g_build_filename(tmpdir, "prom.bin", NULL);
    g_assert_true(g_file_set_contents(prom, (char *)image, PROM_SIZE, NULL));
    qtest_add_func("/sgi-lg1/probe-and-windows", test_probe_and_windows);
    qtest_add_func("/sgi-lg1/registers", test_registers);
    qtest_add_func("/sgi-lg1/graphics-reset", test_graphics_reset);
    qtest_add_func("/sgi-lg1/ports", test_ports);
    qtest_add_func("/sgi-lg1/drawing-on-screen", test_drawing_on_screen);
    qtest_add_func("/sgi-lg1/scroll", test_scroll);
    qtest_add_func("/sgi-lg1/colour-map-variants", test_colour_map_variants);
    qtest_add_func("/sgi-lg1/refusals", test_refusals);
    qtest_add_func("/sgi-lg1/migration", test_migration);
    ret = g_test_run();
    unlink(prom);
    rmdir(tmpdir);
    return ret;
}
