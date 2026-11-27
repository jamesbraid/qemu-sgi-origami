/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI KONA qtests for the shared graphics layer the pipe is built on: the
 * board memory and planes (hw/display/sgi/board-memory.c) that hold its
 * pixels, the scanout (hw/display/sgi/scanout.c) that presents them,
 * marks the display lines drawing changed and runs the vertical retrace,
 * and the migration subsections that carry both. The drawing commands
 * themselves are owned by sn0-origin2000-kona-test.c; here they are only
 * the means of changing pixels.
 *
 * The fixture is KONA as a -device at the empty slot IO4, crossbow0's
 * widget 11, with fabric-hub-widget=9 so the board's DMA reaches node 0's
 * memory.
 *
 * What the scanout did is read from its own trace events and from a
 * screendump of the pipe's console, not from the model's inspection
 * properties, so these cases check what the display shows.
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "qobject/qjson.h"
#include "sgi-kona-fence.h"
#include "sgi-migrate.h"
#include "sgi-test.h"

#define SMALL_WINDOW_SIZE UINT64_C(0x1000000)
#define KONA_WIDGET 11
#define KONA_BASE   (SPACE_IO + (uint64_t)KONA_WIDGET * SMALL_WINDOW_SIZE)
#define KONA_REG(offset) (KONA_BASE + (offset))

#define REG_DMA_FIFO_PUSH KONA_REG(0x80007c)
#define REG_TEXTPORT      KONA_REG(0xc10000)
#define REG_COMMAND_DATA  KONA_REG(0xc1000c)
/* The video token 0x1a6's slot store: offset 0xc + 0x20 * 0x1a6. */
#define REG_VIDEO_SLOT    KONA_REG(0xc1000c + 0x20 * 0x1a6)

#define KONA_QOM_PATH "/machine/module0/kona0"

#define MACHINE_ARGS \
    "-M origin2000,nodes=1,x-uncatalogued-graphics=on -smp 1 -m 64M " \
    "-device sgi-kona,id=kona0,slot=io4," \
    "fabric-hub-widget=9"

/* The one-node machine is small enough to migrate quickly as it is. */
#define MIGRATION_ARGS MACHINE_ARGS

/* Repeated as literals: a test that borrowed the model's could not fail. */
#define KONA_FB_WIDTH  1280
#define KONA_FB_HEIGHT 1024
#define KONA_DMA_ADDR_TAG 0x9000u

/* A node 0 guest RAM address the DMA engine reads pixels from. */
#define DMA_SRC UINT64_C(0x9004)

/* Plane ids, in the order the model declares them. */
#define PLANE_FRONT     0
#define PLANE_FRONT_TAG 2

#define TAG_DIRECT      0
#define TAG_COLOR_INDEX 1

static QTestState *qts;

/* A private temporary directory for one case's log and screendumps. */
static char *kona_tmpdir(void)
{
    GError *err = NULL;
    char *dir = g_dir_make_tmp("sn0-kona-scanout-XXXXXX", &err);

    g_assert_no_error(err);
    return dir;
}

static void kona_textport_push(QTestState *s, uint32_t selector,
                               const uint32_t *args, unsigned argc)
{
    qtest_writel(s, REG_TEXTPORT, 1);
    qtest_writel(s, REG_TEXTPORT, selector);
    for (unsigned i = 0; i < argc; i++) {
        qtest_writel(s, REG_TEXTPORT, args[i]);
    }
}

/* Colour-map entry `index` = 8-bit r, g, b, pre-scaled as the PROM sends. */
static void kona_load_colour(QTestState *s, uint32_t index, uint8_t r,
                             uint8_t g, uint8_t b)
{
    kona_textport_push(s, 0x3,
                       (uint32_t[]){ index, r << 2, g << 2, b << 2 }, 4);
}

/* A node 0 guest RAM address the DMA engine writes pixels read back to. */
#define DMA_DST UINT64_C(0xa004)

