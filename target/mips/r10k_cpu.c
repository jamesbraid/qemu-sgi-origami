/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/* R10000-family properties, model ownership and CPU lifecycle. */

#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/bitops.h"
#include "qemu/cutils.h"
#include "qemu/log.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "cpu.h"
#include "internal.h"
#ifndef CONFIG_USER_ONLY
#include "qemu/error-report.h"
#include "system/system.h"
#include "qemu/main-loop.h"
#endif

/*
 * r10000-prid, r14000-prid and r16000-prid: the whole PRId a part
 * reports, whose implementation number is fixed by the CPU model and
 * whose revision varies by part. @opaque is that implementation number.
 */
static void mips_r10k_prid_get(Object *obj, Visitor *v, const char *name,
                               void *opaque, Error **errp)
{
    R10KCPUProfile *profile = MIPS_CPU(obj)->r10k_profile;
    uint32_t value = profile ? profile->prid : 0;

    visit_type_uint32(v, name, &value, errp);
}

static void mips_r10k_prid_set(Object *obj, Visitor *v, const char *name,
                               void *opaque, Error **errp)
{
    MIPSCPU *cpu = MIPS_CPU(obj);
    uint32_t implementation = (uintptr_t)opaque;
    uint32_t value;

    if (DEVICE(obj)->realized) {
        error_setg(errp, "%s cannot change after CPU realization", name);
        return;
    }
    if (!visit_type_uint32(v, name, &value, errp)) {
        return;
    }
    if ((value & ~0xffu) != implementation << 8) {
        error_setg(errp, "%s requires implementation 0x%02x and zero upper "
                   "bits", name, implementation);
        return;
    }
    if (!cpu->r10k_profile) {
        error_setg(errp, "%s unavailable on this CPU model", name);
        return;
    }
    cpu->r10k_profile->prid = value;
}

/* The CPU models whose PRId is a property, and that property's name. */
static const char *mips_r10k_prid_property(const char *model)
{
    if (!strcmp(model, "R10000")) {
        return "r10000-prid";
    }
    if (!strcmp(model, "R14000")) {
        return "r14000-prid";
    }
    if (!strcmp(model, "R16000")) {
        return "r16000-prid";
    }
    return NULL;
}

static void mips_r10k_reset_mode_get(Object *obj, Visitor *v,
                                     const char *name, void *opaque,
                                     Error **errp)
{
    R10KCPUProfile *profile = MIPS_CPU(obj)->r10k_profile;
    uint32_t value = profile ? profile->reset_mode : 0;

    visit_type_uint32(v, name, &value, errp);
}

static bool mips_r10k_reset_mode_geometry(uint32_t mode,
                                           uint32_t *capacity,
                                           uint32_t *line_size, Error **errp)
{
    uint32_t ss = extract32(mode, CP0C0_R10K_SS, 3);

    *line_size = extract32(mode, CP0C0_R10K_SB, 1) ? 128 : 64;
    if (ss > 5) {
        error_setg(errp, "reset-mode secondary cache size is unsupported");
        return false;
    }
    *capacity = (R10K_SCACHE_SIZE / 2) << ss;
    if (!r10k_scache_size_valid(*capacity) ||
        *capacity / *line_size > R10K_SCACHE_MAX_TAGS) {
        error_setg(errp, "reset-mode secondary cache geometry is unsupported");
        return false;
    }
    return true;
}

static void mips_r10k_reset_mode_set(Object *obj, Visitor *v,
                                     const char *name, void *opaque,
                                     Error **errp)
{
    MIPSCPU *cpu = MIPS_CPU(obj);
    uint32_t value;
    uint32_t capacity, line_size;

    if (DEVICE(obj)->realized) {
        error_setg(errp, "%s cannot change after CPU realization", name);
        return;
    }
    if (!visit_type_uint32(v, name, &value, errp)) {
        return;
    }
    if (value & ~0x01ffffffu) {
        error_setg(errp, "%s uses only Config0 bits 24:0", name);
        return;
    }
    if (!cpu->r10k_profile) {
        error_setg(errp, "%s unavailable on this CPU model", name);
        return;
    }
    /* The R12000 and R16000 check their own geometry at realize. */
    if (opaque &&
        !mips_r10k_reset_mode_geometry(value, &capacity, &line_size, errp)) {
        return;
    }
    cpu->r10k_profile->reset_mode = value;
    cpu->r10k_profile->reset_mode_set = true;
}

