/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#ifndef MIPS_RM7000A_H
#define MIPS_RM7000A_H

void mips_rm7000a_cpu_class_init(ObjectClass *oc, const mips_def_t *def);
bool mips_rm7000a_cpu_validate(MIPSCPU *cpu, Error **errp);
int mips_rm7000a_cpu_post_load(MIPSCPU *cpu);
uint32_t mips_rm7000a_config_reset(MIPSCPU *cpu, uint32_t config);

#endif
