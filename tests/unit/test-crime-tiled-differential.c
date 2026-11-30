/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * Tiled MTE transfers on the live engine and its frozen reference, drawn at
 * random for every depth, stipple, direction and bank, then perturbed.
 */
#include "qemu/osdep.h"
#include "qemu/units.h"
#include "crime-engine-pair.h"
#include "frozen_crime_engine.h"

#define RE_TLB 0x1001000ULL
#define MTE 0x1003000ULL
#define RAM_SIZE (1 * MiB)
#define FRAMES 16
/* The live engine plans at most 512 MiB of 72-byte records. */
#define PLAN_PIXELS ((512ULL << 20) / 72)
#define LIMIT_REASON "tiled transfer plan exceeds limit"

typedef struct Totals {
    unsigned cases, ops, refused, soft, writes, notes, limited, checked;
    GHashTable *reasons;
} Totals;

typedef struct Cmd {
    uint32_t p[10];
    bool copy;
    unsigned dbank, sbank;
    unsigned depth;
    bool stipple;
    int dy;
    unsigned width, height;
} Cmd;

/* The renderer's translation words as last written, per bank. */
typedef struct Tlb {
    uint64_t word[3 * 64];
    int frame[3][256];              /* RAM frame of a tile, or -1 */
    unsigned window[3][256];
} Tlb;

static void tlb_init(Tlb *t)
{
    memset(t, 0, sizeof(*t));
    memset(t->frame, 0xff, sizeof(t->frame));
}

static void tlb_set(Pair *p, Tlb *t, unsigned bank, unsigned index,
                    unsigned entry)
{
    uint64_t *w = &t->word[bank * 64 + index / 4];
    unsigned shift = 48 - 16 * (index % 4);

    *w = (*w & ~(0xffffULL << shift)) | (uint64_t)entry << shift;
    pair_write(p, RE_TLB + bank * 0x200 + (index / 4) * 8, *w, 8);
}

static void tlb_map(Pair *p, Tlb *t, unsigned bank, unsigned index,
                    unsigned frame, unsigned window)
{
    t->frame[bank][index] = frame;
    t->window[bank][index] = window;
    tlb_set(p, t, bank, index, 0x8000 | window << 14 | frame);
}

static unsigned tile_of(unsigned x, unsigned y)
{
    return y / 128 * 16 + x / 512;
}

static uint64_t ram_at(const Tlb *t, unsigned bank, unsigned x, unsigned y)
{
    return (uint64_t)t->frame[bank][tile_of(x, y)] * 65536 +
           (y % 128) * 512 + x % 512;
}

static uint32_t xy(unsigned x, unsigned y)
{
    return x << 16 | y;
}

static void stage(Pair *p, const uint32_t *param, bool skip_start_word)
{
    for (unsigned i = 0; i < 10; i++) {
        if (i != 7 || !skip_start_word) {
            pair_write(p, MTE + 8 * i, param[i], 4);
        }
    }
}

/* Stage the parameters and START by one of the register forms. */
static void run(Pair *p, const uint32_t *param)
{
    unsigned form = pair_below(p, 100);

    stage(p, param, form < 70);
    if (form < 70) {
        pair_write(p, MTE + 0x838, param[7], 4);
    } else {
        unsigned i = pair_chance(p, 50) ? 0 : 7;

        pair_write(p, MTE + 0x800 + 8 * i, param[i], 4);
    }
}

/*
 * A command the engine admits: tiles each mapped to a RAM frame of their
 * own, a few through the second window; false if the RAM has too few frames.
 */
