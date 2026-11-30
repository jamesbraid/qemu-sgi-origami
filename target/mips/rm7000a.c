/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/* RM7000A Config policy: SE is bit 3 and TE bit 12, unlike r5000.c. */
#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "hw/core/qdev-properties.h"
#include "cpu.h"
#include "internal.h"
#include "rm7000a.h"

static const Property rm7000a_properties[] = {
    DEFINE_PROP_UINT32("rm7000a-ep", MIPSCPU, rm7000a_ep, UINT32_MAX),
    DEFINE_PROP_UINT32("rm7000a-se", MIPSCPU, rm7000a_se, UINT32_MAX),
    DEFINE_PROP_UINT32("rm7000a-te", MIPSCPU, rm7000a_te, UINT32_MAX),
    DEFINE_PROP_UINT32("rm7000a-si", MIPSCPU, rm7000a_si, UINT32_MAX),
};

static bool is_rm7000a(const MIPSCPU *cpu)
{
    return !strcmp(cpu->env.cpu_model->name, "RM7000A");
}

void mips_rm7000a_cpu_class_init(ObjectClass *oc, const mips_def_t *def)
{
    if (!strcmp(def->name, "RM7000A")) {
        device_class_set_props(DEVICE_CLASS(oc), rm7000a_properties);
    }
}

bool mips_rm7000a_cpu_validate(MIPSCPU *cpu, Error **errp)
{
    static const struct {
        const char *name;
        uint32_t max;
    } inputs[] = {
        { "rm7000a-ep", 8 }, { "rm7000a-se", 1 },
        { "rm7000a-te", 1 }, { "rm7000a-si", 3 },
    };
    const uint32_t values[] = {
        cpu->rm7000a_ep, cpu->rm7000a_se, cpu->rm7000a_te, cpu->rm7000a_si,
    };

    if (!is_rm7000a(cpu)) {
        return true;
    }
    for (unsigned int i = 0; i < G_N_ELEMENTS(inputs); i++) {
        if (values[i] == UINT32_MAX) {
            error_setg(errp, "%s must be explicitly supplied", inputs[i].name);
            return false;
        }
        if (values[i] > inputs[i].max) {
            error_setg(errp, "%s must be in 0..%u", inputs[i].name,
                       inputs[i].max);
            return false;
        }
    }
    return true;
}

uint32_t mips_rm7000a_config_reset(MIPSCPU *cpu, uint32_t config)
{
    if (is_rm7000a(cpu)) {
        config = deposit32(config, 24, 4, cpu->rm7000a_ep);
        config = deposit32(config, 20, 2, cpu->rm7000a_si);
        config = deposit32(config, 3, 1, cpu->rm7000a_se);
        config = deposit32(config, 12, 1, cpu->rm7000a_te);
    }
    return config;
}

int mips_rm7000a_cpu_post_load(MIPSCPU *cpu)
{
    CPUMIPSState *env = &cpu->env;
    uint32_t reset_config;

    if (!is_rm7000a(cpu)) {
        return 0;
    }
    reset_config = deposit32(env->cpu_model->CP0_Config0,
                             CP0C0_BE, 1, cpu->is_big_endian);
    reset_config = mips_rm7000a_config_reset(cpu, reset_config);
    if (!cpu->rm7000a_modes_loaded ||
        env->CP0_PRid != env->cpu_model->CP0_PRid ||
        env->active_fpu.fcr0 != env->cpu_model->CP1_fcr0 ||
        ((env->CP0_Config0 ^ reset_config) &
         ~env->cpu_model->CP0_Config0_rw_bitmask)) {
        error_report("RM7000A migration requires matching CPU identity "
                     "and modes");
        return -EINVAL;
    }
    return 0;
}
