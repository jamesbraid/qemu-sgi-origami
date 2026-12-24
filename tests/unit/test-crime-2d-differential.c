/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * CRIME 2D drawing, colour transfers and GL commands on the live engine
 * and its frozen reference, built, broken and compared through the shim.
 */
#include "crime-qtest-shim.h"
#include "frozen_crime_engine.h"

static int render_test_main(int argc, char **argv);
#define main render_test_main
#include "../qtest/sgi-crime-render-test.c"
#undef main

enum {
    R_POINT, R_LINE, R_THICK, R_LINE_STIPPLE, R_RECT, R_RECT_STIPPLE,
    R_RECT_CLIPPED, R_RECT_ALPHA, R_COPY, R_UPLOAD, R_DOWNLOAD,
    R_COLOR_UP, R_COLOR_DOWN, R_COLOR_LINEAR,
    R_GL_POINT, R_GL_RECT, R_GL_SPAN, R_GL_TRI, R_GL_TEX,
    R_SZ_POINT, R_SZ_RECT, R_SZ_SPAN, R_SZ_TRI, R_SZ_TEX,
    R_GL_LINE, R_GL_AA, R_SZ_LINE, R_SZ_AA, R_COUNT,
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

/* Every tile of the three tiled banks, so a draw anywhere has RAM. */
static void map_all(QTestState *s)
{
    for (unsigned bank = 0; bank < 3; bank++) {
        for (unsigned index = 0; index < 256; index += 4) {
            uint64_t word = 0;

            for (unsigned i = 0; i < 4; i++) {
                word = word << 16 |
                       (0x8000 | page_for(bank, index + i));
            }
            qtest_writeq(s, RE + 0x1000 + bank * 0x200 + (index / 4) * 8,
                         word);
        }
    }
}

/* Four 64 KiB pages above the tiles' RAM that textures are read from. */
#define TEXTURE_PAGE 784

static void fill_textures(QTestState *s)
{
    g_autofree uint8_t *page = g_malloc(0x10000);

    for (unsigned n = 0; n < 4; n++) {
        for (unsigned i = 0; i < 0x10000; i += 4) {
            stl_be_p(page + i, pair_rng(&s->pair));
        }
        qtest_memwrite(s, (uint64_t)(TEXTURE_PAGE + n) << 16, page, 0x10000);
    }
}

/* The first tile of the depth and stencil bank, as the draws find it. */
static void fill_depth(QTestState *s)
{
    uint8_t row[512];

    for (unsigned y = 0; y < 128; y++) {
        for (unsigned i = 0; i < sizeof(row); i += 4) {
            uint32_t word = pair_rng(&s->pair);

            /* Stencil bytes at the ends of their range, for the counters. */
            if (word & 0x100) {
                word = (word & 0x00ffffff) | (word & 0x200 ? 0xff000000 :
                                              word & 0x400 ? 0xfe000000 :
                                              word & 0x800 ? 0x01000000 : 0);
            }
            stl_be_p(row + i, word);
        }
        qtest_memwrite(s, pixel_address(2, 0, y, 4), row, sizeof(row));
    }
}

static void start_state(QTestState **s, uint64_t seed)
{
    *s = start_indexed_state();
    (*s)->pair.seed = seed;
    map_all(*s);
    fill_textures(*s);
    fill_depth(*s);
}

static void unmap_tile(QTestState *s, unsigned bank, unsigned index)
{
    uint64_t address = RE + 0x1000 + bank * 0x200 + (index / 4) * 8;
    unsigned shift = 48 - (index % 4) * 16;

    qtest_writeq(s, address, qtest_readq(s, address) & ~(0x8000ULL << shift));
}

static uint32_t stipple_word(QTestState *s)
{
    unsigned first = below(s, 32), period = below(s, 4);

    return first << 24 | (first + below(s, 32 - first)) << 16 |
           below(s, period + 1) << 8 | period;
}

/* A draw mode with the bits a 2D shape admits, some at random. */
static uint32_t draw_bits(QTestState *s)
{
    return (0x2f8 & ~0x78U) | (chance(s, 70) ? 15 : below(s, 16)) << 3;
}

static void stage_shape(QTestState *s, unsigned kind)
{
    Shape c = shape_default();

    c.bytes = 1U << below(s, 3);
    c.bank = below(s, 3);
    c.x0 = 16 + below(s, 32);
    c.y0 = 16 + below(s, 32);
    c.x1 = 16 + below(s, 32);
    c.y1 = 16 + below(s, 32);
    c.draw = draw_bits(s);
    c.logic = below(s, 16);
    c.plane = chance(s, 50) ? UINT32_MAX : rng32(s);
    c.foreground = rng32(s);
    c.background = rng32(s);
    c.pattern = rng32(s);
    c.stipple_mode = stipple_word(s);
    switch (kind) {
    case R_POINT:
        c.primitive = 0x0007ffff;
        c.x1 = c.y1 = 65535;
        c.draw |= 0xe0000;
        c.stipple_mode = UINT32_MAX;
        break;
    case R_LINE:
    case R_THICK:
    case R_LINE_STIPPLE:
        c.primitive = 0x01000000 | below(s, 2) << 18 |
                      (kind == R_THICK ? 33 + below(s, 65) : below(s, 33));
        if (kind == R_LINE_STIPPLE) {
            c.draw |= 0x80000 | below(s, 2) << 17;
        }
        break;
    default:
        c.primitive = 0x03000000 | ((c.x1 < c.x0 ? 1 : 0) |
                                    (c.y1 >= c.y0 ? 2 : 0)) << 16;
        if (kind == R_RECT_STIPPLE) {
            c.draw |= 0x40000 | below(s, 2) << 17;
        }
        break;
    }
    if (kind == R_RECT_CLIPPED) {
        unsigned slot = below(s, 5);

        c.draw |= 0x100000;
        c.scissor = bounds(10 + below(s, 10), 10 + below(s, 10),
                           30 + below(s, 20), 30 + below(s, 20));
        c.clip = (1U << (5 + slot)) | (below(s, 2) << slot);
        c.screen = bounds(20 + below(s, 8), 20 + below(s, 8),
                          36 + below(s, 8), 36 + below(s, 8));
    }
    if (kind == R_RECT_ALPHA) {
        c.bytes = 4;
        c.draw |= 0x800;
    }
    if (chance(s, 25)) {
        c.origin_x = below(s, 40);
        c.origin_y = below(s, 40);
    }
    if (chance(s, 12) && kind != R_POINT) {
        c.indexed = true;
    }
    shape_stage(s, &c);
    if (kind == R_RECT_ALPHA) {
        qtest_writel(s, DE + 0x198, below(s, 8) << 8 | below(s, 256));
    }
}

static void stage_copy(QTestState *s)
{
    unsigned depth = below(s, 3), bank = below(s, 3);
    unsigned sbank = chance(s, 60) ? bank : below(s, 3);
    unsigned x0 = 8 + below(s, 40), y0 = 8 + below(s, 40);
    unsigned x1 = x0 + below(s, chance(s, 20) ? 200 : 24);
    unsigned y1 = y0 + below(s, 12);
    unsigned sx = x0 + below(s, 9) - 4, sy = y0 + below(s, 9) - 4;

    if (chance(s, 15)) {
        sx = 2040 + below(s, 16);
        sy = 2040 + below(s, 16);
    }
    setup(s, modes[depth] | bank << 10, true);
    qtest_writel(s, DE, modes[depth] | sbank << 10);
    qtest_writel(s, DE + 0x18, 0x200000 | 0x200 | 0x80 | draw_bits(s) |
                 (chance(s, 20) ? 0x100000 : 0));
    qtest_writel(s, DE + 0x1b0, below(s, 16));
    qtest_writel(s, DE + 0x1b8, chance(s, 50) ? UINT32_MAX : rng32(s));
    qtest_writeq(s, DE + 0x48, bounds(below(s, 20), below(s, 20),
                                      30 + below(s, 60), 30 + below(s, 60)));
    if (chance(s, 30)) {
        qtest_writel(s, DE + 0x50, xy(below(s, 4), below(s, 4)));
        qtest_writel(s, DE + 0x58, xy(below(s, 4), below(s, 4)));
    }
    qtest_writel(s, DE + 0x60, 0x03000000 | ((x1 < x0 ? 1 : 0) |
                                             (y1 >= y0 ? 2 : 0)) << 16);
    qtest_writel(s, DE + 0x70, xy(x0, y0));
    qtest_writel(s, DE + 0x74, xy(x1, y1));
    qtest_writel(s, DE + 0xa0, xy(sx, sy));
}

static void stage_transfer(QTestState *s, bool download)
{
    DeTransfer c = de_transfer_default(download, below(s, 3), below(s, 2),
                                       chance(s, 50) ? 1 : 4, below(s, 4));
    static const uint32_t addresses[] = {
        0x1ffd, 0xffd, 0x1000, 0x3fff0, 0x1fff8, 0x7ff8, 0x0, 0x2ff00,
    };

    c.width = 1 + below(s, 24);
    c.height = 1 + below(s, 6);
    c.gx = 100 + below(s, 60);
    c.gy = 100 + below(s, 60);
    c.tx = 100 + below(s, 60);
    c.ty = 100 + below(s, 60);
    c.address = addresses[below(s, ARRAY_SIZE(addresses))];
    c.pitch = c.width + below(s, 200);
    c.p[0x18 / 4] = 0x200000 | draw_bits(s) | (chance(s, 20) ? 0x100000 : 0);
    c.p[0x1b0 / 4] = below(s, 16);
    c.p[0x1b8 / 4] = chance(s, 50) ? UINT32_MAX : rng32(s);
    c.p[0x48 / 4] = bounds(c.gx + below(s, 4), c.gy + below(s, 2),
                           c.gx + 4 + below(s, 20), c.gy + 3 + below(s, 4));
    de_transfer_geometry(&c);
    de_transfer_prepare(s, &c);
}

/* An address in the 32 pages of a linear bank, often by a page edge. */
static uint32_t color_address(QTestState *s, unsigned bytes, unsigned pixels)
{
    uint32_t span = bytes * pixels + 8;

    if (chance(s, 40)) {
        return (below(s, 30) << 12) + 0x1000 - 1 - below(s, span);
    }
    return below(s, 0x20000 - 4 * span);
}

/* A colour transfer; `kind` says which side is linear, `wide` forces a row. */
static void stage_color(QTestState *s, unsigned kind, unsigned wide)
{
    unsigned sf = below(s, 4), df = below(s, 4);
    unsigned sb = color_formats[sf].bytes, db = color_formats[df].bytes;
    unsigned width = wide ? wide : 1 + below(s, chance(s, 12) ? 140 : 5);
    unsigned height = wide ? 1 : 1 + below(s, chance(s, 12) ? 30 : 4);
    unsigned direction = below(s, 4), bank = below(s, 3);
    unsigned xa = 4 + below(s, 30), ya = 4 + below(s, 30);
    unsigned xb = xa + width - 1, yb = ya + height - 1;
    unsigned sx = xa + below(s, 8), sy = ya + below(s, 8);
    unsigned linear_a = 4 + below(s, 2);
    unsigned slot = below(s, 5);
    uint32_t draw = 0x200078 | (chance(s, 40) ? 0x80 : 0) |
                    (chance(s, 40) ? 0x200 : 0) |
                    (chance(s, 30) ? 0x100000 : 0);
    bool dx = direction & 1, up = direction & 2;

    color_map_linear(s);
    setup(s, color_formats[df].mode, true);
    qtest_writel(s, DE, color_formats[sf].mode |
                 (kind == R_COLOR_DOWN ? bank : linear_a) << 10);
    qtest_writel(s, DE + 8, color_formats[df].mode |
                 (kind == R_COLOR_UP ? bank : 9 - linear_a) << 10);
    qtest_writel(s, DE + 0x18, draw);
    qtest_writel(s, DE + 0x1b0, below(s, 16));
    qtest_writel(s, DE + 0x1b8, chance(s, 40) ? UINT32_MAX : rng32(s));
    qtest_writeq(s, DE + 0x48, bounds(xa + below(s, 3), ya + below(s, 3),
                                      xb + below(s, 3), yb + below(s, 3)));
    if (chance(s, 25)) {
        qtest_writel(s, DE + 0x10, (1U << (5 + slot)) | below(s, 2) << slot);
        qtest_writeq(s, DE + 0x20 + 8 * slot,
                     bounds(xa + below(s, 4), ya + below(s, 4),
                            xb + below(s, 4), yb + below(s, 4)));
    }
    qtest_writel(s, DE + 0x60, 0x03000000 | (dx ? 0x10000 : 0) |
                 (up ? 0x20000 : 0));
    qtest_writel(s, DE + 0x70, xy(dx ? xb : xa, up ? ya : yb));
    qtest_writel(s, DE + 0x74, xy(dx ? xa : xb, up ? yb : ya));
    if (kind == R_COLOR_DOWN) {
        qtest_writel(s, DE + 0xa0, xy(sx, sy));
        qtest_writel(s, DE + 0xa8, 1);
        qtest_writel(s, DE + 0xac, 1);
    } else {
        qtest_writel(s, DE + 0xa0, color_address(s, sb, width * height));
        qtest_writel(s, DE + 0xa8, sb);
        qtest_writel(s, DE + 0xac, sb + (chance(s, 70) ? below(s, 4) : 0));
    }
    if (kind != R_COLOR_UP) {
        qtest_writel(s, DE + 0xb0, color_address(s, db, width * height));
        qtest_writel(s, DE + 0xb4, db);
    }
}

/* A GL vertex field: a pixel offset in 64ths, in any of the three encodings. */
static uint32_t gl_field_value(QTestState *s, bool whole)
{
    static const uint32_t prefixes[] = { 0, 0x00800000, 0x48000000 };
    static const unsigned ties[] = { 0, 1, 31, 32, 33, 63 };
    unsigned pixels = chance(s, 80) ? below(s, 60) :
                      chance(s, 50) ? 2040 + below(s, 16) : below(s, 8192);
    unsigned fraction = whole || chance(s, 30) ? 0 :
                        ties[below(s, ARRAY_SIZE(ties))];

    return prefixes[chance(s, 85) ? 0 : below(s, 3)] + pixels * 64 + fraction;
}

static void stage_gl(QTestState *s, unsigned kind)
{
    static const unsigned modes[] = {
        0x228, 0x229, 0x218, 0x219, 0x124, 0x125, 0x224, 0x225, 0x226, 0x227,
    };
    unsigned mode = modes[below(s, ARRAY_SIZE(modes))] | below(s, 3) << 10;
    unsigned direction = below(s, 4), slot = below(s, 5);
    uint32_t draw = 0x400000 | below(s, 16) << 3 |
                    (chance(s, 30) ? 0x80 : 0) | (chance(s, 40) ? 0x200 : 0) |
                    (chance(s, 40) ? 0x400 : 0) | (chance(s, 40) ? 0x800 : 0) |
                    (chance(s, 30) ? 0x100 : 0) |
                    (chance(s, 30) ? 0x100000 : 0);
    uint32_t x0 = gl_field_value(s, kind != R_GL_POINT);
    uint32_t y0 = gl_field_value(s, kind != R_GL_POINT);
    uint32_t x1 = x0 + 64 * below(s, 24) * (direction & 1 ? -1 : 1);
    uint32_t y1 = kind == R_GL_SPAN ? y0 :
                  y0 + 64 * below(s, 6) * (direction & 2 ? 1 : -1);
    unsigned ox = chance(s, 50) ? 0 : below(s, 40);
    unsigned oy = chance(s, 50) ? 0 : below(s, 40);

    if (chance(s, 15)) {
        ox = (uint16_t)-below(s, 40);
        oy = (uint16_t)-below(s, 40);
    }
    if (kind == R_GL_SPAN) {
        draw |= 0x40000 | (chance(s, 50) ? 0x20000 : 0);
    }
    setup(s, mode, false);
    qtest_writel(s, DE, 0);
    qtest_writel(s, DE + 0x18, draw);
    qtest_writel(s, DE + 0x58, xy(ox, oy));
    qtest_writel(s, DE + 0x60, kind == R_GL_POINT ? 0 :
                 0x03000000 | direction << 16 | (kind == R_GL_SPAN ?
                                                 0x40000 : 0));
    qtest_writeq(s, DE + 0x80, (uint64_t)x0 << 32 | y0);
    qtest_writeq(s, DE + 0x88, (uint64_t)x1 << 32 | y1);
    qtest_writel(s, DE + 0xc0, stipple_word(s));
    qtest_writel(s, DE + 0xc4, rng32(s));
    qtest_writel(s, DE + 0xd0, rng32(s));
    qtest_writel(s, DE + 0xd8, rng32(s));
    qtest_writel(s, DE + 0x198, below(s, 8) << 8 | below(s, 256));
    qtest_writel(s, DE + 0x1a0, rng32(s));
    qtest_writel(s, DE + 0x1a8, below(s, 5) << 8 | below(s, 13) << 4 |
                 below(s, 12));
    qtest_writel(s, DE + 0x1b0, below(s, 16));
    qtest_writel(s, DE + 0x1b8, chance(s, 40) ? UINT32_MAX : rng32(s));
    qtest_writeq(s, DE + 0x48, bounds(below(s, 30), below(s, 30),
                                      20 + below(s, 80), 20 + below(s, 80)));
    if (chance(s, 30)) {
        qtest_writel(s, DE + 0x10, (1U << (5 + slot)) | below(s, 2) << slot);
        qtest_writeq(s, DE + 0x20 + 8 * slot,
                     bounds(below(s, 30), below(s, 30),
                            20 + below(s, 60), 20 + below(s, 60)));
    }
}

/* A 21-bit shade start or slope, with junk above bit 20 now and then. */
static uint32_t shade_value(QTestState *s)
{
    switch (below(s, 5)) {
    case 0:
        return 0;
    case 1:
        return (below(s, 256) << 12) | below(s, 4096);
    case 2:
        return -(below(s, 1 << 14));
    case 3:
        return rng32(s) & 0x1fffff;
    default:
        return rng32(s);
    }
}

static const unsigned shade_registers[] = {
    0xe0, 0xe4, 0xe8, 0xec, 0xf0, 0xf4, 0xf8, 0xfc, 0x100, 0x104, 0x108,
    0x10c,
};

/* Three vertices of a triangle, some collinear or repeated. */
static void stage_triangle_vertices(QTestState *s, bool small)
{
    static const uint32_t prefixes[] = { 0, 0x00800000, 0x48000000 };
    static const unsigned ties[] = { 0, 1, 31, 32, 33, 63 };
    bool wide = !small && chance(s, 4);
    uint32_t v[3][2];

    /* Small triangles, so the plan stays small; a wide one is short. */
    for (unsigned i = 0; i < 3; i++) {
        for (unsigned axis = 0; axis < 2; axis++) {
            unsigned pixels = below(s, small ? 14 : 50);

            if (wide && !axis) {
                pixels = 2000 + below(s, 60);
            }
            v[i][axis] = prefixes[chance(s, 85) ? 0 : below(s, 3)] +
                         pixels * 64 +
                         (chance(s, 60) ? 0 : ties[below(s, ARRAY_SIZE(ties))]);
        }
    }
    if (chance(s, 8)) {
        v[2][0] = v[1][0];
        v[2][1] = v[1][1];
    } else if (chance(s, 8)) {
        v[2][0] = 2 * v[1][0] - v[0][0];
        v[2][1] = 2 * v[1][1] - v[0][1];
    }
    for (unsigned i = 0; i < 3; i++) {
        qtest_writeq(s, DE + 0x80 + 8 * i, (uint64_t)v[i][0] << 32 | v[i][1]);
    }
}

static void stage_triangle(QTestState *s, bool small)
{
    uint32_t draw = qtest_readl(s, DE + 0x18) & ~0x800U;

    qtest_writel(s, DE + 0x18, draw | (chance(s, 60) ? 0x10000 : 0));
    qtest_writel(s, DE + 0x60, 0x02000000 | below(s, 4) << 16 |
                 (chance(s, 50) ? 0x40000 : 0));
    stage_triangle_vertices(s, small);
    for (unsigned i = 0; i < ARRAY_SIZE(shade_registers); i++) {
        qtest_writel(s, DE + shade_registers[i], shade_value(s));
    }
}

/*
 * A GL line between two points in 64ths of a pixel, thin to 8 wide, with
 * stipple, shading and alpha; an anti-aliased one has no stipple.
 */
static void stage_line(QTestState *s, bool aa)
{
    uint32_t draw = qtest_readl(s, DE + 0x18) & ~0x4000U;
    int64_t v[2][2], along, across;
    uint32_t slope;

    for (unsigned i = 0; i < 2; i++) {
        for (unsigned axis = 0; axis < 2; axis++) {
            v[i][axis] = (int64_t)below(s, chance(s, 6) ? 2100 : 40) * 64 +
                         (chance(s, 70) ? below(s, 64) : 0);
        }
    }
    if (chance(s, 6)) {
        v[1][0] = v[0][0];
        v[1][1] = v[0][1];
    } else if (chance(s, 15)) {
        v[1][chance(s, 50)] = v[0][chance(s, 50)];
    }
    along = v[1][0] - v[0][0];
    across = v[1][1] - v[0][1];
    if (llabs(along) < llabs(across)) {
        int64_t swap = along;

        along = across;
        across = swap;
    }
    slope = (uint16_t)(along ? across * 16384 / along : 0);
    draw |= chance(s, 40) ? 0x10000 : 0;
    draw |= aa ? 0x1000 : (chance(s, 40) ? 0x80000 : 0);
    qtest_writel(s, DE + 0x18, draw);
    qtest_writel(s, DE + 0x60, 0x01000000 | below(s, 320));
    qtest_writeq(s, DE + 0x80, (uint64_t)v[0][0] << 32 | v[0][1]);
    qtest_writeq(s, DE + 0x88, (uint64_t)v[1][0] << 32 | v[1][1]);
    qtest_writel(s, DE + 0x190, (chance(s, 90) ? slope : (uint16_t)rng32(s)) <<
                 16 | below(s, 1 << 14));
    qtest_writel(s, DE + 0x194, (1 + below(s, 64)) << 8 | (1 + below(s, 64)));
    for (unsigned i = 0; i < ARRAY_SIZE(shade_registers); i++) {
        qtest_writel(s, DE + shade_registers[i], shade_value(s));
    }
}

/* A signed value of up to `range` either way, as a plane word. */
static uint64_t plane_word(QTestState *s, int64_t range)
{
    uint64_t r = ((uint64_t)rng32(s) << 32 | rng32(s)) % (2 * range);

    return (r - range) + 0x800;
}

static void texture_tlb(QTestState *s)
{
    for (unsigned w = 0; w < 28; w++) {
        uint64_t word = 0;

        for (unsigned i = 0; i < 4; i++) {
            word = word << 16 | (chance(s, 4) ? 0 :
                                 0x8000 | (TEXTURE_PAGE + below(s, 4)));
        }
        qtest_writeq(s, RE + 0x1600 + 8 * w, word);
    }
}

/* The frozen copy refuses decal on kinds 5 to 8; the live sampler draws it. */
static uint32_t not_live_only_texture(uint32_t mode)
{
    unsigned kind = mode >> 20 & 15;

    return (mode & 3) == 1 && kind >= 5 && kind <= 8 ? mode & ~3U : mode;
}

/*
 * A texture state of the shape the sampler models, with the dimensions and
 * plane words at random; `alpha` makes the triangle a texture-alpha one.
 */
static void stage_texture(QTestState *s, bool alpha, unsigned format)
{
    static const unsigned alpha_modes[] = { 0x228, 0x226, 0x227 };
    unsigned u = below(s, 4), v = chance(s, 70) ? u : below(s, 4);
    unsigned d = MAX(u, v), depth = 1 + below(s, 2);
    unsigned kind = depth == 2 || chance(s, 40) ? 1 + below(s, 2) :
                    4 + below(s, 5);
    unsigned min = chance(s, 92) ? below(s, 6) : 6 + below(s, 2);
    int64_t unit = INT64_C(1) << 43;
    uint32_t draw = qtest_readl(s, DE + 0x18) & ~0x800U;
    uint32_t mode = kind << 20 | depth << 18 | (10 - d) << 14 | d << 10 |
                    min << 7 | below(s, 2) << 6 | below(s, 4) << 4 |
                    below(s, 4) << 2 | below(s, 4);

    if (alpha) {
        /* A texture-alpha triangle takes no shade, depth or blend. */
        draw = 0x400000 | 0x78 | 0x800 | (draw & 0x100380);
        qtest_writel(s, DE + 8, (qtest_readl(s, DE + 8) & ~0x3ffU) |
                     alpha_modes[format % ARRAY_SIZE(alpha_modes)]);
    }
    qtest_writel(s, DE + 0x18, draw | 0x8000);
    qtest_writel(s, DE + 0x110, not_live_only_texture(mode));
    qtest_writeq(s, DE + 0x118, (uint64_t)(10 - u) << 44 |
                 (uint64_t)(10 - v) << 40 | (uint64_t)u << 36 |
                 (uint64_t)v << 32 | (uint64_t)((1U << (u + 4)) - 1) << 16 |
                 ((1U << (v + 4)) - 1));
    qtest_writeq(s, DE + 0x120, plane_word(s, 3 * unit));
    qtest_writeq(s, DE + 0x128, plane_word(s, 3 * unit));
    qtest_writel(s, DE + 0x130, chance(s, 90) ? 0x20000800 :
                 rng32(s));
    qtest_writel(s, DE + 0x134, chance(s, 95) ? below(s, 4) : rng32(s));
    for (unsigned offset = 0x138; offset <= 0x150; offset += 8) {
        qtest_writeq(s, DE + offset,
                     chance(s, 30) ? 0 : plane_word(s, unit >> below(s, 6)));
    }
    qtest_writel(s, DE + 0x158, chance(s, 50) ? 0 : rng32(s) >> 4);
    qtest_writel(s, DE + 0x15c, chance(s, 50) ? 0 : rng32(s) >> 4);
    qtest_writel(s, DE + 0x160, rng32(s));
    qtest_writel(s, DE + 0x168, rng32(s));
    texture_tlb(s);
}

/*
 * Depth and stencil state of the engine's shape, with control, stencil
 * and plane words varied and now and then outside it.
 */
static void stage_depth(QTestState *s, bool triangle)
{
    uint32_t draw = qtest_readl(s, DE + 0x18);
    unsigned bits = chance(s, 70) ? 4 | below(s, 2) : 1;
    bool tag = chance(s, 12);
    uint32_t control = below(s, 8) << 25 | (rng32(s) & 0xffffff) |
                       (tag ? 0x1000000 : 0);
    uint32_t stencil = rng32(s) & 0xff77f777;
    int64_t unit = INT64_C(1) << 12;
    int64_t limit = INT64_C(1) << 36;
    int64_t slope = triangle && chance(s, 85) ? unit << below(s, 18) : 0;

    if (chance(s, 50)) {
        bits |= 2;
    }
    if (tag) {
        bits = 5 | (chance(s, 50) ? 2 : 0);
        stencil = below(s, 256) << 24 | 0xff0000 |
                  (chance(s, 50) ? 5 : 7) << 12 |
                  (chance(s, 50) ? 0 : 2) << 4 | 2;
    }
    if (chance(s, 3)) {
        control |= 0xe0000000U;
    }
    if (chance(s, 3)) {
        stencil |= 0x8000;
    }
    qtest_writel(s, DE + 0x18, draw | bits);
    qtest_writel(s, DE + 0x1c0, control);
    qtest_writel(s, DE + 0x1e0, stencil);
    qtest_writel(s, DE + 0x1e8, tag ? (bits & 2 ? 255 : 0) :
                 chance(s, 95) ? below(s, 256) : rng32(s));
    qtest_writeq(s, DE + 0x1c8,
                 chance(s, 90) ? (int64_t)below(s, 1 << 24) * unit - 4 * unit :
                 chance(s, 50) ? limit + 4096 * (int64_t)below(s, 3) - 4096 :
                 -limit - 8192 * (int64_t)below(s, 2));
    qtest_writeq(s, DE + 0x1d0, chance(s, 5) ? limit * 3 : slope);
    qtest_writeq(s, DE + 0x1d8, chance(s, 5) ? -limit * 2 :
                 chance(s, 50) ? -slope : slope >> 3);
    if (triangle && chance(s, 25)) {
        /* An alpha-tested triangle: valid only into an RGBA buffer. */
        qtest_writel(s, DE + 0x18, qtest_readl(s, DE + 0x18) | 0x800);
        if (chance(s, 60)) {
            qtest_writel(s, DE + 8, (qtest_readl(s, DE + 8) & ~0x3ffU) |
                         0x228);
        }
    }
    if (triangle && (qtest_readl(s, DE + 0x18) & 0x800) &&
        (qtest_readl(s, DE + 8) & 0x3fe) == 0x226) {
        /* The reference refuses depth with alpha in a split buffer. */
        qtest_writel(s, DE + 8, (qtest_readl(s, DE + 8) & ~0x3ffU) | 0x228);
    }
}

static void stage(QTestState *s, unsigned kind)
{
    switch (kind) {
    case R_GL_LINE:
    case R_GL_AA:
        stage_gl(s, R_GL_RECT);
        stage_line(s, kind == R_GL_AA);
        break;
    case R_SZ_LINE:
    case R_SZ_AA:
        stage(s, kind - R_SZ_LINE + R_GL_LINE);
        stage_depth(s, kind == R_SZ_LINE);
        break;
    case R_SZ_POINT:
    case R_SZ_RECT:
    case R_SZ_SPAN:
        stage(s, kind - R_SZ_POINT + R_GL_POINT);
        stage_depth(s, false);
        break;
    case R_SZ_TRI:
        stage(s, R_GL_TRI);
        stage_depth(s, true);
        break;
    case R_SZ_TEX:
        stage(s, R_GL_TEX);
        stage_depth(s, true);
        break;
    case R_GL_TRI:
        stage_gl(s, R_GL_RECT);
        stage_triangle(s, false);
        break;
    case R_GL_TEX:
        stage_gl(s, R_GL_RECT);
        stage_triangle(s, true);
        stage_texture(s, chance(s, 30), below(s, 3));
        break;
    case R_GL_POINT:
    case R_GL_RECT:
    case R_GL_SPAN:
        stage_gl(s, kind);
        break;
    case R_COLOR_UP:
    case R_COLOR_DOWN:
    case R_COLOR_LINEAR:
        stage_color(s, kind, 0);
        break;
    case R_COPY:
        stage_copy(s);
        break;
    case R_UPLOAD:
    case R_DOWNLOAD:
        stage_transfer(s, kind == R_DOWNLOAD);
        break;
    default:
        stage_shape(s, kind);
        break;
    }
}

static uint32_t coordinate(QTestState *s)
{
    static const unsigned edge[] = { 0, 1, 127, 128, 511, 512, 2047, 2048 };

    return chance(s, 70) ? below(s, 140) : edge[below(s, ARRAY_SIZE(edge))];
}

/* A vertex word; one axis may be large, never both, so plans stay small. */
static uint32_t vertex_value(QTestState *s)
{
    unsigned x = coordinate(s), y = coordinate(s);

    if (x > 300 && y > 300) {
        y = below(s, 100);
    }
    if (chance(s, 3)) {
        x = 0xffff;
        y = below(s, 100);
    }
    return xy(x, y);
}

static uint32_t mode_value(QTestState *s)
{
    uint32_t mode = below(s, 8) << 10 | below(s, 4) << 8 | below(s, 16) << 4 |
                    below(s, 4) << 2;

    if (chance(s, 10)) {
        mode |= below(s, 4);
    }
    if (chance(s, 10)) {
        mode |= rng32(s) & 0xffffe000U;
    }
    return mode;
}

/* Modes only the live engine draws: ABGR, and 16-bit or 8-in-16 index. */
static uint32_t not_live_only(uint32_t mode)
{
    unsigned depth = mode >> 2 & 3, word = mode >> 8 & 3, low = mode & 3;

    if ((mode >> 10 & 7) < 3 && !(mode >> 4 & 15) && word == 1 &&
        ((depth == 0 && low != 1) || (depth == 1 && !low))) {
        mode |= 0x10;
    }
    if ((mode & 0x3ff) == 0x238) {
        mode |= 0x40; /* a reserved pixel type */
    }
    return mode;
}

/*
 * The live engine ignores the dither bit on a tiled colour index and the
 * reference refuses it, so a state never holds both.
 */
static bool tiled_index(uint32_t mode)
{
    return !(mode >> 4 & 15) && (mode >> 10 & 7) < 3;
}

static bool live_has_dither(QTestState *s)
{
    return s->pair.live.e.render.parameter[0x18 / 4] & 0x100;
}

static uint64_t box_value(QTestState *s)
{
    unsigned x0 = below(s, 80), y0 = below(s, 80);

    if (chance(s, 20)) {
        return ((uint64_t)rng32(s) << 32) | rng32(s);
    }
    return bounds(x0, y0, chance(s, 85) ? x0 + below(s, 60) : below(s, 80),
                  chance(s, 85) ? y0 + below(s, 60) : below(s, 80));
}

static uint32_t step_value(QTestState *s)
{
    static const uint32_t steps[] = {
        0, 1, 2, 4, 5, 0xfffffff, 0x10000000, 0x10000001, 0xffffffff,
    };

    return chance(s, 75) ? steps[below(s, ARRAY_SIZE(steps))] : below(s, 300);
}

static uint32_t address_value(QTestState *s)
{
    static const uint32_t addresses[] = {
        0, 0xfff, 0x1000, 0x1ffd, 0x1ffff, 0x20000, 0x3ffff, 0x7ffffff0,
        0xfffffff0, 0xffffffff,
    };

    return chance(s, 40) ? xy(below(s, 300), below(s, 300)) :
           addresses[below(s, ARRAY_SIZE(addresses))];
}

static uint32_t primitive_value(QTestState *s, uint32_t base)
{
    static const unsigned widths[] = { 0, 1, 31, 32, 33, 64, 65, 97 };

    switch (below(s, 4)) {
    case 0:
        return base ^ (1U << (16 + below(s, 16)));
    case 1:
        return (base & ~0xffffU) | widths[below(s, ARRAY_SIZE(widths))];
    case 2:
        return (rng32(s) & ~0xffffU) | widths[below(s, ARRAY_SIZE(widths))];
    default:
        return (base & 0xff000000U) | (rng32(s) & 0xff0000U);
    }
}

/* A value for register `offset` that tests one admission check. */
static uint64_t flip_value(QTestState *s, unsigned offset, uint32_t base)
{
    switch (offset) {
    case 0x000:
    case 0x008:
    {
        uint32_t mode = not_live_only(chance(s, 30) ?
                                      base ^ (1U << below(s, 14)) :
                                      mode_value(s));

        return tiled_index(mode) && live_has_dither(s) ? mode | 0x10 : mode;
    }
    case 0x010:
        return chance(s, 50) ? below(s, 0x800) :
               (1U << (5 + below(s, 5))) | below(s, 32) | below(s, 8) << 5;
    case 0x018: {
        uint32_t draw = base ^ (1U << below(s, 23)) ^
                        (chance(s, 25) ? 1U << below(s, 23) : 0);

        if (tiled_index(s->pair.live.e.render.parameter[0]) ||
            tiled_index(s->pair.live.e.render.parameter[0x08 / 4])) {
            draw &= ~0x100U;
        }
        return draw;
    }
    case 0x020: case 0x028: case 0x030: case 0x038: case 0x040: case 0x048:
        return box_value(s);
    case 0x050:
    case 0x058: {
        static const uint32_t words[] = {
            0, 1, 0x10001, 0xff00ff, 0x7ff07ff, 0x8000, 0x80000000,
            0x80008000, 0xffffffff, 0x8000ffff,
        };

        return chance(s, 60) ? words[below(s, ARRAY_SIZE(words))] :
               xy(below(s, 2100), below(s, 2100));
    }
    case 0x060:
        return primitive_value(s, base);
    case 0x070: case 0x074: case 0x078:
        return vertex_value(s);
    case 0x0a0: case 0x0b0:
        return address_value(s);
    case 0x0a8: case 0x0ac: case 0x0b4:
        return step_value(s);
    case 0x0c0:
        return chance(s, 50) ? stipple_word(s) :
               chance(s, 50) ? rng32(s) : base ^ (1U << below(s, 32));
    case 0x0e0: case 0x0e4: case 0x0e8: case 0x0ec: case 0x0f0: case 0x0f4:
    case 0x0f8: case 0x0fc: case 0x100: case 0x104: case 0x108: case 0x10c:
        return shade_value(s);
    case 0x080: case 0x084: case 0x088: case 0x08c: case 0x090: case 0x094:
        return chance(s, 85) ? gl_field_value(s, false) : rng32(s);
    case 0x198:
        return below(s, 16) << 8 | below(s, 256);
    case 0x1a8:
        return chance(s, 70) ?
               below(s, 5) << 8 | below(s, 13) << 4 | below(s, 12) :
               rng32(s) & (chance(s, 50) ? 0x1fff : UINT32_MAX);
    case 0x1b0:
        return chance(s, 80) ? below(s, 16) : below(s, 20);
    case 0x1b8:
        return chance(s, 30) ? 0 : chance(s, 30) ? UINT32_MAX : rng32(s);
    default:
        return rng32(s);
    }
}

static const unsigned flip_offsets[] = {
    0x000, 0x008, 0x010, 0x018, 0x020, 0x028, 0x030, 0x038, 0x040, 0x048,
    0x050, 0x058, 0x060, 0x070, 0x074, 0x078, 0x080, 0x084, 0x088, 0x08c,
    0x0a0, 0x0a8, 0x0ac, 0x0b0, 0x0b4, 0x0c0, 0x0c4, 0x0d0, 0x0d8, 0x198,
    0x090, 0x094, 0x190, 0x194, 0x0e0, 0x0e4, 0x0e8, 0x0ec, 0x0f0, 0x0f4,
    0x0f8, 0x0fc,
    0x100, 0x104, 0x108, 0x10c, 0x110, 0x118, 0x120, 0x128, 0x130, 0x134,
    0x138, 0x140, 0x148, 0x150, 0x158, 0x15c, 0x160, 0x168,
    0x1a0, 0x1a8, 0x1b0, 0x1b8, 0x1c0, 0x1c8, 0x1d0, 0x1d8, 0x1e0, 0x1e8,
    0x1d0, 0x1d8, 0x1e0, 0x1e8,
};

/* The 64-bit texture and depth registers: formats and plane words. */
static bool texture_wide(unsigned offset)
{
    return offset == 0x118 || offset == 0x120 || offset == 0x128 ||
           (offset >= 0x138 && offset <= 0x150 && !(offset & 4)) ||
           offset == 0x1c8 || offset == 0x1d0 || offset == 0x1d8;
}

/* The live engine draws more alpha-tested triangles than the reference. */
static uint64_t not_live_only_alpha(QTestState *s, unsigned offset,
                                    uint64_t value)
{
    uint64_t p[128];
    uint32_t draw, dst;
    bool texture_alpha, rgba32, split;

    memcpy(p, s->pair.live.e.render.parameter, sizeof(p));
    if (offset == 0x08 || offset == 0x18 || offset == 0x60) {
        p[offset / 4] = value;
    }
    draw = p[0x18 / 4];
    dst = p[0x08 / 4];
    texture_alpha = (draw & 0x408800) == 0x408800 &&
        !(draw & (0x10000 | 0xe0000 | 0x200000 | 0x4000 | 0x1000 |
                  0x2000 | 0x400 | 5));
    rgba32 = (dst & 0x3ff) == 0x228;
    split = (dst & 0x3fe) == 0x226;
    if ((p[0x60 / 4] >> 24) != 2 || !(draw & 0x800) ||
        !(rgba32 || split) ||
        (rgba32 && ((draw & 5) || texture_alpha)) ||
        (split && texture_alpha && !(draw & 2))) {
        return value;
    }
    return offset == 0x18 ? value & ~0x800ULL :
           offset == 0x08 ? (value & ~0x3ffULL) | 0x124 :
           offset == 0x60 ? value & ~0x2000000ULL : value;
}

static void write_register(QTestState *s, unsigned offset, uint64_t value)
{
    if (offset == 0x1c0 && ((uint32_t)value >> 28) == 0xf) {
        /* The live engine takes depth bits 31:28 all set; the reference not. */
        value &= ~(1ULL << 28);
    }
    value = not_live_only_alpha(s, offset, value);
    if ((offset >= 0x20 && offset <= 0x48) || texture_wide(offset)) {
        qtest_writeq(s, DE + offset, value);
    } else {
        qtest_writel(s, DE + offset, value);
    }
}

static void flip_registers(QTestState *s)
{
    unsigned count = chance(s, 30) ? 2 : 1;

    for (unsigned n = 0; n < count; n++) {
        unsigned offset = flip_offsets[below(s, ARRAY_SIZE(flip_offsets))];
        uint64_t base = s->pair.live.e.render.parameter[offset / 4];

        if ((offset >= 0x110 && offset <= 0x168) ||
            (offset >= 0x1c0 && offset <= 0x1e8)) {
            /* One bit of the texture or depth state, or a fresh word. */
            uint64_t value = chance(s, 70) ?
                base ^ (1ULL << below(s, texture_wide(offset) ? 48 : 32)) :
                ((uint64_t)rng32(s) << 32 | rng32(s)) >> below(s, 40);

            write_register(s, offset, offset == 0x110 ?
                           not_live_only_texture(value) : value);
        } else {
            write_register(s, offset, flip_value(s, offset, base));
        }
    }
}

/* The registers whose write starts a command, as a 4-byte store each. */
static const unsigned start_offsets[] = {
    0x800, 0x808, 0x810, 0x818, 0x850, 0x858, 0x860, 0x870, 0x874, 0x878,
    0x8a0, 0x8a8, 0x8ac, 0x8b0, 0x8b4, 0x8c0, 0x8c4, 0x8d0, 0x8d8, 0x990,
    0x994, 0x9b0, 0x9b8, 0x9f0, 0x880, 0x884, 0x888, 0x88c, 0x890, 0x894,
    0x8e0, 0x8f0, 0x8f8, 0x900, 0x908, 0x90c, 0x9c0, 0x9c8, 0x9d0, 0x9d8,
    0x9e0, 0x9e8,
};

static void start_command(QTestState *s)
{
    unsigned offset = chance(s, 40) ? 0x9f0 :
                      start_offsets[below(s, ARRAY_SIZE(start_offsets))];
    uint32_t base = offset == 0x9f0 ? 0 :
                    s->pair.live.e.render.parameter[(offset - 0x800) / 4];

    if ((offset == 0x870 || offset == 0x8a8 || offset == 0x8c0 ||
         offset == 0x880 || offset == 0x888) && chance(s, 50)) {
        qtest_writeq(s, DE + offset, ((uint64_t)rng32(s) << 32) | rng32(s));
    } else if (chance(s, 50)) {
        qtest_writel(s, DE + offset, base);
    } else {
        uint64_t value = offset == 0x9f0 ? rng32(s) :
            not_live_only_alpha(s, offset - 0x800,
                                flip_value(s, offset - 0x800, base));

        if (offset == 0x9c0 && ((uint32_t)value >> 28) == 0xf) {
            value &= ~(1ULL << 28);
        }
        qtest_writel(s, DE + offset, value);
    }
}

static void inject_failure(QTestState *s, bool near)
{
    CrimeTestHost *h = &s->pair.live.host;
    unsigned k = below(s, near ? 6 : 60);

    switch (below(s, 3)) {
    case 0:
        pair_fail(&s->pair, h->resolves + k, CRIME_TEST_NEVER,
                  CRIME_TEST_NEVER);
        break;
    case 1:
        pair_fail(&s->pair, CRIME_TEST_NEVER, h->reads + k,
                  CRIME_TEST_NEVER);
        break;
    default:
        pair_fail(&s->pair, CRIME_TEST_NEVER, CRIME_TEST_NEVER,
                  h->write_calls + k / 4);
        break;
    }
}

/* Remap tiles onto each other's pages, or off the map: aliases and gaps. */
static void remap_tiles(QTestState *s)
{
    unsigned bank = below(s, 3), index = below(s, 8);

    switch (below(s, 4)) {
    case 0:
        tile(s, bank, index, page_for(below(s, 3), below(s, 8)));
        break;
    case 1:
        unmap_tile(s, bank, index);
        break;
    case 2:
        tile(s, bank, 1, page_for(bank, 0));
        break;
    default:
        texture_tlb(s);
        break;
    }
}

/* A linear page onto a tile's RAM: a colour source over its destination. */
static void remap_linear(QTestState *s)
{
    unsigned frame = page_for(below(s, 3), below(s, 8)) * 16 + below(s, 16);
    unsigned word = below(s, 16);
    uint64_t entry = 0x80000000U | frame;

    qtest_writeq(s, RE + 0x1700 + below(s, 2) * 128 + word * 8,
                 entry << 32 | entry);
}

static void end_command(QTestState *s)
{
    pair_fail(&s->pair, CRIME_TEST_NEVER, CRIME_TEST_NEVER, CRIME_TEST_NEVER);
}

/* One register or two broken, started through any START register. */
static void run_flips(unsigned first, unsigned end, unsigned seed)
{
    for (unsigned n = 0; n < 16; n++) {
        QTestState *s;

        start_state(&s, seed + n);
        for (unsigned round = 0; round < 60; round++) {
            for (unsigned kind = first; kind < end; kind++) {
                stage(s, kind);
                if (chance(s, 85)) {
                    flip_registers(s);
                }
                if (chance(s, 15)) {
                    remap_tiles(s);
                }
                if (chance(s, 8)) {
                    remap_linear(s);
                }
                if (chance(s, 20)) {
                    inject_failure(s, false);
                }
                start_command(s);
                end_command(s);
            }
        }
        qtest_quit(s);
    }
}

static void test_flips(void)
{
    run_flips(0, R_GL_POINT, 7000);
}

static void test_gl_flips(void)
{
    run_flips(R_GL_POINT, R_COUNT, 7500);
}

/* Valid commands, with no flip: every kind is drawn many times. */
static void run_valid(unsigned first, unsigned end, unsigned seed)
{
    for (unsigned n = 0; n < 12; n++) {
        QTestState *s;

        start_state(&s, seed + n);
        for (unsigned round = 0; round < 60; round++) {
            for (unsigned kind = first; kind < end; kind++) {
                stage(s, kind);
                if (chance(s, 20)) {
                    unmap_tile(s, below(s, 3), below(s, 4));
                }
                qtest_writel(s, DE + 0x9f0, rng32(s));
            }
        }
        qtest_quit(s);
    }
}

static void test_valid(void)
{
    run_valid(0, R_GL_POINT, 8000);
}

static void test_gl_valid(void)
{
    run_valid(R_GL_POINT, R_COUNT, 8500);
}

/* Every kind with its k-th resolve, read or write failing. */
static void run_failures(unsigned first, unsigned end, unsigned seed)
{
    QTestState *s;
    CrimeTestHost *h;

    start_state(&s, seed);
    h = &s->pair.live.host;
    for (unsigned kind = first; kind < end; kind++) {
        for (unsigned k = 0; k < 40; k++) {
            for (unsigned which = 0; which < 3; which++) {
                stage(s, kind);
                pair_fail(&s->pair,
                          which == 0 ? h->resolves + k : CRIME_TEST_NEVER,
                          which == 1 ? h->reads + k : CRIME_TEST_NEVER,
                          which == 2 ? h->write_calls + k : CRIME_TEST_NEVER);
                qtest_writel(s, DE + 0x9f0, 0);
                end_command(s);
            }
        }
    }
    qtest_quit(s);
}

static void test_failures(void)
{
    run_failures(0, R_GL_POINT, 9000);
}

static void test_gl_failures(void)
{
    run_failures(R_GL_POINT, R_COUNT, 9100);
}

/* Every kind of colour transfer, valid, with the formats at random. */
static void test_color_pairs(void)
{
    QTestState *s;

    start_state(&s, 9400);
    for (unsigned round = 0; round < 200; round++) {
        for (unsigned kind = R_COLOR_UP; kind <= R_COLOR_LINEAR; kind++) {
            stage(s, kind);
            if (chance(s, 15)) {
                unmap_tile(s, below(s, 3), below(s, 4));
            }
            qtest_writel(s, DE + 0x9f0, rng32(s));
        }
    }
    qtest_quit(s);
}

/* A one-row transfer wide enough that a remapped second tile aliases it. */
static void test_color_aliases(void)
{
    QTestState *s;

    start_state(&s, 9450);
    for (unsigned n = 0; n < 60; n++) {
        unsigned bank;

        stage_color(s, R_COLOR_UP, 600);
        bank = (qtest_readl(s, DE + 8) >> 10) & 7;
        tile(s, bank, 1, page_for(bank, 0));
        qtest_writel(s, DE + 0x9f0, 0);
    }
    qtest_quit(s);
}

/* A linear source in the bank, and at the address, the destination writes. */
static void test_color_overlaps(void)
{
    QTestState *s;

    start_state(&s, 9460);
    for (unsigned n = 0; n < 60; n++) {
        uint32_t source;

        stage_color(s, R_COLOR_LINEAR, 0);
        source = qtest_readl(s, DE);
        qtest_writel(s, DE, (source & ~0x1c00U) |
                     (qtest_readl(s, DE + 8) & 0x1c00U));
        qtest_writel(s, DE + 0xb0, s->pair.live.e.render.parameter[0xa0 / 4] +
                     (chance(s, 50) ? 0 : below(s, 8)));
        qtest_writel(s, DE + 0x9f0, 0);
    }
    qtest_quit(s);
}

/* Lines and points that start off the framebuffer or end past it. */
static void test_edges(void)
{
    static const int origins[] = { 0, 1, 2, 5, 2040, 2046, 2047, 2048, 3000 };
    static const int starts[] = { 0, 1, 2, 3, 100, 2044, 2046, 2047, 2048 };

    for (unsigned n = 0; n < 1; n++) {
        QTestState *s;

        start_state(&s, 9500 + n);
        for (unsigned kind = R_POINT; kind <= R_THICK; kind++) {
            for (unsigned i = 0; i < ARRAY_SIZE(starts); i++) {
                for (unsigned j = 0; j < ARRAY_SIZE(origins); j++) {
                    unsigned k = (i + below(s, 4)) % ARRAY_SIZE(starts);
                    unsigned x1 = starts[k];

                    stage_shape(s, kind);
                    qtest_writel(s, DE + 0x70, xy(starts[i], starts[j % 9]));
                    qtest_writel(s, DE + 0x74, xy(x1, starts[(j + 1) % 9]));
                    qtest_writel(s, DE + 0x58,
                                 xy(origins[j] & 0xffff, origins[i] & 0xffff));
                    qtest_writel(s, DE + 0x9f0, 0);
                }
            }
        }
        qtest_quit(s);
    }
}

/* Stipple modes the engine admits and ones it must refuse, on both kinds. */
static void test_stipple(void)
{
    QTestState *s;

    start_state(&s, 9700);
    for (unsigned i = 0; i < 400; i++) {
        unsigned kind = i % 2 ? R_LINE_STIPPLE : R_RECT_STIPPLE;

        stage_shape(s, kind);
        qtest_writel(s, DE + 0xc0, chance(s, 70) ? stipple_word(s) :
                     rng32(s) & (chance(s, 50) ? 0x1f1f1fffU : UINT32_MAX));
        qtest_writel(s, DE + 0xc4, rng32(s));
        qtest_writel(s, DE + 0x9f0, 0);
    }
    qtest_quit(s);
}

/* The raster operation and byte masks of every kind, valid and not. */
static void run_operations(unsigned first, unsigned end, unsigned seed)
{
    QTestState *s;

    start_state(&s, seed);
    for (unsigned i = 0; i < 300; i++) {
        stage(s, first + i % (end - first));
        qtest_writel(s, DE + 0x1b0, below(s, 20));
        qtest_writel(s, DE + 0x18,
                     s->pair.live.e.render.parameter[0x18 / 4] ^
                     (chance(s, 50) ? 0x200 : 0) ^
                     (chance(s, 50) ? 0x80 : 0) ^ below(s, 16) << 3);
        qtest_writel(s, DE + 0x9f0, 0);
    }
    qtest_quit(s);
}

/* The register tests' own colour transfers, through the same engines. */
static void test_operations(void)
{
    run_operations(0, R_GL_POINT, 9800);
}

static void test_gl_operations(void)
{
    run_operations(R_GL_POINT, R_COUNT, 9900);
}

/* Points at every sample tie and framebuffer edge; boxes and spans past it. */
static void test_gl_edges(void)
{
    static const unsigned pixels[] = {
        0, 1, 2, 127, 128, 2045, 2046, 2047, 2048, 2049, 8191,
    };
    static const unsigned ties[] = { 0, 31, 32, 33, 63 };
    QTestState *s;

    start_state(&s, 9950);
    for (unsigned i = 0; i < ARRAY_SIZE(pixels); i++) {
        for (unsigned j = 0; j < ARRAY_SIZE(pixels); j += 3) {
            for (unsigned t = 0; t < ARRAY_SIZE(ties); t++) {
                unsigned x = pixels[i] * 64 + ties[t];
                unsigned y = pixels[(i + j) % ARRAY_SIZE(pixels)] * 64 +
                             ties[(t + 2) % ARRAY_SIZE(ties)];

                stage_gl(s, R_GL_POINT);
                qtest_writel(s, DE + 0x58, 0);
                qtest_writeq(s, DE + 0x80, (uint64_t)x << 32 | y);
                qtest_writel(s, DE + 0x9f0, 0);
                stage_gl(s, R_GL_RECT);
                qtest_writel(s, DE + 0x58, 0);
                qtest_writel(s, DE + 0x60, 0x03020000);
                qtest_writeq(s, DE + 0x80, (uint64_t)(x & ~63U) << 32 |
                             (y & ~63U));
                qtest_writeq(s, DE + 0x88,
                             (uint64_t)((x & ~63U) + 64 * below(s, 40)) << 32 |
                             ((y & ~63U) + 64 * below(s, 5)));
                qtest_writel(s, DE + 0x9f0, 0);
                stage_gl(s, R_GL_SPAN);
                qtest_writel(s, DE + 0x58, 0);
                qtest_writel(s, DE + 0x60, 0x03060000);
                qtest_writeq(s, DE + 0x80, (uint64_t)(x & ~63U) << 32 |
                             (y & ~63U));
                qtest_writeq(s, DE + 0x88,
                             (uint64_t)((x & ~63U) + 64 * below(s, 70)) << 32 |
                             (y & ~63U));
                qtest_writel(s, DE + 0x9f0, 0);
            }
        }
    }
    qtest_quit(s);
}

/* Triangles on pixel ties, in every vertex order, at the screen edges. */
static void test_gl_triangles(void)
{
    static const int cases[][3][2] = {
        { { 64, 64 }, { 320, 64 }, { 64, 320 } },
        { { 16, 16 }, { 208, 16 }, { 16, 208 } },
        { { -64, -64 }, { 256, -64 }, { -64, 256 } },
        { { 64, 64 }, { 320, 64 }, { 64, 65 } },
        { { 64, 64 }, { 320, 320 }, { 192, 192 } },
        { { 32, 32 }, { 32 + 640, 32 }, { 32, 32 + 640 } },
        { { 1984 * 64, 100 * 64 }, { 2047 * 64, 100 * 64 },
          { 2047 * 64, 130 * 64 } },
        { { 2040 * 64, 2040 * 64 }, { 2060 * 64, 2040 * 64 },
          { 2040 * 64, 2060 * 64 } },
        { { 0, 0 }, { 0, 0 }, { 0, 0 } },
        { { 63, 63 }, { 127, 63 }, { 63, 127 } },
    };
    static const unsigned orders[][3] = {
        { 0, 1, 2 }, { 0, 2, 1 }, { 1, 0, 2 },
        { 1, 2, 0 }, { 2, 0, 1 }, { 2, 1, 0 },
    };
    QTestState *s;

    start_state(&s, 9970);
    for (unsigned n = 0; n < ARRAY_SIZE(cases); n++) {
        for (unsigned o = 0; o < ARRAY_SIZE(orders); o++) {
            for (unsigned direction = 0; direction < 4; direction++) {
                /* A window origin of -8 lets the fields stay positive. */
                int bias = (n + o) & 1 ? 8 * 64 : 0;

                stage(s, R_GL_TRI);
                qtest_writel(s, DE + 0x58, bias ? xy(0xfff8, 0xfff8) : 0);
                qtest_writel(s, DE + 0x60, 0x02000000 | direction << 16);
                for (unsigned i = 0; i < 3; i++) {
                    int x = cases[n][orders[o][i]][0] + bias;
                    int y = cases[n][orders[o][i]][1] + bias;

                    qtest_writeq(s, DE + 0x80 + 8 * i,
                                 (uint64_t)MAX(x, 0) << 32 | MAX(y, 0));
                }
                qtest_writel(s, DE + 0x9f0, 0);
            }
        }
    }
    qtest_quit(s);
}

/* The live engine draws a flat alpha-tested triangle the frozen one refuses. */
static void test_gl_flat_alpha_triangle(void)
{
    static const unsigned modes[] = { 0x228, 0x226, 0x227 };
    QTestState *s;

    start_state(&s, 9971);
    for (unsigned n = 0; n < ARRAY_SIZE(modes); n++) {
        unsigned admitted = s->pair.live_admitted;

        stage(s, R_GL_TRI);
        qtest_writel(s, DE, 0);
        qtest_writel(s, DE + 8, modes[n]);
        /* Alpha test on, no texture, depth or stencil. */
        qtest_writel(s, DE + 0x18, 0x400000 | 0x78 | 0x800);
        qtest_writel(s, DE + 0x198, 7 << 8 | 0x40);
        qtest_writel(s, DE + 0x58, 0);
        qtest_writel(s, DE + 0x60, 0x02000000);
        qtest_writeq(s, DE + 0x80, (uint64_t)(10 * 64) << 32 | 10 * 64);
        qtest_writeq(s, DE + 0x88, (uint64_t)(30 * 64) << 32 | 10 * 64);
        qtest_writeq(s, DE + 0x90, (uint64_t)(10 * 64) << 32 | 30 * 64);
        qtest_writel(s, DE + 0x9f0, 0);
        g_assert_cmpuint(s->pair.live_admitted, ==, admitted + 1);
    }
    qtest_quit(s);
}

/*
 * Every texture format, filter and combine function on a small triangle, with
 * the texture-alpha and split-buffer forms, and states just outside the model.
 */
static void test_gl_textures(void)
{
    static const unsigned kinds[][2] = {
        { 1, 1 }, { 1, 2 }, { 2, 1 }, { 2, 2 }, { 4, 1 },
        { 5, 1 }, { 6, 1 }, { 7, 1 }, { 8, 1 }, { 3, 2 }, { 9, 1 },
    };
    QTestState *s;
    unsigned drawn = 0;

    start_state(&s, 9980);
    for (unsigned k = 0; k < ARRAY_SIZE(kinds); k++) {
        for (unsigned function = 0; function < 4; function++) {
            for (unsigned min = 0; min < 8; min++) {
                unsigned d = 1 + below(s, 3);

                stage(s, R_GL_TEX);
                qtest_writel(s, DE + 0x110, not_live_only_texture(
                             kinds[k][0] << 20 |
                             kinds[k][1] << 18 | (10 - d) << 14 | d << 10 |
                             min << 7 | below(s, 2) << 6 | below(s, 4) << 4 |
                             below(s, 4) << 2 | function));
                qtest_writeq(s, DE + 0x118, (uint64_t)(10 - d) << 44 |
                             (uint64_t)(10 - d) << 40 | (uint64_t)d << 36 |
                             (uint64_t)d << 32 |
                             (uint64_t)((1U << (d + 4)) - 1) << 16 |
                             ((1U << (d + 4)) - 1));
                qtest_writel(s, DE + 0x9f0, 0);
                drawn += s->pair.live.result == MEMTX_OK;
            }
        }
    }
    for (unsigned n = 0; n < 60; n++) {
        stage_gl(s, R_GL_RECT);
        stage_triangle(s, true);
        stage_texture(s, true, n);
        qtest_writel(s, DE + 0x9f0, 0);
        drawn += s->pair.live.result == MEMTX_OK;
    }
    g_test_message("textured commands accepted: %u", drawn);
    g_assert_cmpuint(drawn, >, 100);
    qtest_quit(s);
}

/*
 * Lines in each octant and on each axis, thin to wide, flat and shaded,
 * with and without stipple, some anti-aliased, some needing the phase check.
 */
static void test_gl_lines(void)
{
    static const int dir[][2] = {
        { 1, 0 }, { 1, 1 }, { 0, 1 }, { -1, 1 }, { -1, 0 }, { -1, -1 },
        { 0, -1 }, { 1, -1 }, { 0, 0 },
    };
    static const unsigned widths[] = { 0, 32, 33, 64, 96, 200, 255 };
    QTestState *s;
    unsigned drawn = 0, aa_drawn = 0;

    start_state(&s, 9990);
    for (unsigned d = 0; d < ARRAY_SIZE(dir); d++) {
        for (unsigned w = 0; w < ARRAY_SIZE(widths); w++) {
            for (unsigned variant = 0; variant < 8; variant++) {
                bool aa = variant == 7;
                int64_t length = (variant & 1 ? 20 : 3) * 64 +
                                 (variant & 2 ? 17 : 0);
                int64_t x0 = (30 + (variant & 4 ? 0 : 32)) * 64 + 5 * variant;
                int64_t y0 = 30 * 64 + 31 * (variant & 1);

                stage(s, aa ? R_GL_AA : R_GL_LINE);
                qtest_writel(s, DE + 0x58, 0);
                qtest_writel(s, DE + 0x60, 0x01000000 | widths[w]);
                qtest_writeq(s, DE + 0x80, (uint64_t)x0 << 32 | y0);
                qtest_writeq(s, DE + 0x88,
                             (uint64_t)(x0 + dir[d][0] * length) << 32 |
                             (uint64_t)(y0 + dir[d][1] * length));
                if (aa) {
                    qtest_writel(s, DE + 0x190, ((dir[d][0] && dir[d][1] ?
                                 (dir[d][0] * dir[d][1] < 0 ? -16384 : 16384) :
                                 0) & 0xffff) << 16);
                }
                qtest_writel(s, DE + 0x9f0, 0);
                if (s->pair.live.result == MEMTX_OK) {
                    drawn++;
                    aa_drawn += aa;
                }
            }
        }
    }
    for (unsigned n = 0; n < 80; n++) {
        stage(s, R_SZ_LINE);
        qtest_writeq(s, DE + 0x1d0, (INT64_C(1) << 37) + below(s, 1 << 20));
        qtest_writel(s, DE + 0x9f0, 0);
    }
    g_test_message("lines accepted: %u, anti-aliased: %u", drawn, aa_drawn);
    g_assert_cmpuint(drawn, >, 200);
    g_assert_cmpuint(aa_drawn, >, 5);
    qtest_quit(s);
}

typedef struct CoverageStats {
    unsigned probes, reported, partial, full;
} CoverageStats;

/* The area bits both engines report at one pixel, and whether they report. */
static void compare_coverage(QTestState *s, int x, int y, CoverageStats *st)
{
    uint64_t live = 0, frozen = 0;
    bool l = crime_engine_line_coverage(&s->pair.live.e, x, y, &live);
    bool f = frozen_crime_engine_line_coverage(&s->pair.frozen.e, x, y,
                                               &frozen);

    g_assert_cmpint(l, ==, f);
    st->probes++;
    if (l) {
        double area;

        g_assert_cmphex(live, ==, frozen);
        memcpy(&area, &live, sizeof(area));
        st->reported++;
        st->partial += area > 0 && area < 1;
        st->full += area == 1;
    }
}

static unsigned aa_width(QTestState *s)
{
    static const unsigned edge[] = {
        0, 1, 15, 16, 17, 31, 32, 33, 47, 48, 64, 100, 0x7fff, 0xffff,
    };

    return chance(s, 40) ? edge[below(s, ARRAY_SIZE(edge))] : below(s, 320);
}

/*
 * An anti-aliased line of a chosen kind over the staged one: whole-pixel
 * and fractional ends, exact diagonals, near-flat runs, matching or noisy words.
 */
static void stage_aa_geometry(QTestState *s, int64_t v[2][2], unsigned *ox,
                              unsigned *oy)
{
    int64_t len = chance(s, 80) ? 8 + below(s, 40) : 100 + below(s, 400);
    int64_t base[2] = { (24 + below(s, 8)) * 64, (24 + below(s, 8)) * 64 };
    int64_t along, across, d[2];
    unsigned kind = below(s, 14), major = below(s, 2);
    bool aligned = kind >= 12;
    uint32_t slope, exact, offset, coverage;

    stage(s, R_GL_AA);
    if (chance(s, 70) && kind < 12) {
        base[0] += below(s, 64);
        base[1] += below(s, 64);
    }
    along = len * 64 + (chance(s, 50) ? below(s, 64) : 0);
    across = 0;
    switch (kind) {
    case 1:                                 /* a diagonal */
        across = along;
        break;
    case 2:                                 /* almost along the axis */
        across = below(s, 3);
        break;
    case 3:                                 /* almost along the other axis */
        across = along - below(s, 3);
        break;
    case 4:                                 /* a rational slope */
        across = along * (1 + below(s, 7)) / (2 + below(s, 7));
        break;
    case 5:                                 /* no length */
        along = 0;
        break;
    case 6:                                 /* one subpixel across a run */
        along = 64 * (4 + below(s, 30)) + below(s, 64);
        across = 1;
        break;
    case 12:                                /* whole pixels, flat or diagonal */
    case 13:
        base[0] = 64 * 4 * (6 + below(s, 3));
        base[1] = 64 * 4 * (6 + below(s, 3));
        along = 64 * (2 + below(s, 30));
        across = chance(s, 50) ? along : 0;
        break;
    case 11:                                /* inside one pixel */
        along = below(s, 64);
        across = chance(s, 50) ? 0 : below(s, along + 1);
        break;
    default:
        across = chance(s, 50) ? below(s, along + 1) : 0;
        break;
    }
    if (chance(s, 50)) {
        across = -across;
    }
    d[major] = chance(s, 50) ? along : -along;
    d[1 - major] = across;
    for (unsigned a = 0; a < 2; a++) {
        v[0][a] = base[a];
        v[1][a] = base[a] + d[a];
    }
    *ox = *oy = 0;
    if (kind == 7) {
        /* The origin moves the ends off the screen, or the field limits. */
        *ox = chance(s, 50) ? (uint16_t)-(int)(20 + below(s, 60)) : 0;
        *oy = chance(s, 50) ? (uint16_t)-(int)(20 + below(s, 60)) : 0;
        v[0][0] = chance(s, 50) ? 0x7ffc0 - below(s, 8) * 64 :
                  below(s, 20) * 64;
        v[1][0] = v[0][0] + (chance(s, 50) ? 1 : -1) * 64 * (2 + below(s, 12));
        v[0][1] = below(s, 20) * 64;
        v[1][1] = v[0][1] + (chance(s, 50) ? 1 : -1) * 64 * (2 + below(s, 12));
        v[0][0] = MAX(v[0][0], 0);
        v[1][0] = CLAMP(v[1][0], 0, 0x7ffff);
        v[1][1] = MAX(v[1][1], 0);
        *ox = chance(s, 30) ? below(s, 100) : *ox;
    }
    for (unsigned i = 0; i < 2; i++) {
        for (unsigned a = 0; a < 2; a++) {
            v[i][a] = CLAMP(v[i][a], 0, 0x7ffff);
        }
    }
    along = v[1][major] - v[0][major];
    across = v[1][1 - major] - v[0][1 - major];
    if (llabs(along) < llabs(across)) {
        int64_t swap = along;

        along = across;
        across = swap;
    }
    slope = (uint16_t)(along ? across * 16384 / along : 0);
    exact = slope;
    switch (below(s, 10)) {
    case 0:
        slope = (uint16_t)16384;
        break;
    case 1:
        slope = (uint16_t)-16384;
        break;
    case 2:
        slope = (uint16_t)16385;
        break;
    case 3:
        slope = (uint16_t)(slope + 1 + below(s, 3));
        break;
    case 4:
        slope = (uint16_t)rng32(s);
        break;
    default:
        break;
    }
    offset = chance(s, 70) ? below(s, 1 << 14) : (uint16_t)rng32(s);
    if (chance(s, 10)) {
        /* On the half way mark, where the offset rounds. */
        offset = 0x4000 * (1 + below(s, 3));
    }
    if (aligned) {
        /* Through the pixel centres, so the caps can meet pixel corners. */
        offset = 0;
        slope = exact;
    }
    coverage = (1 + below(s, 64)) << 8 | (1 + below(s, 64));
    if (aligned && chance(s, 80)) {
        static const unsigned ends[] = { 1, 32, 64 };

        coverage = ends[below(s, 3)] << 8 | ends[below(s, 3)];
    }
    switch (aligned ? 99 : below(s, 16)) {
    case 0:
        coverage = 1 << 8 | 1;
        break;
    case 1:
        coverage = 64 << 8 | 64;
        break;
    case 2:
        coverage = 1 << 8 | 64;
        break;
    case 3:
        coverage = rng32(s);
        break;
    case 4:                                 /* a field of zero */
        coverage = (chance(s, 50) ? 0 : (1 + below(s, 64)) << 8) |
                   (chance(s, 50) ? 0 : 1 + below(s, 64));
        break;
    case 5:                                 /* a field past 64 */
        coverage = (chance(s, 50) ? 65 + below(s, 63) : 1 + below(s, 64)) << 8 |
                   (chance(s, 50) ? 65 + below(s, 63) : 1 + below(s, 64));
        break;
    case 6:                                 /* a bit between the fields */
        coverage |= chance(s, 50) ? 0x80 : 0x8000;
        break;
    case 7:                                 /* the two caps meet */
        coverage = (1 + below(s, 63)) << 8;
        coverage |= 64 - (coverage >> 8);
        break;
    default:
        break;
    }
    qtest_writel(s, DE + 0x58, xy(*ox, *oy));
    qtest_writel(s, DE + 0x60, 0x01000000 | aa_width(s));
    qtest_writeq(s, DE + 0x80, (uint64_t)v[0][0] << 32 | v[0][1]);
    qtest_writeq(s, DE + 0x88, (uint64_t)v[1][0] << 32 | v[1][1]);
    qtest_writel(s, DE + 0x190, slope << 16 | offset);
    qtest_writel(s, DE + 0x194, coverage);
}

/*
 * Many anti-aliased lines probed one pixel at a time through the coverage
 * export: along the line, far past it, at the range edge and at noise.
 */
static void test_gl_aa_lines(void)
{
    static const int far[] = {
        0, 1, -1, (1 << 18) - 1, (1 << 18), (1 << 18) + 1, -(1 << 18) + 1,
        -(1 << 18), -(1 << 18) - 1, INT32_MAX, INT32_MIN,
    };
    CoverageStats st = { 0 };
    QTestState *s;
    unsigned drawn = 0;

    start_state(&s, 9991);
    for (unsigned n = 0; n < 2400; n++) {
        int64_t v[2][2];
        unsigned ox, oy;

        stage_aa_geometry(s, v, &ox, &oy);
        qtest_writel(s, DE + 0x9f0, 0);
        drawn += s->pair.live.result == MEMTX_OK;
        for (unsigned i = 0; i <= 8; i++) {
            int x = (v[0][0] + (v[1][0] - v[0][0]) * i / 8) / 64 +
                    (int16_t)ox;
            int y = (v[0][1] + (v[1][1] - v[0][1]) * i / 8) / 64 +
                    (int16_t)oy;

            /* The ends, where the caps cut the band, get the wider look. */
            int reach = i == 0 || i == 8 ? 6 : 3;

            for (int dx = -reach; dx <= reach; dx++) {
                for (int dy = -reach; dy <= reach; dy++) {
                    compare_coverage(s, x + dx, y + dy, &st);
                }
            }
        }
        for (unsigned i = 0; i < ARRAY_SIZE(far); i++) {
            compare_coverage(s, far[i], far[below(s, ARRAY_SIZE(far))], &st);
            compare_coverage(s, (int32_t)rng32(s), (int32_t)rng32(s), &st);
        }
    }
    g_test_message("lines accepted: %u, probes: %u, reported: %u, partial: %u, "
                   "full: %u", drawn, st.probes, st.reported, st.partial,
                   st.full);
    g_assert_cmpuint(drawn, >, 600);
    g_assert_cmpuint(st.partial, >, 20000);
    g_assert_cmpuint(st.full, >, 5000);
    qtest_quit(s);
}

/*
 * Lines shorter than a pixel whose caps cut the same pixel, so the last
 * bit of the area depends on which cap is cut first.
 */
static void test_gl_aa_short_lines(void)
{
    CoverageStats st = { 0 };
    QTestState *s;

    start_state(&s, 9992);
    for (unsigned n = 0; n < 6000; n++) {
        int64_t v[2][2];
        unsigned major = below(s, 2), length = 1 + below(s, 63);
        int64_t at = (24 + below(s, 8)) * 64 + below(s, 64);

        stage(s, R_GL_AA);
        v[0][0] = (24 + below(s, 8)) * 64 + below(s, 64);
        v[0][1] = at;
        v[1][0] = v[0][0];
        v[1][1] = at;
        v[1][major] += chance(s, 50) ? length : -(int64_t)length;
        qtest_writel(s, DE + 0x58, 0);
        qtest_writel(s, DE + 0x60, 0x01000000 | below(s, 64));
        qtest_writeq(s, DE + 0x80, (uint64_t)v[0][0] << 32 | v[0][1]);
        qtest_writeq(s, DE + 0x88, (uint64_t)v[1][0] << 32 | v[1][1]);
        qtest_writel(s, DE + 0x190, below(s, 1 << 14));
        qtest_writel(s, DE + 0x194,
                     (1 + below(s, 64)) << 8 | (1 + below(s, 64)));
        qtest_writel(s, DE + 0x9f0, 0);
        for (int dx = -2; dx <= 2; dx++) {
            for (int dy = -2; dy <= 2; dy++) {
                compare_coverage(s, v[0][0] / 64 + dx, v[0][1] / 64 + dy, &st);
            }
        }
    }
    g_test_message("probes: %u, reported: %u, partial: %u", st.probes,
                   st.reported, st.partial);
    g_assert_cmpuint(st.partial, >, 10000);
    qtest_quit(s);
}

/*
 * Sloped lines shorter than a pixel with overlapping caps: a fused multiply
 * and add in the plane evaluation would round differently.
 */
static void test_gl_aa_sloped_short_lines(void)
{
    CoverageStats st = { 0 };
    QTestState *s;

    start_state(&s, 9993);
    for (unsigned n = 0; n < 6000; n++) {
        int64_t a = 1 + below(s, 63), b = below(s, a + 1);
        int64_t v[2][2], along, across;
        unsigned start = 1 + below(s, 64);
        unsigned cov = start << 8 | MIN(64, 65 - start + below(s, 8));

        v[0][0] = (24 + below(s, 4)) * 64 + below(s, 64);
        v[0][1] = (24 + below(s, 4)) * 64 + below(s, 64);
        v[1][0] = v[0][0] + (chance(s, 50) ? a : -a);
        v[1][1] = v[0][1] + (chance(s, 50) ? b : -b);
        if (chance(s, 50)) {
            int64_t swap = v[1][0];

            v[1][0] = v[1][1];
            v[1][1] = swap;
        }
        along = v[1][0] - v[0][0];
        across = v[1][1] - v[0][1];
        if (llabs(along) < llabs(across)) {
            int64_t swap = along;

            along = across;
            across = swap;
        }
        stage(s, R_GL_AA);
        qtest_writel(s, DE + 0x58, 0);
        qtest_writel(s, DE + 0x60, 0x01000000 | below(s, 64));
        qtest_writeq(s, DE + 0x80, (uint64_t)v[0][0] << 32 | v[0][1]);
        qtest_writeq(s, DE + 0x88, (uint64_t)v[1][0] << 32 | v[1][1]);
        qtest_writel(s, DE + 0x190, (uint16_t)(across * 16384 / along) << 16 |
                     (chance(s, 50) ? 0 : below(s, 1 << 14)));
        qtest_writel(s, DE + 0x194, cov);
        qtest_writel(s, DE + 0x9f0, 0);
        for (int dx = -2; dx <= 2; dx++) {
            for (int dy = -2; dy <= 2; dy++) {
                compare_coverage(s, v[0][0] / 64 + dx, v[0][1] / 64 + dy, &st);
            }
        }
    }
    g_test_message("probes: %u, reported: %u, partial: %u", st.probes,
                   st.reported, st.partial);
    g_assert_cmpuint(st.partial, >, 10000);
    qtest_quit(s);
}

/* Every blend factor pair, usable or not, with alpha test and dither. */
static void test_gl_pipeline(void)
{
    QTestState *s;

    start_state(&s, 9960);
    for (unsigned dst = 0; dst < 7; dst++) {
        for (unsigned src = 0; src < 15; src++) {
            for (unsigned op = 0; op < 14; op++) {
                stage_gl(s, R_GL_RECT);
                qtest_writel(s, DE + 0x18, 0x400000 | 0x78 | 0x400 |
                             (op & 1 ? 0x100 : 0) | (op & 2 ? 0x800 : 0));
                qtest_writel(s, DE + 0x58, 0);
                qtest_writel(s, DE + 0x60, 0x03020000);
                qtest_writeq(s, DE + 0x80, 64ULL << 32 | 64);
                qtest_writeq(s, DE + 0x88, 70ULL * 64 << 32 | 3 * 64);
                qtest_writel(s, DE + 0x1a8, dst << 8 | src << 4 | op);
                qtest_writel(s, DE + 0x198, below(s, 8) << 8 | 0x80);
                qtest_writel(s, DE + 0x9f0, 0);
            }
        }
    }
    qtest_quit(s);
}

static void test_colour_builders(void)
{
    test_color_formats();
    test_color_rops_masks();
    test_color_geometry();
    test_color_components();
    test_color_tiled_traversal();
}


static void test_gl_refusals_reached(void)
{
    static const char *const reasons[] = {
        "unsupported alpha comparison",
        "unsupported primitive state",
        "AA START requires native GL line",
        "unsupported blend function",
        "invalid stipple mode",
        "destination START requires download",
        "unsupported raster operation",
        "unsupported clip mode",
        "invalid screen mask",
        "unsupported screen mask union",
        "invalid scissor",
        "invalid primitive mapping",
        "primitive memory validation failed",
        "unsupported alpha primitive",
        "unsupported depth/stencil state: controls",
        "unsupported depth/stencil state: coefficients",
        "unsupported depth/stencil state: triangle sample range",
        "depth arithmetic overflow",
        "invalid SZ mapping",
        "SZ memory validation failed",
        "validated SZ write failed",
    };

    for (unsigned i = 0; i < ARRAY_SIZE(reasons); i++) {
        if (!g_hash_table_contains(shim_reasons, reasons[i])) {
            g_test_message("GL refusal never reached: %s", reasons[i]);
            g_assert_not_reached();
        }
    }
}

static void test_refusals_reached(void)
{
    static const char *const reasons[] = {
        "unsupported alpha comparison",
        "unsupported primitive state",
        "AA START requires native GL line",
        "unsupported depth/stencil state: controls",
        "unsupported alpha primitive",
        "unsupported stipple or primitive copy",
        "invalid stipple mode",
        "unsupported destination mode",
        "unsupported rectangle source",
        "unsupported indexed transfer",
        "unsupported rectangle layout",
        "destination START requires download",
        "unsupported raster operation",
        "unsupported clip mode",
        "invalid screen mask",
        "unsupported screen mask union",
        "invalid scissor",
        "invalid indexed download",
        "unsupported upload source step",
        "invalid source rectangle",
        "invalid indexed linear envelope",
        "invalid primitive mapping",
        "primitive memory validation failed",
        "validated source failed",
        "validated destination failed",
        "validated RAM write failed",
        "unsupported color transfer",
        "unsupported color raster operation",
        "invalid color screen mask",
        "unsupported color clipping",
        "unsupported color source step",
        "invalid color source envelope",
        "invalid color tiled source",
        "invalid color destination envelope",
        "invalid color mapping",
        "color destination aliases",
        "color source overlaps destination",
        "validated color source failed",
        "validated color destination failed",
        "validated color write failed",
    };

    GHashTableIter it;
    gpointer key;

    g_hash_table_iter_init(&it, shim_reasons);
    while (g_hash_table_iter_next(&it, &key, NULL)) {
        g_test_message("reached: %s", (const char *)key);
    }
    g_assert_cmpuint(shim_writes, >, 100000);
    for (unsigned i = 0; i < ARRAY_SIZE(reasons); i++) {
        if (!g_hash_table_contains(shim_reasons, reasons[i])) {
            g_test_message("refusal never reached: %s", reasons[i]);
            g_assert_not_reached();
        }
    }
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/crime-engine/gl/flips", test_gl_flips);
    g_test_add_func("/crime-engine/gl/valid", test_gl_valid);
    g_test_add_func("/crime-engine/gl/failures", test_gl_failures);
    g_test_add_func("/crime-engine/gl/edges", test_gl_edges);
    g_test_add_func("/crime-engine/gl/operations", test_gl_operations);
    g_test_add_func("/crime-engine/gl/pipeline", test_gl_pipeline);
    g_test_add_func("/crime-engine/gl/triangles", test_gl_triangles);
    g_test_add_func("/crime-engine/gl/flat-alpha-triangle",
                    test_gl_flat_alpha_triangle);
    g_test_add_func("/crime-engine/gl/textures", test_gl_textures);
    g_test_add_func("/crime-engine/gl/lines", test_gl_lines);
    g_test_add_func("/crime-engine/gl/aa-lines", test_gl_aa_lines);
    g_test_add_func("/crime-engine/gl/aa-short-lines", test_gl_aa_short_lines);
    g_test_add_func("/crime-engine/gl/aa-sloped-short-lines",
                    test_gl_aa_sloped_short_lines);
    g_test_add_func("/crime-engine/gl/refusals-reached",
                    test_gl_refusals_reached);
    g_test_add_func("/crime-engine/2d/flips", test_flips);
    g_test_add_func("/crime-engine/2d/valid", test_valid);
    g_test_add_func("/crime-engine/2d/failures", test_failures);
    g_test_add_func("/crime-engine/2d/edges", test_edges);
    g_test_add_func("/crime-engine/2d/stipple", test_stipple);
    g_test_add_func("/crime-engine/2d/operations", test_operations);
    qtest_add_func("2d/colour-builders", test_colour_builders);
    g_test_add_func("/crime-engine/2d/colour-pairs", test_color_pairs);
    g_test_add_func("/crime-engine/2d/colour-aliases", test_color_aliases);
    g_test_add_func("/crime-engine/2d/colour-overlaps", test_color_overlaps);
    g_test_add_func("/crime-engine/2d/refusals-reached",
                    test_refusals_reached);
    return g_test_run();
}
