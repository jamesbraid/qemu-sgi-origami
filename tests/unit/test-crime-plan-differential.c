/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * CRIME render plans (2D shapes and copies, native triangles, depth and
 * stencil) on the live engine and its frozen reference, valid and perturbed.
 */
#include "crime-qtest-shim.h"

static int render_test_main(int argc, char **argv);
#define main render_test_main
#include "../qtest/sgi-crime-render-test.c"
#undef main

static const unsigned out_modes[] = {
    0x228, 0x218, 0x124, 0x224, 0x225, 0x226, 0x227,
};

static unsigned below(QTestState *s, unsigned n)
{
    return pair_below(&s->pair, n);
}

static bool chance(QTestState *s, unsigned percent)
{
    return pair_chance(&s->pair, percent);
}

static uint32_t rng32(QTestState *s)
{
    return pair_rng(&s->pair);
}

static void start_state(QTestState **s, uint64_t seed)
{
    *s = start_indexed_state();
    (*s)->pair.seed = seed;
}

/* A stipple word the engine admits: first <= last, repeat <= period - 1. */
static uint32_t stipple_word(QTestState *s)
{
    unsigned first = below(s, 32), period = below(s, 4);

    return first << 24 | (first + below(s, 32 - first)) << 16 |
           below(s, period + 1) << 8 | period;
}

/* Fields as the 2D shape qtests vary them, inside what their model covers. */
static Shape random_shape(QTestState *s)
{
    Shape c = shape_default();
    unsigned kind = below(s, 3);

    c.bytes = 1U << below(s, 3);
    c.bank = below(s, 3);
    c.x = c.y = 8;
    c.width = c.height = 48;
    c.x0 = 16 + below(s, 32);
    c.y0 = 16 + below(s, 32);
    c.x1 = 16 + below(s, 32);
    c.y1 = 16 + below(s, 32);
    c.draw = 0x2f8 & ~0x78U;
    c.draw |= (chance(s, 70) ? 15 : below(s, 16)) << 3;
    c.logic = below(s, 16);
    c.plane = chance(s, 50) ? UINT32_MAX : rng32(s);
    c.foreground = rng32(s);
    c.background = rng32(s);
    c.old = rng32(s);
    c.pattern = rng32(s);
    c.stipple_mode = stipple_word(s);
    if (kind == 0) {
        c.primitive = 0x0007ffff;
        c.x1 = c.y1 = 65535;
        c.draw |= 0xe0000;
        c.stipple_mode = UINT32_MAX;
    } else if (kind == 1) {
        c.primitive = 0x01000000 | below(s, 2) << 18 | below(s, 4) << 16 |
                      below(s, 97);
        c.draw |= below(s, 2) << 17 | below(s, 2) << 19;
    } else {
        c.primitive = 0x03000000 | ((c.x1 < c.x0 ? 1 : 0) |
                                    (c.y1 >= c.y0 ? 2 : 0)) << 16;
        c.draw |= below(s, 2) << 17 | below(s, 2) << 18;
    }
    if (chance(s, 25)) {
        c.draw |= 0x100000;
        c.scissor = bounds(10 + below(s, 10), 10 + below(s, 10),
                           30 + below(s, 20), 30 + below(s, 20));
    }
    if (chance(s, 20)) {
        unsigned slot = below(s, 5);

        c.clip = (1U << (5 + slot)) | (below(s, 2) << slot);
        c.screen = bounds(20 + below(s, 8), 20 + below(s, 8),
                          36 + below(s, 8), 36 + below(s, 8));
    }
    if (chance(s, 20)) {
        c.origin_x = below(s, 5);
        c.origin_y = below(s, 5);
    }
    if (chance(s, 15)) {
        c.indexed = true;
        c.bytes = 4;
    }
    if (chance(s, 15) && !c.indexed) {
        /* Wide enough to reach a third tile, so remapped tiles can alias. */
        c.bytes = 4;
        c.width = 300;
        c.primitive = 0x03000000;
        c.x0 = 20 + below(s, 20);
        c.x1 = c.x0 + 130 + below(s, 100);
        c.y0 = 16 + below(s, 32);
        c.y1 = 16 + below(s, 32);
        c.primitive |= (c.y1 >= c.y0 ? 2 : 0) << 16;
        c.draw &= ~(1U << 17 | 1U << 18 | 1U << 19);
    }
    return c;
}

