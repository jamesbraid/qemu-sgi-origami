/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#ifndef TESTS_CRIME_SAMPLER_API_H
#define TESTS_CRIME_SAMPLER_API_H

/*
 * The sampler and exact arithmetic under test, in rust/hw/mips/sgi-crime,
 * under the crime_ names the C implementation had.
 */
#include "hw/mips/sgi/crime-texture.h"

/* Fixed capacity is a model work bound, never a wrapping accumulator. */
typedef struct CrimeInteger {
    uint32_t word[16];
} CrimeInteger;

typedef struct CrimeRational {
    CrimeInteger numerator, denominator;
    bool negative;
} CrimeRational;

QEMU_BUILD_BUG_ON(sizeof(CrimeInteger) != 64);
QEMU_BUILD_BUG_ON(sizeof(CrimeRational) != 132);

unsigned sgi_crime_integer_bits(const CrimeInteger *a);
int sgi_crime_integer_compare(const CrimeInteger *a, const CrimeInteger *b);
void sgi_crime_integer_subtract(CrimeInteger *r, const CrimeInteger *a,
                                const CrimeInteger *b);
bool sgi_crime_integer_add(CrimeInteger *r, const CrimeInteger *a,
                           const CrimeInteger *b);
bool sgi_crime_integer_shift(CrimeInteger *r, const CrimeInteger *a,
                             unsigned shift);
bool sgi_crime_integer_multiply(CrimeInteger *r, const CrimeInteger *a,
                                const CrimeInteger *b);
void sgi_crime_integer_divide(CrimeInteger *q, CrimeInteger *rem,
                              const CrimeInteger *a, const CrimeInteger *b);
void sgi_crime_integer_gcd(CrimeInteger *r, const CrimeInteger *a,
                           const CrimeInteger *b);
void sgi_crime_rational_new(CrimeRational *r, int64_t n, uint64_t d);
bool sgi_crime_rational_valid(const CrimeRational *r);
bool sgi_crime_rational_reduce(CrimeRational *r);
bool sgi_crime_rational_is64(const CrimeRational *r);
bool sgi_crime_rational_add(CrimeRational *r, const CrimeRational *a,
                            const CrimeRational *b);
bool sgi_crime_rational_subtract(CrimeRational *r, const CrimeRational *a,
                                 const CrimeRational *b);
bool sgi_crime_rational_multiply(CrimeRational *r, const CrimeRational *a,
                                 const CrimeRational *b);
int sgi_crime_rational_compare(const CrimeRational *a, const CrimeRational *b);
bool sgi_crime_rational_floor(const CrimeRational *a, int64_t *out);

/* Step-level hooks and the allocation failure switch; tests only. */
bool sgi_crime_texture_test_environment(CrimeTexture *texture,
                                        const CrimeRational *texel,
                                        uint32_t *color);
int sgi_crime_texture_test_setup_axis64(
    const CrimeRational *coordinate, unsigned size, unsigned wrap,
    bool linear, int64_t *index, CrimeRational *weights);
bool sgi_crime_texture_test_coordinates(CrimeTexture *texture, int x, int y,
                                        CrimeRational *coordinate);
bool sgi_crime_texture_test_level(CrimeTexture *texture,
                                  const CrimeRational *coordinate,
                                  unsigned level, bool linear,
                                  CrimeRational *result);
void sgi_crime_texture_test_work(CrimeTexture *texture, unsigned fragments,
                                 unsigned taps, unsigned snapshot_bytes);
/* Fail the nth fallible allocation from now; negative disarms. */
void sgi_crime_test_fail_allocation(int nth);

static inline CrimeInteger crime_integer(uint64_t n)
{
    CrimeInteger r = { .word = { n, n >> 32 } };
    return r;
}

static inline unsigned crime_integer_bits(const CrimeInteger *n)
{
    return sgi_crime_integer_bits(n);
}

static inline int crime_integer_compare(const CrimeInteger *a,
                                        const CrimeInteger *b)
{
    return sgi_crime_integer_compare(a, b);
}

static inline void crime_integer_subtract(CrimeInteger *r,
                                          const CrimeInteger *a,
                                          const CrimeInteger *b)
{
    sgi_crime_integer_subtract(r, a, b);
}

static inline bool crime_integer_add(CrimeInteger *r, const CrimeInteger *a,
                                     const CrimeInteger *b)
{
    return sgi_crime_integer_add(r, a, b);
}

static inline bool crime_integer_shift(CrimeInteger *r, const CrimeInteger *a,
                                       unsigned shift)
{
    return sgi_crime_integer_shift(r, a, shift);
}

static inline bool crime_integer_multiply(CrimeInteger *r,
                                          const CrimeInteger *a,
                                          const CrimeInteger *b)
{
    return sgi_crime_integer_multiply(r, a, b);
}

static inline void crime_integer_divide(CrimeInteger *q, CrimeInteger *rem,
                                        const CrimeInteger *a,
                                        const CrimeInteger *b)
{
    sgi_crime_integer_divide(q, rem, a, b);
}

static inline CrimeInteger crime_integer_gcd(CrimeInteger a, CrimeInteger b)
{
    CrimeInteger r;

    sgi_crime_integer_gcd(&r, &a, &b);
    return r;
}

static inline CrimeRational crime_rational(int64_t n, uint64_t d)
{
    CrimeRational r;

    sgi_crime_rational_new(&r, n, d);
    return r;
}

static inline bool crime_rational_valid(const CrimeRational *r)
{
    return sgi_crime_rational_valid(r);
}

static inline bool crime_rational_reduce(CrimeRational *r)
{
    return sgi_crime_rational_reduce(r);
}

static inline bool crime_rational_is64(const CrimeRational *r)
{
    return sgi_crime_rational_is64(r);
}

static inline bool crime_rational_add(CrimeRational *r, const CrimeRational *a,
                                      const CrimeRational *b)
{
    return sgi_crime_rational_add(r, a, b);
}

static inline bool crime_rational_subtract(CrimeRational *r,
                                           const CrimeRational *a,
                                           const CrimeRational *b)
{
    return sgi_crime_rational_subtract(r, a, b);
}

static inline bool crime_rational_multiply(CrimeRational *r,
                                           const CrimeRational *a,
                                           const CrimeRational *b)
{
    return sgi_crime_rational_multiply(r, a, b);
}

static inline int crime_rational_compare(const CrimeRational *a,
                                         const CrimeRational *b)
{
    return sgi_crime_rational_compare(a, b);
}

static inline bool crime_rational_floor(const CrimeRational *a, int64_t *out)
{
    return sgi_crime_rational_floor(a, out);
}

#endif
