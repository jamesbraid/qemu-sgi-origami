/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * Drives the production sampler and exact arithmetic and the frozen C on
 * the same seeded inputs and compares results bit for bit.
 */
#include "qemu/osdep.h"
#include "qemu/host-utils.h"
#include "crime-sampler-api.h"
#include "crime-rational-baseline.h"
#include "crime-texture-baseline.h"

#define RAM_BYTES (224 * 65536)

#ifdef CRIME_TEXTURE_ALLOCATION_WRAP
static int allocation_failure = -1;
static unsigned allocation_count;
void *__real_g_try_malloc(gsize size);
void *__real_g_try_malloc0(gsize size);
void *__real_g_try_malloc0_n(gsize count, gsize size);
void *__wrap_g_try_malloc(gsize size);
void *__wrap_g_try_malloc0(gsize size);
void *__wrap_g_try_malloc0_n(gsize count, gsize size);

static bool fail_allocation(void)
{
    return allocation_failure >= 0 &&
           allocation_count++ == (unsigned)allocation_failure;
}

void *__wrap_g_try_malloc(gsize size)
{
    return fail_allocation() ? NULL : __real_g_try_malloc(size);
}

void *__wrap_g_try_malloc0(gsize size)
{
    return fail_allocation() ? NULL : __real_g_try_malloc0(size);
}

void *__wrap_g_try_malloc0_n(gsize count, gsize size)
{
    return fail_allocation() ? NULL : __real_g_try_malloc0_n(count, size);
}
#endif

/* Fail the nth fallible allocation of whichever side runs next; -1 disarms. */
static void arm_allocation_failure(int nth)
{
#ifdef CRIME_TEXTURE_ALLOCATION_WRAP
    allocation_failure = nth;
    allocation_count = 0;
#endif
    sgi_crime_test_fail_allocation(nth);
}

static uint64_t rnd(uint64_t *state)
{
    *state ^= *state << 13;
    *state ^= *state >> 7;
    *state ^= *state << 17;
    return *state;
}

static unsigned below(uint64_t *state, unsigned n)
{
    return rnd(state) % n;
}

static void assert_integer(const CrimeInteger *a, const CrimeInteger *b)
{
    g_assert_cmpmem(a, sizeof(*a), b, sizeof(*b));
}

static void assert_rational(const CrimeRational *a, const CrimeRational *b)
{
    assert_integer(&a->numerator, &b->numerator);
    assert_integer(&a->denominator, &b->denominator);
    g_assert_cmpint(a->negative, ==, b->negative);
}

static CrimeInteger random_integer(uint64_t *state)
{
    CrimeInteger r = { 0 };
    unsigned shape = below(state, 8);
    unsigned bits = shape < 2 ? below(state, 65) :
                    shape < 4 ? below(state, 129) : below(state, 513);

    for (unsigned i = 0; i < DIV_ROUND_UP(bits, 32); i++) {
        r.word[i] = rnd(state);
    }
    if (bits % 32) {
        r.word[bits / 32] &= (1U << (bits % 32)) - 1;
    }
    if (shape == 4 && bits) {
        /* A power of two or the all-ones value below it. */
        memset(&r, 0, sizeof(r));
        for (unsigned bit = below(state, 2) ? bits - 1 : 0; bit < bits; bit++) {
            r.word[bit / 32] |= 1U << (bit % 32);
        }
    } else if (shape == 5) {
        for (unsigned i = 0; i < 16; i++) {
            if (below(state, 2)) {
                r.word[i] = 0;
            }
        }
    } else if (bits) {
        r.word[(bits - 1) / 32] |= 1U << ((bits - 1) % 32);
    }
    return r;
}

static CrimeRational random_rational(uint64_t *state)
{
    CrimeRational r = { 0 };
    unsigned shape = below(state, 4);

    r.numerator = random_integer(state);
    r.denominator = random_integer(state);
    if (shape == 0) {
        /* Native-sized, the fast path's domain. */
        memset(&r.numerator.word[2], 0, 14 * sizeof(uint32_t));
        memset(&r.denominator.word[2], 0, 14 * sizeof(uint32_t));
    } else if (shape == 1) {
        r.denominator = r.numerator;
        r.numerator = random_integer(state);
    }
    if (!base_integer_bits(&r.denominator)) {
        r.denominator = base_integer(1);
    }
    r.negative = below(state, 2);
    if (below(state, 4)) {
        r.numerator.word[15] &= 0x7fffffff;
    }
    return r;
}

