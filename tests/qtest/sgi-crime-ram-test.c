/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/* A tiled CRIME clear stores whole rows: same bytes, exactly the dirty pages */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "memtx.h"
#include "qobject/qdict.h"
#include "sgi-migrate.h"
#include "sgi-crime-engine.h"

#define BASE 0x14000000ULL
#define RENDERER 0x15000000ULL
#define TLB (RENDERER + 0x1000)
#define TRANSFER (RENDERER + 0x3000)
#define RAM_SIZE (64U << 20)
#define TILE_ROW 512
#define PAGE 4096
#define SEED 0x6c
#define FILL 0xb7

static QTestState *start(void)
{
    QTestState *s = qtest_init("-M none -cpu R10000 -S "
        "-object memory-backend-ram,id=fit,size=64M "
        "-device sgi-crime,id=crime,ram=/objects/fit/fit[0],"
        "crime-profile=legacy-software,functional-memory-transfer=on "
        "-device sgi-ram-fixture,id=f,ram=/objects/fit/fit[0]");

    qtest_sysbus_mmio_map(s, "/machine/peripheral/crime", 0, BASE);
    return s;
}

static char *probe(QTestState *s, const char *line)
{
    g_autoptr(QDict) reply = NULL;

    qtest_qmp_assert_success(s,
        "{'execute':'qom-set','arguments':{'path':'/machine/peripheral/f',"
        "'property':'request','value':%s}}", line);
    reply = qtest_qmp(s,
        "{'execute':'qom-get','arguments':{'path':'/machine/peripheral/f',"
        "'property':'result'}}");
    return g_strdup(qdict_get_str(reply, "return"));
}

/* Which of `count` pages from page `first` were marked; the query clears. */
static char *dirty(QTestState *s, unsigned first, unsigned count)
{
    g_autofree char *line = g_strdup_printf("dirty %u %u", first, count);

    return probe(s, line);
}

/* Start a clear of columns x0..x1, rows y0..y1 of the tiles `tlb` maps. */
static void start_clear_tlb(QTestState *s, uint64_t tlb, unsigned x0,
                            unsigned x1, unsigned y0, unsigned y1,
                            uint8_t fill)
{
    qtest_writeq(s, TLB, tlb);
    qtest_writel(s, TRANSFER, 0);
    qtest_writel(s, TRANSFER + 8, UINT32_MAX);
    qtest_writel(s, TRANSFER + 0x18, fill * 0x01010101U);
    qtest_writel(s, TRANSFER + 0x40, 1);
    qtest_writel(s, TRANSFER + 0x48, 1);
    qtest_writel(s, TRANSFER + 0x30, x0 << 16 | y0);
    qtest_writel(s, TRANSFER + 0x838, x1 << 16 | y1);
}

/* Start a clear of columns x0..x1, rows y0..y1 of the tile at bus `tile`. */
static void start_clear(QTestState *s, uint32_t tile, unsigned x0,
                        unsigned x1, unsigned y0, unsigned y1, uint8_t fill)
{
    start_clear_tlb(s, 0x8000000000000000ULL | (uint64_t)(tile >> 16) << 48,
                    x0, x1, y0, y1, fill);
}

/* Seed the tile with SEED, then clear a rectangle of it to FILL. */
static void clear_rows(QTestState *s, uint32_t tile, unsigned x0, unsigned x1,
                       unsigned y0, unsigned y1)
{
    g_autofree char *seed = g_malloc(PAGE);

    memset(seed, SEED, PAGE);
    for (uint64_t at = tile; at < tile + 65536; at += PAGE) {
        qtest_memwrite(s, at, seed, PAGE);
    }
    g_free(probe(s, "log on"));
    g_free(probe(s, "clean"));
    start_clear(s, tile, x0, x1, y0, y1, FILL);
}

/* Every byte of the tile is FILL inside the rectangle and SEED outside. */
static void check_bytes(QTestState *s, uint32_t tile, unsigned x0,
                        unsigned x1, unsigned y0, unsigned y1)
{
    g_autofree uint8_t *bytes = g_malloc(65536);

    qtest_memread(s, tile, bytes, 65536);
    for (unsigned y = 0; y < 128; y++) {
        for (unsigned x = 0; x < TILE_ROW; x++) {
            bool inside = x >= x0 && x <= x1 && y >= y0 && y <= y1;

            g_assert_cmphex(bytes[y * TILE_ROW + x], ==, inside ? FILL : SEED);
        }
    }
}

static void test_full_rows_ending_on_a_page_end(void)
{
    QTestState *s = start();

    /* Rows 6 and 7 of the tile at 0x30000 end where page 0x30 ends. */
    clear_rows(s, 0x30000, 0, 511, 6, 7);
    g_assert_cmpstr(dirty(s, 0x2f, 4), ==, "0100");
    check_bytes(s, 0x30000, 0, 511, 6, 7);
    qtest_quit(s);
}

static void test_full_rows_crossing_a_page(void)
{
    QTestState *s = start();

    /* Rows 7 and 8 run on from page 0x30 into page 0x31. */
    clear_rows(s, 0x30000, 0, 511, 7, 8);
    g_assert_cmpstr(dirty(s, 0x2f, 4), ==, "0110");
    check_bytes(s, 0x30000, 0, 511, 7, 8);
    qtest_quit(s);
}

static void test_narrow_rows_mark_their_own_page(void)
{
    QTestState *s = start();

    /* Sixteen bytes a row, rows 8 and 9: page 0x31 alone. */
    clear_rows(s, 0x30000, 7, 22, 8, 9);
    g_assert_cmpstr(dirty(s, 0x2f, 4), ==, "0010");
    check_bytes(s, 0x30000, 7, 22, 8, 9);
    qtest_quit(s);
}

static void test_pixels_of_two_pages_at_one_offset_are_not_aliases(void)
{
    QTestState *s = start();

    /* Rows 7 and 15 put a pixel in pages 0x30 and 0x31 at one offset. */
    clear_rows(s, 0x30000, 7, 22, 7, 15);
    g_assert_cmpstr(dirty(s, 0x2f, 4), ==, "0110");
    check_bytes(s, 0x30000, 7, 22, 7, 15);
    qtest_quit(s);
}

static void test_pages_between_two_far_tiles_stay_clean(void)
{
    QTestState *s = start();
    uint64_t tlb = (0x8000ULL | 3) << 48 | (0x8000ULL | 0x10) << 32;

    g_free(probe(s, "log on"));
    g_free(probe(s, "clean"));
    /* Row 7 ends tile 3 at page 0x30 and starts tile 0x10 at page 0x100. */
    start_clear_tlb(s, tlb, 500, 523, 7, 7, FILL);
    g_assert_cmpstr(dirty(s, 0x30, 1), ==, "1");
    g_assert_cmpstr(dirty(s, 0x50, 1), ==, "0");
    g_assert_cmpstr(dirty(s, 0x100, 1), ==, "1");
    qtest_quit(s);
}

static void test_a_run_may_end_at_the_end_of_ram(void)
{
    QTestState *s = start();
    uint32_t tile = RAM_SIZE - 65536;

    /* The last two rows of the last tile end on the last byte of RAM. */
    clear_rows(s, tile, 0, 511, 126, 127);
    g_assert_cmpstr(dirty(s, RAM_SIZE / PAGE - 2, 2), ==, "01");
    check_bytes(s, tile, 0, 511, 126, 127);
    qtest_quit(s);
}

static void expect(QTestState *s, const char *want, const char *line)
{
    g_autofree char *got = probe(s, line);

    g_assert_cmpstr(got, ==, want);
}

