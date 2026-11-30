#include "qemu/osdep.h"
#include "qemu/target-info.h"
#include "cpu.h"
#include "internal.h"
#include "r5000.h"
#include "rm7000a.h"
#include "migration/cpu.h"
#include "migration/qemu-file-types.h"
#include "fpu_helper.h"
#include "qemu/timer.h"
#include "hw/core/clock.h"

static int cpu_pre_save(void *opaque)
{
    MIPSCPU *cpu = opaque;

    if (cpu->env.timer_adjacent_pending) {
        uint64_t now_ticks = clock_ns_to_ticks(cpu->count_clock,
            qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));

        cpu->env.timer_adjacent_migration_age_ticks =
            now_ticks - cpu->env.timer_adjacent_start_ticks;
    }

    mips_r10k_profile_pre_save(cpu);
    if (cpu->env.cfg.performance_counter_pairs == 4) {
        /* Serialize R14000 guest-visible values, not running clock biases. */
        cpu_mips_r10k_perf_freeze(&cpu->env);
    }
    return 0;
}

static void cpu_post_save(void *opaque)
{
    MIPSCPU *cpu = opaque;

    if (cpu->env.cfg.performance_counter_pairs == 4) {
        /* Saving must not change a source VM that continues to run. */
        cpu_mips_r10k_perf_thaw(&cpu->env);
    }
}

static int cpu_pre_load(void *opaque)
{
    MIPSCPU *cpu = opaque;

    cpu->r5000_modes_loaded = false;
    cpu->rm7000a_modes_loaded = false;
    cpu->env.timer_adjacent_pending = false;
    /*
     * The Count-sample window is deliberately not migrated: the virtual
     * clock is frozen while the machine is stopped, so dropping an open
     * window costs at most one tick, and only if a host stall after the
     * resume crosses its target (docs/system/mips/sgi/hardware/r10000.rst).
     */
    cpu->env.timer_window_pending = false;
    mips_r10k_profile_pre_load(opaque);
    return 0;
}

static int cpu_post_load(void *opaque, int version_id)
{
    MIPSCPU *cpu = opaque;
    CPUMIPSState *env = &cpu->env;

    if (mips_r5000_cpu_post_load(cpu)) {
        return -EINVAL;
    }
    if (mips_rm7000a_cpu_post_load(cpu)) {
        return -EINVAL;
    }
    if (mips_r10k_profile_post_load(cpu)) {
        return -EINVAL;
    }
    if (env->timer_adjacent_pending) {
        uint64_t now_ticks = clock_ns_to_ticks(cpu->count_clock,
            qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));

        env->timer_adjacent_start_ticks =
            now_ticks - env->timer_adjacent_migration_age_ticks;
    }

    restore_fp_status(env);
    restore_msa_fp_status(env);
    compute_hflags(env);
    restore_pamask(env);
    cpu_mips_reassert_interrupt(env);
    if (env->r10k) {
        if (env->r10k->CP0_R10K_DelayedWatch) {
            /*
             * A postponed Watch exception crossed with us; keep the exec loop
             * revisiting its deliverability as it did on the source.
             */
            cpu_interrupt(env_cpu(env), CPU_INTERRUPT_DWATCH);
        }
    }
    cpu_mips_r10k_perf_post_load(env);
    mips_tlb_flush_caches(env);
    r10k_tlb_rebuild_active_mask(env);
#ifdef CONFIG_TCG
    /* The loaded arrays decide which pages hold staged lines. */
    r10k_staged_rebuild(env);
#endif

    return 0;
}

/* FPU state */

static int get_fpr(QEMUFile *f, void *pv, size_t size,
                   const VMStateField *field)
{
    int i;
    fpr_t *v = pv;
    /* Restore entire MSA vector register */
    for (i = 0; i < MSA_WRLEN / 64; i++) {
        qemu_get_sbe64s(f, &v->wr.d[i]);
    }
    return 0;
}

static int put_fpr(QEMUFile *f, void *pv, size_t size,
                   const VMStateField *field, JSONWriter *vmdesc)
{
    int i;
    fpr_t *v = pv;
    /* Save entire MSA vector register */
    for (i = 0; i < MSA_WRLEN / 64; i++) {
        qemu_put_sbe64s(f, &v->wr.d[i]);
    }

    return 0;
}

static const VMStateInfo vmstate_info_fpr = {
    .name = "fpr",
    .get  = get_fpr,
    .put  = put_fpr,
};

