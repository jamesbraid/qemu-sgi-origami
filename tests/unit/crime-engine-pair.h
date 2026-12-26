/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#ifndef TESTS_CRIME_ENGINE_PAIR_H
#define TESTS_CRIME_ENGINE_PAIR_H

#include "crime-engine-host.h"

typedef struct Side {
    CrimeEngine e;
    CrimeTestHost host;
    CrimeRefusal ref;
    MemTxResult result;
} Side;

/*
 * The live engine and the frozen reference on identical RAM. Every access
 * goes to both, and the results, notes, writes, state and RAM must match.
 */
typedef struct Pair {
    Side live, frozen;
    GHashTable *reasons;            /* refusal reasons seen */
    unsigned ops, refused, soft, writes, notes;
    uint64_t seed, ram_size;
    bool noisy;
    bool ram_at_end_only;           /* skip the per-write RAM compare */
    bool ignore_calls;              /* skip the host call order compare */
    /* The write being compared. */
    hwaddr offset;
    uint64_t value;
    unsigned size;
    /*
     * A refusal only the live engine makes: a skip that makes no call, and
     * the frozen engine is not run.
     */
    const char *live_only_reason;
    unsigned live_only;
    unsigned live_admitted;         /* live draws, reference refuses */
} Pair;

uint64_t pair_rng(Pair *p);
unsigned pair_below(Pair *p, unsigned n);
bool pair_chance(Pair *p, unsigned percent);
void pair_init(Pair *p, uint64_t seed, bool legacy, uint64_t ram_size,
               bool random_ram);
void pair_free(Pair *p);
void pair_block(Pair *p, uint64_t start, uint64_t end);
void pair_fail(Pair *p, unsigned resolve, unsigned read, unsigned write);
void pair_write(Pair *p, hwaddr offset, uint64_t value, unsigned size);
uint64_t pair_read(Pair *p, hwaddr offset, unsigned size);
void pair_reset(Pair *p);
/* The final RAM check, after the last access. */
void pair_end(Pair *p);

#endif