/* Swapping two banks between commands moves where a bus page lands. */
static void test_a_bank_remap_between_commands_is_seen(void)
{
    QTestState *s = qtest_init("-M none -cpu R10000 -S "
        "-object memory-backend-ram,id=fit,size=256M "
        "-device sgi-crime,id=crime,ram=/objects/fit/fit[0],"
        "crime-profile=legacy-software,functional-memory-transfer=on,"
        "eight-128m-banks=on "
        "-device sgi-ram-fixture,id=f,ram=/objects/fit/fit[0]");
    g_autofree char *other = g_strdup_printf("read %u 8",
                                             (128U << 20) + 0x30000);

    qtest_sysbus_mmio_map(s, "/machine/peripheral/crime", 0, BASE);
    qtest_writeq(s, BASE + 0x208, 0x100);
    qtest_writeq(s, BASE + 0x210, 0x104);
    start_clear(s, 0x30000, 0, 7, 0, 0, 0xb7);
    expect(s, "1 b7b7b7b7b7b7b7b7", "read 196608 8");
    qtest_writeq(s, BASE + 0x208, 0x104);
    qtest_writeq(s, BASE + 0x210, 0x100);
    start_clear(s, 0x30000, 0, 7, 0, 0, 0x5a);
    expect(s, "1 5a5a5a5a5a5a5a5a", other);
    expect(s, "1 b7b7b7b7b7b7b7b7", "read 196608 8");
    qtest_quit(s);
}

/* -m perf: whole-tile clears, to count the instructions a clear costs. */
static void test_tiled_clear_cost(void)
{
    QTestState *s = qtest_init("-M none -cpu R10000 -S "
        "-object memory-backend-ram,id=fit,size=64M "
        "-device sgi-crime,id=crime,ram=/objects/fit/fit[0],"
        "crime-profile=legacy-software,functional-memory-transfer=on");

    qtest_sysbus_mmio_map(s, "/machine/peripheral/crime", 0, BASE);
    for (unsigned i = 0; i < 300; i++) {
        start_clear(s, 0x30000, 0, 511, 0, 127, i);
    }
    qtest_quit(s);
}

static uint64_t stream_fnv(uint64_t hash, const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        hash = (hash ^ data[i]) * 0x100000001b3ULL;
    }
    return hash;
}

/* Tiled bank `bank`: `count` tiles from the 64 KiB page `first`. */
static void stream_map(QTestState *s, unsigned bank, unsigned first,
                       unsigned count)
{
    for (unsigned i = 0; i < count; i += 4) {
        uint64_t word = 0;

        for (unsigned k = 0; k < 4; k++) {
            word = word << 16 | (0x8000 | (first + i + k));
        }
        qtest_writeq(s, TLB + bank * 0x200 + (i / 4) * 8, word);
    }
}

/*
 * -m perf: replay the CRIME_STREAM file (sgi-crime-stream.py), print a digest.
 * CRIME_FRAMES caps the frames drawn; 0 does the setup alone.
 */
/* CPU milliseconds the QEMU process and all its threads have used so far. */
static double process_cpu_ms(QTestState *s)
{
    g_autofree char *path = g_strdup_printf("/proc/%d/stat", qtest_pid(s));
    g_autofree char *text = NULL;
    unsigned long user, system;

    g_assert(g_file_get_contents(path, &text, NULL, NULL));
    /* The command name may hold spaces; the numbers follow the last ')'. */
    g_assert_cmpint(sscanf(strrchr(text, ')') + 1,
                           " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u "
                           "%lu %lu", &user, &system), ==, 2);
    return (user + system) * 1000.0 / sysconf(_SC_CLK_TCK);
}

/* An engine drawing behind the writes must finish before RAM is rewritten. */
static void wait_renderer_idle(QTestState *s)
{
    int64_t until = g_get_monotonic_time() + 60 * G_USEC_PER_SEC;

    while (qtest_readl(s, RENDERER + 0x4000) != 0x1e000000) {
        g_assert_cmpint(g_get_monotonic_time(), <, until);
        g_usleep(100);
    }
}

static uint64_t engine_count(QTestState *s, const char *property)
{
    g_autoptr(QDict) reply = qtest_qmp(s,
        "{'execute':'qom-get','arguments':{'path':'/machine/peripheral/crime',"
        "'property':%s}}", property);

    return qdict_get_int(reply, "return");
}

static uint32_t gl_coord(unsigned pixels)
{
    return 0x48000000 | pixels * 64;
}

static QTestState *engine_start(const char *engine, unsigned mb,
                                const char *props, const char *extra)
{
    QTestState *s = qtest_initf("-M none -cpu R10000 -S "
        "-object memory-backend-ram,id=fit,size=%uM "
        "-device sgi-crime,id=crime,ram=/objects/fit/fit[0],"
        "crime-profile=legacy-software,functional-memory-transfer=on,"
        "x-engine=%s%s "
        "-device sgi-ram-fixture,id=f,ram=/objects/fit/fit[0],migrate-ram=on %s",
        mb, engine, props, extra);

    qtest_sysbus_mmio_map(s, "/machine/peripheral/crime", 0, BASE);
    return s;
}

static QTestState *iris_start(unsigned mb, const char *props,
                              const char *extra)
{
    return engine_start("iris", mb, props, extra);
}

/* Aim the renderer at the tile at bus 0x01000000: shaded, blended triangles. */
static void iris_setup_mode(QTestState *s, uint32_t draw, uint32_t buffer)
{
    qtest_writeq(s, TLB, (0x8000ULL | 0x100) << 48);
    qtest_writel(s, RENDERER + 0x2008, buffer);
    qtest_writel(s, RENDERER + 0x2060, 0x02000000);
    qtest_writel(s, RENDERER + 0x21a8, 0x45);
    qtest_writel(s, RENDERER + 0x2018, draw);
}

/* The mode Quake 1 and 3 drew in when the built-in kernels were recorded. */
static void iris_setup(QTestState *s)
{
    iris_setup_mode(s, 0x00410470, 0x220);
}

static void iris_triangles(QTestState *s, unsigned count)
{
    for (unsigned i = 0; i < count; i++) {
        unsigned x = 1 + i % 40;

        qtest_writeq(s, RENDERER + 0x2080,
                     (uint64_t)gl_coord(x) << 32 | gl_coord(x));
        qtest_writeq(s, RENDERER + 0x2088,
                     (uint64_t)gl_coord(x + 30) << 32 | gl_coord(x));
        qtest_writeq(s, RENDERER + 0x2090,
                     (uint64_t)gl_coord(x) << 32 | gl_coord(x + 20));
        qtest_writeq(s, RENDERER + 0x20e0,
                     ((uint64_t)((20 + 5 * i) & 0xff) << 12) << 32 |
                     60ULL << 12);
        qtest_writeq(s, RENDERER + 0x20e8, (128ULL << 12) << 32 | 20ULL << 12);
        qtest_writel(s, RENDERER + 0x20d0 + 0x800, 0);
    }
}

static bool tile_drawn(QTestState *s, uint8_t *tile)
{
    bool drew = false;

    qtest_memread(s, 0x01000000, tile, 65536);
    for (unsigned i = 0; i < 65536; i++) {
        drew |= tile[i] != 0;
    }
    return drew;
}

/* Draw triangles in a mode and report how many the interpreter drew. */
static uint64_t interp_share(uint32_t draw, uint32_t buffer, unsigned count)
{
    QTestState *s = iris_start(64, "", "");
    uint64_t interp;

    iris_setup_mode(s, draw, buffer);
    iris_triangles(s, count);
    wait_renderer_idle(s);
    g_assert_cmpuint(engine_count(s, "x-engine-drawn"), ==, count);
    interp = engine_count(s, "x-engine-interp-draws");
    g_test_message("crime-iris-interp draw %08x buffer %03x: %" PRIu64
                   " of %u by the interpreter", draw, buffer, interp, count);
    qtest_quit(s);
    return interp;
}

/* The mode the built-in kernels were recorded in has them from the start. */
static void test_iris_triangles_use_kernels(void)
{
    const unsigned count = 200;

    g_assert_cmpuint(interp_share(0x00410470, 0x220, count) * 10, <=, count);
}