/* Registers the perturbations may rewrite; never the draw word. */
static const unsigned plain_words[] = {
    0x0, 0x8, 0x10, 0x20, 0x28, 0x48, 0x50, 0x58, 0x60, 0x70, 0x74, 0x78,
    0x80, 0x84, 0x88, 0x8c, 0x90, 0x94, 0xa0, 0xa8, 0xac, 0xd0, 0xd8,
    0x1a0, 0x1a8, 0x1b0, 0x1b8, 0x1c0, 0x1e0, 0x1e8,
};

static uint32_t odd_value(QTestState *s, uint32_t base)
{
    switch (below(s, 6)) {
    case 0:
        return rng32(s);
    case 1:
        return 1U << below(s, 32);
    case 2:
        return base ^ (1U << below(s, 24));
    case 3:
        return chance(s, 50) ? 0 : UINT32_MAX;
    case 4:
        return 0x1ffff + below(s, 3) - 1;
    default:
        return base + below(s, 5) - 2;
    }
}

/* Fail the k-th read or write of the command about to start. */
static void inject_failure(QTestState *s)
{
    CrimeTestHost *h = &s->pair.live.host;
    unsigned k = below(s, 40);

    if (chance(s, 50)) {
        pair_fail(&s->pair, CRIME_TEST_NEVER, h->reads + k, CRIME_TEST_NEVER);
    } else {
        pair_fail(&s->pair, CRIME_TEST_NEVER, CRIME_TEST_NEVER,
                  h->write_calls + below(s, 6));
    }
}

/* Break the staged command a little, optionally fail its commit, start it. */
static void perturb_start(QTestState *s, bool fail, unsigned banks)
{
    unsigned count = below(s, 3);

    for (unsigned n = 0; n < count; n++) {
        unsigned word = plain_words[below(s, ARRAY_SIZE(plain_words))];

        qtest_writel(s, DE + word, odd_value(s, 0));
    }
    if (chance(s, 40)) {
        /* Point a tile at another bank's page: aliases and overlaps. */
        unsigned bank = below(s, banks), other = below(s, banks);

        if (chance(s, 50)) {
            tile(s, bank, 1, page_for(bank, 0));
        } else {
            tile(s, bank, below(s, 2), page_for(other, below(s, 2)));
        }
    }
    if (fail) {
        inject_failure(s);
    }
    if (chance(s, 70)) {
        qtest_writel(s, DE + 0x9f0, rng32(s));
    } else {
        qtest_writel(s, DE + 0x874, xy(below(s, 64), below(s, 64)));
    }
    pair_fail(&s->pair, CRIME_TEST_NEVER, CRIME_TEST_NEVER,
              CRIME_TEST_NEVER);
}

/* Cases that stay in the qtest model: its pixel model checks them too. */
static void test_shapes_valid(void)
{
    for (unsigned n = 0; n < 40; n++) {
        QTestState *s;

        start_state(&s, 100 + n);
        for (unsigned i = 0; i < 25; i++) {
            Shape c = random_shape(s);

            shape_run(s, &c);
        }
        qtest_quit(s);
    }
}

static void test_shapes_perturbed(void)
{
    for (unsigned n = 0; n < 60; n++) {
        QTestState *s;

        start_state(&s, 500 + n);
        for (unsigned i = 0; i < 25; i++) {
            Shape c = random_shape(s);

            map_region(s, c.bank, c.bytes, c.x, c.y, c.x + c.width - 1,
                       c.y + c.height - 1);
            shape_memory(s, &c, NULL);
            shape_stage(s, &c);
            perturb_start(s, chance(s, 40), 3);
        }
        qtest_quit(s);
    }
}