/*
 * A board's processor mode bits replace Config0 bits 24:0 from reset on,
 * so the secondary-cache size they select is known before realize sizes
 * the cache arrays. BE still follows the big-endian property at reset.
 */
static bool mips_r10k_reset_mode_validate(MIPSCPU *cpu, Error **errp)
{
    R10KCPUProfile *profile = cpu->r10k_profile;
    uint32_t capacity, line_size;

    if (!profile || !profile->reset_mode_set) {
        return true;
    }
    if (!mips_r10k_reset_mode_geometry(profile->reset_mode, &capacity,
                                       &line_size, errp)) {
        return false;
    }
    profile->cpu_model = g_new(mips_def_t, 1);
    *profile->cpu_model = *cpu->env.cpu_model;
    profile->cpu_model->CP0_Config0 =
        (profile->cpu_model->CP0_Config0 & ~0x01ffffffu) |
        profile->reset_mode;
    profile->cpu_model->cfg.scache_size = capacity;
    profile->cpu_model->cfg.scache_line_size = line_size;
    cpu->env.cpu_model = profile->cpu_model;
    profile->valid = true;
    return true;
}

static const char *const r12000_property_names[R12000_PROFILE_FIELDS] = {
    "r12000-prid", "r12000-fpu-id",
};

static void mips_r12000_property_get(Object *obj, Visitor *v,
                                     const char *name, void *opaque,
                                     Error **errp)
{
    MIPSCPU *cpu = MIPS_CPU(obj);
    unsigned int field = (uintptr_t)opaque;
    uint32_t value = cpu->r10k_profile ? cpu->r10k_profile->values[field] : 0;

    visit_type_uint32(v, name, &value, errp);
}

static void mips_r12000_property_set(Object *obj, Visitor *v,
                                     const char *name, void *opaque,
                                     Error **errp)
{
    MIPSCPU *cpu = MIPS_CPU(obj);
    unsigned int field = (uintptr_t)opaque;
    uint32_t value;

    if (DEVICE(obj)->realized) {
        error_setg(errp, "%s cannot change after CPU realization", name);
        return;
    }
    if (!visit_type_uint32(v, name, &value, errp)) {
        return;
    }
    if (!cpu->r10k_profile) {
        error_setg(errp, "%s unavailable on this CPU model", name);
        return;
    }
    cpu->r10k_profile->values[field] = value;
    cpu->r10k_profile->set[field] = true;
}

/* DSD and SysClkDiv override the reset-mode word, which carries them. */
static void mips_r12000_input_set(Object *obj, Visitor *v, const char *name,
                                  void *opaque, Error **errp)
{
    R10KCPUProfile *profile = MIPS_CPU(obj)->r10k_profile;
    bool dsd = opaque;
    uint32_t value;

    if (DEVICE(obj)->realized) {
        error_setg(errp, "%s cannot change after CPU realization", name);
        return;
    }
    if (!visit_type_uint32(v, name, &value, errp)) {
        return;
    }
    if (value > (dsd ? 1 : 15)) {
        error_setg(errp, "%s must be in 0..%d", name, dsd ? 1 : 15);
        return;
    }
    if (dsd) {
        profile->dsd = value;
        profile->dsd_set = true;
    } else {
        profile->sysclk_div = value;
        profile->sysclk_div_set = true;
    }
}

static void mips_r12000_input_get(Object *obj, Visitor *v, const char *name,
                                  void *opaque, Error **errp)
{
    R10KCPUProfile *profile = MIPS_CPU(obj)->r10k_profile;
    uint32_t value = opaque ? profile->dsd : profile->sysclk_div;

    visit_type_uint32(v, name, &value, errp);
}

bool mips_r12000a_enabled(const MIPSCPU *cpu)
{
    return cpu->r10k_profile && cpu->r10k_profile->r12000a;
}

static char *mips_r12000_variant_get(Object *obj, Error **errp)
{
    return g_strdup(mips_r12000a_enabled(MIPS_CPU(obj)) ?
                    "vr12000a" : "r12000");
}