static bool valid_command(Pair *p, Tlb *t, Cmd *c)
{
    unsigned pb, x0, x1, y0, y1, sx0, sy0, ytop, syt;
    unsigned frames[FRAMES], next = 0;
    bool aligned;

    c->copy = pair_chance(p, 40);
    c->depth = c->copy ? 0 : pair_below(p, 3);
    c->stipple = !c->copy && pair_chance(p, 30);
    c->dbank = pair_below(p, 3);
    c->sbank = c->copy && pair_chance(p, 80) ?
               (c->dbank + 1 + pair_below(p, 2)) % 3 : c->dbank;
    c->dy = c->copy && pair_chance(p, 40) ? -1 : 1;
    pb = 1U << c->depth;
    aligned = !c->copy && (c->depth != 2 || c->stipple);
    c->width = 1 + pair_below(p, pair_chance(p, 20) ? 1300 : 200);
    c->height = 1 + pair_below(p, pair_chance(p, 20) ? 280 : 50);
    if (aligned) {
        c->width = (c->width + pb - 1) / pb * pb;
    }
    x0 = pair_below(p, 8192 - c->width + 1) & ~(aligned ? pb - 1 : 0);
    x1 = x0 + c->width - 1;
    y0 = pair_below(p, 2048 - c->height + 1);
    y1 = y0 + c->height - 1;
    sx0 = c->sbank == c->dbank ? x0 : pair_below(p, 8192 - c->width + 1);
    sy0 = pair_below(p, 2048 - c->height + 1);
    ytop = c->dy == 1 ? y0 : y1;
    syt = c->dy == 1 ? sy0 : sy0 + c->height - 1;
    memset(c->p, 0, sizeof(c->p));
    c->p[0] = c->dbank << 2 | c->depth << 8 | c->stipple << 10 | c->copy << 11 |
              (c->copy ? c->sbank << 5 : 0) | pair_below(p, 4);
    c->p[1] = pair_chance(p, 60) ? UINT32_MAX : pair_rng(p);
    c->p[2] = pair_rng(p);
    c->p[3] = pair_rng(p);
    c->p[4] = xy(sx0, syt);
    c->p[5] = xy(sx0 + c->width - 1, c->dy == 1 ? syt + c->height - 1 : sy0);
    c->p[6] = xy(x0, ytop);
    c->p[7] = xy(x1, c->dy == 1 ? y1 : y0);
    c->p[9] = c->dy == 1 ? 1 : UINT32_MAX;
    c->p[8] = c->copy ? c->p[9] : pair_below(p, 3);

    for (unsigned i = 0; i < FRAMES; i++) {
        frames[i] = i;
    }
    for (unsigned i = FRAMES - 1; i; i--) {
        unsigned j = pair_below(p, i + 1), swap = frames[i];

        frames[i] = frames[j];
        frames[j] = swap;
    }
    for (unsigned side = 0; side < (c->copy ? 2 : 1); side++) {
        unsigned bank = side ? c->sbank : c->dbank;
        unsigned fx0 = side ? sx0 : x0, fy0 = side ? sy0 : y0;

        for (unsigned ty = fy0 / 128; ty <= (fy0 + c->height - 1) / 128; ty++) {
            for (unsigned tx = fx0 / 512;
                 tx <= (fx0 + c->width - 1) / 512; tx++) {
                unsigned index = ty * 16 + tx;

                if (t->frame[bank][index] >= 0) {
                    continue;
                }
                if (next == FRAMES) {
                    return false;
                }
                tlb_map(p, t, bank, index, frames[next++],
                        pair_chance(p, 25));
            }
        }
    }
    return true;
}

/* What the rectangle should leave in RAM, for commands the model covers. */
static bool model(const Tlb *t, const Cmd *c, const uint8_t *before,
                  uint8_t *after)
{
    unsigned x0 = c->p[6] >> 16, y0 = c->p[6] & 0xffff;
    unsigned sx0 = c->p[4] >> 16, sy0 = c->p[4] & 0xffff;
    unsigned pb = 1U << c->depth, base = x0 & ~31U;

    if (c->copy && c->sbank == c->dbank) {
        return false;
    }
    memcpy(after, before, RAM_SIZE);
    for (unsigned r = 0; r < c->height; r++) {
        for (unsigned i = 0; i < c->width; i++) {
            unsigned x = x0 + i, y = y0 + c->dy * r;
            unsigned bit = ((x - base) / pb) & 31;
            uint64_t dst = ram_at(t, c->dbank, x, y);

            if (!(c->p[1] & (0x80000000U >> (x & 31))) ||
                (c->stipple && !(c->p[2] & (0x80000000U >> bit)))) {
                continue;
            }
            after[dst] = c->copy ?
                before[ram_at(t, c->sbank, sx0 + i, sy0 + c->dy * r)] :
                c->p[3] >> (8 * (3 - (x & 3)));
        }
    }
    return true;
}

