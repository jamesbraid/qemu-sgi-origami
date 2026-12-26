/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * Runs the live CRIME engine and its frozen reference through the same
 * accesses and RAM and compares returns, refusals, notes, writes and state.
 */
#include "qemu/osdep.h"
#include "qemu/units.h"
#include "crime-engine-pair.h"
#include "frozen_crime_engine.h"

#define CLIP_TLB 0x10016e0ULL
#define TLB 0x1001700ULL
#define MTE 0x1003000ULL
#define RAM_SIZE (1 * MiB)

typedef struct Totals {
    unsigned cases, ops, refused, soft, writes, notes;
    GHashTable *reasons;
} Totals;


/* One RAM page as a transfer TLB entry; a few are wrong in some way. */
static uint32_t tlb_entry(Pair *p, const unsigned *pool, unsigned pages)
{
    static const uint32_t windows[] = { 0, 0x40000, 0x80000 };
    uint32_t frame = pool[pair_below(p, pages)];
    unsigned bad = p->noisy ? 40 : 3;

    if (!pair_chance(p, bad)) {
        return 0x80000000U | (frame + windows[pair_below(p, 3)]);
    }
    switch (pair_below(p, 4)) {
    case 0:
        return 0x80000000U | (frame + 0xc0000);    /* outside every window */
    case 1:
        return 0x80000000U | (frame + (RAM_SIZE >> 12));  /* past RAM */
    case 2:
        return 0x80000000U | frame | (1U << (20 + pair_below(p, 11)));
    default:
        return frame;                              /* valid bit clear */
    }
}

/* Words 0..15 are the first bank's entries, 16..31 the second's. */
static void fill_tlb(Pair *p)
{
    unsigned pool[6];
    unsigned pages = 1 + pair_below(p, 6);

    for (unsigned i = 0; i < pages; i++) {
        pool[i] = pair_below(p, RAM_SIZE >> 12);
    }
    for (unsigned word = 0; word < 32; word++) {
        if (pair_chance(p, 85)) {
            uint64_t hi = tlb_entry(p, pool, pages);
            uint64_t lo = tlb_entry(p, pool, pages);

            pair_write(p, TLB + 8 * word, hi << 32 | lo, 8);
        }
    }
}

/* The parameter slots that can be written and that START on write. */
static const unsigned slots[] = { 0, 1, 3, 4, 5, 6, 7, 8, 9 };

static void start(Pair *p, const uint32_t *param)
{
    unsigned form = pair_below(p, 100);

    if (form < 55) {
        pair_write(p, MTE + 0x838, param[7], 4);
    } else if (form < 65) {
        pair_write(p, MTE + 0x870, 0, 4);
    } else if (form < 72) {
        pair_write(p, MTE + 0x810, param[2], 4);
    } else {
        unsigned i = slots[pair_below(p, ARRAY_SIZE(slots))];

        pair_write(p, MTE + 0x800 + 8 * i, param[i], 4);
    }
}

static void random_failures(Pair *p, unsigned percent)
{
    if (pair_chance(p, percent)) {
        pair_fail(p, pair_chance(p, 40) ? pair_below(p, 6) : CRIME_TEST_NEVER,
                  pair_chance(p, 40) ? pair_below(p, 4) : CRIME_TEST_NEVER,
                  pair_chance(p, 40) ? pair_below(p, 4) : CRIME_TEST_NEVER);
    }
}

