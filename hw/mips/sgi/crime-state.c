/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/* Converts CRIME renderer state between the engines, for migration. */
#include "qemu/osdep.h"
#include "hw/mips/sgi/crime-state.h"

/* Register word index of a CRIME register, and of a translation bank. */
#define WORD(reg) ((CRIME_RE_ABS(reg) - CRIME_RE_BASE) / 4)
#define PARAM_WORD WORD(CRIME_RE_BUFMODE_SRC)
#define MTE_WORD(i) (WORD(CRIME_MTE_MODE) + (i) * 2)
/* The interface buffer diagnostic: 64 data words, then 64 addresses. */
#define IFB_DATA_WORD 0
#define IFB_ADDRESS_WORD (0x200 / 4)

static void put64(uint32_t *regs, unsigned word, const uint64_t *v,
                  unsigned count)
{
    for (unsigned i = 0; i < count; i++) {
        regs[word + 2 * i] = v[i] >> 32;
        regs[word + 2 * i + 1] = v[i];
    }
}

static void get64(const uint32_t *regs, unsigned word, uint64_t *v,
                  unsigned count)
{
    for (unsigned i = 0; i < count; i++) {
        v[i] = (uint64_t)regs[word + 2 * i] << 32 | regs[word + 2 * i + 1];
    }
}

void sgi_crime_state_to_regs(const CrimeRenderState *render,
                             const CrimeTransferState *transfer,
                             uint32_t *regs)
{
    put64(regs, IFB_DATA_WORD, render->ifb_data, 64);
    put64(regs, IFB_ADDRESS_WORD, render->ifb_address, 64);
    put64(regs, WORD(CRIME_RE_TLB_FB_A), render->tlb, 192);
    put64(regs, WORD(CRIME_RE_TLB_TEX), render->texture, 28);
    put64(regs, WORD(CRIME_RE_TLB_CID), transfer->clip, 4);
    put64(regs, WORD(CRIME_RE_TLB_LIN_A), transfer->tlb, 32);
    for (unsigned i = 0; i < ARRAY_SIZE(render->parameter); i++) {
        unsigned size;
        uint64_t v = render->parameter[i];

        if (!crime_engine_register(i * 4, &size)) {
            continue;
        }
        if (size == 4) {
            regs[PARAM_WORD + i] = v;
        } else {
            put64(regs, PARAM_WORD + i, &v, 1);
        }
    }
    for (unsigned i = 0; i < ARRAY_SIZE(transfer->parameter); i++) {
        regs[MTE_WORD(i)] = transfer->parameter[i];
    }
}

void sgi_crime_state_from_regs(const uint32_t *regs, bool legacy_software,
                               bool functional, CrimeRenderState *render,
                               CrimeTransferState *transfer)
{
    memset(render, 0, sizeof(*render));
    memset(transfer->tlb, 0, sizeof(transfer->tlb));
    memset(transfer->parameter, 0, sizeof(transfer->parameter));
    memset(transfer->clip, 0, sizeof(transfer->clip));
    if (!functional) {
        return;
    }
    get64(regs, WORD(CRIME_RE_TLB_LIN_A), transfer->tlb, 32);
    for (unsigned i = 0; i < ARRAY_SIZE(transfer->parameter); i++) {
        /* The stipple mask, parameter 2, is the legacy profile's alone. */
        if (i != 2 || legacy_software) {
            transfer->parameter[i] = regs[MTE_WORD(i)];
        }
    }
    if (!legacy_software) {
        return;
    }
    get64(regs, IFB_DATA_WORD, render->ifb_data, 64);
    get64(regs, IFB_ADDRESS_WORD, render->ifb_address, 64);
    get64(regs, WORD(CRIME_RE_TLB_FB_A), render->tlb, 192);
    get64(regs, WORD(CRIME_RE_TLB_TEX), render->texture, 28);
    get64(regs, WORD(CRIME_RE_TLB_CID), transfer->clip, 4);
    for (unsigned i = 0; i < ARRAY_SIZE(render->parameter); i++) {
        unsigned size;

        if (!crime_engine_register(i * 4, &size)) {
            continue;
        }
        if (size == 4) {
            render->parameter[i] = regs[PARAM_WORD + i];
        } else {
            get64(regs, PARAM_WORD + i, &render->parameter[i], 1);
        }
    }
}
