/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#include "qemu/osdep.h"
#include "qemu/host-utils.h"
#include "qemu/bswap.h"
#include "crime-sampler-api.h"
#include "crime-rational-reference.h"
#include "crime-rational-vectors.h"
#include "crime-rational-361-reference.h"
#include "crime-texture-82-reference.h"

enum {
    CRIME_TEXTURE_SETUP64_ERROR,
    CRIME_TEXTURE_SETUP64_FALLBACK,
    CRIME_TEXTURE_SETUP64_READY,
};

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

static void test_rational_small(void)
{
    for (int a = -12; a <= 12; a++) {
        for (unsigned b = 1; b <= 11; b++) {
            CrimeRational left = crime_rational(a, b);
            for (int c = -9; c <= 9; c++) {
                for (unsigned d = 1; d <= 7; d++) {
                    CrimeRational right = crime_rational(c, d), sum, product;
                    CrimeRational expected_sum = crime_rational((int64_t)a * d +
                                                                (int64_t)c * b,
                                                                b * d);
                    CrimeRational expected_product = crime_rational(a * c,
                                                                    b * d);
                    int64_t floor = 0;
                    int64_t expected_floor = a < 0 ?
                        -((-(int64_t)a + b - 1) / b) : a / b;
                    g_assert_true(crime_rational_add(&sum, &left, &right));
                    g_assert_true(crime_rational_multiply(&product, &left,
                                                          &right));
                    g_assert_cmpint(crime_rational_compare(
                        &sum, &expected_sum), ==, 0);
                    g_assert_cmpint(crime_rational_compare(
                        &product, &expected_product), ==, 0);
                    g_assert_true(crime_rational_floor(&left, &floor));
                    g_assert_cmpint(floor, ==, expected_floor);
                }
            }
        }
    }
}

static void test_rational_limits(void)
{
    CrimeInteger one = crime_integer(1);
    CrimeRational a = crime_rational(1, 1), b = a, result;
    CrimeRational identity = crime_rational(1, 1), twice = crime_rational(2, 1);

    g_assert_true(crime_integer_shift(&a.numerator, &one, 255));
    g_assert_true(crime_integer_shift(&b.numerator, &one, 256));
    g_assert_false(crime_rational_multiply(&result, &a, &b));
    a.negative = true;
    g_assert_true(crime_rational_multiply(&result, &a, &b));
    g_assert_cmpuint(crime_integer_bits(&result.numerator), ==, 512);
    g_assert_false(crime_rational_multiply(&result, &result, &twice));

    a = crime_rational(1, 1);
    b = a;
    g_assert_true(crime_integer_shift(&a.numerator, &one, 509));
    g_assert_true(crime_integer_shift(&a.denominator, &one, 510));
    g_assert_true(crime_integer_add(&a.denominator, &a.denominator, &one));
    b.numerator = a.denominator;
    b.denominator = a.numerator;
    g_assert_true(crime_rational_multiply(&result, &a, &b));
    g_assert_cmpint(crime_rational_compare(&result, &identity), ==, 0);

    g_assert_true(crime_integer_shift(&b.numerator, &one, 510));
    g_assert_true(crime_integer_shift(&b.denominator, &one, 511));
    g_assert_true(crime_integer_add(&b.denominator, &b.denominator, &one));
    g_assert_cmpint(crime_rational_compare(&b, &a), >, 0);
    a = crime_rational(INT64_MIN, 1);
    {
        int64_t floor = 0;
        g_assert_true(crime_rational_floor(&a, &floor));
        g_assert_cmpint(floor, ==, INT64_MIN);
    }
}

static void test_rational_is64_boundaries(void)
{
    CrimeRational value = crime_rational(INT64_MIN, 1);

    g_assert_true(crime_rational_is64(&value));
    value.negative = true;
    g_assert_true(crime_rational_is64(&value));
    for (unsigned i = 2; i < ARRAY_SIZE(value.numerator.word); i++) {
        value.numerator.word[i] = 1;
        g_assert_false(crime_rational_is64(&value));
        value.numerator.word[i] = 0;
        value.denominator.word[i] = 1;
        g_assert_false(crime_rational_is64(&value));
        value.denominator.word[i] = 0;
    }
    value.denominator = crime_integer(0);
    g_assert_false(crime_rational_is64(&value));
}

typedef bool (*RationalIs64)(const CrimeRational *value);

static bool __attribute__((__noinline__))
current_is64(const CrimeRational *value)
{
    return crime_rational_is64(value);
}

static bool __attribute__((__noinline__))
reference_is64(const CrimeRational *value)
{
    return (value->denominator.word[0] | value->denominator.word[1]) &&
           reference_integer_words(&value->numerator) <= 2 &&
           reference_integer_words(&value->denominator) <= 2;
}

static int64_t measure_is64(RationalIs64 check, bool wide, uint64_t *checksum)
{
    CrimeRational value = { .denominator = { .word = {1} } };
    uint64_t result = 1;
    int64_t start = g_get_monotonic_time();

    for (unsigned i = 0; i < 1U << 20; i++) {
        value.numerator.word[0] = i;
        if (wide) {
            value.numerator.word[15] = i & 1;
        }
        result = (result * UINT64_C(0x100000001b3)) ^ check(&value);
    }
    *checksum = result;
    return g_get_monotonic_time() - start;
}

static void test_rational_is64_performance(void)
{
    const char *names[] = {"common", "wide-first-word"};
    for (unsigned wide = 0; wide < ARRAY_SIZE(names); wide++) {
        for (unsigned round = 0; round < 3; round++) {
            uint64_t old_sum = 0, new_sum = 0;
            int64_t old_us, new_us;
            if (round & 1) {
                new_us = measure_is64(current_is64, wide, &new_sum);
                old_us = measure_is64(reference_is64, wide, &old_sum);
            } else {
                old_us = measure_is64(reference_is64, wide, &old_sum);
                new_us = measure_is64(current_is64, wide, &new_sum);
            }
            g_assert_cmphex(old_sum, ==, new_sum);
            g_test_message("is64 %s round %u: old %" PRId64 " us, new %"
                           PRId64 " us, ratio %.3f, checksum %016" PRIx64,
                           names[wide], round, old_us, new_us,
                           new_us ? (double)old_us / new_us : 0, new_sum);
        }
    }
}

static bool texture_ram(void *opaque, uint64_t address, unsigned size,
                         uint64_t *identity, uint8_t *data)
{
    const uint8_t *ram = opaque;
    if (address < 0xa0000 || address + size > 0xb0000) {
        return false;
    }
    *identity = address - 0xa0000;
    memcpy(data, ram + *identity, size);
    return true;
}