/* The pipe's console as a PPM, returned whole; the file is removed. */
static uint8_t *kona_screendump(QTestState *s, const char *dir,
                                const char *name)
{
    g_autofree char *path = g_build_filename(dir, name, NULL);
    static const char header[] = "P6\n1280 1024\n255\n";
    gchar *data = NULL;
    gsize len = 0;
    uint8_t *pixels;

    /* The draws run on the engine's worker after their stores return. */
    kona_fence_at(s, KONA_QOM_PATH);
    qtest_qmp_assert_success(s,
        "{'execute': 'screendump', 'arguments': {'filename': %s, "
        "'device': 'kona0'}}", path);
    g_assert_true(g_file_get_contents(path, &data, &len, NULL));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpuint(len, ==, strlen(header) +
                     (gsize)KONA_FB_WIDTH * KONA_FB_HEIGHT * 3);
    g_assert_cmpmem(data, strlen(header), header, strlen(header));
    pixels = g_memdup2(data + strlen(header), len - strlen(header));
    g_free(data);
    return pixels;
}

/* 0x00RRGGBB at display column x, display line `line` (0 is the top). */
static uint32_t ppm_pixel(const uint8_t *pixels, unsigned x, unsigned line)
{
    const uint8_t *p = pixels + ((size_t)line * KONA_FB_WIDTH + x) * 3;

    return (p[0] << 16) | (p[1] << 8) | p[2];
}

/* The display line a textport wire y lands on: the wire counts upward. */
static unsigned wire_line(unsigned y)
{
    return KONA_FB_HEIGHT - 1 - y;
}

static char *kona_log_read(const char *log)
{
    char *found = NULL;

    g_assert_true(g_file_get_contents(log, &found, NULL, NULL));
    g_assert_cmpint(g_unlink(log), ==, 0);
    return found;
}

static unsigned count_occurrences(const char *haystack, const char *needle)
{
    unsigned n = 0;

    for (const char *p = strstr(haystack, needle); p;
         p = strstr(p + 1, needle)) {
        n++;
    }
    return n;
}

/*
 * The scanout presents 1280x1024 with its retrace at 60 Hz, the model's
 * own choice (SGI_KONA_FIELD_HZ; no timing table for the pipe is held).
 * The mode is traced once at realize. From reset at virtual time 0,
 * retrace n falls at n / 60 s: 30 retraces by 510 ms and 60 by 1010 ms,
 * each bound 10 ms clear of a retrace. A 50 Hz or 72 Hz period, or none,
 * gives other counts. The sgi-vsync output pulses on each of them, with
 * nothing looking at the picture.
 */
static void test_mode_and_retrace_period(void)
{
    g_autofree char *dir = kona_tmpdir();
    g_autofree char *log = g_build_filename(dir, "trace.log", NULL);
    g_autofree char *found = NULL;
    QTestState *s;

    s = qtest_initf("%s -trace enable=sgi_scanout_mode "
                    "-trace enable=sgi_scanout_retrace -D %s",
                    MACHINE_ARGS, log);
    qtest_irq_intercept_out_named(s, KONA_QOM_PATH, "sgi-vsync");
    qtest_clock_step(s, 510 * 1000 * 1000);
    g_assert_cmpuint(qtest_get_irq_raise_count(s, 0), ==, 30);
    qtest_quit(s);
    found = kona_log_read(log);
    g_assert_nonnull(strstr(found, "sgi_scanout_mode 1280x1024 frame 1 "
                                   "clocks at 60 Hz"));
    g_assert_cmpuint(count_occurrences(found, "sgi_scanout_retrace "), ==,
                     30);
    g_assert_nonnull(strstr(found, "sgi_scanout_retrace frame 30 "));
    g_free(found);

    s = qtest_initf("%s -trace enable=sgi_scanout_retrace -D %s",
                    MACHINE_ARGS, log);
    qtest_clock_step(s, 1010 * 1000 * 1000);
    qtest_quit(s);
    found = kona_log_read(log);
    g_assert_cmpuint(count_occurrences(found, "sgi_scanout_retrace "), ==,
                     60);
    g_assert_null(strstr(found, "sgi_scanout_retrace frame 61 "));
    g_rmdir(dir);
}

