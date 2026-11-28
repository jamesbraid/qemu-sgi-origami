/* SPDX-License-Identifier: BSD-3-Clause */
/* Overlay windows on the KONA head, read from screendumps. */
/* Test provider frame, 16x8: pixel (x, y) is red colour, green y, blue x. */
#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "sgi-kona-fence.h"
#include "sgi-test.h"

#define KONA_BASE   (SPACE_IO + UINT64_C(11) * 0x1000000)
#define REG_TEXTPORT (KONA_BASE + 0xc10000)
#define KONA_PATH "/machine/module0/kona0"
#define MACHINE_ARGS \
    "-M origin2000,nodes=1,x-uncatalogued-graphics=on -smp 1 -m 64M " \
    "-device sgi-kona,id=kona0,slot=io4,fabric-hub-widget=9"

#define WIDTH 1280
#define HEIGHT 1024
#define FW 16
#define FH 8

/* Graphics pixels the test draws, at wire y (the wire counts upward). */
static const struct { unsigned x, y; uint32_t rgb; } drawn[] = {
    { 104, 1000, 0x123456 },    /* display line 23 */
    { 700, 600, 0xabcdef },
};

static QTestState *qts;

static void push(uint32_t selector, const uint32_t *args, unsigned argc)
{
    qtest_writel(qts, REG_TEXTPORT, 1);
    qtest_writel(qts, REG_TEXTPORT, selector);
    for (unsigned i = 0; i < argc; i++) {
        qtest_writel(qts, REG_TEXTPORT, args[i]);
    }
}

static void draw(unsigned index, unsigned x, unsigned wire_y, uint32_t rgb)
{
    push(0x3, (uint32_t[]){ index, (rgb >> 16 & 0xff) << 2,
                            (rgb >> 8 & 0xff) << 2, (rgb & 0xff) << 2 }, 4);
    push(0x2, (uint32_t[]){ index }, 1);
    push(0x6, (uint32_t[]){ x, wire_y }, 2);
}

static void set(const char *property, uint32_t value)
{
    qtest_qmp_assert_success(qts,
        "{'execute': 'qom-set', 'arguments': {'path': %s, "
        "'property': %s, 'value': %u}}", KONA_PATH, property, value);
}

static void provider(bool on)
{
    qtest_qmp_assert_success(qts,
        "{'execute': 'qom-set', 'arguments': {'path': %s, "
        "'property': 'x-test-overlay', 'value': %i}}", KONA_PATH, on);
}

static void window(bool enable, uint32_t left, uint32_t top, uint32_t w,
                   uint32_t h)
{
    set("x-test-overlay-left", left);
    set("x-test-overlay-right", left + w);
    set("x-test-overlay-top", top);
    set("x-test-overlay-bottom", top + h);
    set("x-test-overlay-enable", enable);
}

/* The console as 0x00RRGGBB words, from a PPM. */
static uint32_t *screendump(const char *dir)
{
    g_autofree char *path = g_build_filename(dir, "dump.ppm", NULL);
    static const char header[] = "P6\n1280 1024\n255\n";
    g_autofree gchar *data = NULL;
    uint32_t *pixels = g_new(uint32_t, WIDTH * HEIGHT);
    gsize len = 0;

    /* The draws run on the engine's worker after their stores return. */
    kona_fence(qts);
    qtest_qmp_assert_success(qts,
        "{'execute': 'screendump', 'arguments': {'filename': %s, "
        "'device': 'kona0'}}", path);
    g_assert_true(g_file_get_contents(path, &data, &len, NULL));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpuint(len, ==, strlen(header) + (gsize)WIDTH * HEIGHT * 3);
    for (size_t i = 0; i < (size_t)WIDTH * HEIGHT; i++) {
        const uint8_t *p = (uint8_t *)data + strlen(header) + i * 3;

        pixels[i] = p[0] << 16 | p[1] << 8 | p[2];
    }
    return pixels;
}

/* The picture the test drew, and the window over it if enable is set. */
static uint32_t *expected(bool enable, unsigned left, unsigned top,
                          unsigned colour)
{
    uint32_t *e = g_new0(uint32_t, WIDTH * HEIGHT);

    for (unsigned i = 0; i < ARRAY_SIZE(drawn); i++) {
        e[(HEIGHT - 1 - drawn[i].y) * WIDTH + drawn[i].x] = drawn[i].rgb;
    }
    for (unsigned y = 0; enable && y < FH; y++) {
        for (unsigned x = 0; x < FW; x++) {
            e[(top + y) * WIDTH + left + x] = colour << 16 | y << 8 | x;
        }
    }
    return e;
}

static void check(const char *dir, bool enable, unsigned left, unsigned top,
                  unsigned colour)
{
    g_autofree uint32_t *got = screendump(dir);
    g_autofree uint32_t *want = expected(enable, left, top, colour);

    for (size_t i = 0; i < (size_t)WIDTH * HEIGHT; i++) {
        if (got[i] != want[i]) {
            g_test_message("pixel (%zu, %zu): got %06x want %06x",
                           i % WIDTH, i / WIDTH, got[i], want[i]);
            g_assert_cmphex(got[i], ==, want[i]);
        }
    }
}

/* Each picture is what the test drew with the window's frame over it. */
static void test_overlay(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-scanout-overlay-XXXXXX", NULL);

    qts = qtest_init(MACHINE_ARGS);
    for (unsigned i = 0; i < ARRAY_SIZE(drawn); i++) {
        draw(2 + i, drawn[i].x, drawn[i].y, drawn[i].rgb);
    }
    check(dir, false, 0, 0, 0);

    provider(true);
    window(false, 100, 20, FW, FH);
    check(dir, false, 0, 0, 0);

    /* Over the first drawn pixel, which the window hides. */
    window(true, 100, 20, FW, FH);
    check(dir, true, 100, 20, 0);

    window(true, 300, 400, FW, FH);
    check(dir, true, 300, 400, 0);

    set("x-test-overlay-colour", 0x7f);
    check(dir, true, 300, 400, 0x7f);

    window(false, 300, 400, FW, FH);
    check(dir, false, 0, 0, 0);

    window(true, 300, 400, FW, FH);
    provider(false);
    check(dir, false, 0, 0, 0);

    qtest_quit(qts);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("sgi-scanout-overlay/screendump", test_overlay);
    return g_test_run();
}