static void test_integer_differential(void)
{
    const unsigned shifts[] = {0, 1, 31, 32, 33, 63, 64, 127, 128, 255, 256,
                               384, 500, 509, 511, 512, 513};
    uint64_t seed = UINT64_C(0x44696666496e74);

    for (unsigned i = 0; i < 6000; i++) {
        CrimeInteger a = random_integer(&seed), b = random_integer(&seed);
        CrimeInteger x = base_integer(0x1234), y = x;
        unsigned shift = shifts[below(&seed, ARRAY_SIZE(shifts))];
        bool ok, ref;

        g_assert_cmpint(crime_integer_bits(&a), ==,
                        base_integer_bits(&a));
        g_assert_cmpint(crime_integer_compare(&a, &b), ==,
                        base_integer_compare(&a, &b));
        ok = crime_integer_add(&x, &a, &b);
        ref = base_integer_add(&y, &a, &b);
        g_assert_cmpint(ok, ==, ref);
        assert_integer(&x, &y);
        crime_integer_subtract(&x, &a, &b);
        base_integer_subtract(&y, &a, &b);
        assert_integer(&x, &y);
        ok = crime_integer_shift(&x, &a, shift);
        ref = base_integer_shift(&y, &a, shift);
        g_assert_cmpint(ok, ==, ref);
        assert_integer(&x, &y);
        ok = crime_integer_multiply(&x, &a, &b);
        ref = base_integer_multiply(&y, &a, &b);
        g_assert_cmpint(ok, ==, ref);
        assert_integer(&x, &y);
        if (base_integer_bits(&b)) {
            CrimeInteger q, r, expected_q, expected_r;

            crime_integer_divide(&q, &r, &a, &b);
            base_integer_divide(&expected_q, &expected_r, &a, &b);
            assert_integer(&q, &expected_q);
            assert_integer(&r, &expected_r);
        }
        x = crime_integer_gcd(a, b);
        y = base_integer_gcd(a, b);
        assert_integer(&x, &y);
    }
}

static void test_rational_differential(void)
{
    uint64_t seed = UINT64_C(0x44696666526174);
    const int64_t edges[] = {0, 1, -1, 2, 255, INT64_MAX, INT64_MIN,
                             INT64_MIN + 1, -255, 1 << 20};

    for (unsigned i = 0; i < 6000; i++) {
        CrimeRational a = random_rational(&seed), b = random_rational(&seed);
        CrimeRational x = base_rational(7, 11), y = x;
        int64_t fx = 5, fy = 5;
        bool ok, ref;

        if (i % 5 == 0) {
            b.denominator = a.denominator;
        }
        g_assert_cmpint(crime_rational_valid(&a), ==,
                        base_rational_valid(&a));
        g_assert_cmpint(crime_rational_is64(&a), ==,
                        base_rational_is64(&a));
        x = y = a;
        ok = crime_rational_reduce(&x);
        ref = base_rational_reduce(&y);
        g_assert_cmpint(ok, ==, ref);
        assert_rational(&x, &y);
        x = y = base_rational(7, 11);
        ok = crime_rational_add(&x, &a, &b);
        ref = base_rational_add(&y, &a, &b);
        g_assert_cmpint(ok, ==, ref);
        assert_rational(&x, &y);
        x = y = base_rational(7, 11);
        ok = crime_rational_subtract(&x, &a, &b);
        ref = base_rational_subtract(&y, &a, &b);
        g_assert_cmpint(ok, ==, ref);
        assert_rational(&x, &y);
        x = y = base_rational(7, 11);
        ok = crime_rational_multiply(&x, &a, &b);
        ref = base_rational_multiply(&y, &a, &b);
        g_assert_cmpint(ok, ==, ref);
        assert_rational(&x, &y);
        g_assert_cmpint(crime_rational_compare(&a, &b), ==,
                        base_rational_compare(&a, &b));
        ok = crime_rational_floor(&a, &fx);
        ref = base_rational_floor(&a, &fy);
        g_assert_cmpint(ok, ==, ref);
        g_assert_cmpint(fx, ==, fy);
        {
            int64_t n = i % 3 ? (int64_t)rnd(&seed) :
                        edges[below(&seed, ARRAY_SIZE(edges))];
            uint64_t d = i % 4 ? rnd(&seed) | 1 : 1 + below(&seed, 300);

            x = crime_rational(n, d);
            y = base_rational(n, d);
            assert_rational(&x, &y);
        }
    }
}