static void test_point_constant(void)
{
    const unsigned derivatives[] = {0x138, 0x140, 0x148, 0x150, 0x158, 0x15c};
    uint64_t p[128] = { 0 }, tlb[28] = { 0 };
    g_autofree uint8_t *ram = g_malloc0(65536);

    p[0x110 / 4] = (2U << 20) | (2U << 18) | (10U << 14) |
                   (2U << 4) | (2U << 2) | 3U;
    p[0x118 / 4] = UINT64_C(0xaa00000f000f);
    p[0x120 / 4] = p[0x128 / 4] = (UINT64_C(1) << 43) + 0x800;
    p[0x130 / 4] = 0x20000800;
    tlb[93 / 4] = UINT64_C(0x800a) << 32;
    stl_be_p(ram + 0xfc00, 0x2371b9d5);
    for (unsigned omitted = 0; omitted < ARRAY_SIZE(derivatives); omitted++) {
        /* A preceding command leaves one nonzero derivative behind. */
        p[derivatives[omitted] / 4] = 1;
        g_autoptr(CrimeTexture) stale = sgi_crime_texture_new(
            p, tlb, 0, 0, true, texture_ram, ram);
        g_assert_null(stale);
        p[derivatives[omitted] / 4] = 0;
    }
#ifdef CRIME_TEXTURE_ALLOCATION_WRAP
    for (unsigned failure = 0; failure < 3; failure++) {
        CrimeTexture *t;
        uint32_t color = 0x12345678;
        bool sampled = false;
        allocation_failure = failure;
        allocation_count = 0;
        sgi_crime_test_fail_allocation(failure);
        t = sgi_crime_texture_new(p, tlb, 0, 0, true, texture_ram, ram);
        if (t) {
            sampled = sgi_crime_texture_sample(t, 0, 0, &color);
        }
        allocation_failure = -1;
        sgi_crime_test_fail_allocation(-1);
        g_assert_false(sampled);
        g_assert_cmphex(color, ==, 0x12345678);
        sgi_crime_texture_free(t);
    }
#endif
#ifdef CRIME_TEXTURE_TEST
    for (unsigned limit = 0; limit < 3; limit++) {
        g_autoptr(CrimeTexture) t = sgi_crime_texture_new(
            p, tlb, 0, 0, true, texture_ram, ram);
        uint32_t color = 0x12345678;
        g_assert_nonnull(t);
        sgi_crime_texture_test_work(t,
            limit == 0 ? CRIME_TEXTURE_MAX_FRAGMENTS : 0,
            limit == 1 ? CRIME_TEXTURE_MAX_TAPS : 0,
            limit == 2 ? CRIME_TEXTURE_MAX_SNAPSHOT : 0);
        g_assert_false(sgi_crime_texture_sample(t, 0, 0, &color));
        g_assert_cmphex(color, ==, 0x12345678);
        g_assert_cmphex(ldl_be_p(ram + 0xfc00), ==, 0x2371b9d5);
    }
#endif
    {
        g_autoptr(CrimeTexture) t = sgi_crime_texture_new(
            p, tlb, 17, -31, true, texture_ram, ram);
        g_assert_nonnull(t);
        for (int x = -4; x <= 4; x++) {
            uint32_t color = 0x12345678;
            g_assert_true(sgi_crime_texture_sample(t, x, 3 * x, &color));
            g_assert_cmphex(color, ==, 0x2371b9d5);
        }
    }
}

static void assert_rational(const CrimeRational *a, const CrimeRational *b);

static bool texture_axis_setup_reference(CrimeRational value, unsigned size,
                                         unsigned wrap, bool linear,
                                         int64_t *index,
                                         CrimeRational weights[2])
{
    CrimeRational zero = crime_rational(0, 1), one = crime_rational(1, 1);
    CrimeRational half = crime_rational(1, 2);
    CrimeRational half_texel = crime_rational(1, 2 * size), lo, hi;
    CrimeRational scale = crime_rational(size, 1), integer;
    int64_t whole;

    if (wrap == 1) {
        if (!crime_rational_floor(&value, &whole)) {
            return false;
        }
        lo = crime_rational(whole, 1);
        if (!crime_rational_subtract(&value, &value, &lo)) {
            return false;
        }
    } else {
        lo = zero;
        hi = one;
        if (wrap == 2) {
            lo = half_texel;
            if (!crime_rational_subtract(&hi, &one, &half_texel)) {
                return false;
            }
        } else if (wrap == 3) {
            lo = half_texel;
            lo.negative = true;
            if (!crime_rational_add(&hi, &one, &half_texel)) {
                return false;
            }
        }
        if (crime_rational_compare(&value, &lo) < 0) {
            value = lo;
        } else if (crime_rational_compare(&value, &hi) > 0) {
            value = hi;
        }
    }
    if (!crime_rational_multiply(&value, &value, &scale) ||
        (linear && !crime_rational_subtract(&value, &value, &half)) ||
        !crime_rational_floor(&value, index)) {
        return false;
    }
    integer = crime_rational(*index, 1);
    if (!crime_rational_subtract(&weights[1], &value, &integer) ||
        !crime_rational_subtract(&weights[0], &one, &weights[1])) {
        return false;
    }
    if (!linear && wrap != 1 && *index == size &&
        !crime_integer_bits(&weights[1].numerator)) {
        (*index)--;
    }
    return true;
}