/*
 * A tap on the pipe is handed each retrace's picture, 10 bits wide: the
 * engine's 10-bit scan-out, which today widens its 8-bit picture.
 */
static uint64_t kona_wide_frames(QTestState *s)
{
    QDict *rsp = qtest_qmp(s, "{'execute': 'qom-get', 'arguments': "
                           "{'path': %s, 'property': 'x-test-wide-frames'}}",
                           KONA_QOM_PATH);
    uint64_t n = qdict_get_uint(rsp, "return");

    qobject_unref(rsp);
    return n;
}

static uint64_t kona_tap_frames(QTestState *s)
{
    QDict *rsp = qtest_qmp(s, "{'execute': 'qom-get', 'arguments': "
                           "{'path': %s, 'property': 'x-test-tap-frames'}}",
                           KONA_QOM_PATH);
    uint64_t n = qdict_get_uint(rsp, "return");

    qobject_unref(rsp);
    return n;
}

static void test_wide_tap(void)
{
    QTestState *s = qtest_init(MACHINE_ARGS);
    uint64_t v[3], wide;
    const char *props[3] = { "x-test-tap-frames", "x-test-tap-hash",
                             "x-test-tap-hash10" };

    qtest_qmp_assert_success(s,
        "{'execute': 'qom-set', 'arguments': {'path': %s, "
        "'property': 'x-test-tap', 'value': true}}", KONA_QOM_PATH);
    qtest_clock_step(s, 51 * 1000 * 1000);
    /* The last frame goes out when its compose on a pool thread lands. */
    for (int i = 0; i < 3000 && kona_tap_frames(s) < 3; i++) {
        g_usleep(10000);
    }
    for (int i = 0; i < 3; i++) {
        QDict *rsp = qtest_qmp(s, "{'execute': 'qom-get', 'arguments': "
                               "{'path': %s, 'property': %s}}",
                               KONA_QOM_PATH, props[i]);

        v[i] = qdict_get_uint(rsp, "return");
        qobject_unref(rsp);
    }
    g_assert_cmpuint(v[0], ==, 3);
    g_assert_cmpuint(v[1], !=, 0);
    g_assert_cmpuint(v[2], !=, 0);
    /* The wide frame is composed once for the pipe's drawing, not per frame. */
    wide = kona_wide_frames(s);
    g_assert_cmpuint(wide, >=, 1);
    qtest_clock_step(s, 100 * 1000 * 1000);
    g_assert_cmpuint(kona_wide_frames(s), ==, wide);
    qtest_quit(s);
}

static uint64_t kona_cpu_frames(QTestState *s)
{
    QDict *rsp = qtest_qmp(s, "{'execute': 'qom-get', 'arguments': "
                           "{'path': %s, 'property': 'x-test-cpu-frames'}}",
                           KONA_QOM_PATH);
    uint64_t n = qdict_get_uint(rsp, "return");

    qobject_unref(rsp);
    return n;
}

static uint64_t kona_composed_rows(QTestState *s)
{
    QDict *rsp = qtest_qmp(s, "{'execute': 'qom-get', 'arguments': "
                           "{'path': %s, 'property': 'x-test-composed-rows'}}",
                           KONA_QOM_PATH);
    uint64_t n = qdict_get_uint(rsp, "return");

    qobject_unref(rsp);
    return n;
}

/*
 * The scan-out takes the engine's picture when the engine says rows of it
 * changed: a store to a register the picture does not depend on composes
 * nothing, and a textport point composes the one row it drew in, once.
 */