static void test_axis_setup_differential(void)
{
    const unsigned sizes[] = {0, 1, 2, 3, 4, 16, 255, 1000, 1024, 1025};
    uint64_t seed = UINT64_C(0x4469666641786973);

    for (unsigned i = 0; i < 20000; i++) {
        CrimeRational value = random_rational(&seed);
        unsigned size = sizes[below(&seed, ARRAY_SIZE(sizes))];
        unsigned wrap = below(&seed, 5), linear = below(&seed, 2);
        CrimeRational weights[2], expected[2];
        int64_t index = 0, expected_index = 0;
        int result, reference;

        if (i % 4) {
            value.denominator = base_integer(1 + below(&seed, 40));
            value.numerator = base_integer(rnd(&seed) >> below(&seed, 64));
        }
        result = sgi_crime_texture_test_setup_axis64(&value, size, wrap, linear,
                                                     &index, weights);
        reference = base_texture_test_setup_axis64(&value, size, wrap,
                                                       linear, &expected_index,
                                                       expected);
        g_assert_cmpint(result, ==, reference);
        if (result == 2) {
            g_assert_cmpint(index, ==, expected_index);
            assert_rational(&weights[0], &expected[0]);
            assert_rational(&weights[1], &expected[1]);
        }
    }
}

typedef struct SideRam {
    const uint8_t *data;
    uint64_t reads, trace, attempts;
    unsigned fail_after;
    bool fail;
} SideRam;

static bool side_ram(void *opaque, uint64_t address, unsigned size,
                     uint64_t *identity, uint8_t *data)
{
    SideRam *ram = opaque;

    if (address + size > RAM_BYTES) {
        return false;
    }
    if (ram->fail && ram->attempts++ == ram->fail_after) {
        return false;
    }
    ram->reads++;
    ram->trace = (ram->trace ^ address ^ size) * UINT64_C(0x100000001b3);
    *identity = address;
    memcpy(data, ram->data + address, size);
    return true;
}

/* The frozen copy refuses decal on kinds 5 to 8; the live sampler draws it. */
static uint64_t not_live_only(uint64_t mode)
{
    unsigned kind = mode >> 20 & 15;

    return (mode & 3) == 1 && kind >= 5 && kind <= 8 ? mode & ~UINT64_C(3) :
           mode;
}

static const unsigned formats[][2] = {
    {1, 1}, {1, 2}, {2, 1}, {2, 2}, {4, 1}, {5, 1}, {6, 1}, {7, 1}, {8, 1},
};

typedef struct Case {
    uint64_t p[128], tlb[28];
    int anchor[2];
    bool point;
} Case;

static uint64_t scaled(int64_t base, int shift)
{
    return (uint64_t)(shift >= 0 ? base >> shift :
                      base * (INT64_C(1) << -shift));
}

/*
 * A texture state in or near the admitted subset. Fields are chosen so many
 * cases reach a color; a few are corrupted so the refusal paths are compared.
 */