#define VMSTATE_FPR_ARRAY_V(_f, _s, _n, _v)                     \
    VMSTATE_ARRAY(_f, _s, _n, _v, vmstate_info_fpr, fpr_t)

#define VMSTATE_FPR_ARRAY(_f, _s, _n)                           \
    VMSTATE_FPR_ARRAY_V(_f, _s, _n, 0)

static const VMStateField vmstate_fpu_fields[] = {
    VMSTATE_FPR_ARRAY(fpr, CPUMIPSFPUContext, 32),
    VMSTATE_UINT32(fcr0, CPUMIPSFPUContext),
    VMSTATE_UINT32(fcr31, CPUMIPSFPUContext),
    VMSTATE_END_OF_LIST()
};

static const VMStateDescription vmstate_fpu = {
    .name = "cpu/fpu",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = vmstate_fpu_fields
};

static const VMStateDescription vmstate_inactive_fpu = {
    .name = "cpu/inactive_fpu",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = vmstate_fpu_fields
};

/* TC state */

static const VMStateField vmstate_tc_fields[] = {
    VMSTATE_UINTTL_ARRAY(gpr, TCState, 32),
#if defined(TARGET_MIPS64)
    VMSTATE_UINT64_ARRAY(gpr_hi, TCState, 32),
#endif /* TARGET_MIPS64 */
    VMSTATE_UINTTL(PC, TCState),
    VMSTATE_UINTTL_ARRAY(HI, TCState, MIPS_DSP_ACC),
    VMSTATE_UINTTL_ARRAY(LO, TCState, MIPS_DSP_ACC),
    VMSTATE_UINTTL_ARRAY(ACX, TCState, MIPS_DSP_ACC),
    VMSTATE_UINTTL(DSPControl, TCState),
    VMSTATE_INT32(CP0_TCStatus, TCState),
    VMSTATE_INT32(CP0_TCBind, TCState),
    VMSTATE_UINTTL(CP0_TCHalt, TCState),
    VMSTATE_UINTTL(CP0_TCContext, TCState),
    VMSTATE_UINTTL(CP0_TCSchedule, TCState),
    VMSTATE_UINTTL(CP0_TCScheFBack, TCState),
    VMSTATE_INT32(CP0_Debug_tcstatus, TCState),
    VMSTATE_UINTTL(CP0_UserLocal, TCState),
    VMSTATE_INT32(msacsr, TCState),
    VMSTATE_UINTTL_ARRAY(mxu_gpr, TCState, NUMBER_OF_MXU_REGISTERS - 1),
    VMSTATE_UINTTL(mxu_cr, TCState),
    VMSTATE_END_OF_LIST()
};

static const VMStateDescription vmstate_tc = {
    .name = "cpu/tc",
    .version_id = 2,
    .minimum_version_id = 2,
    .fields = vmstate_tc_fields
};

static const VMStateDescription vmstate_inactive_tc = {
    .name = "cpu/inactive_tc",
    .version_id = 2,
    .minimum_version_id = 2,
    .fields = vmstate_tc_fields
};

static const VMStateDescription vmstate_octeon_multiplier_tc = {
    .name = "cpu/tc/octeon_multiplier",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64_ARRAY(octeon.MPL, TCState, OCTEON_MULTIPLIER_REGS),
        VMSTATE_UINT64_ARRAY(octeon.P, TCState, OCTEON_MULTIPLIER_REGS),
        VMSTATE_END_OF_LIST()
    }
};

typedef struct OcteonLLMTreePutData {
    QEMUFile *f;
} OcteonLLMTreePutData;

static gboolean put_octeon_llm_tree_entry(gpointer key, gpointer value,
                                          gpointer user_data)
{
    OcteonLLMTreePutData *data = user_data;

    qemu_put_be64(data->f, *(uint64_t *)key);
    qemu_put_be64(data->f, *(uint64_t *)value);
    return false;
}

static int put_octeon_llm_tree(QEMUFile *f, void *pv, size_t size,
                               const VMStateField *field, JSONWriter *vmdesc)
{
    QTree *tree = *(QTree **)pv;
    OcteonLLMTreePutData data = { .f = f };
    uint32_t nnodes = tree ? q_tree_nnodes(tree) : 0;

    qemu_put_be32(f, nnodes);
    if (tree) {
        q_tree_foreach(tree, put_octeon_llm_tree_entry, &data);
    }

    return 0;
}

