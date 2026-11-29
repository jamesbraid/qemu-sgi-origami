/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Idle detection for MIPS processors (idle-detect.c). A machine opts a CPU
 * in with mips_idle_detect_attach(); every other entry needs cpu->idle.
 */

#ifndef TARGET_MIPS_IDLE_DETECT_H
#define TARGET_MIPS_IDLE_DETECT_H

#include "cpu.h"

bool mips_idle_detect_attach(MIPSCPU *cpu, Error **errp);
/* Whether @cpu is halted by an idle park rather than by the guest or board. */
bool mips_idle_detect_parked(MIPSCPU *cpu);

/* At exception entry, before the state is changed; BQL held. */
void mips_idle_detect_exception(MIPSCPU *cpu, uint64_t pc);
/* At a BP_CPU breakpoint no debug command owns; no BQL; may not return. */
void mips_idle_detect_breakpoint(MIPSCPU *cpu);
void mips_idle_detect_reset(MIPSCPU *cpu);

#endif
