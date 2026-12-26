/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Renderer state between the two engines: the legacy engine's saved fields
 * and the iris engine's register words, indexed by (offset from
 * CRIME_RE_BASE) / 4.
 */
#ifndef HW_MIPS_SGI_CRIME_STATE_H
#define HW_MIPS_SGI_CRIME_STATE_H

#include "hw/mips/sgi/crime-engine.h"

/* Words of regs both functions need. */
#define CRIME_STATE_REG_WORDS (0x4000 / 4)

void sgi_crime_state_to_regs(const CrimeRenderState *render,
                             const CrimeTransferState *transfer,
                             uint32_t *regs);
/*
 * Fill what the legacy engine holds under this profile; ecc_enable and the
 * interface buffer head are left alone.
 */
void sgi_crime_state_from_regs(const uint32_t *regs, bool legacy_software,
                               bool functional, CrimeRenderState *render,
                               CrimeTransferState *transfer);

#endif
