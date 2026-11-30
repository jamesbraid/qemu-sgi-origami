/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/* R3000 state, allocated only for a CPU definition with cfg.mips1_cp0. */

#ifndef MIPS_R3K_H
#define MIPS_R3K_H

#define R3K_SR_IEC      0
#define R3K_SR_KUC      1
#define R3K_SR_STACK    0x3f
#define R3K_SR_ISC      16
#define R3K_SR_SWC      17
#define R3K_SR_CM       19

/* The R3010 interrupt output reaches hardware interrupt 0 on the Indigo. */
#define R3K_FPINT_IRQ   2

/* Each primary cache, 32 Kbytes on the Indigo's R3000A, one-word lines. */
#define R3K_CACHE_BYTES (32 * 1024)
#define R3K_CACHE_TAG_SHIFT 15

typedef struct R3KState {
    /* Bit n set once a reference to unimplemented CP0 register n is logged. */
    uint32_t cp0_logged;
    /* Virtual time of the last reset: Random counts down from 63 there. */
    uint64_t random_origin_ns;
    /* The caches: data and word-valid flags, and the data cache's tags. */
    uint8_t icache[R3K_CACHE_BYTES];
    uint8_t dcache[R3K_CACHE_BYTES];
    uint8_t ivalid[R3K_CACHE_BYTES / 4];
    uint8_t dvalid[R3K_CACHE_BYTES / 4];
    uint32_t dtag[R3K_CACHE_BYTES / 4];
} R3KState;

#endif