static void test_scanout_composes_the_marked_rows(void)
{
    uint64_t rows, frames;

    qtest_system_reset(qts);
    qtest_qmp_assert_success(qts,
        "{'execute': 'qom-set', 'arguments': {'path': %s, "
        "'property': 'x-test-tap', 'value': true}}", KONA_QOM_PATH);
    qtest_clock_step(qts, 100 * 1000 * 1000);
    rows = kona_composed_rows(qts);
    frames = kona_cpu_frames(qts);
    g_assert_cmpuint(rows, >=, KONA_FB_HEIGHT);
    g_assert_cmpuint(frames, >=, 1);

    qtest_writel(qts, KONA_REG(0x5c), 0x3e2210);
    qtest_clock_step(qts, 100 * 1000 * 1000);
    g_assert_cmpuint(kona_composed_rows(qts), ==, rows);
    g_assert_cmpuint(kona_cpu_frames(qts), ==, frames);

    kona_textport_push(qts, 0x6, (uint32_t[]){ 700, 700 }, 2);
    qtest_clock_step(qts, 100 * 1000 * 1000);
    g_assert_cmpuint(kona_composed_rows(qts), ==, rows + 1);
    g_assert_cmpuint(kona_cpu_frames(qts), ==, frames + 1);
    qtest_clock_step(qts, 100 * 1000 * 1000);
    g_assert_cmpuint(kona_composed_rows(qts), ==, rows + 1);
}

/*
 * Reset clears the framebuffer and the console shows it cleared: a pixel
 * drawn and presented before the reset is black in the screendump after.
 */
static void test_reset_repaints(void)
{
    g_autofree char *dir = kona_tmpdir();
    g_autofree uint8_t *before = NULL;
    g_autofree uint8_t *after = NULL;

    qtest_system_reset(qts);
    kona_load_colour(qts, 2, 0x12, 0x34, 0x56);
    kona_textport_push(qts, 0x2, (uint32_t[]){ 2 }, 1);
    kona_textport_push(qts, 0x6, (uint32_t[]){ 700, 700 }, 2);
    before = kona_screendump(qts, dir, "before.ppm");
    g_assert_cmphex(ppm_pixel(before, 700, wire_line(700)), ==, 0x123456);
    qtest_system_reset(qts);
    after = kona_screendump(qts, dir, "after.ppm");
    g_assert_cmphex(ppm_pixel(after, 700, wire_line(700)), ==, 0);
    g_rmdir(dir);
}

/*
 * Video command 0x3c, TempBlankAllChannels, as the IRIX 6.5.30 X server's
 * screen saver sends it (its screen blank in the KONA X driver module): the
 * command number at the video token's slot, one data word, 1 to blank and 0 to
 * unblank, then the checksum, the number plus the data word.
 */
static void kona_temp_blank(QTestState *s, uint32_t blank)
{
    qtest_writel(s, REG_VIDEO_SLOT, 0x3c);
    qtest_writel(s, REG_COMMAND_DATA, blank);
    qtest_writel(s, REG_COMMAND_DATA, 0x3c + blank);
}

/*
 * A display blanked at the migration point stays blank on the destination
 * and unblanks there: the blank is device state, not the console's.
 */
static void test_migration_carries_temp_blank(void)
{
    g_autofree char *dir = kona_tmpdir();
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate.sock", dir);
    g_autofree char *dest_args = NULL;
    g_autofree uint8_t *blanked = NULL;
    g_autofree uint8_t *shown = NULL;
    QTestState *from, *to;

    from = qtest_init(MIGRATION_ARGS);
    kona_load_colour(from, 6, 0x10, 0x20, 0x30);
    kona_textport_push(from, 0x2, (uint32_t[]){ 6 }, 1);
    kona_textport_push(from, 0x6, (uint32_t[]){ 200, 300 }, 2);
    kona_temp_blank(from, 1);

    dest_args = g_strdup_printf("%s -incoming %s", MIGRATION_ARGS, uri);
    to = qtest_init(dest_args);
    sgi_migrate_stopped(from, uri);

    blanked = kona_screendump(to, dir, "blanked.ppm");
    g_assert_cmphex(ppm_pixel(blanked, 200, wire_line(300)), ==, 0);
    kona_temp_blank(to, 0);
    shown = kona_screendump(to, dir, "shown.ppm");
    g_assert_cmphex(ppm_pixel(shown, 200, wire_line(300)), ==, 0x102030);

    qtest_quit(to);
    qtest_quit(from);
    g_rmdir(dir);
}

