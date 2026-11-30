/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * GL RGBA transfers on the live CRIME engine and its frozen reference,
 * from the render qtest's builders, then perturbed registers or a failing host.
 */
#include "crime-qtest-shim.h"

static int render_test_main(int argc, char **argv);
#define main render_test_main
#include "../qtest/sgi-crime-render-test.c"
#undef main

static const unsigned tiled_out[] = {
    0x228, 0x218, 0x124, 0x224, 0x225, 0x226, 0x227,
};
static const unsigned tiled_in[] = {0x228, 0x124, 0x224, 0x225, 0x226, 0x227};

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

static unsigned small_or(QTestState *s, unsigned most, unsigned few)
{
    return 1 + below(s, chance(s, 20) ? most : few);
}

/* Fields as the transfer qtests vary them, inside what their model covers. */
static GLTransferCase random_case(QTestState *s)
{
    static const int edges[] = {126, -2, 2046};
    static const uint32_t classes[] = {0, 0x00800000, 0x48000000};
    GLTransferCase t = gl_transfer_case();
    unsigned kind = below(s, 3), linear = below(s, 2), bank = below(s, 3);
    int origin = (int)below(s, 3) - 1;

    if (kind == 0) {
        t.source_mode = 0x1228 | linear << 10;
        t.destination_mode = tiled_out[below(s, 7)] | bank << 10;
        t.kx = small_or(s, 16, 3);
        t.ky = small_or(s, 16, 3);
        t.advance = 4 + below(s, 40);
        t.address ^= linear ? 0x80000000U : 0;
    } else if (kind == 1) {
        t.source_mode = tiled_in[below(s, 6)] | bank << 10;
        t.destination_mode = 0x1228 | linear << 10;
        t.stride = 4 + below(s, 40);
        t.linear = (t.linear & ~3U) | below(s, 4);
    } else {
        t.source_mode = tiled_in[below(s, 6)] | ((bank + 1) % 3) << 10;
        t.destination_mode = tiled_out[below(s, 7)] | bank << 10;
        t.hx = chance(s, 50) ? 1 : -1;
        t.hy = chance(s, 50) ? 1 : -1;
    }
    if (chance(s, 15)) {
        t.source_mode |= 0xa5e00001;
        t.destination_mode |= 0x5a5fe000;
    }
    t.direction = below(s, 4);
    t.width = chance(s, 40) ? 2 * t.kx + 1 : small_or(s, 20, 8);
    t.height = chance(s, 40) ? 2 * t.ky + 1 : small_or(s, 10, 6);
    t.x = chance(s, 25) ? edges[below(s, 3)] : 100 + (int)below(s, 40);
    t.y = chance(s, 25) ? edges[below(s, 3)] : 100 + (int)below(s, 40);
    if (kind == 0 && chance(s, 20)) {
        /* Where a remapped tile meets the linear source, or aliases itself. */
        t.x = 126 + below(s, 2);
        t.y = 82 + below(s, 4);
        t.height = MAX(t.height, 6);
        t.width = chance(s, 40) ? 130 + below(s, 10) : MAX(t.width, 3);
        t.destination_mode = (t.destination_mode & ~0x1fffU) | 0x228;
        t.source_mode = 0x1228;
        t.address = 0x12345ffd;
    }
    if (t.x < 100 || t.x > 140 || t.y < 100 || t.y > 140) {
        /* The qtest model's pixel region needs a few pixels to be valid. */
        t.width = MAX(t.width, 4);
        t.height = MAX(t.height, 4);
    }
    t.coordinate_class = classes[below(s, 3)];
    t.ox += origin;
    t.oy -= 2 * origin;
    t.sox -= 3 * origin;
    t.soy += origin;
    if (chance(s, 35)) {
        t.draw = (t.draw & ~0x78U) | below(s, 16) << 3;
    }
    if (chance(s, 30)) {
        t.draw |= 0x100;
    }
    if (chance(s, 30)) {
        t.draw |= 0x80;
        t.plane = rng32(s);
    }
    if (chance(s, 30)) {
        t.draw |= 0x200;
        t.rop = below(s, 16);
    }
    if (chance(s, 35)) {
        t.draw |= 0x400;
        t.function = below(s, 5) << 8 | below(s, 13) << 4 | below(s, 12);
        t.constant = rng32(s);
    }
    if (chance(s, 20)) {
        t.draw |= 0x10000;
    }
    if (chance(s, 20)) {
        t.primitive_extra = 1U << (19 + below(s, 5));
    }
    if (chance(s, 30)) {
        t.draw |= 0x100000;
        t.scissor = bounds(t.x + (t.width > 1) - t.ox,
                           t.y + (t.height > 1) - t.oy,
                           t.x + t.width - 1 - t.ox,
                           t.y + t.height - 1 - t.oy);
    }
    if (chance(s, 25)) {
        unsigned slot = below(s, 5);

        t.clip = (1U << (5 + slot)) | (below(s, 2) << slot);
        t.screen[slot] = bounds(127, 127, 130, 129);
    }
    return t;
}