static void random_case(uint64_t *s, Case *c, unsigned format, unsigned filter,
                        unsigned wrap_x, unsigned wrap_y, unsigned function,
                        bool forced)
{
    unsigned u = below(s, 11), v = below(s, 11), d = MAX(u, v);
    unsigned minimum = forced ? filter / 2 : below(s, 16) ? below(s, 6) :
                       6 + below(s, 2);
    unsigned magnification = forced ? filter & 1 : below(s, 2);
    unsigned flags = below(s, 4);
    int64_t q = below(s, 3) ? 1 + below(s, 1 << 12) : 1 + below(s, 1 << 19);
    int64_t scale[2] = { INT64_C(1) << (14 - 4 * (flags & 1)),
                         INT64_C(1) << (14 - 4 * ((flags >> 1) & 1)) };
    bool negative = !below(s, 4);

    memset(c, 0, sizeof(*c));
    if (!forced) {
        format = below(s, ARRAY_SIZE(formats));
        wrap_x = below(s, 4);
        wrap_y = below(s, 4);
        function = below(s, 4);
    }
    c->p[0x110 / 4] = (uint64_t)below(s, 2) << 24 |
        (uint64_t)formats[format][0] << 20 | formats[format][1] << 18 |
        (10 - d) << 14 | d << 10 | minimum << 7 | magnification << 6 |
        wrap_x << 4 | wrap_y << 2 | function;
    c->p[0x118 / 4] = (uint64_t)(10 - u) << 44 | (uint64_t)(10 - v) << 40 |
        (uint64_t)u << 36 | (uint64_t)v << 32 |
        (uint64_t)((1U << (u + 4)) - 1) << 16 | ((1U << (v + 4)) - 1);
    c->p[0x134 / 4] = flags | (below(s, 16) ? 0 : UINT64_C(1) << 40) |
                      (below(s, 32) ? 0 : 4);
    if (!below(s, 24)) {
        /* One corrupted field: the model must refuse it identically. */
        c->p[below(s, 2) ? 0x110 / 4 : 0x118 / 4] ^=
            UINT64_C(1) << below(s, 48);
    }
    c->p[0x110 / 4] = not_live_only(c->p[0x110 / 4]);
    for (unsigned axis = 0; axis < 2; axis++) {
        int64_t fraction = (int64_t)below(s, 4096) - 1536;
        int64_t base = q * scale[axis] * 4096;
        unsigned o = axis ? 0x128 : 0x120;
        unsigned dx = axis ? 0x148 : 0x138, dy = axis ? 0x150 : 0x140;

        c->p[o / 4] = (uint64_t)(q * scale[axis] * fraction / 1024 * 4096);
        c->p[dx / 4] = scaled(base, (int)below(s, 18) - 4) ^
                       (below(s, 4) ? 0 : below(s, 256));
        c->p[dy / 4] = scaled(base, (int)below(s, 18) - 4);
        if (below(s, 2)) {
            c->p[dx / 4] = -c->p[dx / 4];
        }
        if (below(s, 2)) {
            c->p[dy / 4] = -c->p[dy / 4];
        }
    }
    c->p[0x130 / 4] = (uint64_t)((negative ? -q : q) * 4096);
    if (!below(s, 32)) {
        c->p[0x130 / 4] = 0;
    }
    if (!below(s, 4)) {
        int64_t step = (q * 4096) >> (8 + below(s, 8));

        c->p[0x158 / 4] = (uint32_t)(below(s, 2) ? step : -step);
        c->p[0x15c / 4] = (uint32_t)(below(s, 2) ? step : -step);
    }
    c->p[0x160 / 4] = rnd(s);
    c->p[0x168 / 4] = rnd(s);
    c->point = !below(s, 8);
    if (c->point) {
        const unsigned derivatives[] = {0x138, 0x140, 0x148, 0x150, 0x158,
                                        0x15c};

        for (unsigned i = 0; i < ARRAY_SIZE(derivatives); i++) {
            c->p[derivatives[i] / 4] = 0;
        }
        if (!below(s, 8)) {
            c->p[derivatives[below(s, ARRAY_SIZE(derivatives))] / 4] = 1;
        }
    }
    for (unsigned i = 0; i < 28; i++) {
        for (unsigned j = 0; j < 4; j++) {
            unsigned page = (4 * i + j) * 2;
            uint16_t entry = below(s, 64) ? 0x8000 | page :
                             below(s, 2) ? page : 0x8000 | 0x7fff;

            c->tlb[i] |= (uint64_t)entry << (48 - 16 * j);
        }
    }
    c->anchor[0] = (int)below(s, 2048) - 1024;
    c->anchor[1] = (int)below(s, 2048) - 1024;
}

static struct {
    unsigned textures, refused, samples, succeeded;
} stats;