/*
 * A stream from a display that is not blanked carries no blank subsection,
 * and loading it into a machine whose display is blanked shows the frame:
 * the loaded state, not the destination's own, decides the blank.
 */
static void test_migration_without_blank_unblanks(void)
{
    g_autofree char *dir = kona_tmpdir();
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate.sock", dir);
    g_autofree char *dest_args = NULL;
    g_autofree uint8_t *shown = NULL;
    QTestState *from, *to;

    from = qtest_init(MIGRATION_ARGS);
    kona_load_colour(from, 6, 0x10, 0x20, 0x30);
    kona_textport_push(from, 0x2, (uint32_t[]){ 6 }, 1);
    kona_textport_push(from, 0x6, (uint32_t[]){ 200, 300 }, 2);

    dest_args = g_strdup_printf("%s -incoming %s", MIGRATION_ARGS, uri);
    to = qtest_init(dest_args);
    kona_temp_blank(to, 1);
    sgi_migrate_stopped(from, uri);

    shown = kona_screendump(to, dir, "shown.ppm");
    g_assert_cmphex(ppm_pixel(shown, 200, wire_line(300)), ==, 0x102030);

    qtest_quit(to);
    qtest_quit(from);
    g_rmdir(dir);
}

/*
 * A deskside pipe configured as a real two-GE InfiniteReality2: its DG5-2
 * display generator, 030-1055-001, has two channels.
 */
#define DG5_2_ARGS \
    "-M origin2000,nodes=1,x-uncatalogued-graphics=on -smp 1 -m 64M " \
    "-device '{\"driver\":\"sgi-kona\",\"id\":\"kona0\"," \
    "\"slot\":\"io4\",\"fabric-hub-widget\":9," \
    "\"other-identity-parts\":[],\"product\":\"ir2\"," \
    "\"display\":\"dg5-2\"}'"

#define DG5_2_GVO_ARGS \
    "-M origin2000,nodes=1,x-uncatalogued-graphics=on -smp 1 -m 64M " \
    "-device '{\"driver\":\"sgi-kona\",\"id\":\"kona0\"," \
    "\"slot\":\"io4\",\"fabric-hub-widget\":9," \
    "\"other-identity-parts\":[],\"product\":\"ir2\"," \
    "\"display\":\"dg5-2-gvo\"}'"

int main(int argc, char **argv)
{
    int ret;

    g_test_init(&argc, &argv, NULL);
    qts = qtest_init(MACHINE_ARGS);

    qtest_add_func("sn0/origin2000/kona-scanout/wide-tap", test_wide_tap);
    qtest_add_func("sn0/origin2000/kona-scanout/mode-and-retrace-period",
                   test_mode_and_retrace_period);
    qtest_add_func("sn0/origin2000/kona-scanout/composes-the-marked-rows",
                   test_scanout_composes_the_marked_rows);
    qtest_add_func("sn0/origin2000/kona-scanout/reset-repaints",
                   test_reset_repaints);
    qtest_add_func("sn0/origin2000/kona-scanout/migration-carries-temp-blank",
                   test_migration_carries_temp_blank);
    qtest_add_func("sn0/origin2000/kona-scanout/"
                   "migration-without-blank-unblanks",
                   test_migration_without_blank_unblanks);


    ret = g_test_run();
    qtest_quit(qts);
    return ret;
}