/*
 * A blended triangle in a 32-bit mode with all four byte lanes on has no
 * built-in kernel. The jit compiles one in the background while the
 * interpreter draws, so it reaches kernels after a warm-up and not before.
 */
static void test_iris_all_lanes_reach_kernels_after_warm_up(void)
{
    const unsigned batch = 20;
    QTestState *s;
    int64_t start, until;
    uint64_t before, cold;

    s = iris_start(64, "", "");
    start = g_get_monotonic_time();
    until = start + 60 * G_USEC_PER_SEC;

    iris_setup_mode(s, 0x00410478, 0x227);
    iris_triangles(s, batch);
    wait_renderer_idle(s);
    cold = engine_count(s, "x-engine-interp-draws");
    g_test_message("crime-iris-jit cold: %" PRIu64 " of %u by the "
                   "interpreter, first batch idle after %" PRId64 " ms",
                   cold, batch, (g_get_monotonic_time() - start) / 1000);
    do {
        g_assert_cmpint(g_get_monotonic_time(), <, until);
        before = engine_count(s, "x-engine-interp-draws");
        iris_triangles(s, batch);
        wait_renderer_idle(s);
    } while (engine_count(s, "x-engine-interp-draws") != before);
    g_test_message("crime-iris-jit warm after %" PRId64 " ms, %" PRIu64
                   " draws", (g_get_monotonic_time() - start) / 1000,
                   engine_count(s, "x-engine-drawn"));
    before = engine_count(s, "x-engine-interp-draws");
    iris_triangles(s, 200);
    wait_renderer_idle(s);
    g_assert_cmpuint(engine_count(s, "x-engine-interp-draws"), ==, before);
    qtest_quit(s);
}

static void iris_run(QTestState *s)
{
    qtest_qmp_assert_success(s, "{'execute':'cont'}");
}