static void mips_r12000_variant_set(Object *obj, const char *value,
                                     Error **errp)
{
    MIPSCPU *cpu = MIPS_CPU(obj);

    if (DEVICE(obj)->realized || cpu->r10k_profile->valid) {
        error_setg(errp, "r12000-variant cannot change after CPU realization");
        return;
    }
    if (strcmp(value, "r12000") && strcmp(value, "vr12000a")) {
        error_setg(errp, "r12000-variant requires r12000 or vr12000a");
        return;
    }
    cpu->r10k_profile->r12000a = !strcmp(value, "vr12000a");
}

/*
 * The last-secondary-error syndrome is a property of the R12000A variant,
 * and of the R14000 and R16000 with no selector. Plain R12000 and R10000
 * parts have no such field.
 */
bool mips_r10k_has_syndrome(const MIPSCPU *cpu)
{
    const char *name;

    if (!cpu->r10k_profile) {
        return false;
    }
    name = MIPS_CPU_GET_CLASS(cpu)->cpu_def->name;
    return cpu->r10k_profile->r12000a || !strcmp(name, "R14000") ||
           !strcmp(name, "R16000");
}

#ifndef CONFIG_USER_ONLY
bool mips_r12000a_report_secondary_error(MIPSCPU *cpu,
                                        const R12000SecondaryReport *report,
                                        Error **errp)
{
    BQL_LOCK_GUARD();

    if (!DEVICE(cpu)->realized || !mips_r10k_has_syndrome(cpu)) {
        error_setg(errp, "secondary syndrome capture requires a realized "
                   "vr12000a, R14000 or R16000");
        return false;
    }
    if (!report || report->syndrome > 0x1ff ||
        (unsigned)report->path > R12000_SECONDARY_OTHER ||
        (unsigned)report->error > R12000_SECONDARY_UNCORRECTABLE) {
        error_setg(errp, "invalid secondary-data report");
        return false;
    }
    if (!report->cache_op && report->error != R12000_SECONDARY_GOOD &&
        (report->path == R12000_SECONDARY_REFILL ||
         report->path == R12000_SECONDARY_WRITEBACK)) {
        /* BQL publishes the value and internal bookkeeping together. */
        cpu->r10k_profile->r12000a_syndrome = report->syndrome;
        cpu->r10k_profile->r12000a_captured = true;
    }
    return true;
}
#endif

/*
 * The R12000 reports the PRId and FPU identification its board supplies,
 * and its reset-mode word selects the secondary cache: SS its capacity,
 * 512 KiB to 16 MiB, and SB 16- or 32-word blocks.
 */
static bool mips_r12000_validate(MIPSCPU *cpu, Error **errp)
{
    R10KCPUProfile *profile = cpu->r10k_profile;
    uint32_t mode, ss, bytes, words, ec, sc, k0, dsd;
    /* Explicit A adds EC=12 (PClk/SysClk=7), not a secondary divisor. */
    uint32_t max_ec = profile->r12000a ? 12 : 11;

    for (unsigned int i = 0; i < R12000_PROFILE_FIELDS; i++) {
        if (!profile->set[i]) {
            error_setg(errp, "R12000 requires %s", r12000_property_names[i]);
            return false;
        }
    }
    if (!profile->reset_mode_set) {
        error_setg(errp, "R12000 requires reset-mode");
        return false;
    }
    if (profile->dsd_set) {
        profile->reset_mode = deposit32(profile->reset_mode, 24, 1,
                                        profile->dsd);
    }
    if (profile->sysclk_div_set) {
        profile->reset_mode = deposit32(profile->reset_mode, CP0C0_R10K_EC, 4,
                                        profile->sysclk_div);
    }
    mode = profile->reset_mode;
    ss = (mode >> CP0C0_R10K_SS) & 7;
    words = (mode >> CP0C0_R10K_SB) & 1 ? 32 : 16;
    bytes = ss <= 5 ? 512 * KiB << ss : 0;
    ec = (mode >> CP0C0_R10K_EC) & 15;
    sc = (mode >> CP0C0_R10K_SC) & 7;
    k0 = mode & 7;
    dsd = (mode >> 22) & 7;
    if ((profile->values[R12000_PRID] & 0xff00) != 0x0e00) {
        error_setg(errp, "r12000-prid requires implementation 0x0e");
    } else if (k0 < 2 || k0 == 6 || ec < 3 || ec > max_ec ||
               sc < 2 || sc == 6 || (dsd != 0 && dsd != 4)) {
        error_setg(errp, "reset-mode has a reserved encoding");
    } else if (((mode >> CP0C0_BE) & 1) != cpu->is_big_endian) {
        error_setg(errp, "reset-mode endianness differs from CPU");
    } else if (ss > 5) {
        /* SS codes 0 to 5 select 512 KiB to 16 MiB; 6 and 7 are reserved. */
        error_setg(errp, "reset-mode secondary cache size is reserved");
    } else if (words == 16 && bytes > 2 * MiB) {
        /* Tag and MRU state for 64-byte blocks migrates only to 2 MiB. */
        error_setg(errp, "reset-mode 16-word secondary-cache blocks support "
                   "at most 2 MiB of secondary cache");
    } else {
        profile->cpu_model = g_new(mips_def_t, 1);
        *profile->cpu_model = *cpu->env.cpu_model;
        profile->cpu_model->CP0_PRid =
            profile->values[R12000_PRID];
        profile->cpu_model->CP1_fcr0 =
            profile->values[R12000_FPU_ID];
        profile->cpu_model->CP0_Config0 |= mode;
        profile->cpu_model->cfg.scache_size = bytes;
        profile->cpu_model->cfg.scache_line_size = words * 4;
        cpu->env.cpu_model = profile->cpu_model;
        profile->valid = true;
        return true;
    }
    return false;
}