static int get_octeon_llm_tree(QEMUFile *f, void *pv, size_t size,
                               const VMStateField *field)
{
    QTree **treep = pv;
    uint32_t nnodes = qemu_get_be32(f);

    if (*treep) {
        q_tree_destroy(*treep);
    }
    *treep = mips_octeon_llm_tree_new();

    for (uint32_t i = 0; i < nnodes; i++) {
        uint64_t addr = qemu_get_be64(f);
        uint64_t value = qemu_get_be64(f);

        mips_octeon_llm_store(treep, addr, value);
    }

    return 0;
}

static const VMStateInfo vmstate_info_octeon_llm_tree = {
    .name = "octeon_llm_tree",
    .get = get_octeon_llm_tree,
    .put = put_octeon_llm_tree,
};

#define VMSTATE_OCTEON_LLM_TREE(_f, _s) {                         \
    .name = stringify(_f),                                        \
    .version_id = 1,                                              \
    .info = &vmstate_info_octeon_llm_tree,                        \
    .offset = vmstate_offset_pointer(_s, _f, QTree),              \
}

/* MVP state */

static const VMStateDescription vmstate_mvp = {
    .name = "cpu/mvp",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_INT32(CP0_MVPControl, CPUMIPSMVPContext),
        VMSTATE_INT32(CP0_MVPConf0, CPUMIPSMVPContext),
        VMSTATE_INT32(CP0_MVPConf1, CPUMIPSMVPContext),
        VMSTATE_END_OF_LIST()
    }
};

/* TLB state */

static int get_tlb(QEMUFile *f, void *pv, size_t size,
                   const VMStateField *field)
{
    r4k_tlb_t *v = pv;
    uint32_t flags;

    if (target_long_bits() == 64) {
        v->VPN = qemu_get_be64(f);
    } else {
        v->VPN = qemu_get_be32(f);
    }
    qemu_get_be32s(f, &v->PageMask);
    qemu_get_be16s(f, &v->ASID);
    qemu_get_be32s(f, &v->MMID);
    qemu_get_be32s(f, &flags);
    v->G = (flags >> 10) & 1;
    /*
     * Three bits each, not two: a cache algorithm runs to seven, and reading
     * only two of its bits turned an uncached accelerated entry into a
     * cacheable one on the way back in.
     */
    v->C0 = (flags >> 7) & 7;
    v->C1 = (flags >> 4) & 7;
    v->UC0 = (flags >> 16) & 3;
    v->UC1 = (flags >> 18) & 3;
    v->V0 = (flags >> 3) & 1;
    v->V1 = (flags >> 2) & 1;
    v->D0 = (flags >> 1) & 1;
    v->D1 = (flags >> 0) & 1;
    v->EHINV = (flags >> 15) & 1;
    v->RI1 = (flags >> 14) & 1;
    v->RI0 = (flags >> 13) & 1;
    v->XI1 = (flags >> 12) & 1;
    v->XI0 = (flags >> 11) & 1;
    qemu_get_be64s(f, &v->PFN[0]);
    qemu_get_be64s(f, &v->PFN[1]);

    return 0;
}

static int put_tlb(QEMUFile *f, void *pv, size_t size,
                   const VMStateField *field, JSONWriter *vmdesc)
{
    r4k_tlb_t *v = pv;

    uint16_t asid = v->ASID;
    uint32_t mmid = v->MMID;
    /*
     * The sixteen bits this used to be were completely full, so the uncached
     * attribute goes above them rather than squeezing in. Everything below bit
     * 16 keeps the position it always had.
     */
    uint32_t flags = ((v->UC1 << 18) |
                      (v->UC0 << 16) |
                      (v->EHINV << 15) |
                      (v->RI1 << 14) |
                      (v->RI0 << 13) |
                      (v->XI1 << 12) |
                      (v->XI0 << 11) |
                      (v->G << 10) |
                      (v->C0 << 7) |
                      (v->C1 << 4) |
                      (v->V0 << 3) |
                      (v->V1 << 2) |
                      (v->D0 << 1) |
                      (v->D1 << 0));

    if (target_long_bits() == 64) {
        qemu_put_be64(f, v->VPN);
    } else {
        qemu_put_be32(f, v->VPN);
    }
    qemu_put_be32s(f, &v->PageMask);
    qemu_put_be16s(f, &asid);
    qemu_put_be32s(f, &mmid);
    qemu_put_be32s(f, &flags);
    qemu_put_be64s(f, &v->PFN[0]);
    qemu_put_be64s(f, &v->PFN[1]);

    return 0;
}