static void compare_case(uint64_t *s, const Case *c, const uint8_t *data,
                         unsigned samples, bool with_limits)
{
    SideRam a_ram = { .data = data }, b_ram = { .data = data };
    g_autoptr(CrimeTexture) a = NULL;
    g_autoptr(BaseTexture) b = NULL;
    unsigned fail_after = below(s, 6);
    bool fail = !below(s, 8);

    a_ram.fail = b_ram.fail = fail;
    a_ram.fail_after = b_ram.fail_after = fail_after;
    a = sgi_crime_texture_new(c->p, c->tlb, c->anchor[0], c->anchor[1],
                              c->point, side_ram, &a_ram);
    b = base_texture_new(c->p, c->tlb, c->anchor[0], c->anchor[1],
                             c->point, side_ram, &b_ram);
    stats.textures++;
    g_assert_cmpint(a != NULL, ==, b != NULL);
    if (!a) {
        stats.refused++;
        return;
    }
    if (with_limits) {
        unsigned which = below(s, 3), margin = below(s, 4);

        sgi_crime_texture_test_work(a,
            which == 0 ? CRIME_TEXTURE_MAX_FRAGMENTS - margin : 0,
            which == 1 ? CRIME_TEXTURE_MAX_TAPS - margin * 3 : 0,
            which == 2 ? CRIME_TEXTURE_MAX_SNAPSHOT - margin * 9 : 0);
        base_texture_test_work(b,
            which == 0 ? CRIME_TEXTURE_MAX_FRAGMENTS - margin : 0,
            which == 1 ? CRIME_TEXTURE_MAX_TAPS - margin * 3 : 0,
            which == 2 ? CRIME_TEXTURE_MAX_SNAPSHOT - margin * 9 : 0);
    }
    for (unsigned i = 0; i < samples; i++) {
        int x = c->anchor[0] + (int)below(s, 41) - 20;
        int y = c->anchor[1] + (int)below(s, 41) - 20;
        uint32_t color_a = rnd(s), color_b = color_a, before = color_a;
        bool ok = sgi_crime_texture_sample(a, x, y, &color_a);
        bool ref = base_texture_sample(b, x, y, &color_b);

        stats.samples++;
        stats.succeeded += ref;
        g_assert_cmpint(ok, ==, ref);
        g_assert_cmphex(color_a, ==, color_b);
        if (!ok) {
            g_assert_cmphex(color_a, ==, before);
        }
        g_assert_cmpuint(a_ram.reads, ==, b_ram.reads);
        g_assert_cmpuint(a_ram.attempts, ==, b_ram.attempts);
        g_assert_cmphex(a_ram.trace, ==, b_ram.trace);
    }
}

static uint8_t *random_ram(uint64_t *s)
{
    uint8_t *data = g_malloc(RAM_BYTES);

    for (unsigned i = 0; i < RAM_BYTES; i += 8) {
        uint64_t word = rnd(s);

        memcpy(data + i, &word, 8);
    }
    return data;
}

static void test_sampler_random(void)
{
    uint64_t seed = UINT64_C(0x4469666653616d70);
    g_autofree uint8_t *data = random_ram(&seed);

    memset(&stats, 0, sizeof(stats));
    for (unsigned i = 0; i < 3000; i++) {
        Case c;

        random_case(&seed, &c, 0, 0, 0, 0, 0, false);
        compare_case(&seed, &c, data, 6, !below(&seed, 16));
    }
    g_test_message("random: %u textures (%u refused), %u samples, %u colored",
                   stats.textures, stats.refused, stats.samples,
                   stats.succeeded);
    /* A comparison that mostly refuses proves nothing. */
    g_assert_cmpuint(stats.succeeded, >, stats.samples / 8);
}

