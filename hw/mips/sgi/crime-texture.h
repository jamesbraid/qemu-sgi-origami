/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#ifndef HW_MIPS_SGI_CRIME_TEXTURE_H
#define HW_MIPS_SGI_CRIME_TEXTURE_H

/* Rust, rust/hw/mips/sgi-crime/src/texture.rs, which repeats these limits. */
#define CRIME_TEXTURE_MAX_FRAGMENTS 4194304U
#define CRIME_TEXTURE_MAX_TAPS 33554432U
#define CRIME_TEXTURE_MAX_SNAPSHOT 7340032U

typedef struct CrimeTexture CrimeTexture;
typedef bool (*CrimeTextureRead)(void *opaque, uint64_t address, unsigned size,
                                 uint64_t *identity, uint8_t *data);

/* NULL if the texture state is outside the model or memory runs out. */
CrimeTexture *sgi_crime_texture_new(const uint64_t *parameter,
                                    const uint64_t *tlb,
                                    int anchor_x, int anchor_y, bool point,
                                    CrimeTextureRead read, void *opaque);
bool sgi_crime_texture_sample(CrimeTexture *texture, int x, int y,
                              uint32_t *color);
void sgi_crime_texture_free(CrimeTexture *texture);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CrimeTexture, sgi_crime_texture_free)

#endif
