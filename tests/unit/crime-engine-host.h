/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#ifndef TESTS_CRIME_ENGINE_HOST_H
#define TESTS_CRIME_ENGINE_HOST_H

#include "hw/mips/sgi/crime-engine.h"

typedef struct CrimeTestWrite {
    uint64_t bus;
    unsigned length;
    size_t data;                /* offset into CrimeTestHost.bytes */
} CrimeTestWrite;

/* One host call the engine made, whether or not it succeeded. */
typedef struct CrimeTestCall {
    char kind;                  /* 'r'esolve, 'R'ead or 'w'rite */
    uint64_t bus;
    unsigned length;
} CrimeTestCall;

typedef struct CrimeTestNote {
    CrimeNote note;
    uint64_t a, b, c;
} CrimeTestNote;

/*
 * RAM as an unbanked CRIME decodes it: the same bytes at 0, 0x40000000
 * and 0x80000000. Every call is logged; a call number from fail_* on fails.
 * With CRIME_TEST_RUNS set it also serves runs and RAM in place, unlogged, so
 * a test compares RAM and results, not calls.
 */
typedef struct CrimeTestHost {
    CrimeEngineHost ops;
    uint8_t *ram;
    uint64_t size;
    unsigned long *dirty;               /* pages RAM may have written to */
    uint64_t block_start, block_end;    /* RAM offsets resolve refuses */
    GArray *writes;                     /* CrimeTestWrite */
    GByteArray *bytes;
    GArray *notes;                      /* CrimeTestNote */
    GArray *calls;                      /* CrimeTestCall, in call order */
    unsigned resolves, reads, write_calls;
    unsigned fail_resolve, fail_read, fail_write;
    bool runs;                          /* serve read and write runs */
} CrimeTestHost;

#define CRIME_TEST_NEVER UINT_MAX

void crime_test_host_init(CrimeTestHost *h, uint64_t size);
void crime_test_host_free(CrimeTestHost *h);
/* RAM behind a bus range, or NULL; the caller may write it, so it is marked. */
uint8_t *crime_test_host_ptr(CrimeTestHost *h, uint64_t bus, unsigned length);
/* A copy of RAM that holds only the pages written so far. */
typedef struct CrimeTestRamImage {
    uint8_t *data;
    unsigned long *dirty;
    uint64_t size;
} CrimeTestRamImage;

CrimeTestRamImage *crime_test_host_save_ram(CrimeTestHost *h);
void crime_test_host_load_ram(CrimeTestHost *h, const CrimeTestRamImage *img);
/* Make one host's RAM match another's, without mapping an image between. */
void crime_test_host_copy_ram(CrimeTestHost *to, const CrimeTestHost *from);
void crime_test_ram_image_free(CrimeTestRamImage *img);
/* Mark RAM pages that code outside the host calls writes through ram. */
void crime_test_host_touch(CrimeTestHost *h, uint64_t offset, uint64_t length);
/* Whether two hosts' RAM match, reading only pages either may have written. */
bool crime_test_host_ram_equal(CrimeTestHost *a, CrimeTestHost *b);
/* Re-decide whether runs are offered, after fail_* or the block change. */
void crime_test_host_update_runs(CrimeTestHost *h);
/* Forget logged calls and counters, keep RAM and the block range. */
void crime_test_host_clear_log(CrimeTestHost *h);

#endif