static void test_sampler_matrix(void)
{
    uint64_t seed = UINT64_C(0x446966664d617472);
    g_autofree uint8_t *data = random_ram(&seed);

    memset(&stats, 0, sizeof(stats));
    for (unsigned format = 0; format < ARRAY_SIZE(formats); format++) {
        for (unsigned filter = 0; filter < 12; filter++) {
            for (unsigned wrap_x = 0; wrap_x < 4; wrap_x++) {
                for (unsigned wrap_y = 0; wrap_y < 4; wrap_y++) {
                    for (unsigned function = 0; function < 4; function++) {
                        Case c;

                        random_case(&seed, &c, format, filter, wrap_x, wrap_y,
                                    function, true);
                        compare_case(&seed, &c, data, 2, false);
                    }
                }
            }
        }
    }
    g_test_message("matrix: %u textures (%u refused), %u samples, %u colored",
                   stats.textures, stats.refused, stats.samples,
                   stats.succeeded);
    g_assert_cmpuint(stats.succeeded, >, stats.samples / 8);
}

static void test_level_and_environment(void)
{
    uint64_t seed = UINT64_C(0x446966664c766c45);
    g_autofree uint8_t *data = random_ram(&seed);
    const unsigned denominators[] = {1, 15, 31, 255, 7905, 3, 256};
    unsigned colored = 0, wide = 0;

    for (unsigned i = 0; i < 1500; i++) {
        Case c;
        SideRam a_ram = { .data = data }, b_ram = { .data = data };
        g_autoptr(CrimeTexture) a = NULL;
        g_autoptr(BaseTexture) b = NULL;

        random_case(&seed, &c, 0, 0, 0, 0, 0, false);
        a = sgi_crime_texture_new(c.p, c.tlb, c.anchor[0], c.anchor[1],
                                  c.point, side_ram, &a_ram);
        b = base_texture_new(c.p, c.tlb, c.anchor[0], c.anchor[1],
                                 c.point, side_ram, &b_ram);
        g_assert_cmpint(a != NULL, ==, b != NULL);
        if (!a) {
            continue;
        }
        for (unsigned k = 0; k < 4; k++) {
            CrimeRational texel[4], coordinate[2], ra[4], rb[4];
            CrimeRational ca[2], cb[2];
            uint32_t color_a = rnd(&seed), color_b = color_a;
            unsigned level = below(&seed, ((c.p[0x110 / 4] >> 10) & 15) + 1);
            bool linear = below(&seed, 2);
            int x = c.anchor[0] + (int)below(&seed, 17) - 8;
            int y = c.anchor[1] + (int)below(&seed, 17) - 8;
            bool ok, ref;

            for (unsigned n = 0; n < 4; n++) {
                unsigned d =
                    denominators[below(&seed, ARRAY_SIZE(denominators))];

                texel[n] = (CrimeRational) {
                    .numerator = base_integer(below(&seed, d + 2)),
                    .denominator = base_integer(d),
                    .negative = !below(&seed, 16),
                };
                if (!below(&seed, 6)) {
                    texel[n] = random_rational(&seed);
                }
            }
            ok = sgi_crime_texture_test_environment(a, texel, &color_a);
            ref = base_texture_test_environment(b, texel, &color_b);
            g_assert_cmpint(ok, ==, ref);
            g_assert_cmphex(color_a, ==, color_b);

            ca[0] = ca[1] = cb[0] = cb[1] = base_rational(7, 11);
            ok = sgi_crime_texture_test_coordinates(a, x, y, ca);
            ref = base_texture_test_coordinates(b, x, y, cb);
            g_assert_cmpint(ok, ==, ref);
            assert_rational(&ca[0], &cb[0]);
            assert_rational(&ca[1], &cb[1]);
            if (ok) {
                coordinate[0] = ca[0];
                coordinate[1] = ca[1];
                for (unsigned n = 0; n < 4; n++) {
                    ra[n] = rb[n] = base_rational(7, 11);
                }
                ok = sgi_crime_texture_test_level(a, coordinate, level, linear,
                                                  ra);
                ref = base_texture_test_level(b, coordinate, level, linear,
                                              rb);
                g_assert_cmpint(ok, ==, ref);
                g_assert_cmpuint(a_ram.reads, ==, b_ram.reads);
                g_assert_cmphex(a_ram.trace, ==, b_ram.trace);
                if (ok) {
                    colored++;
                    for (unsigned n = 0; n < 4; n++) {
                        assert_rational(&ra[n], &rb[n]);
                    }
                }
            }

            /*
             * Coordinates the planes cannot produce reach the general rational path:
             * wide numerators, huge magnitudes.
             */
            for (unsigned axis = 0; axis < 2; axis++) {
                coordinate[axis] = random_rational(&seed);
                if (below(&seed, 2)) {
                    coordinate[axis].numerator.word[2] = 0;
                    coordinate[axis].denominator.word[2] = 0;
                }
                if (below(&seed, 3) == 0) {
                    coordinate[axis].denominator.word[2] = 1;
                    coordinate[axis].numerator = base_integer(rnd(&seed));
                }
                if (!base_integer_bits(&coordinate[axis].denominator)) {
                    coordinate[axis].denominator = base_integer(1);
                }
            }
            for (unsigned n = 0; n < 4; n++) {
                ra[n] = rb[n] = base_rational(7, 11);
            }
            ok = sgi_crime_texture_test_level(a, coordinate, level, linear,
                                              ra);
            ref = base_texture_test_level(b, coordinate, level, linear, rb);
            g_assert_cmpint(ok, ==, ref);
            g_assert_cmpuint(a_ram.reads, ==, b_ram.reads);
            g_assert_cmphex(a_ram.trace, ==, b_ram.trace);
            if (ok) {
                wide++;
                for (unsigned n = 0; n < 4; n++) {
                    assert_rational(&ra[n], &rb[n]);
                }
            }
        }
    }
    g_test_message("level: %u plane, %u wide results compared", colored, wide);
    g_assert_cmpuint(colored, >, 100);
    g_assert_cmpuint(wide, >, 100);
}