/* Flip, boundary or break one thing, or fail a call of the commit. */
static void perturb(Pair *p, Tlb *t, Cmd *c)
{
    unsigned bank = pair_chance(p, 70) ? c->dbank : c->sbank;
    unsigned used[256], n = 0, count = c->width * c->height;

    for (unsigned i = 0; i < 256; i++) {
        if (t->frame[bank][i] >= 0) {
            used[n++] = i;
        }
    }
    switch (pair_below(p, 9)) {
    case 0:
        tlb_set(p, t, bank, used[pair_below(p, n)], 0);
        break;
    case 1:
        if (n > 1) {
            unsigned a = used[pair_below(p, n)], b = used[pair_below(p, n)];

            tlb_map(p, t, bank, a, t->frame[bank][b],
                    pair_chance(p, 50) ? t->window[bank][b] : 1);
        }
        break;
    case 2:
        tlb_map(p, t, bank, used[pair_below(p, n)],
                FRAMES + pair_below(p, 4), 0);
        break;
    case 3:
        c->p[pair_below(p, 10)] ^= 1U << pair_below(p, 32);
        break;
    case 4:
        c->p[pair_below(p, 10)] = pair_rng(p);
        break;
    case 5: {
        static const uint32_t edges[] = {
            0, 1, 511, 512, 8191, 8192, 8193, 127, 128, 2047, 2048, 2049,
        };
        unsigned slot = 4 + pair_below(p, 4);

        c->p[slot] = edges[pair_below(p, ARRAY_SIZE(edges))] << 16 |
                     edges[pair_below(p, ARRAY_SIZE(edges))];
        break;
    }
    case 6:
        pair_fail(p, pair_below(p, 2 * count + 3), pair_below(p, count + 2),
                  pair_below(p, count + 2));
        break;
    case 7:
        pair_fail(p, CRIME_TEST_NEVER, pair_below(p, count + 2),
                  CRIME_TEST_NEVER);
        break;
    default: {
        uint64_t s = (uint64_t)pair_below(p, FRAMES) << 16;

        pair_block(p, s, s + 512 * (1 + pair_below(p, 200)));
        break;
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
    t->limited += p->live_only;
    g_hash_table_iter_init(&it, p->reasons);
    while (g_hash_table_iter_next(&it, &key, NULL)) {
        g_hash_table_add(t->reasons, key);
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
                   "%u notes, %u distinct reasons, %u over the plan limit, "
                   "%u checked against the model", name, t->cases, t->ops,
                   t->refused, t->soft, t->writes, t->notes,
                   g_hash_table_size(t->reasons), t->limited, t->checked);
}

/* Pixels of the plan the parameters ask for, as the engine counts them. */
static uint64_t plan_pixels(const uint32_t *param)
{
    int x0 = param[6] >> 16, x1 = param[7] >> 16;
    int y0 = param[6] & 0xffff, y1 = param[7] & 0xffff;

    return x1 < x0 ? 0 : (uint64_t)(x1 - x0 + 1) * (abs(y1 - y0) + 1);
}

/*
 * The live engine refuses a plan over the limit where the frozen one would
 * allocate it: the only difference allowed.
 */
static void run_sized(Pair *p, const uint32_t *param)
{
    p->live_only_reason = plan_pixels(param) > PLAN_PIXELS ? LIMIT_REASON :
                                                             NULL;
    run(p, param);
    p->live_only_reason = NULL;
}

static void step(Pair *p, Tlb *t, Totals *tot)
{
    Cmd c;
    g_autofree uint8_t *before = g_malloc(RAM_SIZE);
    g_autofree uint8_t *after = g_malloc(RAM_SIZE);
    bool perturbed = pair_chance(p, 55), modelled;

    pair_fail(p, CRIME_TEST_NEVER, CRIME_TEST_NEVER, CRIME_TEST_NEVER);
    pair_block(p, 0, 0);
    for (unsigned i = 0; i < ARRAY_SIZE(t->word); i++) {
        if (t->word[i]) {
            pair_write(p, RE_TLB + (i / 64) * 0x200 + (i % 64) * 8, 0, 8);
        }
    }
    tlb_init(t);
    if (!valid_command(p, t, &c)) {
        return;
    }
    memcpy(before, p->live.host.ram, RAM_SIZE);
    modelled = !perturbed && model(t, &c, before, after);
    if (perturbed) {
        perturb(p, t, &c);
    }
    run_sized(p, c.p);
    if (modelled) {
        g_assert(!memcmp(p->live.host.ram, after, RAM_SIZE));
        tot->checked++;
    }
    for (unsigned i = 0; i < 3; i++) {
        pair_read(p, MTE + 8 * pair_below(p, 10), 4);
    }
}

static void test_random(void)
{
    static const char *const reasons[] = {
        "unsupported tiled transfer",
        "invalid tiled source bounds",
        "invalid tiled mapping",
        "unsupported tiled alias or overlap",
        "validated source failed",
        "validated RAM write failed",
    };
    Totals t = { .reasons = g_hash_table_new(g_str_hash, g_str_equal) };

    for (unsigned i = 0; i < 400; i++) {
        Pair p;
        Tlb tlb;

        pair_init(&p, 1000 + i, true, RAM_SIZE, true);
        tlb_init(&tlb);
        for (unsigned n = 0; n < 6; n++) {
            step(&p, &tlb, &t);
            if (pair_chance(&p, 10)) {
                pair_reset(&p);
                tlb_init(&tlb);
            }
        }
        pair_end(&p);
        absorb(&t, &p);
        pair_free(&p);
    }
    report("random", &t);
    g_assert_cmpuint(t.writes, >, 5000);
    g_assert_cmpuint(t.checked, >, 100);
    require_reasons(&t, reasons, ARRAY_SIZE(reasons));
    g_hash_table_destroy(t.reasons);
}

/*
 * A fill of w by h bytes from (x, y) in bank 0 at pixel depth `depth`; a
 * plan over the limit goes to the live engine alone.
 */
static bool sweep_fill(Pair *p, unsigned depth, unsigned x, unsigned y,
                       unsigned w, unsigned h)
{
    uint32_t param[10] = { 0 };
    unsigned pb = 1U << depth;
    bool admitted = x + w <= 8192 && y + h <= 2048 &&
                    (depth == 2 || (x % pb == 0 && (x + w) % pb == 0));

    param[0] = depth << 8;
    param[1] = UINT32_MAX;
    param[3] = pair_rng(p);
    param[6] = xy(x, y);
    param[7] = xy(x + w - 1, y + h - 1);
    param[9] = 1;
    run_sized(p, param);
    return admitted && (uint64_t)w * h > PLAN_PIXELS;
}

static void test_sweep(void)
{
    static const unsigned widths[] = { 1, 2, 4, 511, 512, 513, 4096, 8192 };
    static const unsigned heights[] = { 1, 127, 128, 129, 2048 };
    static const unsigned xs[] = { 0, 1, 508, 511, 512, 8191 };
    static const unsigned ys[] = { 0, 1, 127, 128, 2047 };
    Totals t = { .reasons = g_hash_table_new(g_str_hash, g_str_equal) };
    unsigned expected = 0;
    Pair p;
    Tlb tlb;

    pair_init(&p, 77, true, RAM_SIZE, true);
    tlb_init(&tlb);
    for (unsigned i = 0; i < 3; i++) {
        tlb_map(&p, &tlb, 0, i, i, i & 1);
    }
    for (unsigned d = 0; d < 3; d++) {
        for (unsigned a = 0; a < ARRAY_SIZE(widths); a++) {
            for (unsigned b = 0; b < ARRAY_SIZE(heights); b++) {
                for (unsigned c = 0; c < ARRAY_SIZE(xs); c++) {
                    expected += sweep_fill(&p, d, xs[c],
                                           ys[(a + b + c) % ARRAY_SIZE(ys)],
                                           widths[a], heights[b]);
                }
            }
        }
    }
    /* Either side of the limit: the largest plan runs, one more is refused. */
    expected += sweep_fill(&p, 2, 0, 0, 8192, 910);
    expected += sweep_fill(&p, 2, 0, 0, 8192, 911);
    expected += sweep_fill(&p, 2, 0, 0, 3640, 2048);
    expected += sweep_fill(&p, 2, 0, 0, 3641, 2048);
    expected += sweep_fill(&p, 2, 0, 0, 8192, 2048);
    expected += sweep_fill(&p, 0, 0, 0, 8192, 911);
    pair_end(&p);
    absorb(&t, &p);
    pair_free(&p);
    report("sweep", &t);
    g_assert_cmpuint(t.limited, ==, expected);
    g_assert_true(g_hash_table_contains(t.reasons, LIMIT_REASON));
    g_assert_true(g_hash_table_contains(t.reasons, "invalid tiled mapping"));
    g_hash_table_destroy(t.reasons);
}

/* A copy of w by h bytes from bank 0 to bank 1, at the positions given. */
static void edge_copy(Pair *p, unsigned sx, unsigned sy, unsigned dx,
                      unsigned dy, unsigned w, unsigned h)
{
    uint32_t param[10] = { 0 };

    param[0] = 1 << 11 | 1 << 2;
    param[1] = UINT32_MAX;
    param[4] = xy(sx, sy);
    param[5] = xy(sx + w - 1, sy + h - 1);
    param[6] = xy(dx, dy);
    param[7] = xy(dx + w - 1, dy + h - 1);
    param[8] = param[9] = 1;
    run(p, param);
}

/* Rectangles one byte inside, on and past each edge of the buffers. */
static void test_edges(void)
{
    static const unsigned widths[] = { 1, 4, 512, 513 };
    static const unsigned heights[] = { 1, 2, 128 };
    Totals t = { .reasons = g_hash_table_new(g_str_hash, g_str_equal) };
    Pair p;
    Tlb tlb;

    pair_init(&p, 9, true, RAM_SIZE, true);
    tlb_init(&tlb);
    tlb_map(&p, &tlb, 0, 255, 1, 0);
    tlb_map(&p, &tlb, 0, 0, 2, 1);
    tlb_map(&p, &tlb, 1, 0, 3, 0);
    tlb_map(&p, &tlb, 1, 255, 4, 1);
    for (unsigned a = 0; a < ARRAY_SIZE(widths); a++) {
        for (unsigned b = 0; b < ARRAY_SIZE(heights); b++) {
            for (int ex = -1; ex <= 1; ex++) {
                for (int ey = -1; ey <= 1; ey++) {
                    unsigned w = widths[a], h = heights[b];
                    unsigned x = 8192 - w + ex, y = 2048 - h + ey;

                    edge_copy(&p, x, y, 0, 0, w, h);
                    edge_copy(&p, 0, 0, x, y, w, h);
                    edge_copy(&p, x, y, x, y, w, h);
                }
            }
        }
    }
    pair_end(&p);
    absorb(&t, &p);
    pair_free(&p);
    report("edges", &t);
    g_assert_true(g_hash_table_contains(t.reasons,
                                        "invalid tiled source bounds"));
    g_assert_true(g_hash_table_contains(t.reasons,
                                        "unsupported tiled transfer"));
    g_hash_table_destroy(t.reasons);
}

/* The widest rectangle that fits the RAM, all 16 tiles of a row of tiles. */
static void test_full_width(void)
{
    Totals t = { .reasons = g_hash_table_new(g_str_hash, g_str_equal) };
    uint32_t param[10] = { 0 };
    uint8_t *before;
    Pair p;
    Tlb tlb;

    pair_init(&p, 5, true, RAM_SIZE, true);
    tlb_init(&tlb);
    for (unsigned i = 0; i < 16; i++) {
        tlb_map(&p, &tlb, 0, i, 15 - i, 0);
    }
    before = g_memdup2(p.live.host.ram, RAM_SIZE);
    param[0] = 2 << 8 | 1;
    param[1] = UINT32_MAX;
    param[3] = 0x11223344;
    param[6] = xy(0, 5);
    param[7] = xy(8191, 104);
    param[9] = 1;
    run(&p, param);
    for (unsigned y = 0; y < 128; y++) {
        for (unsigned x = 0; x < 8192; x++) {
            uint64_t at = ram_at(&tlb, 0, x, y);

            g_assert_cmphex(p.live.host.ram[at], ==,
                            y >= 5 && y < 105 ? (0x11223344 >>
                                                 (8 * (3 - (x & 3)))) & 0xff :
                            before[at]);
        }
    }
    g_assert_cmpuint(p.writes, ==, 8192 * 100);
    pair_end(&p);
    absorb(&t, &p);
    pair_free(&p);
    g_free(before);
    g_hash_table_destroy(t.reasons);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/crime-tiled/differential/random", test_random);
    g_test_add_func("/crime-tiled/differential/sweep", test_sweep);
    g_test_add_func("/crime-tiled/differential/edges", test_edges);
    g_test_add_func("/crime-tiled/by-hand/full-width", test_full_width);
    return g_test_run();
}