/*
 * The R16000's FPU identification is fixed by its model; its PRId
 * revision is the part's (r16000-prid). Its reset-mode word selects
 * 128-byte lines and a 4, 8 or 16 MiB secondary cache.
 */
static bool mips_r16000_validate(MIPSCPU *cpu, Error **errp)
{
    R10KCPUProfile *profile = cpu->r10k_profile;
    uint32_t mode, ss;

    if (!profile->reset_mode_set) {
        error_setg(errp, "R16000 requires reset-mode");
        return false;
    }
    mode = profile->reset_mode;
    ss = (mode >> CP0C0_R10K_SS) & 7;
    if (ss < 3 || ss > 5) {
        error_setg(errp, "reset-mode must select a 4, 8 or 16 MiB "
                   "secondary cache");
    } else if (!((mode >> CP0C0_R10K_SB) & 1)) {
        error_setg(errp,
                   "reset-mode requires Config0 SB=1 for 128-byte lines");
    } else if (((mode >> CP0C0_BE) & 1) != cpu->is_big_endian) {
        error_setg(errp, "reset-mode endianness differs from CPU");
    } else {
        profile->cpu_model = g_new(mips_def_t, 1);
        *profile->cpu_model = *cpu->env.cpu_model;
        profile->cpu_model->CP0_Config0 |= mode;
        profile->cpu_model->cfg.scache_size = 512 * KiB << ss;
        profile->cpu_model->cfg.scache_line_size = 128;
        cpu->env.cpu_model = profile->cpu_model;
        profile->valid = true;
        return true;
    }
    return false;
}