static const VMStateInfo vmstate_info_tlb = {
    .name = "tlb_entry",
    .get  = get_tlb,
    .put  = put_tlb,
};

#define VMSTATE_TLB_ARRAY_V(_f, _s, _n, _v)                     \
    VMSTATE_ARRAY(_f, _s, _n, _v, vmstate_info_tlb, r4k_tlb_t)

#define VMSTATE_TLB_ARRAY(_f, _s, _n)                           \
    VMSTATE_TLB_ARRAY_V(_f, _s, _n, 0)

static const VMStateDescription vmstate_tlb = {
    .name = "cpu/tlb",
    /*
     * Version 4 widened the flags word to carry the uncached attribute. A
     * version 3 stream is refused rather than read, because the attribute would
     * come back zero, and zero is not memory: it names the Hub, so a restored
     * guest would find every mapped uncached page pointing at the wrong space
     * without any indication that it had happened.
     */
    .version_id = 4,
    .minimum_version_id = 4,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(nb_tlb, CPUMIPSTLBContext),
        VMSTATE_UINT32(tlb_in_use, CPUMIPSTLBContext),
        VMSTATE_TLB_ARRAY(mmu.r4k.tlb, CPUMIPSTLBContext, MIPS_TLB_MAX),
        VMSTATE_END_OF_LIST()
    }
};

/* MIPS CPU state */

static bool mips_timer_needed(void *opaque)
{
    MIPSCPU *cpu = opaque;
    return cpu->env.timer != NULL;
}

static bool mips_r5000_modes_needed(void *opaque)
{
    MIPSCPU *cpu = opaque;

    return mips_r5000_has_modes(cpu->env.cpu_model);
}

static int mips_r5000_modes_pre_load(void *opaque)
{
    return mips_r5000_modes_needed(opaque) ? 0 : -EINVAL;
}

static int mips_r5000_modes_post_load(void *opaque, int version_id)
{
    MIPS_CPU(opaque)->r5000_modes_loaded = true;
    return 0;
}

static const VMStateDescription mips_vmstate_r5000_modes = {
    .name = "cpu/r5000-modes",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = mips_r5000_modes_needed,
    .pre_load = mips_r5000_modes_pre_load,
    .post_load = mips_r5000_modes_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_EQUAL(r5000_ec, MIPSCPU),
        VMSTATE_UINT32_EQUAL(r5000_ep, MIPSCPU),
        VMSTATE_END_OF_LIST()
    },
};

static bool mips_rm7000a_modes_needed(void *opaque)
{
    MIPSCPU *cpu = opaque;

    return !strcmp(cpu->env.cpu_model->name, "RM7000A");
}

static int mips_rm7000a_modes_pre_load(void *opaque)
{
    return mips_rm7000a_modes_needed(opaque) ? 0 : -EINVAL;
}

static int mips_rm7000a_modes_post_load(void *opaque, int version_id)
{
    MIPS_CPU(opaque)->rm7000a_modes_loaded = true;
    return 0;
}

static const VMStateDescription mips_vmstate_rm7000a_modes = {
    .name = "cpu/rm7000a-modes",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = mips_rm7000a_modes_needed,
    .pre_load = mips_rm7000a_modes_pre_load,
    .post_load = mips_rm7000a_modes_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_EQUAL(rm7000a_ep, MIPSCPU),
        VMSTATE_UINT32_EQUAL(rm7000a_se, MIPSCPU),
        VMSTATE_UINT32_EQUAL(rm7000a_te, MIPSCPU),
        VMSTATE_UINT32_EQUAL(rm7000a_si, MIPSCPU),
        VMSTATE_UINT64_ARRAY(env.rm7000a.watch, MIPSCPU, 2),
        VMSTATE_UINT32(env.rm7000a.watch_mask, MIPSCPU),
        VMSTATE_UINT32(env.rm7000a.perf_ctrl, MIPSCPU),
        VMSTATE_UINT32(env.rm7000a.perf_count, MIPSCPU),
        VMSTATE_UINT32_ARRAY(env.rm7000a.control, MIPSCPU, 5),
        VMSTATE_END_OF_LIST()
    },
};

static bool mips_r4000_sc_needed(void *opaque)
{
    return MIPS_CPU(opaque)->env.r4k_sc != NULL;
}

static const VMStateDescription vmstate_r4000_sc_tags = {
    .name = "mips/r4000-sc-tags",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(tag, R4000SCState, R4000_SC_LINES),
        VMSTATE_END_OF_LIST()
    }
};