static void test_limits(void)
{
    uint64_t seed = UINT64_C(0x446966664c696d69);
    g_autofree uint8_t *data = random_ram(&seed);

    /* Allocation failure: the struct, then each page's two buffers. */
    for (unsigned i = 0; i < 40; i++) {
        Case c;

        random_case(&seed, &c, 0, 0, 0, 0, 0, false);
        c.p[0x110 / 4] &= ~(UINT64_C(15) << 20 | UINT64_C(3) << 18);
        c.p[0x110 / 4] |= UINT64_C(2) << 20 | UINT64_C(2) << 18;
        for (int nth = 0; nth < 8; nth++) {
            SideRam a_ram = { .data = data }, b_ram = { .data = data };
            CrimeTexture *a;
            BaseTexture *b;
            bool ok = false, ref = false;
            uint32_t color_a = 0x12345678, color_b = 0x12345678;

            arm_allocation_failure(nth);
            a = sgi_crime_texture_new(c.p, c.tlb, c.anchor[0], c.anchor[1],
                                      c.point, side_ram, &a_ram);
            if (a) {
                ok = sgi_crime_texture_sample(a, c.anchor[0] + 1,
                                              c.anchor[1] + 2, &color_a);
            }
            arm_allocation_failure(nth);
            b = base_texture_new(c.p, c.tlb, c.anchor[0], c.anchor[1],
                                     c.point, side_ram, &b_ram);
            if (b) {
                ref = base_texture_sample(b, c.anchor[0] + 1,
                                              c.anchor[1] + 2, &color_b);
            }
            arm_allocation_failure(-1);
            g_assert_cmpint(a != NULL, ==, b != NULL);
            g_assert_cmpint(ok, ==, ref);
            g_assert_cmphex(color_a, ==, color_b);
            g_assert_cmpuint(a_ram.reads, ==, b_ram.reads);
            sgi_crime_texture_free(a);
            base_texture_free(b);
        }
    }
}

/* Planes of a captured textured triangle, as in test-crime-texture.c. */
static void captured_state(uint64_t p[128], uint64_t tlb[28], unsigned filter)
{
    memset(p, 0, 128 * sizeof(*p));
    p[0x110 / 4] = (18160340 & ~(7U << 7)) | filter << 7;
    p[0x118 / 4] = UINT64_C(4) << 44 | UINT64_C(4) << 40 |
                   UINT64_C(6) << 36 | UINT64_C(6) << 32 | 0x03ff03ff;
    p[0x134 / 4] = 3;
    p[0x120 / 4] = UINT64_C(35013003315200);
    p[0x138 / 4] = UINT64_C(68725694464);
    p[0x140 / 4] = 7397376;
    p[0x128 / 4] = UINT64_C(719994226688);
    p[0x148 / 4] = 6731465;
    p[0x150 / 4] = -UINT64_C(68002770944);
    p[0x130 / 4] = 536872000;
    p[0x158 / 4] = 5056;
    p[0x15c / 4] = 6016;
    for (unsigned i = 0; i < 28; i++) {
        tlb[i] = 0;
        for (unsigned j = 0; j < 4; j++) {
            tlb[i] |= (uint64_t)(0x8000 | (4 * i + j) * 2) << (48 - 16 * j);
        }
    }
}