/* 2D copies: source before destination per pixel, overlaps, aliased tiles. */
static void random_copy(QTestState *s)
{
    unsigned depth = below(s, 3), bytes = 1U << depth, bank = below(s, 3);
    unsigned sbank = chance(s, 60) ? bank : below(s, 3);
    unsigned x0 = 8 + below(s, 40), y0 = 8 + below(s, 40);
    unsigned x1 = x0 + below(s, 24), y1 = y0 + below(s, 12);
    unsigned sx = x0 + below(s, 9) - 4, sy = y0 + below(s, 9) - 4;
    unsigned lanes = chance(s, 70) ? 15 : below(s, 16);
    uint32_t draw = 0x200000 | 0x200 | 0x80 | lanes << 3;

    map_region(s, bank, bytes, 0, 0, 100, 100);
    map_region(s, sbank, bytes, 0, 0, 100, 100);
    for (unsigned bk = 0; bk < 2; bk++) {
        qtest_memset(s, (uint64_t)page_for(bk ? sbank : bank, 0) << 16,
                     rng32(s), 0x10000);
    }
    setup(s, modes[depth] | bank << 10, true);
    qtest_writel(s, DE, modes[depth] | sbank << 10);
    qtest_writel(s, DE + 0x18, draw);
    qtest_writel(s, DE + 0x1b0, below(s, 16));
    qtest_writel(s, DE + 0x1b8, chance(s, 50) ? UINT32_MAX : rng32(s));
    if (chance(s, 30)) {
        qtest_writel(s, DE + 0x50, xy(below(s, 4), below(s, 4)));
        qtest_writel(s, DE + 0x58, xy(below(s, 4), below(s, 4)));
    }
    if (chance(s, 25)) {
        /* Source and destination tiles share a page: forced overlap. */
        tile(s, sbank, 0, page_for(bank, 0));
    }
    rectangle(s, x0, y0, x1, y1, sx, sy);
}

static void test_copies(void)
{
    for (unsigned n = 0; n < 40; n++) {
        QTestState *s;

        start_state(&s, 900 + n);
        for (unsigned i = 0; i < 15; i++) {
            random_copy(s);
        }
        qtest_quit(s);
    }
}

static void test_copies_failing(void)
{
    for (unsigned n = 0; n < 30; n++) {
        QTestState *s;

        start_state(&s, 1300 + n);
        for (unsigned i = 0; i < 15; i++) {
            unsigned depth = below(s, 3), bank = below(s, 3);

            map_region(s, bank, 1U << depth, 0, 0, 100, 100);
            qtest_memset(s, (uint64_t)page_for(bank, 0) << 16, rng32(s),
                         0x10000);
            setup(s, modes[depth] | bank << 10, true);
            qtest_writel(s, DE + 0x18, 0x2002f8);
            qtest_writel(s, DE + 0x1b0, below(s, 16));
            inject_failure(s);
            rectangle(s, 20, 20, 20 + below(s, 8), 20 + below(s, 4),
                      30 + below(s, 8), 25);
            pair_fail(&s->pair, CRIME_TEST_NEVER, CRIME_TEST_NEVER,
                      CRIME_TEST_NEVER);
        }
        qtest_quit(s);
    }
}

/* Native triangles: blend, dither and every output format through pack. */
static void test_triangles_valid(void)
{
    for (unsigned n = 0; n < 40; n++) {
        QTestState *s;
        unsigned m = n % ARRAY_SIZE(out_modes);
        Shape c;

        start_state(&s, 1700 + n);
        c = pipeline_prepare(s, out_modes[m], m % 3);
        for (unsigned i = 0; i < 40; i++) {
            unsigned draw = TRIANGLE_DRAW;

            draw |= chance(s, 50) ? 0x400 : 0;
            draw |= chance(s, 40) ? 0x100 : 0;
            if (chance(s, 20)) {
                draw = (draw & ~0x78U) | below(s, 16) << 3;
            }
            pipeline_check(s, &c, out_modes[m], rng32(s), rng32(s),
                           below(s, 5) << 8 | below(s, 13) << 4 | below(s, 12),
                           draw | (chance(s, 30) ? 0x80 : 0), below(s, 16),
                           chance(s, 50) ? UINT32_MAX : rng32(s));
        }
        qtest_quit(s);
    }
}