static int mips_r4000_sc_pre_load(void *opaque)
{
    /* A destination without r4000-sc has nowhere to load the tags. */
    return MIPS_CPU(opaque)->env.r4k_sc ? 0 : -EINVAL;
}

static const VMStateDescription mips_vmstate_r4000_sc = {
    .name = "cpu/r4000-sc",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = mips_r4000_sc_needed,
    .pre_load = mips_r4000_sc_pre_load,
    .fields = (const VMStateField[]) {
        VMSTATE_STRUCT_POINTER(env.r4k_sc, MIPSCPU, vmstate_r4000_sc_tags,
                               R4000SCState),
        VMSTATE_END_OF_LIST()
    }
};

static bool mips_nmi_needed(void *opaque)
{
    MIPSCPU *cpu = opaque;

    return cpu->nmi_level;
}

static bool mips_r3k_needed(void *opaque)
{
    return MIPS_CPU(opaque)->env.r3k != NULL;
}

static const VMStateDescription vmstate_r3k_state = {
    .name = "cpu/r3k-state",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64(random_origin_ns, R3KState),
        VMSTATE_UINT8_ARRAY(icache, R3KState, R3K_CACHE_BYTES),
        VMSTATE_UINT8_ARRAY(dcache, R3KState, R3K_CACHE_BYTES),
        VMSTATE_UINT8_ARRAY(ivalid, R3KState, R3K_CACHE_BYTES / 4),
        VMSTATE_UINT8_ARRAY(dvalid, R3KState, R3K_CACHE_BYTES / 4),
        VMSTATE_END_OF_LIST()
    }
};

/* A subsection of its own so older streams load; not named "cpu/r3k...". */
static const VMStateDescription vmstate_r3k_dtag_state = {
    .name = "cpu/r3k-dtag-state",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(dtag, R3KState, R3K_CACHE_BYTES / 4),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription mips_vmstate_r3k_dtag = {
    .name = "cpu/dtag-r3k",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = mips_r3k_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_STRUCT_POINTER(env.r3k, MIPSCPU, vmstate_r3k_dtag_state,
                               R3KState),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription mips_vmstate_r3k = {
    .name = "cpu/r3k",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = mips_r3k_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_STRUCT_POINTER(env.r3k, MIPSCPU, vmstate_r3k_state, R3KState),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription mips_vmstate_nmi = {
    .name = "cpu/nmi",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = mips_nmi_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_BOOL(nmi_level, MIPSCPU),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription mips_vmstate_timer = {
    .name = "cpu/timer",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = mips_timer_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_TIMER_PTR(env.timer, MIPSCPU),
        VMSTATE_END_OF_LIST()
    }
};

static bool mips_timer_adjacent_needed(void *opaque)
{
    MIPSCPU *cpu = opaque;

    /* The next instruction may have executed without writing Compare. */
    return cpu->env.timer_adjacent_pending &&
           cpu->env.timer_adjacent_pc == cpu->env.active_tc.PC;
}

static int mips_timer_adjacent_post_load(void *opaque, int version_id)
{
    MIPSCPU *cpu = opaque;

    cpu->env.timer_adjacent_pending = true;
    cpu->env.timer_adjacent_pc = cpu->env.active_tc.PC;
    return 0;
}

static const VMStateDescription mips_vmstate_timer_adjacent = {
    .name = "cpu/r10k-timer-adjacent",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = mips_timer_adjacent_needed,
    .post_load = mips_timer_adjacent_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(env.timer_adjacent_count, MIPSCPU),
        VMSTATE_UINT64(env.timer_adjacent_migration_age_ticks, MIPSCPU),
        VMSTATE_END_OF_LIST()
    }
};

static bool mips_r14k_performance_needed(void *opaque)
{
    MIPSCPU *cpu = opaque;

    return cpu->env.cfg.performance_counter_pairs == 4;
}

static const VMStateDescription mips_vmstate_r14k_performance = {
    .name = "cpu/r14k-performance",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = mips_r14k_performance_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_SUB_ARRAY(env.CP0_Performance, MIPSCPU, 4, 4, 0,
                          vmstate_info_int32, int32_t),
        VMSTATE_END_OF_LIST()
    }
};

/*
 * Where the counters share IP[7] with the timer, whether the timer is
 * holding the level up decides what a performance counter write may take
 * down on the far side, so a pending timer level travels. Other processors
 * reconstruct exactly the old behaviour from Cause alone, and a clear level
 * matches the field's default, so neither sends the section.
 */
static bool mips_timer_ip7_needed(void *opaque)
{
    MIPSCPU *cpu = opaque;

    return cpu->env.cfg.performance_counter_pairs && cpu->env.cp0_timer_ip7;
}

static const VMStateDescription mips_vmstate_timer_ip7 = {
    /*
     * Not "cpu/timer-ip7": the subsection loader nests by name prefix, so
     * a sibling extending "cpu/timer" is taken for a child of that section
     * and fails the whole load being looked up there.
     */
    .name = "cpu/r10k-timer-ip7",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = mips_timer_ip7_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(env.cp0_timer_ip7, MIPSCPU),
        VMSTATE_END_OF_LIST()
    }
};