/* Samples per texture: one creates a texture per primitive and fragments. */
static int64_t time_side(bool production, unsigned filter, unsigned textures,
                         unsigned samples, const uint8_t *data,
                         uint64_t *checksum)
{
    uint64_t p[128], tlb[28], sum = 1;
    int64_t begin;

    captured_state(p, tlb, filter);
    begin = g_get_monotonic_time();
    for (unsigned n = 0; n < textures; n++) {
        SideRam ram = { .data = data };
        g_autoptr(CrimeTexture) a = NULL;
        g_autoptr(BaseTexture) b = NULL;

        if (production) {
            a = sgi_crime_texture_new(p, tlb, 597, 621, false, side_ram, &ram);
        } else {
            b = base_texture_new(p, tlb, 597, 621, false, side_ram, &ram);
        }
        for (unsigned i = 0; i < samples; i++) {
            uint32_t color = 0x91b3d5f7U ^ i * 0x12345U;
            bool ok = production ?
                sgi_crime_texture_sample(a, 320 + i % 32, 528 + i / 32,
                                         &color) :
                base_texture_sample(b, 320 + i % 32, 528 + i / 32, &color);

            g_assert_true(ok);
            sum = (sum ^ color) * UINT64_C(0x100000001b3);
        }
    }
    *checksum = sum;
    return g_get_monotonic_time() - begin;
}

static void test_sampler_performance(void)
{
    uint64_t seed = UINT64_C(0x4469666650657266);
    g_autofree uint8_t *data = random_ram(&seed);
    const unsigned filters[] = { 0, 1, 3, 5 };
    const unsigned shapes[][2] = { { 2000, 1 }, { 20, 256 } };

    for (unsigned f = 0; f < ARRAY_SIZE(filters); f++) {
        for (unsigned s = 0; s < ARRAY_SIZE(shapes); s++) {
            for (unsigned round = 0; round < 4; round++) {
                uint64_t base_sum, prod_sum;
                int64_t base_us, prod_us;

                if (round & 1) {
                    prod_us = time_side(true, filters[f], shapes[s][0],
                                        shapes[s][1], data, &prod_sum);
                    base_us = time_side(false, filters[f], shapes[s][0],
                                        shapes[s][1], data, &base_sum);
                } else {
                    base_us = time_side(false, filters[f], shapes[s][0],
                                        shapes[s][1], data, &base_sum);
                    prod_us = time_side(true, filters[f], shapes[s][0],
                                        shapes[s][1], data, &prod_sum);
                }
                g_assert_cmphex(base_sum, ==, prod_sum);
                g_test_message("sampler filter=%u textures=%u samples=%u "
                               "round=%u base=%" PRId64 " us prod=%" PRId64
                               " us ratio=%.3f", filters[f], shapes[s][0],
                               shapes[s][1], round, base_us, prod_us,
                               prod_us ? (double)base_us / prod_us : 0);
            }
        }
    }
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/crime/differential/integer", test_integer_differential);
    g_test_add_func("/crime/differential/rational", test_rational_differential);
    g_test_add_func("/crime/differential/axis-setup",
                    test_axis_setup_differential);
    g_test_add_func("/crime/differential/sampler-random", test_sampler_random);
    g_test_add_func("/crime/differential/sampler-matrix", test_sampler_matrix);
    g_test_add_func("/crime/differential/level-environment",
                    test_level_and_environment);
    g_test_add_func("/crime/differential/limits", test_limits);
    if (g_test_perf()) {
        g_test_add_func("/crime/differential/sampler-performance",
                        test_sampler_performance);
    }
    return g_test_run();
}