void mips_r10k_cpu_class_init(ObjectClass *oc, const void *data)
{
    const struct mips_def_t *def = data;

    if (!(def->insn_flags & INSN_R10K)) {
        return;
    }
    if (mips_r10k_prid_property(def->name)) {
        object_class_property_add(oc, mips_r10k_prid_property(def->name),
                                  "uint32", NULL, mips_r10k_prid_get,
                                  mips_r10k_prid_set, NULL,
                                  (void *)(uintptr_t)
                                  ((def->CP0_PRid >> 8) & 0xff));
    }
    /*
     * Every part takes its board's mode bits; the R10000 and R14000 check
     * the cache geometry they select when set, the others at realize.
     */
    object_class_property_add(oc, "reset-mode", "uint32", NULL,
                              mips_r10k_reset_mode_get,
                              mips_r10k_reset_mode_set, NULL,
                              (!strcmp(def->name, "R10000") ||
                               !strcmp(def->name, "R14000")) ?
                              (void *)1 : NULL);
    object_class_property_set_description(oc, "reset-mode",
        "Board processor mode bits, Config0 bits 24:0 from reset");
    if (!strcmp(def->name, "R12000")) {
        object_class_property_add_str(oc, "r12000-variant",
                                       mips_r12000_variant_get,
                                       mips_r12000_variant_set);
        object_class_property_set_description(oc, "r12000-variant",
            "Common R12000 or bounded NEC VR12000A interface; no ECC detector");
        for (uintptr_t i = 0; i < R12000_PROFILE_FIELDS; i++) {
            object_class_property_add(oc, r12000_property_names[i], "uint32",
                                      NULL,
                                      mips_r12000_property_get,
                                      mips_r12000_property_set,
                                      NULL, (void *)i);
        }
        object_class_property_add(oc, "x-r12000-dsd", "uint32", NULL,
                                  mips_r12000_input_get,
                                  mips_r12000_input_set, NULL, (void *)1);
        object_class_property_set_description(oc, "x-r12000-dsd",
            "Config DSD, bit 24, replacing the reset-mode word's");
        object_class_property_add(oc, "x-r12000-sysclk-div", "uint32", NULL,
                                  mips_r12000_input_get,
                                  mips_r12000_input_set, NULL, NULL);
        object_class_property_set_description(oc, "x-r12000-sysclk-div",
            "Config SysClkDiv, bits 12:9, replacing the reset-mode word's");
    }
}

void mips_r10k_cpu_init(MIPSCPU *cpu)
{
    MIPSCPUClass *mcc = MIPS_CPU_GET_CLASS(cpu);

    if (!(mcc->cpu_def->insn_flags & INSN_R10K)) {
        return;
    }
    cpu->r10k_profile = g_new0(R10KCPUProfile, 1);
    if (mips_r10k_prid_property(mcc->cpu_def->name)) {
        cpu->r10k_profile->prid = mcc->cpu_def->CP0_PRid;
    }
}

bool mips_r10k_cpu_validate(MIPSCPU *cpu, Error **errp)
{
    const char *name = MIPS_CPU_GET_CLASS(cpu)->cpu_def->name;

    if (!strcmp(name, "R12000")) {
        return mips_r12000_validate(cpu, errp);
    }
    if (!strcmp(name, "R16000")) {
        return mips_r16000_validate(cpu, errp);
    }
    return mips_r10k_reset_mode_validate(cpu, errp);
}

/*
 * The secondary cache's derived geometry for capacity r10k->scache_size and
 * a line of @line_size bytes (0 for the R10000's 128). The bounds are the
 * diagnostic arrays' largest supported shape; a geometry outside them
 * makes every secondary-cache operation inert.
 */
static void r10k_scache_geometry_init(R10KState *r10k, uint32_t line_size)
{
    uint32_t size = r10k->scache_size;

    if (!line_size) {
        line_size = R10K_SCACHE_LINE_SIZE;
    }
    r10k->scache_line_size = line_size;
    r10k->scache_sets = size / line_size / R10K_SCACHE_WAYS;
    r10k->scache_quad_sets = size / 16 / R10K_SCACHE_WAYS;
    r10k->scache_geometry_valid =
        size && (line_size == 64 || line_size == R10K_SCACHE_LINE_SIZE) &&
        size / line_size <= R10K_SCACHE_MAX_TAGS &&
        r10k->scache_sets <= R10K_SCACHE_MAX_SETS &&
        size / 8 <= R10K_SCACHE_MAX_DWORDS &&
        size / 16 <= R10K_SCACHE_MAX_QUADWORDS;
}

void mips_r10k_cpu_realize(MIPSCPU *cpu)
{
    if (cpu->env.cpu_model->insn_flags & INSN_R10K) {
        uint32_t capacity;
        uint32_t alloc_size;
        R10KState *r10k;

        cpu->env.r10k = g_new0(R10KState, 1);
        r10k = cpu->env.r10k;

        capacity = r10k_scache_capacity(cpu->env.cpu_model->cfg.scache_size,
            extract32(cpu->env.cpu_model->CP0_Config0, CP0C0_R10K_SS, 3));
        if (capacity == 0) {
            capacity = R10K_SCACHE_SIZE;
        }
        alloc_size = MAX(capacity, R10K_SCACHE_SIZE);
        r10k->scache_size = capacity;
        r10k_scache_geometry_init(r10k,
                                  cpu->env.cpu_model->cfg.scache_line_size);
        r10k->scache_taglo = g_new0(uint32_t, alloc_size / 64);
        r10k->scache_taghi = g_new0(uint8_t, alloc_size / 64);
        r10k->scache_mru = g_new0(uint8_t, alloc_size / 128);
        r10k->scache_data = g_new0(uint64_t, alloc_size / 8);
        r10k->scache_ecc = g_new0(uint16_t, alloc_size / 16);
    }
}