static bool mips_octeon_needed(void *opaque)
{
    MIPSCPU *cpu = opaque;

    return cpu->env.insn_flags & INSN_OCTEON;
}

static const VMStateDescription mips_vmstate_octeon_multiplier = {
    .name = "cpu/octeon_multiplier",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = mips_octeon_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_STRUCT(env.active_tc, MIPSCPU, 1,
                       vmstate_octeon_multiplier_tc, TCState),
        VMSTATE_STRUCT_ARRAY(env.tcs, MIPSCPU, MIPS_SHADOW_SET_MAX, 1,
                             vmstate_octeon_multiplier_tc, TCState),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription mips_vmstate_octeon_crypto = {
    .name = "cpu/octeon_crypto",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = mips_octeon_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64_ARRAY(env.octeon_crypto.hsh_dat, MIPSCPU, 16),
        VMSTATE_UINT64_ARRAY(env.octeon_crypto.hsh_iv, MIPSCPU, 8),
        VMSTATE_UINT64(env.octeon_crypto.sha3_dat24, MIPSCPU),
        VMSTATE_UINT64_ARRAY(env.octeon_crypto.des3_key, MIPSCPU, 3),
        VMSTATE_UINT64(env.octeon_crypto.des3_iv, MIPSCPU),
        VMSTATE_UINT64(env.octeon_crypto.des3_result, MIPSCPU),
        VMSTATE_UINT64_ARRAY(env.octeon_crypto.aes_resinp, MIPSCPU, 2),
        VMSTATE_UINT64_ARRAY(env.octeon_crypto.aes_iv, MIPSCPU, 2),
        VMSTATE_UINT64_ARRAY(env.octeon_crypto.aes_key, MIPSCPU, 4),
        VMSTATE_UINT32(env.octeon_crypto.crc_poly, MIPSCPU),
        VMSTATE_UINT32(env.octeon_crypto.crc_iv, MIPSCPU),
        VMSTATE_UINT64_ARRAY(env.octeon_crypto.gfm_mul, MIPSCPU, 2),
        VMSTATE_UINT64_ARRAY(env.octeon_crypto.gfm_resinp, MIPSCPU, 2),
        VMSTATE_UINT16(env.octeon_crypto.gfm_poly, MIPSCPU),
        VMSTATE_UINT8(env.octeon_crypto.aes_keylen, MIPSCPU),
        VMSTATE_UINT8(env.octeon_crypto.crc_len, MIPSCPU),
        VMSTATE_UINT64(env.octeon_crypto.chord, MIPSCPU),
        VMSTATE_UINT64_ARRAY(env.octeon_crypto.llm_data, MIPSCPU, 2),
        VMSTATE_OCTEON_LLM_TREE(env.octeon_crypto.llm36, MIPSCPU),
        VMSTATE_OCTEON_LLM_TREE(env.octeon_crypto.llm64, MIPSCPU),
        VMSTATE_END_OF_LIST()
    }
};