static void random_triangle(QTestState *s, bool fail)
{
    unsigned m = below(s, ARRAY_SIZE(out_modes)), bank = below(s, 3);
    Shape c = triangle_prepare(s, bank, 0, 0);
    int vertex[3][2];
    unsigned order[3] = { 0, 1, 2 };
    uint32_t draw = TRIANGLE_DRAW | below(s, 2) << 10 | below(s, 2) << 8 |
                    below(s, 2) << 9 | below(s, 2) << 7 | below(s, 2) << 16;

    for (unsigned i = 0; i < 3; i++) {
        vertex[i][0] = (int)below(s, 400) - 40;
        vertex[i][1] = (int)below(s, 400) - 40;
    }
    for (unsigned i = 2; i > 0; i--) {
        unsigned j = below(s, i + 1), t = order[i];

        order[i] = order[j];
        order[j] = t;
    }
    qtest_writel(s, DE + 8, out_modes[m] | bank << 10);
    qtest_writel(s, DE + 0x1a0, rng32(s));
    qtest_writel(s, DE + 0x1a8, below(s, 5) << 8 | below(s, 13) << 4 |
                 below(s, 12));
    qtest_writel(s, DE + 0x1b0, below(s, 16));
    qtest_writel(s, DE + 0x1b8, chance(s, 50) ? UINT32_MAX : rng32(s));
    qtest_writel(s, DE + 0xd0, rng32(s));
    if (draw & 0x10000) {
        const int start[4] = { 10 * 4096, 20 * 4096, 30 * 4096, 40 * 4096 };
        const int dx[4] = { 4096, -8192, 12288, -4096 };
        const int dy[4] = { 8192, 4096, -4096, -8192 };

        pipeline_shade(s, start, dx, dy);
    }
    triangle_vertices(s, vertex, chance(s, 50) ? order : NULL, chance(s, 50));
    qtest_writel(s, DE + 0x18, draw);
    shape_memory(s, &c, NULL);
    perturb_start(s, fail, 3);
}

static void test_triangles_perturbed(void)
{
    for (unsigned n = 0; n < 60; n++) {
        QTestState *s;

        start_state(&s, 2100 + n);
        for (unsigned i = 0; i < 20; i++) {
            random_triangle(s, chance(s, 40));
        }
        qtest_quit(s);
    }
}

/* Depth and stencil, in the forms the qtest model covers. */
static SZCase random_sz(QTestState *s)
{
    SZCase v = sz_case();
    static const unsigned values[] = { 0, 1, 0x53, 254, 255 };

    v.draw = TRIANGLE_DRAW | below(s, 8);
    v.control = below(s, 8) << 25;
    v.stencil = values[below(s, 5)] << 24 | below(s, 256) << 16 |
                below(s, 8) << 12 |
                below(s, 6) << 8 | below(s, 6) << 4 | below(s, 6);
    v.mask = below(s, 256);
    v.start = (int64_t)(14 + below(s, 8)) * 4096;
    v.dx = ((int64_t)below(s, 5) - 2) * 2048;
    v.dy = ((int64_t)below(s, 5) - 2) * 2048;
    v.old = values[below(s, 5)] << 24 | below(s, 40);
    v.color = rng32(s);
    v.plane = chance(s, 60) ? UINT32_MAX : rng32(s);
    v.bank = below(s, 2);
    v.mode = chance(s, 60) ? 0x228 : 0x124;
    v.rectangle = chance(s, 40);
    if (v.rectangle) {
        v.dx = v.dy = 0;
    }
    return v;
}

static void test_depth_valid(void)
{
    for (unsigned n = 0; n < 30; n++) {
        QTestState *s;

        start_state(&s, 2700 + n);
        for (unsigned i = 0; i < 30; i++) {
            SZCase v = random_sz(s);

            sz_run(s, &v);
        }
        qtest_quit(s);
    }
}