static void random_linear(Pair *p)
{
    uint32_t param[10] = { 0 };
    unsigned dst = pair_chance(p, 92) ? 4 + pair_below(p, 2) : pair_below(p, 8);
    unsigned src = pair_chance(p, 92) ? 4 + pair_below(p, 2) : pair_below(p, 8);
    bool copy = pair_chance(p, 45);

    if (pair_chance(p, 85)) {
        fill_tlb(p);
    }
    param[0] = dst << 2 | (copy ? 1U << 11 | src << 5 : 0) | pair_below(p, 4);
    if (pair_chance(p, 4)) {
        param[0] |= 1U << (8 + pair_below(p, 24));
    }
    param[1] = pair_chance(p, 95) ? UINT32_MAX : pair_rng(p);
    param[3] = pair_chance(p, 30) ? 0 : pair_rng(p);
    param[4] = pair_below(p, 6 * 4096);
    param[6] = pair_below(p, 6 * 4096);
    /* Mostly equal lengths, so copies reach the commit. */
    param[5] = param[4] +
               pair_below(p, pair_chance(p, 80) ? 3 * 4096 : 40 * 4096);
    param[7] = pair_chance(p, 75) ? param[6] + (param[5] - param[4]) :
               param[6] + pair_below(p, 3 * 4096);
    if (pair_chance(p, 3)) {
        param[7] = param[6] - 1;
    }
    if (pair_chance(p, 2)) {
        param[5] = param[4] + 0x20000;
    }
    if (pair_chance(p, 6)) {
        /* Equal ranges at the top of the 4 GiB address space. */
        uint32_t len = pair_below(p, 2 * 4096);

        param[4] = UINT32_MAX - len - pair_below(p, 4096);
        param[5] = param[4] + len;
        param[6] = UINT32_MAX - len - pair_below(p, 4096);
        param[7] = param[6] + len;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(slots); i++) {
        pair_write(p, MTE + 8 * slots[i], param[slots[i]],
                  pair_chance(p, 97) ? 4 : 8);
    }
    if (pair_chance(p, 10)) {
        pair_write(p, MTE + 0x10, pair_rng(p), 4);
    }
    random_failures(p, 20);
    if (pair_chance(p, 15)) {
        uint64_t s = (uint64_t)pair_below(p, RAM_SIZE >> 12) << 12;

        pair_block(p, s, s + 4096 * (1 + pair_below(p, 3)));
    }
    start(p, param);
    if (pair_chance(p, 30)) {
        start(p, param);
    }
    for (unsigned i = 0; i < 3; i++) {
        pair_read(p, MTE + 8 * slots[pair_below(p, ARRAY_SIZE(slots))], 4);
    }
    pair_read(p, TLB + 8 * pair_below(p, 32), 8);
}

static void random_clip(Pair *p)
{
    uint32_t param[10] = { 0 };
    unsigned x0 = pair_below(p, 512), y0 = pair_below(p, 1600);
    unsigned x1 = pair_chance(p, 90) ?
                  MIN(511, x0 + pair_below(p, 200)) : pair_below(p, 600);
    unsigned y1 = pair_chance(p, 90) ?
                  y0 + pair_below(p, 40) : pair_below(p, 2100);

    for (unsigned i = 0; i < 4; i++) {
        uint64_t word = 0;

        for (unsigned j = 0; j < 4; j++) {
            /* 64 KiB tiles of the 1 MiB RAM, a few past it, some invalid. */
            unsigned entry = pair_below(p, 16 + 8) |
                             (pair_chance(p, 85) ? 0x8000 : 0);

            word = word << 16 | entry;
        }
        pair_write(p, CLIP_TLB + 8 * i, word, 8);
    }
    param[0] = 6 << 2 | (pair_chance(p, 50) ? 1 : 0) |
               (pair_chance(p, 5) ? 0x100 : 0);
    param[1] = pair_chance(p, 97) ? UINT32_MAX : 0;
    param[3] = pair_rng(p);
    param[6] = x0 << 16 | y0;
    param[7] = x1 << 16 | y1;
    param[9] = pair_chance(p, 97) ? 1 : 2;
    for (unsigned i = 0; i < ARRAY_SIZE(slots); i++) {
        pair_write(p, MTE + 8 * slots[i], param[slots[i]], 4);
    }
    if (pair_chance(p, 20)) {
        pair_fail(p, CRIME_TEST_NEVER, CRIME_TEST_NEVER, pair_below(p, 6));
    }
    start(p, param);
    pair_read(p, CLIP_TLB + 8 * pair_below(p, 4), 8);
}

/* Stray accesses around the window: widths, alignment, unmapped offsets. */
static void random_noise(Pair *p)
{
    static const unsigned sizes[] = { 1, 2, 4, 8 };
    unsigned n = 1 + pair_below(p, 6);

    for (unsigned i = 0; i < n; i++) {
        hwaddr off = 0x1000000 + pair_below(p, 0x5000);

        if (pair_chance(p, 50)) {
            pair_write(p, off, pair_rng(p), sizes[pair_below(p, 4)]);
        } else {
            pair_read(p, off, sizes[pair_below(p, 4)]);
        }
    }
}

static void absorb(Totals *t, Pair *p)
{
    GHashTableIter it;
    gpointer key;

    t->cases++;
    t->ops += p->ops;
    t->refused += p->refused;
    t->soft += p->soft;
    t->writes += p->writes;
    t->notes += p->notes;
    g_hash_table_iter_init(&it, p->reasons);
    while (g_hash_table_iter_next(&it, &key, NULL)) {
        g_hash_table_add(t->reasons, key);
    }
}