static void start_state(QTestState **s, uint64_t seed)
{
    *s = start_indexed_state();
    (*s)->pair.seed = seed;
}

/* Cases that stay in the qtest model: its reference model checks them too. */
static void test_random_valid(void)
{
    for (unsigned n = 0; n < 60; n++) {
        QTestState *s;

        start_state(&s, 1000 + n);
        for (unsigned i = 0; i < 30; i++) {
            GLTransferCase t = random_case(s);

            gl_transfer_run(s, &t);
        }
        qtest_quit(s);
    }
}

static uint32_t base_value(const GLTransferCase *t, unsigned word)
{
    switch (word) {
    case 0x0:
        return t->source_mode;
    case 0x8:
        return t->destination_mode;
    case 0x18:
        return t->draw;
    case 0x1a8:
        return t->function;
    case 0x1b0:
        return t->rop;
    default:
        return 0;
    }
}

/* Stage a drawn command, break some of its registers, and start it. */
static void perturb(QTestState *s, const GLTransferCase *t)
{
    static const unsigned words[] = {
        0x0, 0x8, 0x10, 0x18, 0x50, 0x58, 0x60, 0x80, 0x84, 0x88, 0x8c,
        0xa0, 0xa8, 0xac, 0xb0, 0xb4, 0x1a0, 0x1a8, 0x1b0, 0x1b8,
    };
    static const unsigned starts[] = {
        0x0, 0x8, 0x10, 0x18, 0x50, 0x58, 0x60, 0xa0, 0xa8, 0xac, 0xb0, 0xb4,
        0x190, 0x194, 0x1a0, 0x1a8, 0x1b0, 0x1b8,
    };
    unsigned count = 1 + below(s, 3);

    gl_transfer_stage(s, t);
    for (unsigned n = 0; n < count; n++) {
        unsigned word = words[below(s, ARRAY_SIZE(words))];
        uint32_t base = base_value(t, word), value;

        switch (below(s, 7)) {
        case 5:
            value = 0xffffff00U + below(s, 256);
            break;
        case 6:
            value = 0x1ffff + below(s, 3) - 1;
            break;
        case 0:
            value = rng32(s);
            break;
        case 1:
            value = 1U << below(s, 32);
            break;
        case 2:
            value = base ^ (1U << below(s, 24));
            break;
        case 3:
            value = chance(s, 50) ? 0 : UINT32_MAX;
            break;
        default:
            value = base + below(s, 5) - 2;
            break;
        }
        qtest_writel(s, DE + word, value);
    }
    if (chance(s, 15)) {
        unsigned slot = below(s, 6);

        qtest_writeq(s, DE + 0x20 + 8 * slot,
                     bounds(below(s, 4000), below(s, 4000),
                            below(s, 4000), below(s, 4000)));
    }
    if (chance(s, 20)) {
        qtest_writel(s, DE + 0x10, rng32(s) & 0x3ff);
    }
    if (chance(s, 20)) {
        /* Point a tile at the 64 KiB frames the linear banks map. */
        unsigned bank = below(s, 3), index = below(s, 4) + 16 * below(s, 2);

        tile(s, bank, index, 0x40 + below(s, 2));
    }
    if (((t->destination_mode >> 10) & 7) < 3 && t->x >= 126 && t->x < 128 &&
        t->y >= 82 && t->y < 86 && chance(s, 80)) {
        unsigned bank = (t->destination_mode >> 10) & 7;

        tile(s, bank, 0, 0x40);
        if (t->width > 128) {
            tile(s, bank, 0, 0x41);
            tile(s, bank, 1, 0x41);
        }
    }
    if (chance(s, 25)) {
        pair_fail(&s->pair, s->pair.live.host.resolves + below(s, 80),
                  CRIME_TEST_NEVER, CRIME_TEST_NEVER);
    }
    if (chance(s, 60)) {
        qtest_writel(s, DE + 0x9f0, rng32(s));
    } else {
        unsigned word = starts[below(s, ARRAY_SIZE(starts))];

        qtest_writel(s, DE + 0x800 + word, base_value(t, word) +
                     (chance(s, 50) ? 0 : below(s, 3)));
    }
    pair_fail(&s->pair, CRIME_TEST_NEVER, CRIME_TEST_NEVER,
              CRIME_TEST_NEVER);
}

