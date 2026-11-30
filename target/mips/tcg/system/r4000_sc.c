/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/* R4000SC secondary cache tags, no data (docs/system/mips/sgi/ip20.rst). */

#include "qemu/osdep.h"
#include "cpu.h"
#include "internal.h"
#include "exec/helper-proto.h"

#define TAG_STATE_SHIFT   10
#define TAG_STATE_MASK    (7u << TAG_STATE_SHIFT)
#define TAG_VINDEX_SHIFT  7
#define TAG_ECC_MASK      0x7fu
#define STATE_CLEAN_EXCL  4

static uint32_t *sc_line(CPUMIPSState *env, target_ulong addr)
{
    return &env->r4k_sc->tag[(addr & (R4000_SC_SIZE - 1)) >>
                             R4000_SC_LINE_SHIFT];
}

/* SI (2) and SD (3) share one tag array; primary ops never get here. */
void r4000_sc_cache_op(CPUMIPSState *env, target_ulong addr, uint32_t op)
{
    switch (extract32(op, 2, 3)) {
    case 0: /* Index Writeback Invalidate: the tag address stays */
        *sc_line(env, addr) &= ~TAG_STATE_MASK;
        break;
    case 1: /* Index Load Tag */
        env->CP0_TagLo = *sc_line(env, addr);
        break;
    case 2: /* Index Store Tag; ECC is not modelled */
        *sc_line(env, addr) = env->CP0_TagLo & ~TAG_ECC_MASK;
        break;
    default: /* hit operations and Create Dirty Exclusive: no effect */
        break;
    }
}

void HELPER(r4000_sc_fill)(CPUMIPSState *env, target_ulong addr)
{
    uint32_t va = addr;
    uint32_t pa = va & 0x1fffffff;

    /* kseg0 only: unmapped, so the physical address is the low 29 bits */
    if (!env->r4k_sc || addr != (target_ulong)(int32_t)va ||
        extract32(va, 29, 3) != 4) {
        return;
    }
    *sc_line(env, pa) = (pa >> 17) << 13 |
                        STATE_CLEAN_EXCL << TAG_STATE_SHIFT |
                        extract32(va, 12, 3) << TAG_VINDEX_SHIFT;
}