const VMStateDescription vmstate_mips_cpu = {
    .name = "cpu",
    .version_id = 23,
    .minimum_version_id = 23,
    .pre_save = cpu_pre_save,
    .post_save = cpu_post_save,
    .pre_load = cpu_pre_load,
    .post_load = cpu_post_load,
    .fields = (const VMStateField[]) {
        /* Active TC */
        VMSTATE_STRUCT(env.active_tc, MIPSCPU, 1, vmstate_tc, TCState),

        /* Active FPU */
        VMSTATE_STRUCT(env.active_fpu, MIPSCPU, 1, vmstate_fpu,
                       CPUMIPSFPUContext),

        /* MVP */
        VMSTATE_STRUCT_POINTER(mvp, MIPSCPU, vmstate_mvp,
                               CPUMIPSMVPContext),

        /* TLB */
        VMSTATE_STRUCT_POINTER(env.tlb, MIPSCPU, vmstate_tlb,
                               CPUMIPSTLBContext),

        /* CPU metastate */
        VMSTATE_UINT32(env.current_tc, MIPSCPU),
        VMSTATE_UNUSED(sizeof(uint32_t)), /* was current_fpu */
        VMSTATE_INT32(env.error_code, MIPSCPU),
        VMSTATE_UINTTL(env.btarget, MIPSCPU),
        VMSTATE_UINTTL(env.bcond, MIPSCPU),

        /* Remaining CP0 registers */
        VMSTATE_INT32(env.CP0_Index, MIPSCPU),
        VMSTATE_INT32(env.CP0_VPControl, MIPSCPU),
        VMSTATE_INT32(env.CP0_Random, MIPSCPU),
        VMSTATE_INT32(env.CP0_VPEControl, MIPSCPU),
        VMSTATE_INT32(env.CP0_VPEConf0, MIPSCPU),
        VMSTATE_INT32(env.CP0_VPEConf1, MIPSCPU),
        VMSTATE_UINTTL(env.CP0_YQMask, MIPSCPU),
        VMSTATE_UINTTL(env.CP0_VPESchedule, MIPSCPU),
        VMSTATE_UINTTL(env.CP0_VPEScheFBack, MIPSCPU),
        VMSTATE_INT32(env.CP0_VPEOpt, MIPSCPU),
        VMSTATE_UINT64(env.CP0_EntryLo0, MIPSCPU),
        VMSTATE_UINT64(env.CP0_EntryLo1, MIPSCPU),
        VMSTATE_INT32(env.CP0_GlobalNumber, MIPSCPU),
        VMSTATE_UINTTL(env.CP0_Context, MIPSCPU),
        VMSTATE_INT32(env.CP0_MemoryMapID, MIPSCPU),
        VMSTATE_INT32(env.CP0_PageMask, MIPSCPU),
        VMSTATE_INT32(env.CP0_PageGrain, MIPSCPU),
        VMSTATE_UINTTL(env.CP0_SegCtl0, MIPSCPU),
        VMSTATE_UINTTL(env.CP0_SegCtl1, MIPSCPU),
        VMSTATE_UINTTL(env.CP0_SegCtl2, MIPSCPU),
        VMSTATE_UINTTL(env.CP0_PWBase, MIPSCPU),
        VMSTATE_UINTTL(env.CP0_PWField, MIPSCPU),
        VMSTATE_UINTTL(env.CP0_PWSize, MIPSCPU),
        VMSTATE_INT32(env.CP0_Wired, MIPSCPU),
        VMSTATE_INT32(env.CP0_PWCtl, MIPSCPU),
        VMSTATE_INT32(env.CP0_SRSConf0, MIPSCPU),
        VMSTATE_INT32(env.CP0_SRSConf1, MIPSCPU),
        VMSTATE_INT32(env.CP0_SRSConf2, MIPSCPU),
        VMSTATE_INT32(env.CP0_SRSConf3, MIPSCPU),
        VMSTATE_INT32(env.CP0_SRSConf4, MIPSCPU),
        VMSTATE_INT32(env.CP0_HWREna, MIPSCPU),
        VMSTATE_UINTTL(env.CP0_BadVAddr, MIPSCPU),
        VMSTATE_UINT32(env.CP0_BadInstr, MIPSCPU),
        VMSTATE_UINT32(env.CP0_BadInstrP, MIPSCPU),
        VMSTATE_UINT32(env.CP0_BadInstrX, MIPSCPU),
        VMSTATE_INT32(env.CP0_Count, MIPSCPU),
        VMSTATE_UNUSED(sizeof(uint32_t)), /* was CP0_SAARI */
        VMSTATE_UNUSED(2 * sizeof(uint64_t)), /* was CP0_SAAR[2] */
        VMSTATE_UINTTL(env.CP0_EntryHi, MIPSCPU),
        VMSTATE_INT32(env.CP0_Compare, MIPSCPU),
        VMSTATE_INT32(env.CP0_Status, MIPSCPU),
        VMSTATE_INT32(env.CP0_IntCtl, MIPSCPU),
        VMSTATE_INT32(env.CP0_SRSCtl, MIPSCPU),
        VMSTATE_INT32(env.CP0_SRSMap, MIPSCPU),
        VMSTATE_INT32(env.CP0_Cause, MIPSCPU),
        VMSTATE_UINTTL(env.CP0_EPC, MIPSCPU),
        VMSTATE_INT32(env.CP0_PRid, MIPSCPU),
        VMSTATE_UINTTL(env.CP0_EBase, MIPSCPU),
        VMSTATE_UINTTL(env.CP0_CMGCRBase, MIPSCPU),
        VMSTATE_INT32(env.CP0_Config0, MIPSCPU),
        VMSTATE_INT32(env.CP0_Config1, MIPSCPU),
        VMSTATE_INT32(env.CP0_Config2, MIPSCPU),
        VMSTATE_INT32(env.CP0_Config3, MIPSCPU),
        VMSTATE_INT32(env.CP0_Config4, MIPSCPU),
        VMSTATE_INT32(env.CP0_Config5, MIPSCPU),
        VMSTATE_INT32(env.CP0_Config6, MIPSCPU),
        VMSTATE_INT32(env.CP0_Config7, MIPSCPU),
        VMSTATE_UINT64(env.CP0_LLAddr, MIPSCPU),
        VMSTATE_UINT64_ARRAY(env.CP0_MAAR, MIPSCPU, MIPS_MAAR_MAX),
        VMSTATE_INT32(env.CP0_MAARI, MIPSCPU),
        VMSTATE_UINTTL(env.lladdr, MIPSCPU),
        VMSTATE_UINTTL_ARRAY(env.CP0_WatchLo, MIPSCPU, 8),
        VMSTATE_UINT64_ARRAY(env.CP0_WatchHi, MIPSCPU, 8),
        VMSTATE_UINTTL(env.CP0_XContext, MIPSCPU),
        VMSTATE_INT32(env.CP0_Framemask, MIPSCPU),
        /* was the low word of CP0_Diagnostic, now in cpu/r10k-diagnostic */
        VMSTATE_UNUSED(sizeof(int32_t)),
        VMSTATE_INT32(env.CP0_Debug, MIPSCPU),
        VMSTATE_UINTTL(env.CP0_DEPC, MIPSCPU),
        VMSTATE_SUB_ARRAY(env.CP0_Performance, MIPSCPU, 0, 4, 0,
                          vmstate_info_int32, int32_t),
        VMSTATE_INT32(env.CP0_ErrCtl, MIPSCPU),
        VMSTATE_UINT64(env.CP0_TagLo, MIPSCPU),
        VMSTATE_INT32(env.CP0_DataLo, MIPSCPU),
        VMSTATE_INT32(env.CP0_TagHi, MIPSCPU),
        VMSTATE_INT32(env.CP0_DataHi, MIPSCPU),
        VMSTATE_UINTTL(env.CP0_ErrorEPC, MIPSCPU),
        VMSTATE_INT32(env.CP0_DESAVE, MIPSCPU),
        VMSTATE_UINTTL_ARRAY(env.CP0_KScratch, MIPSCPU, MIPS_KSCRATCH_NUM),

        /* Inactive TC */
        VMSTATE_STRUCT_ARRAY(env.tcs, MIPSCPU, MIPS_SHADOW_SET_MAX, 1,
                             vmstate_inactive_tc, TCState),
        VMSTATE_STRUCT_ARRAY(env.fpus, MIPSCPU, MIPS_FPU_MAX, 1,
                             vmstate_inactive_fpu, CPUMIPSFPUContext),

        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &mips_vmstate_r16000_profile,
        &mips_vmstate_r12000_profile,
        &mips_vmstate_r10k_syndrome,
        &mips_vmstate_nmi,
        &mips_vmstate_r5000_modes,
        &mips_vmstate_rm7000a_modes,
        &mips_vmstate_r4000_sc,
        &mips_vmstate_timer,
        &mips_vmstate_timer_adjacent,
        &mips_vmstate_timer_ip7,
        &mips_vmstate_r14k_performance,
        &mips_vmstate_r10k,
        &mips_vmstate_r3k,
        &mips_vmstate_r3k_dtag,
        &mips_vmstate_r14k_scache,
        &mips_vmstate_r12000_extra,
        &mips_vmstate_r10k_scache_4m,
        &mips_vmstate_r10k_scache_8m,
        &mips_vmstate_r10k_scache_16m,
        &mips_vmstate_octeon_multiplier,
        &mips_vmstate_octeon_crypto,
        NULL
    }
};
