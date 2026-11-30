/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#ifndef MIPS_RM7000A_STATE_H
#define MIPS_RM7000A_STATE_H

/* Registers the RM7000A model stores and returns but does not act on. */
typedef struct RM7000AState {
    uint64_t watch[2];      /* Watch1, Watch2: CP0 registers 18 and 19 */
    uint32_t watch_mask;    /* CP0 register 24 */
    uint32_t perf_ctrl;     /* CP0 register 22 */
    uint32_t perf_count;    /* CP0 register 25 */
    /* CFC0/CTC0 registers 18, 19, 20, 26, 27: IPLLO, IPLHI, IntControl, ... */
    uint32_t control[5];    /* ... Imprecise Error 1 and 2 */
} RM7000AState;

#endif
