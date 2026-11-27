/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/* R3000 processor state lifecycle. */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "cpu.h"
#include "internal.h"
#ifndef CONFIG_USER_ONLY
#include "exec/cputlb.h"
#include "qemu/timer.h"
#endif

void mips_r3k_cpu_init(MIPSCPU *cpu)
{
    if (cpu->env.cpu_model->cfg.mips1_cp0) {
        cpu->env.r3k = g_new0(R3KState, 1);
    }
}

void mips_r3k_cpu_reset(MIPSCPU *cpu)
{
    if (cpu->env.r3k) {
        *cpu->env.r3k = (R3KState) { };
#ifndef CONFIG_USER_ONLY
        cpu->env.r3k->random_origin_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
#endif
    }
}

void mips_r3k_cpu_finalize(MIPSCPU *cpu)
{
    g_free(cpu->env.r3k);
    cpu->env.r3k = NULL;
}

#ifndef CONFIG_USER_ONLY
/* IsC and SwC pick the address space of every cached data page: refill. */
void mips_r3k_status_changed(CPUMIPSState *env, uint32_t old)
{
    uint32_t cache = (1 << R3K_SR_ISC) | (1 << R3K_SR_SWC);
    uint32_t now = env->CP0_Status;

    if ((old ^ now) & cache) {
        tlb_flush(env_cpu(env));
    }
    /* Instruction fetch from the other cache is not modelled. */
    if ((now & cache) == (1 << R3K_SR_SWC) && !(old & (1 << R3K_SR_SWC))) {
        qemu_log_mask(LOG_UNIMP, "r3000: Status.SwC without IsC swaps the "
                      "instruction and data caches; fetch is unchanged\n");
    }
}
#endif