static void test_depth_perturbed(void)
{
    for (unsigned n = 0; n < 40; n++) {
        QTestState *s;

        start_state(&s, 3100 + n);
        for (unsigned i = 0; i < 25; i++) {
            SZCase v = random_sz(s);
            Shape c = pipeline_prepare(s, v.mode, v.bank);
            unsigned wide = chance(s, 40) ? 140 : 3;

            map_region(s, 2, 4, 0, 0, 3, 3);
            sz_initialize(s, &c, v.old);
            sz_program(s, &v);
            if (wide > 3) {
                map_region(s, 2, 4, 0, 0, wide, 15);
                map_region(s, v.bank, 4, 0, 0, wide, 15);
            }
            if (v.rectangle) {
                qtest_writel(s, DE + 0x60, 0x03020000);
                qtest_writel(s, DE + 0x88, wide * 64);
                qtest_writel(s, DE + 0x8c, 3 * 64);
            } else if (wide > 3) {
                qtest_writel(s, DE + 0x88, wide * 32);
            }
            if (wide > 3 && chance(s, 60)) {
                /* Second tile onto the first, or colour onto a depth page. */
                unsigned way = below(s, 3);

                tile(s, way == 0 ? 2 : v.bank, 1,
                     page_for(way == 1 ? v.bank : 2, 0));
            }
            if (chance(s, 35)) {
                /* The depth bank and the colour bank share a page. */
                tile(s, 2, 0, page_for(v.bank, 0));
            }
            perturb_start(s, chance(s, 50), 3);
        }
        qtest_quit(s);
    }
}

static void test_refusals_reached(void)
{
    static const char *const reasons[] = {
        "primitive memory validation failed",
        "SZ memory validation failed",
        "validated source failed",
        "validated destination failed",
        "validated RAM write failed",
        "validated triangle read failed",
        "validated color write failed",
        "validated SZ write failed",
    };

    g_assert_cmpuint(shim_writes, >, 100000);
    for (unsigned i = 0; i < ARRAY_SIZE(reasons); i++) {
        if (!g_hash_table_contains(shim_reasons, reasons[i])) {
            g_test_message("refusal never reached: %s", reasons[i]);
            g_assert_not_reached();
        }
    }
}

static void test_wide_settings_checked(void)
{
    const char *name = NULL;
    uint64_t low = 0, high = 0;
    g_autofree char *saved = g_strdup(g_getenv("SGI_CRIME_WORKERS"));

    g_setenv("SGI_CRIME_WORKERS", "65", true);
    g_assert_false(sgi_crime_wide_check(&name, &low, &high));
    g_assert_cmpstr(name, ==, "SGI_CRIME_WORKERS");
    g_assert_cmpuint(low, ==, 1);
    g_assert_cmpuint(high, ==, 64);
    if (saved) {
        g_setenv("SGI_CRIME_WORKERS", saved, true);
    } else {
        g_unsetenv("SGI_CRIME_WORKERS");
    }
    g_assert_true(sgi_crime_wide_check(&name, &low, &high));
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/crime-engine/plan/wide-settings-checked",
                    test_wide_settings_checked);
    g_test_add_func("/crime-engine/plan/shapes-valid", test_shapes_valid);
    g_test_add_func("/crime-engine/plan/shapes-perturbed",
                    test_shapes_perturbed);
    g_test_add_func("/crime-engine/plan/copies", test_copies);
    g_test_add_func("/crime-engine/plan/copies-failing", test_copies_failing);
    g_test_add_func("/crime-engine/plan/triangles-valid",
                    test_triangles_valid);
    g_test_add_func("/crime-engine/plan/triangles-perturbed",
                    test_triangles_perturbed);
    g_test_add_func("/crime-engine/plan/depth-valid", test_depth_valid);
    g_test_add_func("/crime-engine/plan/depth-perturbed",
                    test_depth_perturbed);
    g_test_add_func("/crime-engine/plan/refusals-reached",
                    test_refusals_reached);
    return g_test_run();
}