static void test_texture_axis_setup64(void)
{
    const struct {
        uint64_t numerator, denominator;
        bool negative;
    } coordinates[] = {
        {0, 1, false}, {0, 1, true}, {1, 2, false}, {1, 2, true},
        {UINT64_MAX, UINT64_MAX - 2, false},
        {INT64_MAX, UINT64_MAX, false}, {INT64_MAX, 1, false},
        {UINT64_C(1) << 63, 1, true},
        {(UINT64_C(1) << 63) + 1, 1, true},
        {UINT64_MAX, 1, false}, {1, UINT64_MAX, false},
        {UINT64_C(1) << 63, UINT64_MAX, false},
    };
    const unsigned sizes[] = {1, 4, 1024};

    for (unsigned c = 0; c < ARRAY_SIZE(coordinates); c++) {
        CrimeRational value = {
            .numerator = crime_integer(coordinates[c].numerator),
            .denominator = crime_integer(coordinates[c].denominator),
            .negative = coordinates[c].negative,
        };
        for (unsigned s = 0; s < ARRAY_SIZE(sizes); s++) {
            for (unsigned wrap = 0; wrap < 4; wrap++) {
                for (unsigned linear = 0; linear < 2; linear++) {
                    CrimeRational expected_weights[2], actual_weights[2];
                    int64_t expected_index = 0, actual_index = 0;
                    bool expected_ok = texture_axis_setup_reference(
                        value, sizes[s], wrap, linear, &expected_index,
                        expected_weights);
                    int result = sgi_crime_texture_test_setup_axis64(
                        &value, sizes[s], wrap, linear, &actual_index,
                        actual_weights);

                    if (!expected_ok) {
                        g_assert_cmpint(result, ==,
                                       CRIME_TEXTURE_SETUP64_ERROR);
                        continue;
                    }
                    if (crime_integer_bits(&expected_weights[1].denominator) >
                            64 && linear) {
                        g_assert_cmpint(result, ==,
                                       CRIME_TEXTURE_SETUP64_FALLBACK);
                        continue;
                    }
                    g_assert_cmpint(result, ==, CRIME_TEXTURE_SETUP64_READY);
                    g_assert_cmpint(actual_index, ==, expected_index);
                    assert_rational(&actual_weights[0], &expected_weights[0]);
                    assert_rational(&actual_weights[1], &expected_weights[1]);
                }
            }
        }
    }
    {
        CrimeRational wide = {
            .numerator = { .word = {0, 0, 1} },
            .denominator = crime_integer(1),
        };
        CrimeRational weights[2];
        int64_t index;
        g_assert_cmpint(sgi_crime_texture_test_setup_axis64(
            &wide, 4, 0, true, &index, weights), ==,
            CRIME_TEXTURE_SETUP64_FALLBACK);
    }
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

static void test_division_vectors(void)
{
    for (unsigned i = 0; i < ARRAY_SIZE(crime_division_vectors); i++) {
        const CrimeDivisionVector *v = &crime_division_vectors[i];
        CrimeInteger q, r, gcd;
        g_test_message("independent division/GCD vector %u", i);
        crime_integer_divide(&q, &r, &v->a, &v->b);
        assert_integer(&q, &v->quotient);
        assert_integer(&r, &v->remainder);
        gcd = crime_integer_gcd(v->a, v->b);
        assert_integer(&gcd, &v->gcd);
        reference_integer_divide(&q, &r, &v->a, &v->b);
        assert_integer(&q, &v->quotient);
        assert_integer(&r, &v->remainder);
    }
}

static void test_rational_vectors(void)
{
    for (unsigned i = 0; i < ARRAY_SIZE(crime_rational_vectors); i++) {
        const CrimeRationalVector *v = &crime_rational_vectors[i];
        CrimeRational a = crime_rational(7, 11), b = a, sentinel = a;
        bool actual, reference;
        g_test_message("independent rational vector %u", i);
        actual = crime_rational_add(&a, &v->a, &v->b);
        reference = reference_rational_add(&b, &v->a, &v->b);
        g_assert_cmpint(actual, ==, v->add_allowed);
        g_assert_cmpint(actual, ==, reference);
        assert_rational(&a, actual ? &v->sum : &sentinel);
        assert_rational(&a, &b);
        a = b = sentinel;
        actual = crime_rational_multiply(&a, &v->a, &v->b);
        reference = reference_rational_multiply(&b, &v->a, &v->b);
        g_assert_cmpint(actual, ==, v->multiply_allowed);
        g_assert_cmpint(actual, ==, reference);
        assert_rational(&a, actual ? &v->product : &sentinel);
        assert_rational(&a, &b);
    }
}

static uint64_t math_random(uint64_t *state)
{
    *state ^= *state << 13;
    *state ^= *state >> 7;
    *state ^= *state << 17;
    return *state;
}

static CrimeInteger math_integer(uint64_t *state, unsigned bits)
{
    CrimeInteger result = { 0 };
    for (unsigned i = 0; i < DIV_ROUND_UP(bits, 32); i++) {
        result.word[i] = math_random(state);
    }
    if (bits % 32) {
        result.word[bits / 32] &= (1U << (bits % 32)) - 1;
    }
    if (bits) {
        result.word[(bits - 1) / 32] |= 1U << ((bits - 1) % 32);
    }
    return result;
}

static void test_math_reference(void)
{
    const unsigned shifts[] = {0, 1, 31, 32, 63, 64, 127, 128, 511, 512, 513};
    uint64_t seed = UINT64_C(0x5121284352494d45);
    CrimeInteger zero = crime_integer(0), gcd;
    gcd = crime_integer_gcd(zero, zero);
    assert_integer(&gcd, &zero);
    for (unsigned i = 0; i < 256; i++) {
        unsigned bits = i * 73 % 513;
        CrimeInteger a = math_integer(&seed, bits);
        CrimeInteger b = math_integer(&seed, i * 137 % 512 + 1);
        CrimeInteger q, r, expected_q, expected_r;
        CrimeInteger alias_a = a, alias_b = b;
        g_test_message("reference vector %u: %u/%u bits", i, bits,
                       reference_integer_bits(&b));
        reference_integer_divide(&expected_q, &expected_r, &a, &b);
        crime_integer_divide(&q, &r, &a, &b);
        assert_integer(&q, &expected_q);
        assert_integer(&r, &expected_r);
        crime_integer_divide(&alias_a, &alias_b, &alias_a, &alias_b);
        assert_integer(&alias_a, &q);
        assert_integer(&alias_b, &r);
        gcd = crime_integer_gcd(a, b);
        expected_q = reference_integer_gcd(a, b);
        assert_integer(&gcd, &expected_q);
        for (unsigned j = 0; j < ARRAY_SIZE(shifts); j++) {
            bool actual, reference;
            q = r = crime_integer(0x12345678);
            actual = crime_integer_shift(&q, &a, shifts[j]);
            reference = reference_integer_shift(&r, &a, shifts[j]);
            g_assert_cmpint(actual, ==, reference);
            assert_integer(&q, &r);
        }
        if (i < 64) {
            CrimeRational left = { .numerator = a, .denominator = b };
            CrimeRational right = crime_rational((int)i - 31, i + 1);
            CrimeRational actual = crime_rational(7, 11), expected = actual;
            bool ok, ref_ok;
            left.numerator.word[15] &= 0x7fffffff;
            left.negative = i & 1;
            g_assert_true(reference_rational_reduce(&left));
            ok = crime_rational_add(&actual, &left, &right);
            ref_ok = reference_rational_add(&expected, &left, &right);
            g_assert_cmpint(ok, ==, ref_ok);
            assert_rational(&actual, &expected);
            actual = expected = crime_rational(7, 11);
            ok = crime_rational_multiply(&actual, &left, &right);
            ref_ok = reference_rational_multiply(&expected, &left, &right);
            g_assert_cmpint(ok, ==, ref_ok);
            assert_rational(&actual, &expected);
        }
    }
}

static void test_equal_denominators(void)
{
    uint64_t seed = UINT64_C(0x5144656e6f6d);
    for (unsigned i = 0; i < 192; i++) {
        CrimeRational a = { 0 }, b = { 0 };
        CrimeRational actual = crime_rational(7, 11), expected = actual;
        bool ok, reference;
        a.denominator = b.denominator = math_integer(&seed, i % 512 + 1);
        a.numerator = math_integer(&seed, i * 73 % 511 + 1);
        b.numerator = math_integer(&seed, i * 137 % 511 + 1);
        a.negative = i & 1;
        b.negative = i & 2;
        if (i < 8) {
            CrimeInteger one = crime_integer(1);
            a.denominator = b.denominator = crime_integer(2);
            g_assert_true(crime_integer_shift(&a.numerator, &one, 510));
            b.numerator = a.numerator;
            a.negative = i & 1;
            b.negative = i & 2;
        }
        ok = crime_rational_add(&actual, &a, &b);
        reference = previous_rational_add(&expected, &a, &b);
        g_assert_cmpint(ok, ==, reference);
        assert_rational(&actual, &expected);
        {
            CrimeRational alias = a;
            bool alias_ok = crime_rational_add(&alias, &alias, &b);
            g_assert_cmpint(alias_ok, ==, reference);
            assert_rational(&alias, reference ? &expected : &a);
        }
    }
}

static void test_native_fraction_boundaries(void)
{
    const uint64_t values[] = {
        0, 1, 2, UINT32_MAX, UINT64_C(1) << 63, UINT64_MAX - 4,
        UINT64_MAX - 2, UINT64_MAX,
    };
    for (unsigned a = 0; a < ARRAY_SIZE(values); a++) {
        for (unsigned b = 0; b < ARRAY_SIZE(values); b++) {
            for (unsigned sign = 0; sign < 4; sign++) {
                CrimeRational left = {
                    .numerator = crime_integer(values[a]),
                    .denominator = crime_integer(values[b] | 1),
                    .negative = sign & 1,
                };
                CrimeRational right = {
                    .numerator = crime_integer(values[b]),
                    .denominator = crime_integer(values[a] | 1),
                    .negative = !!(sign & 2),
                };
                CrimeRational actual = crime_rational(7, 11), expected = actual;
                bool ok, ref;
                ok = crime_rational_add(&actual, &left, &right);
                ref = previous_rational_add(&expected, &left, &right);
                g_assert_cmpint(ok, ==, ref);
                assert_rational(&actual, &expected);
                actual = expected = crime_rational(7, 11);
                ok = crime_rational_multiply(&actual, &left, &right);
                ref = previous_rational_multiply(&expected, &left, &right);
                g_assert_cmpint(ok, ==, ref);
                assert_rational(&actual, &expected);
            }
        }
    }
}

static void test_divide_zero(void)
{
    if (g_test_subprocess()) {
        CrimeInteger a = crime_integer(1), zero = crime_integer(0), q, r;
        crime_integer_divide(&q, &r, &a, &zero);
        return;
    }
    g_test_trap_subprocess(NULL, 0, 0);
    g_test_trap_assert_failed();
}

static void test_reference_divide_zero(void)
{
    if (g_test_subprocess()) {
        CrimeInteger a = crime_integer(1), zero = crime_integer(0), q, r;
        reference_integer_divide(&q, &r, &a, &zero);
        return;
    }
    g_test_trap_subprocess(NULL, 0, 0);
    g_test_trap_assert_failed();
}

typedef uint64_t (*MathKernel)(unsigned operation, unsigned iteration);

#define MATH_KERNEL(name, prefix) \
static uint64_t __attribute__((__noinline__)) \
name(unsigned operation, unsigned iteration) \
{ \
    unsigned index = operation >= 4 ? \
        ARRAY_SIZE(crime_division_vectors) - 8 + iteration % 8 : \
        ARRAY_SIZE(crime_division_vectors) - 24 + iteration % 16; \
    const CrimeDivisionVector *v = &crime_division_vectors[index]; \
    CrimeInteger a = v->a, q, r; \
    a.word[0] ^= iteration; \
    if (operation == 0 || operation == 4) { \
        prefix ## _integer_divide(&q, &r, &a, &v->b); \
        return q.word[0] ^ r.word[0]; \
    } \
    if (operation == 1 || operation == 5) { \
        q = prefix ## _integer_gcd(a, v->b); \
        return q.word[0]; \
    } \
    const CrimeRationalVector *pair = \
        &crime_rational_vectors[7 + iteration % 24]; \
    CrimeRational left = pair->a, right = pair->b; \
    CrimeRational result = crime_rational(7, 11); \
    if (operation == 6) { \
        right = (CrimeRational) { .numerator = crime_integer(1), \
            .denominator = left.denominator, .negative = iteration & 1 }; \
    } \
    bool ok = operation == 2 || operation == 6 ? \
        prefix ## _rational_add(&result, &left, &right) : \
        prefix ## _rational_multiply(&result, &left, &right); \
    return result.numerator.word[0] ^ result.denominator.word[0] ^ \
           ((uint64_t)ok << 63) ^ ((uint64_t)result.negative << 62); \
}

MATH_KERNEL(math_current, crime)
MATH_KERNEL(math_reference, previous)

static int64_t math_measure(MathKernel kernel, unsigned operation,
                             uint64_t *checksum)
{
    int64_t start = g_get_monotonic_time();
    uint64_t result = 1;
    for (unsigned i = 0; i < 8192; i++) {
        result = (result ^ kernel(operation, i)) * UINT64_C(0x100000001b3);
    }
    *checksum = result;
    return g_get_monotonic_time() - start;
}

static void test_rational_performance(void)
{
    const char *names[] = {
        "divide-72-160", "gcd-72-160", "rational-add", "rational-multiply",
        "divide-256-512", "gcd-256-512", "add-equal-denominators",
    };
    for (unsigned operation = 0; operation < ARRAY_SIZE(names); operation++) {
        for (unsigned round = 0; round < 3; round++) {
            uint64_t old_sum = 0, new_sum = 0;
            int64_t old_us, new_us;
            if (round & 1) {
                new_us = math_measure(math_current, operation, &new_sum);
                old_us = math_measure(math_reference, operation, &old_sum);
            } else {
                old_us = math_measure(math_reference, operation, &old_sum);
                new_us = math_measure(math_current, operation, &new_sum);
            }
            g_assert_cmphex(old_sum, ==, new_sum);
            g_test_message("%s round %u: old %" PRId64 " us, new %" PRId64
                           " us, ratio %.3f, checksum %016" PRIx64,
                           names[operation], round, old_us, new_us,
                           new_us ? (double)old_us / new_us : 0, new_sum);
        }
    }
}

typedef struct SamplerRam {
    uint8_t *data;
    uint64_t reads, trace, attempts;
    unsigned fail_after;
    bool fail;
} SamplerRam;

static bool sampler_ram(void *opaque, uint64_t address, unsigned size,
                         uint64_t *identity, uint8_t *data)
{
    SamplerRam *ram = opaque;
    if (address + size > 224 * 65536) {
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

/* Numeric device planes captured from our C sampler, never vendor code. */
static void sampler_state(uint64_t p[128], uint64_t tlb[28])
{
    memset(p, 0, 128 * sizeof(*p));
    p[0x110 / 4] = 18160340;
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

static Int128 texture_coordinate_product(int64_t a, int64_t b)
{
    uint64_t low, high;
    muls64(&low, &high, a, b);
    return int128_make128(low, high);
}

static bool texture_coordinates_reference(const uint64_t p[128], int anchor_x,
                                           int anchor_y, int x, int y,
                                           CrimeRational *coordinate)
{
    static const unsigned reg[3][3] = {
        {0x120, 0x138, 0x140}, {0x128, 0x148, 0x150}, {0x130, 0x158, 0x15c},
    };
    int64_t plane[3][3], extracted[3];
    CrimeRational one = crime_rational(1, 1);

    for (unsigned i = 0; i < 3; i++) {
        for (unsigned j = 0; j < 3; j++) {
            plane[i][j] = p[reg[i][j] / 4];
        }
        Int128 value = int128_makes64(plane[i][0]);
        int64_t lo = i == 2 ? INT32_MIN : INT64_MIN;
        int64_t hi = i == 2 ? INT32_MAX : INT64_MAX;

        value = int128_add(value, texture_coordinate_product(
            plane[i][1], (int64_t)x - anchor_x));
        value = int128_add(value, texture_coordinate_product(
            plane[i][2], (int64_t)y - anchor_y));
        if (int128_lt(value, int128_makes64(lo)) ||
            int128_gt(value, int128_makes64(hi))) {
            return false;
        }
        extracted[i] = int128_getlo(int128_rshift(value, 12));
    }
    if (!extracted[2]) {
        return false;
    }
    for (unsigned i = 0; i < 2; i++) {
        int64_t n = extracted[2] < 0 ? -extracted[i] : extracted[i];
        uint64_t d = extracted[2] < 0 ? -extracted[2] : extracted[2];
        CrimeRational quotient = crime_rational(n, d);
        CrimeRational scale = crime_rational(1,
            1U << (14 - 4 * ((p[0x134 / 4] >> i) & 1)));

        if (!crime_rational_multiply(&coordinate[i], &quotient, &scale) ||
            !crime_rational_subtract(&coordinate[i], &coordinate[i], &one)) {
            return false;
        }
    }
    return true;
}

static void test_texture_coordinate_rational(void)
{
    const int delta[] = {-1, 0, 1};
    const int point[][2] = { {597, 621}, {342, 537}, {800, 800}, {0, 0} };
    g_autofree uint8_t *data = g_malloc(224 * 65536);

    for (unsigned i = 0; i < 224 * 65536; i++) {
        data[i] = (i * 13) ^ (i >> 8) ^ (i >> 16);
    }
    for (unsigned flags = 0; flags < 4; flags++) {
        for (unsigned negative_q = 0; negative_q < 2; negative_q++) {
            for (unsigned derivative = 0; derivative < 2; derivative++) {
                for (unsigned d = 0; d < ARRAY_SIZE(delta); d++) {
                    uint64_t p[128], tlb[28];
                    const uint64_t q = 0x20000;
                    uint64_t scale_u = UINT64_C(1) <<
                        (14 - 4 * (flags & 1));
                    uint64_t scale_v = UINT64_C(1) <<
                        (14 - 4 * ((flags >> 1) & 1));
                    int64_t s = q * scale_u + delta[d];
                    int64_t t = q * scale_v - delta[d];
                    SamplerRam ram = {.data = data};

                    sampler_state(p, tlb);
                    p[0x134 / 4] = flags;
                    p[0x120 / 4] = s * 4096;
                    p[0x128 / 4] = t * 4096;
                    p[0x130 / 4] = q * 4096;
                    if (!derivative) {
                        p[0x138 / 4] = p[0x140 / 4] = 0;
                        p[0x148 / 4] = p[0x150 / 4] = 0;
                    }
                    p[0x158 / 4] = p[0x15c / 4] = 0;
                    if (negative_q) {
                        for (unsigned i = 0; i < 6; i++) {
                            static const unsigned numerator[] = {
                                0x120, 0x138, 0x140, 0x128, 0x148, 0x150,
                            };
                            p[numerator[i] / 4] = -p[numerator[i] / 4];
                        }
                        p[0x130 / 4] = -p[0x130 / 4];
                    }
                    g_autoptr(CrimeTexture) texture = sgi_crime_texture_new(
                        p, tlb, 597, 621, false, sampler_ram, &ram);
                    g_assert_nonnull(texture);
                    for (unsigned v = 0; v < ARRAY_SIZE(point); v++) {
                        CrimeRational actual[2], expected[2];
                        bool ok = sgi_crime_texture_test_coordinates(
                            texture, point[v][0], point[v][1], actual);
                        bool reference = texture_coordinates_reference(
                            p, 597, 621, point[v][0], point[v][1], expected);

                        g_assert_cmpint(ok, ==, reference);
                        if (ok) {
                            assert_rational(&actual[0], &expected[0]);
                            assert_rational(&actual[1], &expected[1]);
                        }
                    }
                    g_assert_cmpuint(ram.reads, ==, 0);
                }
            }
        }
    }
    for (unsigned flags = 0; flags < 4; flags++) {
        for (unsigned negative_q = 0; negative_q < 2; negative_q++) {
            uint64_t p[128], tlb[28];
            CrimeRational actual[2], expected[2], reference[2];
            const int64_t extracted[] = {
                -(INT64_C(1) << 51), (INT64_C(1) << 51) - 1,
            };
            int64_t q = negative_q ? -(INT64_C(1) << 19) :
                                     (INT64_C(1) << 19) - 1;
            SamplerRam ram = {.data = data};

            sampler_state(p, tlb);
            p[0x134 / 4] = flags;
            p[0x120 / 4] = INT64_MIN;
            p[0x128 / 4] = INT64_MAX;
            p[0x130 / 4] = negative_q ? (uint64_t)(int64_t)INT32_MIN :
                                         INT32_MAX;
            g_autoptr(CrimeTexture) texture = sgi_crime_texture_new(
                p, tlb, 597, 621, false, sampler_ram, &ram);
            g_assert_nonnull(texture);
            bool ok = sgi_crime_texture_test_coordinates(
                texture, 597, 621, actual);
            bool reference_ok = texture_coordinates_reference(
                p, 597, 621, 597, 621, reference);

            g_assert_true(ok);
            g_assert_true(reference_ok);
            for (unsigned i = 0; i < 2; i++) {
                uint64_t d = q < 0 ? -q : q;
                uint64_t scale = UINT64_C(1) <<
                    (14 - 4 * ((flags >> i) & 1));
                int64_t n = q < 0 ? -extracted[i] : extracted[i];

                expected[i] = crime_rational(n - (int64_t)(d * scale),
                                              d * scale);
                assert_rational(&actual[i], &expected[i]);
                assert_rational(&reference[i], &expected[i]);
            }
            g_assert_cmpuint(ram.reads, ==, 0);
        }
    }
    for (unsigned failure = 0; failure < 2; failure++) {
        uint64_t p[128], tlb[28];
        CrimeRational actual[2], expected[2];
        SamplerRam ram = {.data = data};
        sampler_state(p, tlb);
        if (failure) {
            p[0x138 / 4] = INT64_MAX;
        } else {
            p[0x130 / 4] = 0;
            p[0x158 / 4] = p[0x15c / 4] = 0;
        }
        g_autoptr(CrimeTexture) texture = sgi_crime_texture_new(
            p, tlb, 597, 621, false, sampler_ram, &ram);
        g_assert_nonnull(texture);
        actual[0] = actual[1] = crime_rational(7, 11);
        expected[0] = expected[1] = crime_rational(7, 11);
        bool ok = sgi_crime_texture_test_coordinates(
            texture, 598, 621, actual);
        bool reference = texture_coordinates_reference(
            p, 597, 621, 598, 621, expected);
        g_assert_cmpint(ok, ==, reference);
        if (!ok) {
            assert_rational(&actual[0], &expected[0]);
            assert_rational(&actual[1], &expected[1]);
        }
        g_assert_cmpuint(ram.reads, ==, 0);
    }
}

static void test_texture_fallback_tap_failure(void)
{
    const uint64_t bytes = 224 * 65536;
    uint64_t p[128], tlb[28];
    CrimeRational coordinate[2] = {
        { .numerator = crime_integer(UINT64_C(1) << 63),
          .denominator = crime_integer(UINT64_MAX) },
        { .numerator = crime_integer(UINT64_C(1) << 63),
          .denominator = crime_integer(UINT64_MAX) },
    };
    CrimeRational weights[2], result[4];
    int64_t index;
    SamplerRam ram = { .fail = true, .fail_after = 1 };
    g_autofree uint8_t *data = g_malloc0(bytes);

    sampler_state(p, tlb);
    p[0x110 / 4] &= ~((3U << 4) | (3U << 2));
    ram.data = data;
    g_autoptr(CrimeTexture) t = sgi_crime_texture_new(
        p, tlb, 0, 0, false, sampler_ram, &ram);
    g_assert_nonnull(t);
    for (unsigned axis = 0; axis < 2; axis++) {
        g_assert_cmpint(sgi_crime_texture_test_setup_axis64(
            &coordinate[axis], 4, 0, true, &index, weights), ==,
            CRIME_TEXTURE_SETUP64_FALLBACK);
    }
    for (unsigned c = 0; c < 4; c++) {
        result[c] = crime_rational(7, 11);
    }
    g_assert_false(sgi_crime_texture_test_level(t, coordinate, 4, true,
                                                result));
    g_assert_cmpuint(ram.attempts, ==, 2);
    g_assert_cmpuint(ram.reads, ==, 1);
}

static int64_t sampler_measure(bool previous, unsigned count, bool white,
                                SamplerRam *ram, uint64_t *checksum)
{
    uint64_t p[128], tlb[28], result = 1;
    int64_t begin;
    sampler_state(p, tlb);
    ram->reads = 0;
    ram->trace = 1;
    begin = g_get_monotonic_time();
    if (previous) {
        g_autoptr(Frozen82Texture) t = frozen82_texture_new(
            p, tlb, 597, 621, false, sampler_ram, ram);
        g_assert_nonnull(t);
        for (unsigned i = 0; i < count; i++) {
            uint32_t color = white ? UINT32_MAX : 0x91b3d5f7U ^ i * 0x12345U;
            g_assert_true(frozen82_texture_sample(t, 320 + i % 32,
                                                  528 + i / 32, &color));
            result = (result ^ color) * UINT64_C(0x100000001b3);
        }
    } else {
        g_autoptr(CrimeTexture) t = sgi_crime_texture_new(
            p, tlb, 597, 621, false, sampler_ram, ram);
        g_assert_nonnull(t);
        for (unsigned i = 0; i < count; i++) {
            uint32_t color = white ? UINT32_MAX : 0x91b3d5f7U ^ i * 0x12345U;
            g_assert_true(sgi_crime_texture_sample(t, 320 + i % 32,
                                               528 + i / 32, &color));
            result = (result ^ color) * UINT64_C(0x100000001b3);
        }
    }
    *checksum = result;
    return g_get_monotonic_time() - begin;
}

static void sampler_compare(unsigned count, bool timing)
{
    SamplerRam old = { 0 }, current = { 0 };
    g_autofree uint8_t *data = g_malloc(224 * 65536);
    for (unsigned i = 0; i < 224 * 65536; i++) {
        data[i] = (i * 13) ^ (i >> 8) ^ (i >> 16);
    }
    old.data = current.data = data;
    for (unsigned white = 0; white < 2; white++) {
        for (unsigned round = 0; round < (timing ? 3 : 1); round++) {
            uint64_t old_sum, new_sum;
            int64_t old_us, new_us;
            if (round & 1) {
                new_us = sampler_measure(false, count, white,
                                         &current, &new_sum);
                old_us = sampler_measure(true, count, white, &old, &old_sum);
            } else {
                old_us = sampler_measure(true, count, white, &old, &old_sum);
                new_us = sampler_measure(false, count, white,
                                         &current, &new_sum);
            }
            g_assert_cmphex(old_sum, ==, new_sum);
            g_assert_cmpuint(old.reads, ==, current.reads);
            g_assert_cmphex(old.trace, ==, current.trace);
            g_test_message("captured sampler white=%u samples=%u round=%u "
                           "old82f=%" PRId64 " us new=%" PRId64
                           " us ratio=%.3f reads=%" PRIu64 " output=%016" PRIx64
                           " source=%016" PRIx64,
                           white, count, round, old_us, new_us,
                           new_us ? (double)old_us / new_us : 0,
                           current.reads, new_sum, current.trace);
        }
    }
}

static void test_sampler_matrix(void)
{
    const unsigned formats[][2] = {
        {1, 1}, {1, 2}, {2, 1}, {2, 2}, {4, 1},
        {5, 1}, {6, 1}, {7, 1}, {8, 1},
    };
    const int points[][2] = { {342, 537}, {597, 621}, {800, 800}, {0, 0} };
    const unsigned numerator_words[] = {0x120, 0x138, 0x140,
                                        0x128, 0x148, 0x150};
    const unsigned denominator_words[] = {0x130, 0x158, 0x15c};
    g_autofree uint8_t *data = g_malloc(224 * 65536);
    for (unsigned i = 0; i < 224 * 65536; i++) {
        data[i] = (i * 13) ^ (i >> 8) ^ (i >> 16);
    }
    for (unsigned format = 0; format < ARRAY_SIZE(formats); format++) {
        for (unsigned filter = 0; filter < 6; filter++) {
            for (unsigned wrap = 0; wrap < 4; wrap++) {
                for (unsigned function = 0; function < 4; function++) {
                    uint64_t p[128], tlb[28];
                    SamplerRam old = {.data = data}, current = old;
                    sampler_state(p, tlb);
                    p[0x110 / 4] = (filter & 1) << 24 |
                        formats[format][0] << 20 | formats[format][1] << 18 |
                        4U << 14 | 6U << 10 | filter << 7 | (wrap & 1) << 6 |
                        wrap << 4 | ((wrap + filter) % 4) << 2 | function;
                    p[0x160 / 4] = 0x175badc9;
                    p[0x168 / 4] = 0x39c765a1;
                    if (wrap & 1) {
                        p[0x134 / 4] = 0;
                        for (unsigned i = 0; i < ARRAY_SIZE(numerator_words);
                             i++) {
                            p[numerator_words[i] / 4] *= 16;
                        }
                    }
                    if (filter & 1) {
                        for (unsigned i = 0; i < ARRAY_SIZE(numerator_words);
                             i++) {
                            unsigned index = numerator_words[i] / 4;
                            p[index] = -p[index];
                        }
                        for (unsigned i = 0; i < ARRAY_SIZE(denominator_words);
                             i++) {
                            unsigned index = denominator_words[i] / 4;
                            p[index] = (uint32_t)-p[index];
                        }
                    }
                    g_autoptr(CrimeTexture) t = sgi_crime_texture_new(
                        p, tlb, 597, 621, false, sampler_ram, &current);
                    g_autoptr(Frozen82Texture) previous = frozen82_texture_new(
                        p, tlb, 597, 621, false, sampler_ram, &old);
                    /* Only the live sampler draws decal on kinds 5 to 8. */
                    if (function == 1 && formats[format][0] >= 5) {
                        g_assert_nonnull(t);
                        g_assert_null(previous);
                        continue;
                    }
                    g_assert_cmpint(t != NULL, ==, previous != NULL);
                    if (!t) {
                        continue;
                    }
                    for (unsigned i = 0; i < ARRAY_SIZE(points); i++) {
                        uint32_t a = 0x91b3d5f7 ^ i * 0x12345U, b = a;
                        bool ok = sgi_crime_texture_sample(t, points[i][0],
                                                       points[i][1], &a);
                        bool ref = frozen82_texture_sample(previous,
                            points[i][0], points[i][1], &b);
                        g_assert_cmpint(ok, ==, ref);
                        g_assert_cmphex(a, ==, b);
                        g_assert_cmpuint(current.reads, ==, old.reads);
                        g_assert_cmphex(current.trace, ==, old.trace);
                    }
                }
            }
        }
    }
}

static bool environment_compare(CrimeTexture *t, Frozen82Texture *previous,
                                  const CrimeRational *texel, uint32_t primary,
                                  int alias)
{
    CrimeRational current[4], reference[4];
    uint32_t a = primary, b = primary, *out = &a, *expected = &b;
    bool ok, ref;

    memcpy(current, texel, sizeof(current));
    memcpy(reference, texel, sizeof(reference));
    if (alias >= 0) {
        out = alias < 4 ? &current[alias].numerator.word[0] :
                         &current[alias - 4].denominator.word[0];
        expected = alias < 4 ? &reference[alias].numerator.word[0] :
                              &reference[alias - 4].denominator.word[0];
    }
    uint32_t before = *out;
    ok = sgi_crime_texture_test_environment(t, current, out);
    ref = frozen82_texture_test_environment(previous, reference, expected);
    g_assert_cmpint(ok, ==, ref);
    g_assert_cmphex(*out, ==, *expected);
    if (!ok) {
        g_assert_cmphex(*out, ==, before);
    }
    for (unsigned c = 0; c < 4; c++) {
        assert_rational(&current[c], &reference[c]);
    }
    return ok;
}

static void test_environment_boundaries(void)
{
    const unsigned formats[][2] = {
        {1, 1}, {1, 2}, {2, 1}, {2, 2}, {4, 1},
        {5, 1}, {6, 1}, {7, 1}, {8, 1},
    };
    const CrimeInteger denominators[] = {
        { .word = {1} }, { .word = {2} }, { .word = {3} }, { .word = {255} },
        { .word = {256} }, { .word = {0, 0, 0, 0x00800000} },
        { .word = {UINT32_MAX, UINT32_MAX, UINT32_MAX, 0x00ffffff} },
        { .word = {0, 0, 0, 0x01000000} },
        { .word = {1, 0, 0, 0x01000000} },
    };
    const uint32_t primary[] = {
        0, UINT32_MAX, 0x01010101, 0x7f80feff, 0xfffe8001, 0x39a175c7,
    };
    CrimeInteger zero = crime_integer(0), one = crime_integer(1);
    CrimeInteger two = crime_integer(2);

    for (unsigned format = 0; format < ARRAY_SIZE(formats); format++) {
        for (unsigned function = 0; function < 4; function++) {
            uint64_t p[128], tlb[28];
            sampler_state(p, tlb);
            p[0x110 / 4] &= ~((15U << 20) | (3U << 18) | 3U);
            p[0x110 / 4] |= formats[format][0] << 20 |
                            formats[format][1] << 18 | function;
            p[0x168 / 4] = 0xff007f80;
            SamplerRam ram = { 0 };
            g_autoptr(CrimeTexture) t = sgi_crime_texture_new(
                p, tlb, 597, 621, false, sampler_ram, &ram);
            g_autoptr(Frozen82Texture) previous = frozen82_texture_new(
                p, tlb, 597, 621, false, sampler_ram, &ram);
            /* Only the live sampler draws decal on kinds 5 to 8. */
            if (function == 1 && formats[format][0] >= 5) {
                g_assert_nonnull(t);
                g_assert_null(previous);
                continue;
            }
            g_assert_cmpint(t != NULL, ==, previous != NULL);
            if (!t) {
                continue;
            }
            for (unsigned d = 0; d < ARRAY_SIZE(denominators); d++) {
                CrimeInteger values[8], half, remainder;

                crime_integer_divide(&half, &remainder, &denominators[d], &two);
                values[0] = zero;
                values[1] = one;
                values[2] = zero;
                if (crime_integer_bits(&half)) {
                    crime_integer_subtract(&values[2], &half, &one);
                }
                values[3] = half;
                g_assert_true(crime_integer_add(&values[4], &half, &one));
                crime_integer_subtract(&values[5], &denominators[d], &one);
                values[6] = denominators[d];
                g_assert_true(crime_integer_add(&values[7], &denominators[d],
                                                &one));
                for (unsigned n = 0; n < ARRAY_SIZE(values); n++) {
                    CrimeRational texel[4];

                    for (unsigned c = 0; c < 4; c++) {
                        texel[c] = (CrimeRational) {
                            .numerator = values[(n + c) % ARRAY_SIZE(values)],
                            .denominator = denominators[d],
                        };
                    }
                    for (unsigned f = 0; f < ARRAY_SIZE(primary); f++) {
                        environment_compare(t, previous, texel, primary[f], -1);
                    }
                    for (unsigned alias = 0; alias < 8; alias++) {
                        environment_compare(t, previous, texel, 0, alias);
                    }
                    texel[n % 4].negative = true;
                    environment_compare(t, previous, texel, 0x7f80feff, -1);
                }
            }
            CrimeRational excessive[4];
            for (unsigned c = 0; c < 4; c++) {
                excessive[c] = crime_rational(1, 1);
                for (unsigned w = 0; w < 16; w++) {
                    excessive[c].numerator.word[w] = UINT32_MAX;
                    excessive[c].denominator.word[w] = UINT32_MAX;
                }
                excessive[c].numerator.word[15] = 0x7fffffff;
            }
            g_assert_false(environment_compare(t, previous, excessive,
                                                0xfefefefe, -1));
            for (unsigned alias = 0; alias < 8; alias++) {
                g_assert_false(environment_compare(t, previous, excessive,
                                                    0, alias));
            }
            g_assert_cmpuint(ram.reads, ==, 0);
        }
    }
    /* All byte factors, including the alpha BLEND rule for format 6. */
    for (unsigned type = 2; type <= 6; type += 4) {
        for (unsigned e = 0; e < 256; e++) {
            uint64_t p[128], tlb[28];
            SamplerRam ram = { 0 };
            CrimeRational texel[4];
            sampler_state(p, tlb);
            p[0x110 / 4] &= ~((15U << 20) | (3U << 18) | 3U);
            p[0x110 / 4] |= type << 20 | 1U << 18 | 2;
            p[0x168 / 4] = e * 0x01010101U;
            g_autoptr(CrimeTexture) t = sgi_crime_texture_new(
                p, tlb, 597, 621, false, sampler_ram, &ram);
            g_autoptr(Frozen82Texture) previous = frozen82_texture_new(
                p, tlb, 597, 621, false, sampler_ram, &ram);
            g_assert_nonnull(t);
            g_assert_nonnull(previous);
            for (unsigned c = 0; c < 4; c++) {
                texel[c] = crime_rational(c & 1 ? 2 : 1, 3);
            }
            for (unsigned f = 0; f < 256; f++) {
                environment_compare(t, previous, texel, f * 0x01010101U, -1);
            }
            for (unsigned c = 0; c < 4; c++) {
                texel[c] = crime_rational(1, 1);
            }
            if (!e) {
                uint32_t color = UINT32_MAX;
                g_assert_true(sgi_crime_texture_test_environment(
                    t, texel, &color));
                g_assert_cmphex(color, ==, type == 6 ? 0 : 0x000000ff);
            }
        }
    }
}

static void test_sampler_reference(void)
{
    sampler_compare(32, false);
}

static void test_sampler_performance(void)
{
    sampler_compare(512, true);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/crime/rational/small", test_rational_small);
    g_test_add_func("/crime/rational/is64-boundaries",
                    test_rational_is64_boundaries);
    g_test_add_func("/crime/rational/native-fractions",
                    test_native_fraction_boundaries);
    g_test_add_func("/crime/rational/equal-denominators",
                    test_equal_denominators);
    g_test_add_func("/crime/texture/captured-reference",
                    test_sampler_reference);
    g_test_add_func("/crime/texture/environment-boundaries",
                    test_environment_boundaries);
    g_test_add_func("/crime/texture/format-filter-reference",
                    test_sampler_matrix);
    g_test_add_func("/crime/rational/limits", test_rational_limits);
    g_test_add_func("/crime/texture/constant-point", test_point_constant);
    g_test_add_func("/crime/texture/axis-setup64",
                    test_texture_axis_setup64);
    g_test_add_func("/crime/texture/coordinate-rational",
                    test_texture_coordinate_rational);
    g_test_add_func("/crime/texture/fallback-tap-failure",
                    test_texture_fallback_tap_failure);
    g_test_add_func("/crime/rational/division-vectors", test_division_vectors);
    g_test_add_func("/crime/rational/python-vectors", test_rational_vectors);
    g_test_add_func("/crime/rational/random-reference", test_math_reference);
    g_test_add_func("/crime/rational/zero-divisor", test_divide_zero);
    g_test_add_func("/crime/rational/reference-zero-divisor",
                    test_reference_divide_zero);
    if (g_test_perf()) {
        g_test_add_func("/crime/rational/is64-performance",
                        test_rational_is64_performance);
        g_test_add_func("/crime/rational/performance",
                    test_rational_performance);
        g_test_add_func("/crime/texture/performance", test_sampler_performance);
    }
    return g_test_run();
}