/*
 * Zero only chunks that are not already zero, so fresh calloc'd arrays stay
 * unfaulted.
 */
static void r10k_clear(void *buf, size_t len)
{
    for (size_t off = 0; off < len; off += 4096) {
        size_t n = MIN(4096, len - off);

        if (!buffer_is_zero(buf + off, n)) {
            memset(buf + off, 0, n);
        }
    }
}

/* A cold reset reloads the board's mode word; only bit 15 is applied. */
static void mips_r10k_latch_mode_word(MIPSCPU *cpu)
{
    R10KState *r10k = cpu->env.r10k;
    const uint32_t geometry = (7u << CP0C0_R10K_SS) | (1u << CP0C0_R10K_SB);
    uint32_t word, differs;

    if (!r10k->mode_word(r10k->mode_word_opaque, &word)) {
        cpu->is_big_endian = r10k->mode_word_default_big;
        return;
    }
    cpu->is_big_endian = extract32(word, CP0C0_BE, 1);
    differs = geometry & (word ^ cpu->env.cpu_model->CP0_Config0);
    if (differs && !r10k->mode_word_logged) {
        r10k->mode_word_logged = true;
        qemu_log_mask(LOG_UNIMP, "r10k: mode word 0x%08x names another "
                      "secondary cache than the CPU's; kept as built\n",
                      word);
    }
}

void mips_r10k_cpu_reset(MIPSCPU *cpu)
{
    CPUMIPSState *env = &cpu->env;

    /* Cold initialization clears diagnostics while preserving board links. */
    if (env->r10k) {
        R10KState *r10k = env->r10k;

        memset(r10k, 0, offsetof(R10KState, bus_request));
        if (r10k->scache_size) {
            uint32_t alloc_size = MAX(r10k->scache_size, R10K_SCACHE_SIZE);

            r10k_clear(r10k->scache_taglo,
                       (alloc_size / 64) * sizeof(uint32_t));
            r10k_clear(r10k->scache_taghi,
                       (alloc_size / 64) * sizeof(uint8_t));
            r10k_clear(r10k->scache_mru, (alloc_size / 128) * sizeof(uint8_t));
            r10k_clear(r10k->scache_data, alloc_size);
            r10k_clear(r10k->scache_ecc, (alloc_size / 16) * sizeof(uint16_t));
#if defined(CONFIG_TCG) && !defined(CONFIG_USER_ONLY)
            /* No line survives a reset, so no page stays staged. */
            r10k_staged_rebuild(env);
#endif
        }
        r10k->CP0_TagLo_rw_bitmask = env->cpu_model->CP0_TagLo_rw_bitmask;
        r10k->CP0_ECC_rw_bitmask = env->cpu_model->CP0_ECC_rw_bitmask;
        r10k->CP0_Config0_preserve_bitmask =
            env->cpu_model->CP0_Config0_preserve_bitmask;
        r10k->CP0_PageMask_rw_bitmask = env->cpu_model->CP0_PageMask_rw_bitmask;
        r10k->CP0_Framemask_rw_bitmask =
            env->cpu_model->CP0_Framemask_rw_bitmask;
        r10k->CP0_EntryLo_extra_rw_bitmask =
            env->cpu_model->CP0_EntryLo_extra_rw_bitmask;
        r10k->xkseg_limit = env->cpu_model->xkseg_limit;
        if (r10k->mode_word) {
            mips_r10k_latch_mode_word(cpu);
        }
    }

    if (mips_r10k_prid_property(env->cpu_model->name)) {
        env->CP0_PRid = cpu->r10k_profile->prid;
    }
}

