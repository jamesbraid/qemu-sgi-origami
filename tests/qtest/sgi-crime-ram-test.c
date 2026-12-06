/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/* A tiled CRIME clear stores whole rows: same bytes, exactly the dirty pages */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "qobject/qdict.h"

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

static void test_stream_cost(void)
{
    const char *path = g_getenv("CRIME_STREAM");
    const char *limit = g_getenv("CRIME_FRAMES");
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
    s = qtest_init("-M none -cpu R10000 -S -d guest_errors,unimp "
        "-object memory-backend-ram,id=fit,size=64M "
        "-device sgi-crime,id=crime,ram=/objects/fit/fit[0],"
        "crime-profile=legacy-software,functional-memory-transfer=on "
        "-device sgi-ram-fixture,id=f,ram=/objects/fit/fit[0]");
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
    /* With no "begin" line the window is the whole stream. */
    g_test_message("crime-stream-time wall_ms %.0f cpu_ms %.0f frames %u",
                   (g_get_monotonic_time() - wall_start) / 1000.0,
                   process_cpu_ms(s) - cpu_start, drawn);
    state = qtest_qmp_assert_success_ref(s, "{'execute':'query-status'}");
    g_assert_cmpstr(qdict_get_str(state, "status"), ==, "prelaunch");
    for (char **l = lines; *l; l++) {
        g_autofree uint8_t *bytes = NULL;
        uint64_t offset, len;

        if (sscanf(*l, "digest %" SCNx64 " %" SCNx64, &offset, &len) == 2) {
            bytes = g_malloc(len);
            qtest_memread(s, offset, bytes, len);
            hash = stream_fnv(hash, bytes, len);
        }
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
    if (g_test_perf()) {
        qtest_add_func("/sgi/crime/ram/clear-cost", test_tiled_clear_cost);
        qtest_add_func("/sgi/crime/ram/stream-cost", test_stream_cost);
    }
    return g_test_run();
}
