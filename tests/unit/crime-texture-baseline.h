/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#ifndef TESTS_CRIME_TEXTURE_BASELINE_H
#define TESTS_CRIME_TEXTURE_BASELINE_H

#include "crime-sampler-api.h"

/* The sampler as it was at d4755a0fc16, kept as the differential reference. */
typedef struct BaseTexture BaseTexture;

BaseTexture *base_texture_new(const uint64_t *parameter,
                                      const uint64_t *tlb,
                                      int anchor_x, int anchor_y, bool point,
                                      CrimeTextureRead read, void *opaque);
bool base_texture_sample(BaseTexture *texture, int x, int y,
                             uint32_t *color);
void base_texture_free(BaseTexture *texture);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(BaseTexture, base_texture_free)

bool base_texture_test_environment(BaseTexture *texture,
                                       const CrimeRational *texel,
                                       uint32_t *color);
int base_texture_test_setup_axis64(
    const CrimeRational *coordinate, unsigned size, unsigned wrap,
    bool linear, int64_t *index, CrimeRational *weights);
bool base_texture_test_coordinates(BaseTexture *texture, int x, int y,
                                       CrimeRational *coordinate);
bool base_texture_test_level(BaseTexture *texture,
                                 const CrimeRational *coordinate,
                                 unsigned level, bool linear,
                                 CrimeRational *result);
void base_texture_test_work(BaseTexture *texture, unsigned fragments,
                                unsigned taps, unsigned snapshot_bytes);

#endif