#ifndef CONFIG_USER_ONLY
/*
 * A machine links a bus-request handler to all of its R10000-family
 * processors or to none. Translated blocks are shared between a cluster's
 * processors, and whether a prefetch emits a call is decided at
 * translation, not carried in the block flags; a board linking some
 * processors and not others would have a block translated on an unlinked
 * one drop the linked ones' requests.
 */
static void r10k_bus_handler_check(Notifier *notifier, void *data)
{
    CPUState *cs;

    CPU_FOREACH(cs) {
        MIPSCPU *cpu = MIPS_CPU(cs);

        if (cpu->env.r10k && !cpu->env.r10k->bus_request) {
            error_report("CPU %d has no R10000 bus-request handler while "
                         "another processor of this machine has one",
                         cs->cpu_index);
            abort();
        }
    }
}

static Notifier r10k_bus_handler_notifier = {
    .notify = r10k_bus_handler_check,
};
static bool r10k_bus_handler_check_queued;
#endif

/*
 * Translation reads whether a handler exists to decide if a prefetch needs
 * a call at all, so the board links it before the processor first runs,
 * never changes it after, and links every processor or none: see
 * r10k_bus_handler_check(), which runs once the machine is built.
 */
void r10k_cpu_set_bus_handler(MIPSCPU *cpu,
                              R10KBusSystemRequestFn handler,
                              void *opaque)
{
    if (cpu->env.r10k) {
        cpu->env.r10k->bus_request = handler;
        cpu->env.r10k->bus_request_opaque = opaque;
    }
#ifndef CONFIG_USER_ONLY
    if (handler && !r10k_bus_handler_check_queued) {
        r10k_bus_handler_check_queued = true;
        qemu_add_machine_init_done_notifier(&r10k_bus_handler_notifier);
    }
#endif
}

void r10k_cpu_set_mode_word_source(MIPSCPU *cpu, R10KModeWordFn source,
                                   void *opaque)
{
    if (cpu->env.r10k) {
        cpu->env.r10k->mode_word = source;
        cpu->env.r10k->mode_word_opaque = opaque;
        cpu->env.r10k->mode_word_default_big = cpu->is_big_endian;
    }
}

void r10k_cpu_set_requester_id(MIPSCPU *cpu, uint16_t requester_id)
{
    if (cpu->env.r10k) {
        cpu->env.r10k->requester_id = requester_id;
    }
}

void mips_r10k_cpu_unrealize(MIPSCPU *cpu)
{
    if (cpu->env.r10k) {
        g_free(cpu->env.r10k->scache_taglo);
        g_free(cpu->env.r10k->scache_taghi);
        g_free(cpu->env.r10k->scache_mru);
        g_free(cpu->env.r10k->scache_data);
        g_free(cpu->env.r10k->scache_ecc);
        g_clear_pointer(&cpu->env.r10k, g_free);
    }
    cpu->env.cpu_model = MIPS_CPU_GET_CLASS(cpu)->cpu_def;
    if (cpu->r10k_profile) {
        g_clear_pointer(&cpu->r10k_profile->cpu_model, g_free);
        cpu->r10k_profile->valid = false;
    }
}

void mips_r10k_cpu_finalize(MIPSCPU *cpu)
{
    mips_r10k_cpu_unrealize(cpu);
    g_clear_pointer(&cpu->r10k_profile, g_free);
}

#ifndef CONFIG_USER_ONLY
/*
 * tlb_active_mask holds one bit per TLB entry that can match, so the
 * R10000 conflict scan in r10k_invalidate_conflicts() visits only those.
 * Entries from 64 up are not tracked.
 */
void r10k_tlb_note_active(CPUMIPSState *env, int idx, bool active)
{
    if (idx < 64) {
        if (active) {
            env->tlb_active_mask |= 1ULL << idx;
        } else {
            env->tlb_active_mask &= ~(1ULL << idx);
        }
    }
}

/* Rebuild the map from the entries, which survive reset and migration. */
void r10k_tlb_rebuild_active_mask(CPUMIPSState *env)
{
    env->tlb_active_mask = 0;
    if (!env->tlb) {
        return;
    }
    for (int i = 0; i < env->tlb->nb_tlb && i < 64; i++) {
        if (!env->tlb->mmu.r4k.tlb[i].EHINV) {
            env->tlb_active_mask |= 1ULL << i;
        }
    }
}
#endif
