/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#ifndef MIPS_R5000_H
#define MIPS_R5000_H

bool mips_r5000_has_modes(const mips_def_t *def);
void mips_r5000_cpu_class_init(ObjectClass *oc, const mips_def_t *def);
bool mips_r5000_cpu_validate(MIPSCPU *cpu, Error **errp);
int mips_r5000_cpu_post_load(MIPSCPU *cpu);
uint32_t mips_r5000_config_reset(MIPSCPU *cpu, uint32_t config);

void mips_r5000_log_unmodelled(CPUMIPSState *env, const char *reg,
                               uint32_t bits);

static inline void mips_r5000_log_status_write(CPUMIPSState *env,
                                               target_ulong val)
{
    if (unlikely(val & env->cfg.unmodelled_status_bits)) {
        mips_r5000_log_unmodelled(env, "Status",
                                  val & env->cfg.unmodelled_status_bits);
    }
}

static inline void mips_r5000_log_cause_write(CPUMIPSState *env,
                                              target_ulong val)
{
    if (unlikely(val & env->cfg.unmodelled_cause_bits)) {
        mips_r5000_log_unmodelled(env, "Cause",
                                  val & env->cfg.unmodelled_cause_bits);
    }
}

#endif
