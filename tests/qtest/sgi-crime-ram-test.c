/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/* A tiled CRIME clear stores whole rows: same bytes, exactly the dirty pages */
#include "qemu/osdep.h"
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

/* Start a clear of columns x0..x1, rows y0..y1 of the tile at bus `tile`. */
static void start_clear(QTestState *s, uint32_t tile, unsigned x0,
                        unsigned x1, unsigned y0, unsigned y1, uint8_t fill)
{
    qtest_writeq(s, TLB, 0x8000000000000000ULL | (uint64_t)(tile >> 16) << 48);
    qtest_writel(s, TRANSFER, 0);
    qtest_writel(s, TRANSFER + 8, UINT32_MAX);
    qtest_writel(s, TRANSFER + 0x18, fill * 0x01010101U);
    qtest_writel(s, TRANSFER + 0x40, 1);
    qtest_writel(s, TRANSFER + 0x48, 1);
    qtest_writel(s, TRANSFER + 0x30, x0 << 16 | y0);
    qtest_writel(s, TRANSFER + 0x838, x1 << 16 | y1);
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
    qtest_add_func("/sgi/crime/ram/ram-end",
                   test_a_run_may_end_at_the_end_of_ram);
    qtest_add_func("/sgi/crime/ram/bank-remap",
                   test_a_bank_remap_between_commands_is_seen);
    if (g_test_perf()) {
        qtest_add_func("/sgi/crime/ram/clear-cost", test_tiled_clear_cost);
    }
    return g_test_run();
}