/*
 * Read and write failures are not injected: the frozen engine asserts on
 * them where the Rust one refuses, so they are covered by crate tests.
 */
static void test_random_perturbed(void)
{
    for (unsigned n = 0; n < 80; n++) {
        QTestState *s;

        start_state(&s, 5000 + n);
        for (unsigned i = 0; i < 25; i++) {
            GLTransferCase t = random_case(s);

            gl_transfer_run(s, &t);
            perturb(s, &t);
            if (chance(s, 40)) {
                perturb(s, &t);
            }
        }
        qtest_quit(s);
    }
}

/* Pitches and addresses on each side of the 32 page and 4 GiB limits. */
static void test_envelope_edges(void)
{
    QTestState *s;

    start_state(&s, 9000);
    color_map_linear(s);
    for (unsigned kind = 0; kind < 2; kind++) {
        for (unsigned d = 0; d < 8; d++) {
            for (unsigned top = 0; top < 2; top++) {
                GLTransferCase t = gl_transfer_case();

                t.width = t.height = 2;
                t.source_mode = kind ? 0x628 : 0x1228;
                t.destination_mode = kind ? 0x1628 : 0x228;
                if (top) {
                    t.address = t.linear = 0xfffffff0U + 2 * d;
                } else {
                    t.advance = t.stride = 0x1eff4 + d;
                }
                gl_transfer_stage(s, &t);
                qtest_writel(s, DE + 0x9f0, 0);
            }
        }
    }
    qtest_quit(s);
}

static void test_refusals_reached(void)
{
    static const char *const reasons[] = {
        "unsupported GL pixel transfer",
        "unsupported GL transfer START",
        "unsupported GL transfer color state",
        "invalid GL transfer clipping",
        "unsupported GL upload steps",
        "invalid GL upload envelope",
        "unsupported GL tiled source",
        "invalid GL source coordinates",
        "unsupported GL download stride",
        "invalid GL download envelope",
        "invalid GL transfer mapping",
        "invalid GL transfer source RAM",
        "GL transfer destination aliases",
        "GL linear transfer overlaps",
    };

    g_assert_cmpuint(shim_writes, >, 300000);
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
    g_test_add_func("/crime-engine/gl-transfer/random-valid",
                    test_random_valid);
    g_test_add_func("/crime-engine/gl-transfer/random-perturbed",
                    test_random_perturbed);
    g_test_add_func("/crime-engine/gl-transfer/envelope-edges",
                    test_envelope_edges);
    g_test_add_func("/crime-engine/gl-transfer/refusals-reached",
                    test_refusals_reached);
    return g_test_run();
}