/* A stream the device rejects leaves the destination's renderer as it was. */
static void test_iris_migration_refused(void)
{
    const char name[] = "sgi-crime/profile";
    g_autofree char *dir = g_dir_make_tmp("crime-iris-refused-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "state", NULL);
    g_autofree char *uri = g_strdup_printf("file:%s", path);
    g_autofree char *stream = NULL;
    QTestState *from = iris_start(64, "", "");
    QTestState *to = iris_start(64, "", "-incoming defer");
    int64_t until = g_get_monotonic_time() + 120 * G_USEC_PER_SEC;
    gsize size;
    char *state;

    qtest_writeq(from, TLB, 0x1111);
    qtest_writeq(to, TLB, 0x2222);
    g_assert_cmphex(qtest_readq(to, TLB), ==, 0x2222);
    sgi_migrate_stopped(from, uri);
    g_assert_true(g_file_get_contents(path, &stream, &size, NULL));
    state = memmem(stream, size, name, sizeof(name) - 1);
    g_assert_nonnull(state);
    /* The memory error address, which only the device's last check sees. */
    stl_be_p(state + sizeof(name) - 1 + 4 + 27, 1);
    g_assert_true(g_file_set_contents(path, stream, size, NULL));
    qtest_qmp_assert_success(to, "{'execute':'migrate-incoming',"
        "'arguments':{'uri':%s,'exit-on-error':false}}", uri);
    for (bool failed = false; !failed;) {
        g_autoptr(QDict) info =
            qtest_qmp_assert_success_ref(to, "{'execute':'query-migrate'}");
        const char *status = qdict_get_str(info, "status");

        g_assert_cmpstr(status, !=, "completed");
        g_assert_cmpint(g_get_monotonic_time(), <, until);
        failed = !strcmp(status, "failed");
    }
    g_assert_cmphex(qtest_readq(to, TLB), ==, 0x2222);
    qtest_quit(from);
    qtest_quit(to);
    g_unlink(path);
    g_rmdir(dir);
}

/* Migrate a running machine, which halts the engine at the stop, into `to`. */
static void iris_migrate(QTestState *from, QTestState *to)
{
    g_autofree char *dir = g_dir_make_tmp("crime-iris-migrate-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", sock);

    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_migrate_resume(to);
    g_unlink(sock);
    g_rmdir(dir);
}

/* The registers cross a migration: later triangles match a run without one. */
static void test_iris_migration_keeps_registers(void)
{
    g_autofree uint8_t *want = g_malloc(65536);
    g_autofree uint8_t *got = g_malloc(65536);
    QTestState *control = iris_start(64, "", "");
    QTestState *from = iris_start(64, "", "");
    QTestState *to = iris_start(64, "", "-incoming defer");

    iris_setup(control);
    iris_triangles(control, 300);
    wait_renderer_idle(control);
    g_assert_true(tile_drawn(control, want));
    iris_run(from);
    iris_setup(from);
    iris_migrate(from, to);
    iris_triangles(to, 300);
    wait_renderer_idle(to);
    g_assert_true(tile_drawn(to, got));
    g_assert_cmpmem(got, 65536, want, 65536);
    qtest_quit(control);
    qtest_quit(from);
    qtest_quit(to);
}

/*
 * Holds each transfer long enough to stop the machine during the first one,
 * even on a loaded host. A case waits this long for every transfer it runs.
 */
#define HOLD_TRANSFER ",x-engine-transfer-lag-us=5000000"

/*
 * A transfer still waiting in the engine at the stop finishes before the RAM
 * is sent, and the triangles queued behind it run on the destination.
 */
static void test_iris_migration_keeps_queued_drawing(void)
{
    g_autofree uint8_t *want = g_malloc(65536);
    g_autofree uint8_t *got = g_malloc(65536);
    QTestState *control = iris_start(64, "", "");
    QTestState *from = iris_start(64, HOLD_TRANSFER, "");
    QTestState *to = iris_start(64, "", "-incoming defer");
    int64_t at;

    start_clear(control, 0x01000000, 0, 511, 0, 127, FILL);
    iris_setup(control);
    iris_triangles(control, 300);
    wait_renderer_idle(control);
    g_assert_true(tile_drawn(control, want));
    g_assert_cmphex(want[65535], ==, FILL);
    iris_run(from);
    start_clear(from, 0x01000000, 0, 511, 0, 127, FILL);
    iris_setup(from);
    iris_triangles(from, 300);
    iris_migrate(from, to);
    wait_renderer_idle(to);
    g_assert_true(tile_drawn(to, got));
    g_assert_cmpmem(got, 65536, want, 65536);
    /* The stopped source has a halted engine with writes queued. */
    at = g_get_monotonic_time();
    g_assert_cmphex(qtest_readl(from, RENDERER + 0x4000), !=, 0x1e000000);
    qtest_readl(from, RENDERER + 0x2018);
    g_assert_cmpint(g_get_monotonic_time() - at, <, 2 * G_USEC_PER_SEC);
    qtest_quit(control);
    qtest_quit(from);
    qtest_quit(to);
}

/* Queued writes run through the bank mapping the destination restored. */
static void test_iris_migration_restores_banks_before_drawing(void)
{
    const char *banks = ",eight-128m-banks=on";
    g_autofree char *other = g_strdup_printf("read %u 8", (128U << 20) +
                                             0x30000);
    g_autofree char *other_row = g_strdup_printf("read %u 8", (128U << 20) +
                                                 0x30000 + TILE_ROW);
    g_autofree char *lagged = g_strconcat(banks, HOLD_TRANSFER, NULL);
    QTestState *from = iris_start(256, lagged, "");
    QTestState *to = iris_start(256, banks, "-incoming defer");
    int64_t at;

    iris_run(from);
    qtest_writeq(from, BASE + 0x208, 0x100);
    qtest_writeq(from, BASE + 0x210, 0x104);
    start_clear(from, 0x30000, 0, 7, 0, 0, 0xb7);
    wait_renderer_idle(from);
    qtest_writeq(from, BASE + 0x208, 0x104);
    qtest_writeq(from, BASE + 0x210, 0x100);
    start_clear(from, 0x30000, 0, 7, 0, 0, 0x11);
    start_clear(from, 0x30000, 0, 7, 1, 1, 0x5a);
    iris_migrate(from, to);
    wait_renderer_idle(to);
    expect(to, "1 b7b7b7b7b7b7b7b7", "read 196608 8");
    expect(to, "1 1111111111111111", other);
    expect(to, "1 5a5a5a5a5a5a5a5a", other_row);
    /* A bank write to the stopped source does not wait on its halted engine. */
    at = g_get_monotonic_time();
    qtest_writeq(from, BASE + 0x208, 0x100);
    g_assert_cmpint(g_get_monotonic_time() - at, <, 2 * G_USEC_PER_SEC);
    qtest_quit(from);
    qtest_quit(to);
}

/* Inputs 22 to 27 as INTSTAT shows them. */
static uint32_t renderer_inputs(QTestState *s)
{
    return qtest_readq(s, BASE + 0x10) & 0x0fc00000;
}

static void arm(QTestState *s, unsigned input, bool raised)
{
    qtest_writeq(s, BASE + 0x18, 1U << input);
    g_assert_cmpint(qtest_get_irq(s, 0), ==, raised);
    qtest_writeq(s, BASE + 0x18, 0);
}

/* What IRIX needs: 25 once the level reaches the empty field, 26 quiet. */
static void test_renderer_interrupts(const void *opaque)
{
    QTestState *s = engine_start(opaque, 64, "", "");

    qtest_irq_intercept_out_named(s, "/machine/peripheral/crime", "cpu-ip");
    g_assert_cmphex(renderer_inputs(s), ==, 0);
    /* Full 20, empty 0, stall 19: the word IRIX runs with. */
    qtest_writel(s, RENDERER + 0x400, 10 | 19 << 7 | 0 << 14 | 20 << 21);
    g_assert_cmphex(renderer_inputs(s), ==, 0x0b400000);
    arm(s, 26, false);
    arm(s, 25, true);
    /* Writing zero clears a latch; it sets again while the cause holds. */
    qtest_writeq(s, BASE + 0x28, 0);
    g_assert_cmphex(renderer_inputs(s), ==, 0x0b400000);
    arm(s, 22, true);
    /* A cold reset forgets the word; written again, what holds is reported. */
    qtest_system_reset(s);
    g_assert_cmphex(renderer_inputs(s), ==, 0);
    qtest_writel(s, RENDERER + 0x400, 10 | 19 << 7 | 0 << 14 | 20 << 21);
    g_assert_cmphex(renderer_inputs(s), ==, 0x0b400000);
    qtest_quit(s);
}

/* With writes queued behind a slow transfer the level is above both fields. */
static void test_queued_levels(void)
{
    QTestState *s = iris_start(64, ",x-engine-transfer-lag-us=2000000", "");

    qtest_irq_intercept_out_named(s, "/machine/peripheral/crime", "cpu-ip");
    iris_run(s);
    /* Full 0 and empty 0: any queued write is above both. */
    qtest_writel(s, RENDERER + 0x400, 0);
    start_clear(s, 0x01000000, 0, 511, 0, 127, FILL);
    iris_setup(s);
    g_assert_cmphex(renderer_inputs(s) & 0x0e000000, ==, 1U << 26);
    arm(s, 25, false);
    arm(s, 26, true);
    wait_renderer_idle(s);
    g_assert_cmphex(renderer_inputs(s) & 0x0e000000, ==, 0x0a000000);
    arm(s, 25, true);
    arm(s, 26, false);
    /* A cold reset with writes still queued starts clean. */
    start_clear(s, 0x01000000, 0, 511, 0, 127, FILL);
    iris_setup(s);
    qtest_system_reset(s);
    g_assert_cmphex(renderer_inputs(s), ==, 0);
    qtest_writel(s, RENDERER + 0x400, 0);
    g_assert_cmphex(renderer_inputs(s), ==, 0x0b400000);
    qtest_quit(s);
}

static unsigned status_level(QTestState *s)
{
    return (qtest_readl(s, RENDERER + 0x4000) >> 18) & 0x7f;
}

/* STATUS and inputs 25 and 26 agree on a queue of more than 64 writes. */
static void test_full_queue_level(void)
{
    QTestState *s = iris_start(64, "", "");

    iris_run(s);
    /* Full 48, empty 24. */
    qtest_writel(s, RENDERER + 0x400, 10 | 47 << 7 | 24 << 14 | 48 << 21);
    /* A stop drains the queue, so fill it while halted. */
    qtest_qmp_assert_success(s, "{'execute':'stop'}");
    start_clear(s, 0x01000000, 0, 511, 0, 127, FILL);
    for (unsigned i = 0; i < 80; i++) {
        qtest_writel(s, RENDERER + 0x2060, 0x02000000);
    }
    g_assert_cmpuint(status_level(s), ==, 64);
    g_assert_cmphex(renderer_inputs(s) & 0x06000000, ==, 1U << 26);
    /* IRIX's full handler moves the threshold above the level it read. */
    qtest_writel(s, RENDERER + 0x400, 10 | 47 << 7 | 24 << 14 | 65 << 21);
    g_assert_cmphex(renderer_inputs(s) & 0x04000000, ==, 0);
    iris_run(s);
    wait_renderer_idle(s);
    g_assert_cmpuint(status_level(s), ==, 0);
    g_assert_cmphex(renderer_inputs(s) & 0x06000000, ==, 1U << 25);
    qtest_quit(s);
}

/* A write that crosses the full mark raises input 23 with no register read. */
static void test_full_latch_at_write(void)
{
    QTestState *s = iris_start(64, "", "");

    qtest_irq_intercept_out_named(s, "/machine/peripheral/crime", "cpu-ip");
    iris_run(s);
    /* Full 48, empty 24. */
    qtest_writel(s, RENDERER + 0x400, 10 | 47 << 7 | 24 << 14 | 48 << 21);
    qtest_writeq(s, BASE + 0x18, 1U << 23);
    g_assert_cmpint(qtest_get_irq(s, 0), ==, 0);
    qtest_qmp_assert_success(s, "{'execute':'stop'}");
    start_clear(s, 0x01000000, 0, 511, 0, 127, FILL);
    for (unsigned i = 0; i < 80; i++) {
        qtest_writel(s, RENDERER + 0x2060, 0x02000000);
    }
    g_assert_cmpint(qtest_get_irq(s, 0), ==, 1);
    qtest_quit(s);
}

/* A halted engine keeps what it is given, so a queued write would show. */
static void test_control_not_queued(void)
{
    QTestState *s = iris_start(64, "", "");

    iris_run(s);
    qtest_qmp_assert_success(s, "{'execute':'stop'}");
    /* Full 0 and empty 0: one queued write is above both. */
    qtest_writel(s, RENDERER + 0x400, 0);
    g_assert_cmpuint(status_level(s), ==, 0);
    g_assert_cmphex(renderer_inputs(s), ==, 0x0b400000);
    /* The reset at +0x408 unprograms the word, and takes no slot either. */
    qtest_writel(s, RENDERER + 0x408, 0);
    g_assert_cmpuint(status_level(s), ==, 0);
    qtest_writeq(s, BASE + 0x28, 0);
    g_assert_cmphex(renderer_inputs(s), ==, 0);
    qtest_quit(s);
}

/* A read the engine holds past the retry limit answers busy, without a stop. */
/* An ignored 2-byte write neither stops the machine nor loses queued work. */
static void test_iris_ignored_access_keeps_drawing(void)
{
    QTestState *s = iris_start(64, ",x-engine-transfer-lag-us=5000000",
                               MEMTX_TEST_DEVICE);
    g_autoptr(QDict) reply = NULL;
    uint8_t first, last;

    iris_run(s);
    start_clear(s, 0x01000000, 0, 511, 0, 0, FILL);
    start_clear(s, 0x01000000, 0, 511, 1, 1, FILL);
    g_assert_cmpint(memtx_writew(s, RENDERER + 0x2000, 0), ==, MEMTX_OK);
    qtest_memread(s, 0x01000000 + TILE_ROW, &last, 1);
    g_assert_cmphex(last, !=, FILL);
    reply = qtest_qmp_assert_success_ref(s, "{'execute':'query-status'}");
    g_assert_cmpstr(qdict_get_str(reply, "status"), ==, "running");
    wait_renderer_idle(s);
    qtest_memread(s, 0x01000000, &first, 1);
    qtest_memread(s, 0x01000000 + TILE_ROW, &last, 1);
    g_assert_cmphex(first, ==, FILL);
    g_assert_cmphex(last, ==, FILL);
    qtest_quit(s);
}

static void test_stuck_read(void)
{
    QTestState *s = iris_start(64, ",x-engine-transfer-lag-us=12000000", "");
    g_autoptr(QDict) reply = NULL;

    iris_run(s);
    start_clear(s, 0x01000000, 0, 511, 0, 127, FILL);
    g_assert_cmphex(qtest_readl(s, RENDERER + 0x4000) & 0x1e000000, ==, 0);
    reply = qtest_qmp_assert_success_ref(s, "{'execute':'query-status'}");
    g_assert_cmpstr(qdict_get_str(reply, "status"), ==, "running");
    qtest_quit(s);
}

/* The same count on a read of a running engine that is still drawing. */
static void test_running_queue_level(void)
{
    QTestState *s = iris_start(64, "", "");

    iris_run(s);
    iris_setup(s);
    /* Full 48, empty 24. */
    qtest_writel(s, RENDERER + 0x400, 10 | 47 << 7 | 24 << 14 | 48 << 21);
    /* Queue large triangles while halted, so a resumed engine is behind. */
    qtest_qmp_assert_success(s, "{'execute':'stop'}");
    qtest_writeq(s, RENDERER + 0x2080,
                 (uint64_t)gl_coord(1) << 32 | gl_coord(1));
    qtest_writeq(s, RENDERER + 0x2088,
                 (uint64_t)gl_coord(500) << 32 | gl_coord(1));
    qtest_writeq(s, RENDERER + 0x2090,
                 (uint64_t)gl_coord(1) << 32 | gl_coord(120));
    for (unsigned i = 0; i < 30000; i++) {
        qtest_writel(s, RENDERER + 0x20d0 + 0x800, 0);
    }
    iris_run(s);
    g_assert_cmpuint(status_level(s), ==, 64);
    qtest_writeq(s, BASE + 0x28, 0);
    g_assert_cmphex(renderer_inputs(s) & 0x06000000, ==, 1U << 26);
    wait_renderer_idle(s);
    g_assert_cmpuint(status_level(s), ==, 0);
    qtest_quit(s);
}

/* The legacy engine draws inside each write; only iris has to be waited for. */
static void wait_engine(QTestState *s, const char *engine)
{
    if (g_str_equal(engine, "iris")) {
        wait_renderer_idle(s);
    }
}

/*
 * Set the renderer up and clear the tile on one engine, migrate, and draw on
 * the other: the picture matches the destination engine's run without one.
 */
static void migrate_between_engines(const char *source, const char *dest)
{
    g_autofree uint8_t *want = g_malloc(65536);
    g_autofree uint8_t *got = g_malloc(65536);
    QTestState *control = engine_start(dest, 64, "", "");
    QTestState *from = engine_start(source, 64, "", "");
    QTestState *to = engine_start(dest, 64, "", "-incoming defer");

    start_clear(control, 0x01000000, 0, 511, 0, 127, FILL);
    iris_setup(control);
    iris_triangles(control, 300);
    wait_engine(control, dest);
    g_assert_true(tile_drawn(control, want));
    iris_run(from);
    start_clear(from, 0x01000000, 0, 511, 0, 127, FILL);
    iris_setup(from);
    wait_engine(from, source);
    iris_migrate(from, to);
    iris_triangles(to, 300);
    wait_engine(to, dest);
    g_assert_true(tile_drawn(to, got));
    g_assert_cmpmem(got, 65536, want, 65536);
    qtest_quit(control);
    qtest_quit(from);
    qtest_quit(to);
}

static void test_migration_legacy_to_iris(void)
{
    migrate_between_engines("legacy", "iris");
}

static void test_migration_iris_to_legacy(void)
{
    migrate_between_engines("iris", "legacy");
}

/* MTE, clip, texture and translation registers, at the widths tests use. */
static const struct {
    uint32_t offset;
    unsigned width;
    unsigned count;
} migrated[] = {
    { 0x3000, 4, 1 }, { 0x3008, 4, 1 }, { 0x3018, 4, 1 }, { 0x3030, 4, 1 },
    { 0x3038, 4, 1 }, { 0x2010, 4, 1 }, { 0x2020, 8, 6 }, { 0x2110, 4, 1 },
    { 0x2118, 8, 3 }, { 0x2130, 4, 1 }, { 0x1600, 8, 28 }, { 0x16e0, 8, 4 },
    { 0x1700, 8, 32 },
};

static void migrated_write(QTestState *s)
{
    for (unsigned i = 0; i < ARRAY_SIZE(migrated); i++) {
        for (unsigned n = 0; n < migrated[i].count; n++) {
            uint32_t offset = migrated[i].offset + migrated[i].width * n;
            uint64_t value = 0x00010001U * (offset >> 2);

            if (migrated[i].width == 4) {
                qtest_writel(s, RENDERER + offset, value);
            } else {
                qtest_writeq(s, RENDERER + offset, value << 32 | (value ^ 1));
            }
        }
    }
}

static uint64_t migrated_read(QTestState *s, uint32_t offset, unsigned width)
{
    return width == 4 ? qtest_readl(s, RENDERER + offset) :
                        qtest_readq(s, RENDERER + offset);
}

/* A loaded register reads as if it had been written on the destination. */
static void migrate_registers(const char *source, const char *dest)
{
    QTestState *control = engine_start(dest, 64, "", "");
    QTestState *from = engine_start(source, 64, "", "");
    QTestState *to = engine_start(dest, 64, "", "-incoming defer");

    iris_run(control);
    migrated_write(control);
    wait_engine(control, dest);
    iris_run(from);
    migrated_write(from);
    wait_engine(from, source);
    iris_migrate(from, to);
    wait_engine(to, dest);
    for (unsigned i = 0; i < ARRAY_SIZE(migrated); i++) {
        for (unsigned n = 0; n < migrated[i].count; n++) {
            uint32_t offset = migrated[i].offset + migrated[i].width * n;

            g_test_message("register 0x%x", offset);
            g_assert_cmphex(migrated_read(to, offset, migrated[i].width), ==,
                            migrated_read(control, offset, migrated[i].width));
        }
    }
    qtest_quit(control);
    qtest_quit(from);
    qtest_quit(to);
}

static void test_registers_legacy_to_iris(void)
{
    migrate_registers("legacy", "iris");
}

static void test_registers_iris_to_legacy(void)
{
    migrate_registers("iris", "legacy");
}

/* Writes still queued in the iris engine run on the legacy destination. */
static void test_migration_queued_iris_to_legacy(void)
{
    g_autofree uint8_t *want = g_malloc(65536);
    g_autofree uint8_t *got = g_malloc(65536);
    QTestState *control = engine_start("legacy", 64, "", "");
    QTestState *from = iris_start(64, ",x-engine-transfer-lag-us=5000000", "");
    QTestState *to = engine_start("legacy", 64, "", "-incoming defer");

    start_clear(control, 0x01000000, 0, 511, 0, 127, FILL);
    iris_setup(control);
    iris_triangles(control, 30);
    g_assert_true(tile_drawn(control, want));
    iris_run(from);
    start_clear(from, 0x01000000, 0, 511, 0, 127, FILL);
    iris_setup(from);
    iris_triangles(from, 30);
    iris_migrate(from, to);
    g_assert_true(tile_drawn(to, got));
    g_assert_cmpmem(got, 65536, want, 65536);
    qtest_quit(control);
    qtest_quit(from);
    qtest_quit(to);
}

/* A load that finishes queued drawing raises idle with no register access. */
static void test_migration_raises_idle(void)
{
    QTestState *from = iris_start(64, "", "");
    QTestState *to = engine_start("legacy", 64, "", "-incoming defer");

    qtest_irq_intercept_out_named(to, "/machine/peripheral/crime", "cpu-ip");
    iris_run(from);
    qtest_writel(from, RENDERER + 0x400, 10 | 19 << 7 | 0 << 14 | 20 << 21);
    /* A stopped engine keeps the clear queued, so the source is busy. */
    qtest_qmp_assert_success(from, "{'execute':'stop'}");
    start_clear(from, 0x01000000, 0, 511, 0, 127, FILL);
    qtest_writeq(from, BASE + 0x18, 1U << 27);
    g_assert_cmphex(renderer_inputs(from) & (1U << 27), ==, 0);
    iris_migrate(from, to);
    /* IRQ changes arrive with a qtest reply; a RAM read touches no register. */
    qtest_readb(to, 0);
    g_assert_cmpint(qtest_get_irq(to, 0), ==, 1);
    qtest_quit(from);
    qtest_quit(to);
}

/* A dump of a stopped machine reads RAM without reaching a register. */
static void test_iris_stop_finishes_drawing(void)
{
    /* Both transfers must finish inside the stop's 10 s drain. */
    QTestState *s = iris_start(64, ",x-engine-transfer-lag-us=4000000", "");
    uint8_t first, last;

    iris_run(s);
    start_clear(s, 0x01000000, 0, 511, 0, 0, FILL);
    start_clear(s, 0x01000000, 0, 511, 1, 1, FILL);
    qtest_qmp_assert_success(s, "{'execute':'stop'}");
    qtest_memread(s, 0x01000000, &first, 1);
    qtest_memread(s, 0x01000000 + TILE_ROW, &last, 1);
    g_assert_cmphex(first, ==, FILL);
    g_assert_cmphex(last, ==, FILL);
    qtest_quit(s);
}

/*
 * IRIX's GL issues these and expects them drawn (software expectation,
 * crime devices/re/refused-states.md, f2207373dff3); sgi-crime skips.
 */
typedef struct Issued {
    const char *path;
    uint32_t primitive;
    uint32_t draw;      /* the bit that makes sgi-crime refuse */
    uint32_t want;      /* what every covered pixel then holds */
    bool legacy_draws;  /* the control: sgi-crime draws it too */
    bool transfer;      /* a one-pixel copy, as glCopyPixels issues it */
} Issued;

#define PLAIN_DRAW 0x00400078U
#define FOG_DRAW 0x4000U
#define TEXTURE_DRAW 0x8000U
#define PLAIN_COLOR 0x13579bdfU
/* A fog factor of zero leaves the fog colour and the fragment's alpha. */
#define FOGGED 0x804020dfU
#define TEXEL 0x2371b9d5U
/* The transfer path's own word; a program's stage bits are added to it. */
#define TRANSFER_DRAW 0x00600078U

static const Issued issued[] = {
    { "/sgi/crime/ram/irix/fog-triangle", 0x02000000, FOG_DRAW, FOGGED,
      true },
    /* Replace mode leaves the texel's alpha, which fog keeps. */
    { "/sgi/crime/ram/irix/fog-textured-triangle", 0x02000000,
      FOG_DRAW | TEXTURE_DRAW, 0x804020d5U, true },
    /* DrawMode bit 12 is the line antialias the library leaves set. */
    { "/sgi/crime/ram/irix/fog-smooth-triangle", 0x02000000,
      FOG_DRAW | TEXTURE_DRAW | 0x1000, 0x804020d5U },
    { "/sgi/crime/ram/irix/fog-point", 0x00000000, FOG_DRAW, FOGGED },
    { "/sgi/crime/ram/irix/fog-line", 0x01000020, FOG_DRAW, FOGGED },
    { "/sgi/crime/ram/irix/fog-rectangle", 0x03020000, FOG_DRAW, FOGGED },
    { "/sgi/crime/ram/irix/texture-point", 0x00000000, TEXTURE_DRAW, TEXEL },
    { "/sgi/crime/ram/irix/texture-line", 0x01000020, TEXTURE_DRAW, TEXEL },
    { "/sgi/crime/ram/irix/texture-rectangle", 0x03020000, TEXTURE_DRAW,
      TEXEL },
    /* Pixel transfers carry the program's stages (pixel-transfer.md). */
    { "/sgi/crime/ram/irix/transfer", 0x03020000, 0, PLAIN_COLOR,
      true, true },
    { "/sgi/crime/ram/irix/transfer-fog", 0x03020000, FOG_DRAW, FOGGED,
      false, true },
    { "/sgi/crime/ram/irix/transfer-texture", 0x03020000, TEXTURE_DRAW,
      TEXEL, false, true },
    /* A depth or stencil test that never passes leaves the destination. */
    { "/sgi/crime/ram/irix/transfer-depth", 0x03020000, 0x6, 0,
      false, true },
    { "/sgi/crime/ram/irix/transfer-stencil", 0x03020000, 0x1, 0,
      false, true },
};

static void issued_stages(QTestState *s)
{
    /* Fog colour, then a factor of zero with no slopes. */
    qtest_writel(s, RENDERER + 0x2170, 0x80402000);
    qtest_writel(s, RENDERER + 0x2178, 0);
    qtest_writel(s, RENDERER + 0x2180, 0);
    qtest_writel(s, RENDERER + 0x2188, 0);
    /* A 1x1 RGBA8 texture in replace mode, one coordinate everywhere. */
    qtest_writeq(s, RENDERER + 0x1600 + (93 / 4) * 8, UINT64_C(0x800a) << 32);
    qtest_writel(s, 0xafc00, TEXEL);
    qtest_writel(s, RENDERER + 0x2110, (2U << 20) | (2U << 18) | (10U << 14) |
                 (2U << 4) | (2U << 2) | 3U);
    qtest_writeq(s, RENDERER + 0x2118, UINT64_C(0xaa00000f000f));
    qtest_writeq(s, RENDERER + 0x2120, (UINT64_C(1) << 43) + 0x800);
    qtest_writeq(s, RENDERER + 0x2128, (UINT64_C(1) << 43) + 0x800);
    qtest_writel(s, RENDERER + 0x2130, 0x20000800);
}

/* Copy one PLAIN_COLOR pixel from the next tile to the tile's first pixel. */
static void issued_transfer(QTestState *s, uint32_t draw)
{
    static const uint32_t cleared[] = {
        0x2010, 0x2058, 0x2080, 0x2084, 0x2088, 0x208c,
        0x20a0, 0x21b0, 0x21c0, 0x21e0,
    };

    qtest_memset(s, 0x01000000, 0, 3 * 65536);
    qtest_writel(s, 0x01010000, PLAIN_COLOR);
    for (unsigned bank = 0; bank < 3; bank++) {
        qtest_writeq(s, TLB + 0x200 * bank, (0x8000ULL | (0x100 + bank)) << 48);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(cleared); i++) {
        qtest_writel(s, RENDERER + cleared[i], 0);
    }
    /* A source window offset of -4096 makes XFER_SRC the pixel itself. */
    qtest_writel(s, RENDERER + 0x2050, 0xf000f000);
    qtest_writel(s, RENDERER + 0x2000, 0x628);
    qtest_writel(s, RENDERER + 0x2008, 0x228);
    qtest_writel(s, RENDERER + 0x2018, draw);
    qtest_writel(s, RENDERER + 0x2060, 0x03020000);
    for (uint32_t at = 0x2080; at < 0x2090; at += 4) {
        qtest_writel(s, RENDERER + at, gl_coord(0));
    }
    qtest_writel(s, RENDERER + 0x20a8, 1);
    qtest_writel(s, RENDERER + 0x20ac, 1);
    qtest_writel(s, RENDERER + 0x21b8, UINT32_MAX);
    qtest_writel(s, RENDERER + 0x21e8, 0xff);
    qtest_writeq(s, RENDERER + 0x21c8, 0);
    issued_stages(s);
    qtest_writel(s, RENDERER + 0x29f0, 0);
}

/* Draw the shape flat into the tile at 0x01000000 and read the tile back. */
static void issued_draw(QTestState *s, const Issued *c, uint32_t draw,
                        uint32_t *tile)
{
    if (c->transfer) {
        issued_transfer(s, draw);
        return;
    }
    qtest_memset(s, 0x01000000, 0, 65536);
    qtest_writeq(s, TLB, (0x8000ULL | 0x100) << 48);
    qtest_writel(s, RENDERER + 0x2008, 0x228);
    qtest_writel(s, RENDERER + 0x2018, draw);
    qtest_writel(s, RENDERER + 0x2060, c->primitive);
    if (c->primitive >> 24 == 3) {
        qtest_writeq(s, RENDERER + 0x2080, (8ULL * 64) << 32 | 8 * 64);
        qtest_writeq(s, RENDERER + 0x2088, (12ULL * 64) << 32 | 12 * 64);
    } else if (c->primitive >> 24 == 2) {
        qtest_writeq(s, RENDERER + 0x2080,
                     (uint64_t)gl_coord(8) << 32 | gl_coord(8));
        qtest_writeq(s, RENDERER + 0x2088,
                     (uint64_t)gl_coord(24) << 32 | gl_coord(8));
        qtest_writeq(s, RENDERER + 0x2090,
                     (uint64_t)gl_coord(8) << 32 | gl_coord(24));
    } else {
        qtest_writeq(s, RENDERER + 0x2080, (8ULL * 64) << 32 | 8 * 64);
        qtest_writeq(s, RENDERER + 0x2088, (12ULL * 64) << 32 | 8 * 64);
    }
    issued_stages(s);
    qtest_writel(s, RENDERER + 0x20d0 + 0x800, PLAIN_COLOR);
}

static uint32_t issued_base(const Issued *c)
{
    return c->transfer ? TRANSFER_DRAW : PLAIN_DRAW;
}

static void issued_read(QTestState *s, const char *engine, const Issued *c,
                        uint32_t draw, uint32_t *tile)
{
    issued_draw(s, c, draw, tile);
    wait_engine(s, engine);
    qtest_memread(s, 0x01000000, tile, 65536);
}

/* The engine's covered pixels, undecorated, then each holding c->want. */
static void issued_check(QTestState *s, const char *engine, const Issued *c)
{
    g_autofree uint32_t *plain = g_new(uint32_t, 16384);
    g_autofree uint32_t *got = g_new(uint32_t, 16384);
    unsigned covered = 0;

    issued_read(s, engine, c, issued_base(c), plain);
    for (unsigned i = 0; i < 16384; i++) {
        covered += be32_to_cpu(plain[i]) == PLAIN_COLOR;
    }
    g_assert_cmpuint(covered, >, 0);
    issued_read(s, engine, c, issued_base(c) | c->draw, got);
    for (unsigned i = 0; i < 16384; i++) {
        g_assert_cmphex(be32_to_cpu(got[i]), ==,
                        be32_to_cpu(plain[i]) ? c->want : 0);
    }
}

static void test_issued_iris(gconstpointer data)
{
    QTestState *iris = engine_start("iris", 64, "", "");

    issued_check(iris, "iris", data);
    qtest_quit(iris);
}

/* sgi-crime draws the control and skips everything else. */
static void test_issued_legacy(gconstpointer data)
{
    const Issued *c = data;
    g_autofree uint32_t *tile = g_new(uint32_t, 16384);
    QTestState *legacy = engine_start("legacy", 64, "", "");
    g_autoptr(QDict) state = NULL;

    if (c->legacy_draws) {
        issued_check(legacy, "legacy", c);
    } else {
        issued_read(legacy, "legacy", c, issued_base(c), tile);
        qtest_qmp_assert_success(legacy, "{'execute':'cont'}");
        issued_draw(legacy, c, issued_base(c) | c->draw, tile);
        qtest_memread(legacy, 0x01000000, tile, 65536);
        for (unsigned i = 0; i < 16384; i++) {
            g_assert_cmphex(tile[i], ==, 0);
        }
        g_assert_cmphex(qtest_readl(legacy, RENDERER + 0x2018), ==,
                        issued_base(c) | c->draw);
        g_assert_cmphex(qtest_readl(legacy, RENDERER + 0x4000) & ~0x3ffffU,
                        ==, 0x1e000000);
        state = qtest_qmp_assert_success_ref(legacy,
                                             "{'execute':'query-status'}");
        g_assert_cmpstr(qdict_get_str(state, "status"), ==, "running");
    }
    qtest_quit(legacy);
}

/*
 * The single-bit TLB writes of SGI's ide diagnostic (crime
 * devices/crime/errors.md, b89ac2ae).
 */
static void test_tlb_walking_bit(gconstpointer engine)
{
    QTestState *s = engine_start(engine, 64, "", "");

    for (unsigned bit = 0; bit < 64; bit++) {
        qtest_writeq(s, TLB, UINT64_C(1) << bit);
        g_assert_cmphex(qtest_readq(s, TLB), ==, UINT64_C(1) << bit);
    }
    qtest_quit(s);
}

static void test_stream_cost(void)
{
    const char *path = g_getenv("CRIME_STREAM");
    const char *limit = g_getenv("CRIME_FRAMES");
    /* CRIME_ENGINE=",x-engine=iris" adds the iris engine's properties. */
    const char *engine = g_getenv("CRIME_ENGINE");
    unsigned frames = limit ? atoi(limit) : UINT_MAX, drawn = 0;
    bool has_begin, began;
    g_autofree char *text = NULL;
    g_autofree uint8_t *page = g_malloc(PAGE);
    g_auto(GStrv) lines = NULL;
    g_autoptr(QDict) state = NULL;
    uint64_t hash = 0xcbf29ce484222325ULL, seed = 0x9e3779b97f4a7c15ULL;
    int64_t wall_start = 0;
    double cpu_start = 0;
    QTestState *s;

    if (!path || !g_file_get_contents(path, &text, NULL, NULL)) {
        g_test_skip("CRIME_STREAM names no stream");
        return;
    }
    lines = g_strsplit(text, "\n", -1);
    has_begin = strstr(text, "\nbegin\n");
    began = !has_begin;
    s = qtest_initf("-M none -cpu R10000 -S -d guest_errors,unimp "
        "-object memory-backend-ram,id=fit,size=64M "
        "-device sgi-crime,id=crime,ram=/objects/fit/fit[0],"
        "crime-profile=legacy-software,functional-memory-transfer=on%s "
        "-device sgi-ram-fixture,id=f,ram=/objects/fit/fit[0]",
        engine ? engine : "");
    qtest_sysbus_mmio_map(s, "/machine/peripheral/crime", 0, BASE);
    if (g_getenv("CRIME_DIRTY_LOG")) {
        /* A guest display watches RAM, which makes each store cost more. */
        g_free(probe(s, "log on"));
    }
    wall_start = g_get_monotonic_time();
    cpu_start = process_cpu_ms(s);
    for (char **l = lines; *l && (!began || drawn < frames); l++) {
        unsigned size, bank, first, count, byte;
        uint64_t offset, value, len;

        if (!strcmp(*l, "begin")) {
            began = true;
            wall_start = g_get_monotonic_time();
            cpu_start = process_cpu_ms(s);
        } else if (!strcmp(*l, "frame")) {
            drawn++;
        } else if (sscanf(*l, "map %u %x %u", &bank, &first, &count) == 3) {
            stream_map(s, bank, first, count);
        } else if (sscanf(*l, "fill %" SCNx64 " %" SCNx64, &offset, &len)
                   == 2) {
            if (engine) {
                wait_renderer_idle(s);
            }
            for (uint64_t at = 0; at < len; at += PAGE) {
                for (unsigned i = 0; i < PAGE; i += 2) {
                    uint32_t r;

                    seed = seed * 6364136223846793005ULL +
                           1442695040888963407ULL;
                    r = seed >> 33;
                    stw_be_p(page + i,
                             (r & 0x7fff) | ((r >> 16 & 7) ? 0x8000 : 0));
                }
                qtest_memwrite(s, offset + at, page, PAGE);
            }
        } else if (sscanf(*l, "memset %" SCNx64 " %" SCNx64 " %u", &offset,
                          &len, &byte) == 3) {
            if (engine) {
                wait_renderer_idle(s);
            }
            qtest_memset(s, offset, byte, len);
        } else if (!strncmp(*l, "digest ", 7)) {
            continue;
        } else if (sscanf(*l, "%u %" SCNx64 " %" SCNx64, &size, &offset,
                          &value) == 3 && (began || offset < 0x2800 ||
                                           offset >= 0x3000)) {
            if (size == 8) {
                qtest_writeq(s, RENDERER + offset, value);
            } else {
                qtest_writel(s, RENDERER + offset, value);
            }
        }
    }
    if (engine) {
        wait_renderer_idle(s);
    }
    /* With no "begin" line the window is the whole stream. */
    g_test_message("crime-stream-time wall_ms %.0f cpu_ms %.0f frames %u",
                   (g_get_monotonic_time() - wall_start) / 1000.0,
                   process_cpu_ms(s) - cpu_start, drawn);
    state = qtest_qmp_assert_success_ref(s, "{'execute':'query-status'}");
    g_assert_cmpstr(qdict_get_str(state, "status"), ==, "prelaunch");
    /* CRIME_DUMP names a file for the digested bytes, to diff two engines. */
    FILE *dump = g_getenv("CRIME_DUMP") ? fopen(g_getenv("CRIME_DUMP"), "wb")
                                        : NULL;

    for (char **l = lines; *l; l++) {
        g_autofree uint8_t *bytes = NULL;
        uint64_t offset, len;

        if (sscanf(*l, "digest %" SCNx64 " %" SCNx64, &offset, &len) == 2) {
            bytes = g_malloc(len);
            qtest_memread(s, offset, bytes, len);
            hash = stream_fnv(hash, bytes, len);
            if (dump) {
                fwrite(bytes, 1, len, dump);
            }
        }
    }
    if (dump) {
        fclose(dump);
    }
    g_test_message("crime-stream-digest %016" PRIx64 " frames %u", hash,
                   drawn);
    if (g_getenv("CRIME_STREAM_DIGEST")) {
        g_assert_cmphex(hash, ==,
                        g_ascii_strtoull(g_getenv("CRIME_STREAM_DIGEST"),
                                         NULL, 16));
    }
    qtest_quit(s);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/sgi/crime/ram/page-end",
                   test_full_rows_ending_on_a_page_end);
    qtest_add_func("/sgi/crime/ram/page-cross",
                   test_full_rows_crossing_a_page);
    qtest_add_func("/sgi/crime/ram/narrow",
                   test_narrow_rows_mark_their_own_page);
    qtest_add_func("/sgi/crime/ram/pages-one-offset",
                   test_pixels_of_two_pages_at_one_offset_are_not_aliases);
    qtest_add_func("/sgi/crime/ram/far-tiles",
                   test_pages_between_two_far_tiles_stay_clean);
    qtest_add_func("/sgi/crime/ram/ram-end",
                   test_a_run_may_end_at_the_end_of_ram);
    qtest_add_func("/sgi/crime/ram/bank-remap",
                   test_a_bank_remap_between_commands_is_seen);
    if (CRIME_HAS_IRIS) {
        qtest_add_func("/sgi/crime/ram/iris-kernels",
                       test_iris_triangles_use_kernels);
        qtest_add_func("/sgi/crime/ram/iris-jit",
                       test_iris_all_lanes_reach_kernels_after_warm_up);
        qtest_add_func("/sgi/crime/ram/iris-migration",
                       test_iris_migration_keeps_registers);
        qtest_add_func("/sgi/crime/ram/iris-migration-refused",
                       test_iris_migration_refused);
        qtest_add_func("/sgi/crime/ram/iris-migration-queued",
                       test_iris_migration_keeps_queued_drawing);
        qtest_add_func("/sgi/crime/ram/iris-migration-banks",
                       test_iris_migration_restores_banks_before_drawing);
    }
    qtest_add_data_func("/sgi/crime/ram/renderer-interrupts", "legacy",
                        test_renderer_interrupts);
    if (CRIME_HAS_IRIS) {
        qtest_add_data_func("/sgi/crime/ram/iris-renderer-interrupts",
                            "iris", test_renderer_interrupts);
        qtest_add_func("/sgi/crime/ram/iris-queued-levels", test_queued_levels);
        qtest_add_func("/sgi/crime/ram/iris-full-latch-at-write",
                       test_full_latch_at_write);
        qtest_add_func("/sgi/crime/ram/iris-control-not-queued",
                       test_control_not_queued);
        qtest_add_func("/sgi/crime/ram/iris-stuck-read", test_stuck_read);
        qtest_add_func("/sgi/crime/ram/iris-ignored-access",
                       test_iris_ignored_access_keeps_drawing);
        qtest_add_func("/sgi/crime/ram/iris-running-queue-level",
                       test_running_queue_level);
        qtest_add_func("/sgi/crime/ram/iris-full-queue-level",
                       test_full_queue_level);
        qtest_add_func("/sgi/crime/ram/migration-legacy-to-iris",
                       test_migration_legacy_to_iris);
        qtest_add_func("/sgi/crime/ram/migration-iris-to-legacy",
                       test_migration_iris_to_legacy);
        qtest_add_func("/sgi/crime/ram/registers-legacy-to-iris",
                       test_registers_legacy_to_iris);
        qtest_add_func("/sgi/crime/ram/registers-iris-to-legacy",
                       test_registers_iris_to_legacy);
        qtest_add_func("/sgi/crime/ram/migration-raises-idle",
                       test_migration_raises_idle);
        qtest_add_func("/sgi/crime/ram/migration-queued-iris-to-legacy",
                       test_migration_queued_iris_to_legacy);
        qtest_add_func("/sgi/crime/ram/iris-stop-drains",
                       test_iris_stop_finishes_drawing);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(issued); i++) {
        g_autofree char *legacy = g_strconcat(issued[i].path, "/legacy", NULL);
        g_autofree char *iris = g_strconcat(issued[i].path, "/iris", NULL);

        qtest_add_data_func(legacy, &issued[i], test_issued_legacy);
        if (CRIME_HAS_IRIS && !crime_engine_skip_iris(iris)) {
            qtest_add_data_func(iris, &issued[i], test_issued_iris);
        }
    }
    qtest_add_data_func("/sgi/crime/ram/tlb-walking-bit/legacy", "legacy",
                        test_tlb_walking_bit);
    if (CRIME_HAS_IRIS) {
        qtest_add_data_func("/sgi/crime/ram/tlb-walking-bit/iris", "iris",
                            test_tlb_walking_bit);
    }
    if (g_test_perf()) {
        qtest_add_func("/sgi/crime/ram/clear-cost", test_tiled_clear_cost);
        qtest_add_func("/sgi/crime/ram/stream-cost", test_stream_cost);
    }
    return g_test_run();
}
