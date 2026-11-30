/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * CRIME 2D drawing, colour transfers and GL commands on the live engine
 * and its frozen reference, built, broken and compared through the shim.
 */
#include "crime-qtest-shim.h"

static int render_test_main(int argc, char **argv);
#define main render_test_main
#include "../qtest/sgi-crime-render-test.c"
#undef main

enum {
    R_POINT, R_LINE, R_THICK, R_LINE_STIPPLE, R_RECT, R_RECT_STIPPLE,
    R_RECT_CLIPPED, R_RECT_ALPHA, R_COPY, R_UPLOAD, R_DOWNLOAD,
    R_COLOR_UP, R_COLOR_DOWN, R_COLOR_LINEAR, R_COUNT,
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

static void start_state(QTestState **s, uint64_t seed)
{
    *s = start_indexed_state();
    (*s)->pair.seed = seed;
    map_all(*s);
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

static void stage(QTestState *s, unsigned kind)
{
    switch (kind) {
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
        return chance(s, 30) ? base ^ (1U << below(s, 14)) : mode_value(s);
    case 0x010:
        return chance(s, 50) ? below(s, 0x800) :
               (1U << (5 + below(s, 5))) | below(s, 32) | below(s, 8) << 5;
    case 0x018:
        return base ^ (1U << below(s, 23)) ^
               (chance(s, 25) ? 1U << below(s, 23) : 0);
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
    case 0x198:
        return below(s, 16) << 8 | below(s, 256);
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
    0x050, 0x058, 0x060, 0x070, 0x074, 0x078, 0x0a0, 0x0a8, 0x0ac, 0x0b0,
    0x0b4, 0x0c0, 0x0c4, 0x0d0, 0x0d8, 0x198, 0x1b0, 0x1b8, 0x1c0, 0x1c8,
    0x1d0, 0x1d8, 0x1e0, 0x1e8,
};

static void write_register(QTestState *s, unsigned offset, uint64_t value)
{
    if (offset >= 0x20 && offset <= 0x48) {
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

        write_register(s, offset, flip_value(s, offset,
            s->pair.live.e.render.parameter[offset / 4]));
    }
}

/* The registers whose write starts a command, as a 4-byte store each. */
static const unsigned start_offsets[] = {
    0x800, 0x808, 0x810, 0x818, 0x850, 0x858, 0x860, 0x870, 0x874, 0x878,
    0x8a0, 0x8a8, 0x8ac, 0x8b0, 0x8b4, 0x8c0, 0x8c4, 0x8d0, 0x8d8, 0x990,
    0x994, 0x9b0, 0x9b8, 0x9f0,
};

static void start_command(QTestState *s)
{
    unsigned offset = chance(s, 40) ? 0x9f0 :
                      start_offsets[below(s, ARRAY_SIZE(start_offsets))];
    uint32_t base = offset == 0x9f0 ? 0 :
                    s->pair.live.e.render.parameter[(offset - 0x800) / 4];

    if ((offset == 0x870 || offset == 0x8a8 || offset == 0x8c0) &&
        chance(s, 50)) {
        qtest_writeq(s, DE + offset, ((uint64_t)rng32(s) << 32) | rng32(s));
    } else if (chance(s, 50)) {
        qtest_writel(s, DE + offset, base);
    } else {
        qtest_writel(s, DE + offset,
                     offset == 0x9f0 ? rng32(s) :
                     flip_value(s, offset - 0x800, base));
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

    switch (below(s, 3)) {
    case 0:
        tile(s, bank, index, page_for(below(s, 3), below(s, 8)));
        break;
    case 1:
        unmap_tile(s, bank, index);
        break;
    default:
        tile(s, bank, 1, page_for(bank, 0));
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
static void test_flips(void)
{
    for (unsigned n = 0; n < 16; n++) {
        QTestState *s;

        start_state(&s, 7000 + n);
        for (unsigned round = 0; round < 60; round++) {
            for (unsigned kind = 0; kind < R_COUNT; kind++) {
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

/* Valid commands, with no flip: every kind is drawn many times. */
static void test_valid(void)
{
    for (unsigned n = 0; n < 12; n++) {
        QTestState *s;

        start_state(&s, 8000 + n);
        for (unsigned round = 0; round < 60; round++) {
            for (unsigned kind = 0; kind < R_COUNT; kind++) {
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

/* Every kind with its k-th resolve, read or write failing. */
static void test_failures(void)
{
    QTestState *s;
    CrimeTestHost *h;

    start_state(&s, 9000);
    h = &s->pair.live.host;
    for (unsigned kind = 0; kind < R_COUNT; kind++) {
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
static void test_operations(void)
{
    QTestState *s;

    start_state(&s, 9800);
    for (unsigned i = 0; i < 300; i++) {
        stage(s, i % R_COUNT);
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
static void test_colour_builders(void)
{
    test_color_formats();
    test_color_rops_masks();
    test_color_geometry();
    test_color_components();
    test_color_tiled_traversal();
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