static void run_cases(unsigned cases, bool legacy, uint64_t seed,
                      void (*generate)(Pair *), Totals *t)
{
    for (unsigned i = 0; i < cases; i++) {
        Pair p;

        pair_init(&p, seed + i, legacy, RAM_SIZE, true);
        for (unsigned step = 0; step < 4; step++) {
            generate(&p);
            if (pair_chance(&p, 12)) {
                random_noise(&p);
            }
            if (pair_chance(&p, 8)) {
                pair_reset(&p);
            }
        }
        pair_end(&p);
        absorb(t, &p);
        pair_free(&p);
    }
}

static void require_reasons(Totals *t, const char *const *reasons,
                            unsigned count)
{
    for (unsigned i = 0; i < count; i++) {
        if (!g_hash_table_contains(t->reasons, reasons[i])) {
            g_test_message("refusal never reached: %s", reasons[i]);
            g_assert_not_reached();
        }
    }
}

static void report(const char *name, const Totals *t)
{
    g_test_message("%s: %u cases, %u ops, %u refused, %u soft, %u writes, "
                   "%u notes, %u distinct reasons", name, t->cases, t->ops,
                   t->refused, t->soft, t->writes, t->notes,
                   g_hash_table_size(t->reasons));
}

static void test_mte_linear(void)
{
    static const char *const reasons[] = {
        "unsupported transfer mode or mask",
        "invalid destination translation or bounds",
        "invalid source translation or bounds",
        "destination aliases itself",
        "source and destination overlap",
        "validated RAM read failed",
        "validated RAM write failed",
    };
    Totals t = { .reasons = g_hash_table_new(g_str_hash, g_str_equal) };

    run_cases(4000, false, 1, random_linear, &t);
    run_cases(4000, true, 100000, random_linear, &t);
    report("linear", &t);
    g_assert_cmpuint(t.writes, >, 5000);
    g_assert_cmpuint(t.notes, >, 500);
    require_reasons(&t, reasons, ARRAY_SIZE(reasons));
    g_hash_table_destroy(t.reasons);
}

static void test_clip_clear(void)
{
    static const char *const reasons[] = {
        "unsupported CLIP clear",
        "invalid CLIP destination",
        "CLIP destination aliases itself",
        "validated CLIP RAM write failed",
    };
    Totals t = { .reasons = g_hash_table_new(g_str_hash, g_str_equal) };

    run_cases(2000, true, 200000, random_clip, &t);
    report("clip", &t);
    g_assert_cmpuint(t.writes, >, 2000);
    require_reasons(&t, reasons, ARRAY_SIZE(reasons));
    g_hash_table_destroy(t.reasons);
}

static void test_noise(void)
{
    Totals t = { .reasons = g_hash_table_new(g_str_hash, g_str_equal) };

    run_cases(500, false, 300000, random_noise, &t);
    run_cases(500, true, 400000, random_noise, &t);
    report("noise", &t);
    g_assert_cmpuint(t.refused, >, 100);
    g_assert_cmpuint(t.soft, >, 100);
    g_hash_table_destroy(t.reasons);
}

/* A clear worked out by hand, which also checks the harness itself. */
static void test_linear_clear_by_hand(void)
{
    Pair p;

    pair_init(&p, 7, false, RAM_SIZE, false);
    memset(p.live.host.ram + 0x3000, 0x5c, 4096);
    memset(p.frozen.host.ram + 0x3000, 0x5c, 4096);
    crime_test_host_touch(&p.live.host, 0x3000, 4096);
    crime_test_host_touch(&p.frozen.host, 0x3000, 4096);
    pair_write(&p, TLB, 0x8000000380000009ULL, 8);
    pair_write(&p, MTE, 4 << 2, 4);
    pair_write(&p, MTE + 8, UINT32_MAX, 4);
    pair_write(&p, MTE + 0x18, 0xa7a7a7a7, 4);
    pair_write(&p, MTE + 0x30, 7, 4);
    pair_write(&p, MTE + 0x838, 37, 4);
    g_assert_cmpuint(p.writes, ==, 1);
    g_assert_cmphex(p.live.host.ram[0x3006], ==, 0x5c);
    g_assert_cmphex(p.live.host.ram[0x3007], ==, 0xa7);
    g_assert_cmphex(p.live.host.ram[0x3025], ==, 0xa7);
    g_assert_cmphex(p.live.host.ram[0x3026], ==, 0x5c);
    pair_free(&p);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/crime-engine/by-hand/linear-clear",
                    test_linear_clear_by_hand);
    g_test_add_func("/crime-engine/differential/mte-linear", test_mte_linear);
    g_test_add_func("/crime-engine/differential/clip-clear", test_clip_clear);
    g_test_add_func("/crime-engine/differential/noise", test_noise);
    return g_test_run();
}
