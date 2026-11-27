/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/* R3000 coprocessor 0, exceptions and RFE; unverified (hardware/r3000.rst). */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/plugin.h"
#include "qemu/bswap.h"
#include "qemu/timer.h"
#include "cpu.h"
#include "internal.h"
#include "exec/cputlb.h"
#include "exec/page-protection.h"
#include "exec/helper-proto.h"
#include "hw/core/irq.h"
#include "../tcg-internal.h"
#include "../trace.h"

/* CP0 registers the R3000 implements, by register number. */
enum {
    R3K_CP0_INDEX = 0,
    R3K_CP0_RANDOM = 1,
    R3K_CP0_ENTRYLO = 2,
    R3K_CP0_CONTEXT = 4,
    R3K_CP0_BADVADDR = 8,
    R3K_CP0_ENTRYHI = 10,
    R3K_CP0_STATUS = 12,
    R3K_CP0_CAUSE = 13,
    R3K_CP0_EPC = 14,
    R3K_CP0_PRID = 15,
};

#define R3K_INDEX_P         0x80000000u
#define R3K_INDEX_MASK      0x00003f00u
#define R3K_ENTRYLO_MASK    0xffffff00u
#define R3K_ENTRYHI_MASK    0xffffffc0u
#define R3K_CONTEXT_PTEBASE 0xffe00000u
#define R3K_ASID_MASK       0xfc0u
#define R3K_PAGE_MASK       0xfffff000u
#define R3K_TLB_ENTRIES     64
/* Entries 0 to 7 are only written by TLBWI; Random runs from 63 to 8. */
#define R3K_RANDOM_FIRST    8

/* Random counts down one per cycle from 63 at reset to 8; sample the clock. */
static uint32_t r3k_random(CPUMIPSState *env)
{
    MIPSCPU *cpu = env_archcpu(env);
    uint64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    uint64_t ticks = clock_ns_to_ticks(cpu->clock,
                                       now - env->r3k->random_origin_ns);

    return 63 - ticks % (R3K_TLB_ENTRIES - R3K_RANDOM_FIRST);
}

static void r3k_log_cp0_once(CPUMIPSState *env, const char *op, int reg)
{
    uint32_t bit = 1u << (reg & 31);

    if (!(env->r3k->cp0_logged & bit)) {
        env->r3k->cp0_logged |= bit;
        qemu_log_mask(LOG_UNIMP, "r3000: %s of CP0 register %d is not "
                      "implemented\n", op, reg);
    }
}

target_ulong HELPER(r3k_mfc0)(CPUMIPSState *env, uint32_t reg)
{
    switch (reg) {
    case R3K_CP0_INDEX:
        return (int32_t)env->CP0_Index;
    case R3K_CP0_RANDOM:
        return r3k_random(env) << 8;
    case R3K_CP0_ENTRYLO:
        return (int32_t)env->CP0_EntryLo0;
    case R3K_CP0_CONTEXT:
        return (int32_t)env->CP0_Context;
    case R3K_CP0_BADVADDR:
        return (int32_t)env->CP0_BadVAddr;
    case R3K_CP0_ENTRYHI:
        return (int32_t)env->CP0_EntryHi;
    case R3K_CP0_STATUS:
        return (int32_t)env->CP0_Status;
    case R3K_CP0_CAUSE:
        return (int32_t)qatomic_read(&env->CP0_Cause);
    case R3K_CP0_EPC:
        return (int32_t)env->CP0_EPC;
    case R3K_CP0_PRID:
        return (int32_t)env->CP0_PRid;
    default:
        r3k_log_cp0_once(env, "mfc0", reg);
        return 0;
    }
}

/* Status and Cause are the generic helpers' business: see gen_mtc0_mips1(). */
void HELPER(r3k_mtc0)(CPUMIPSState *env, target_ulong val, uint32_t reg)
{
    switch (reg) {
    case R3K_CP0_INDEX:
        env->CP0_Index = (env->CP0_Index & R3K_INDEX_P) |
                         (val & R3K_INDEX_MASK);
        break;
    case R3K_CP0_ENTRYLO:
        env->CP0_EntryLo0 = val & R3K_ENTRYLO_MASK;
        break;
    case R3K_CP0_CONTEXT:
        env->CP0_Context = (int32_t)((env->CP0_Context & ~R3K_CONTEXT_PTEBASE) |
                                     (val & R3K_CONTEXT_PTEBASE));
        break;
    case R3K_CP0_ENTRYHI:
        /* The QEMU TLB is not tagged with an ASID. */
        if ((env->CP0_EntryHi ^ val) & R3K_ASID_MASK) {
            tlb_flush(env_cpu(env));
        }
        env->CP0_EntryHi = (int32_t)(val & R3K_ENTRYHI_MASK);
        break;
    case R3K_CP0_EPC:
        env->CP0_EPC = (int32_t)val;
        break;
    case R3K_CP0_RANDOM:
    case R3K_CP0_BADVADDR:
    case R3K_CP0_PRID:
        /* Read-only: the write has no effect. */
        break;
    default:
        r3k_log_cp0_once(env, "mtc0", reg);
        break;
    }
}

/* RFE pops the Status stack: previous to current, old stays. */
void HELPER(rfe)(CPUMIPSState *env)
{
    uint32_t sr = env->CP0_Status;

    env->CP0_Status = (sr & ~0xfu) | ((sr >> 2) & 0xfu);
    compute_hflags(env);
    cpu_mips_reassert_interrupt(env);
}

/* No coprocessor 2 or 3 exists: unusable while CUn is clear, else reserved. */
void HELPER(r3k_cop23)(CPUMIPSState *env, uint32_t z)
{
    if (!(env->CP0_Status & (1U << (CP0St_CU0 + z)))) {
        do_raise_exception_err(env, EXCP_CpU, z, GETPC());
    }
    qemu_log_mask(LOG_UNIMP, "r3000: coprocessor %u is not modelled\n", z);
    do_raise_exception(env, EXCP_RI, GETPC());
}

void r3k_do_interrupt(CPUState *cs)
{
    CPUMIPSState *env = cpu_env(cs);
    uint64_t last_pc = env->active_tc.PC;
    uint32_t sr = env->CP0_Status;
    bool utlb = false;
    bool bev;
    int code;

    switch (cs->exception_index) {
    case EXCP_RESET:
        cpu_reset(cs);
        return;
    case EXCP_EXT_INTERRUPT:
        code = 0;
        break;
    case EXCP_LTLBL:
        code = 1;
        break;
    case EXCP_TLBL:
    case EXCP_TLBS:
        code = cs->exception_index == EXCP_TLBL ? 2 : 3;
        /* A user-segment refill has its own vector. */
        utlb = (env->error_code & EXCP_TLB_NOMATCH) &&
               (target_ulong)env->CP0_BadVAddr < KSEG0_BASE;
        break;
    case EXCP_AdEL:
        code = 4;
        break;
    case EXCP_AdES:
        code = 5;
        break;
    case EXCP_IBE:
        code = 6;
        break;
    case EXCP_DBE:
        code = 7;
        break;
    case EXCP_SYSCALL:
        code = 8;
        break;
    case EXCP_BREAK:
        code = 9;
        break;
    case EXCP_RI:
        code = 10;
        break;
    case EXCP_CpU:
        code = 11;
        cp0_cause_update(env, 0x3 << CP0Ca_CE, env->error_code << CP0Ca_CE);
        break;
    case EXCP_OVERFLOW:
        code = 12;
        break;
    default:
        qemu_log_mask(LOG_UNIMP, "r3000: exception %d has no MIPS I "
                      "equivalent; taken as reserved instruction\n",
                      cs->exception_index);
        code = 10;
        break;
    }

    env->CP0_EPC = exception_resume_pc(env);
    if (env->hflags & MIPS_HFLAG_BMASK) {
        cp0_cause_update(env, 0x1f << CP0Ca_EC, (code << CP0Ca_EC) |
                         (1U << CP0Ca_BD));
    } else {
        cp0_cause_update(env, (0x1f << CP0Ca_EC) | (1U << CP0Ca_BD),
                         code << CP0Ca_EC);
    }
    /* Push the Status stack; the new current mode is kernel, no interrupts. */
    env->CP0_Status = (sr & ~R3K_SR_STACK) | ((sr << 2) & (R3K_SR_STACK & ~3));
    env->hflags &= ~MIPS_HFLAG_BMASK;
    compute_hflags(env);
    bev = sr & (1 << CP0St_BEV);
    env->active_tc.PC = (bev ? env->exception_base + 0x100 : KSEG0_BASE) +
                        (utlb ? 0 : 0x80);

    if (cs->exception_index != EXCP_EXT_INTERRUPT) {
        trace_mips_exception(cs->cpu_index, 0, code,
                             mips_exception_name(cs->exception_index),
                             last_pc, env->CP0_BadVAddr, env->CP0_Status,
                             env->CP0_Cause);
        qemu_plugin_vcpu_exception_cb(cs, last_pc);
    } else {
        qemu_plugin_vcpu_interrupt_cb(cs, last_pc);
    }
    cs->exception_index = EXCP_NONE;
}

/* 64 one-page entries in slot 0 of the shared type; EHINV never matches. */
static bool r3k_entry_matches(const CPUMIPSState *env, const r4k_tlb_t *t,
                              uint32_t vaddr)
{
    return !t->EHINV && (uint32_t)t->VPN == (vaddr & R3K_PAGE_MASK) &&
           (t->G || t->ASID == ((env->CP0_EntryHi >> 6) & 0x3f));
}

static int r3k_map_address(CPUMIPSState *env, hwaddr *physical, int *prot,
                           target_ulong address, MMUAccessType access_type,
                           MemTxAttrs *attrs)
{
    uint32_t vaddr = address;

    for (unsigned int i = 0; i < R3K_TLB_ENTRIES; i++) {
        const r4k_tlb_t *t = &env->tlb->mmu.r4k.tlb[i];

        if (!r3k_entry_matches(env, t, vaddr)) {
            continue;
        }
        if (!t->V0) {
            return TLBRET_INVALID;
        }
        if (access_type == MMU_DATA_STORE && !t->D0) {
            return TLBRET_DIRTY;
        }
        attrs->mips_cca = t->C0;
        *physical = t->PFN[0] | (vaddr & ~R3K_PAGE_MASK);
        *prot = PAGE_READ | PAGE_EXEC | (t->D0 ? PAGE_WRITE : 0);
        return TLBRET_MATCH;
    }
    return TLBRET_NOMATCH;
}

static void r3k_flush_entry(CPUMIPSState *env, const r4k_tlb_t *t)
{
    if (!t->EHINV) {
        tlb_flush_page(env_cpu(env), t->VPN);
    }
}

static void r3k_write_entry(CPUMIPSState *env, unsigned int idx)
{
    r4k_tlb_t *t = &env->tlb->mmu.r4k.tlb[idx];
    uint32_t hi = env->CP0_EntryHi;
    uint32_t lo = env->CP0_EntryLo0;

    r3k_flush_entry(env, t);
    *t = (r4k_tlb_t) {
        .VPN = (int32_t)(hi & R3K_PAGE_MASK),
        .ASID = (hi >> 6) & 0x3f,
        .G = (lo >> 8) & 1,
        .V0 = (lo >> 9) & 1,
        .D0 = (lo >> 10) & 1,
        /* N, non-cacheable, is cache algorithm 2; cached is 3. */
        .C0 = (lo >> 11) & 1 ? 2 : 3,
        .PFN[0] = lo & R3K_PAGE_MASK,
    };
    r3k_flush_entry(env, t);
}

static void r3k_helper_tlbwi(CPUMIPSState *env)
{
    r3k_write_entry(env, (env->CP0_Index >> 8) & 0x3f);
}

static void r3k_helper_tlbwr(CPUMIPSState *env)
{
    r3k_write_entry(env, r3k_random(env));
}

static void r3k_helper_tlbr(CPUMIPSState *env)
{
    const r4k_tlb_t *t = &env->tlb->mmu.r4k.tlb[(env->CP0_Index >> 8) & 0x3f];
    uint32_t hi = (uint32_t)t->VPN | t->ASID << 6;

    if ((env->CP0_EntryHi ^ hi) & R3K_ASID_MASK) {
        tlb_flush(env_cpu(env));
    }
    env->CP0_EntryHi = (int32_t)hi;
    env->CP0_EntryLo0 = t->PFN[0] | (t->C0 == 2) << 11 | t->D0 << 10 |
                        t->V0 << 9 | t->G << 8;
}

static void r3k_helper_tlbp(CPUMIPSState *env)
{
    env->CP0_Index = R3K_INDEX_P;
    for (unsigned int i = 0; i < R3K_TLB_ENTRIES; i++) {
        if (r3k_entry_matches(env, &env->tlb->mmu.r4k.tlb[i],
                              env->CP0_EntryHi)) {
            env->CP0_Index = i << 8;
            break;
        }
    }
}

void r3k_mmu_init(CPUMIPSState *env)
{
    env->tlb->nb_tlb = R3K_TLB_ENTRIES;
    env->tlb->map_address = r3k_map_address;
    env->tlb->helper_tlbwi = r3k_helper_tlbwi;
    env->tlb->helper_tlbwr = r3k_helper_tlbwr;
    env->tlb->helper_tlbr = r3k_helper_tlbr;
    env->tlb->helper_tlbp = r3k_helper_tlbp;
    for (unsigned int i = 0; i < R3K_TLB_ENTRIES; i++) {
        env->tlb->mmu.r4k.tlb[i].EHINV = 1;
    }
}

/* A failed translation leaves the faulting address where the refill needs. */
void r3k_mmu_exception_regs(CPUMIPSState *env, target_ulong address,
                            int tlb_error)
{
    env->CP0_BadVAddr = address;
    if (tlb_error == TLBRET_BADADDR) {
        return;
    }
    env->CP0_Context = (int32_t)((env->CP0_Context & R3K_CONTEXT_PTEBASE) |
                                 ((address >> 10) & 0x001ffffc));
    env->CP0_EntryHi = (int32_t)((env->CP0_EntryHi & R3K_ASID_MASK) |
                                 (address & R3K_PAGE_MASK));
}

/* IsC: cached data references hit a wrapping array (SwC: the I one). */
static uint8_t *r3k_cache_array(CPUMIPSState *env, uint8_t **valid)
{
    bool swapped = env->CP0_Status & (1 << R3K_SR_SWC);

    *valid = swapped ? env->r3k->ivalid : env->r3k->dvalid;
    return swapped ? env->r3k->icache : env->r3k->dcache;
}

static uint64_t r3k_cache_read(void *opaque, hwaddr addr, unsigned size)
{
    CPUMIPSState *env = &MIPS_CPU(opaque)->env;
    unsigned int off = addr & (R3K_CACHE_BYTES - 1);
    uint8_t *valid;
    uint8_t *data = r3k_cache_array(env, &valid);

    if (valid[off / 4]) {
        env->CP0_Status &= ~(1 << R3K_SR_CM);
    } else {
        env->CP0_Status |= 1 << R3K_SR_CM;
    }
    return ldn_be_p(data + off, size);
}

static void r3k_cache_write(void *opaque, hwaddr addr, uint64_t val,
                            unsigned size)
{
    CPUMIPSState *env = &MIPS_CPU(opaque)->env;
    unsigned int off = addr & (R3K_CACHE_BYTES - 1);
    uint8_t *valid;
    uint8_t *data = r3k_cache_array(env, &valid);

    stn_be_p(data + off, size, val);
    valid[off / 4] = size == 4;
}

static const MemoryRegionOps r3k_cache_ops = {
    .read = r3k_cache_read,
    .write = r3k_cache_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
    .impl = { .min_access_size = 1, .max_access_size = 4 },
};

void r3k_cache_window_init(MIPSCPU *cpu)
{
    memory_region_init_io(&cpu->r3k_cache_window, OBJECT(cpu), &r3k_cache_ops,
                          cpu, "r3000-isolated-cache", 1ULL << 32);
}

/* The R3010 signals an enabled exception on its interrupt pin, not a trap. */
void r3k_fpint_update(CPUMIPSState *env)
{
    uint32_t fcr31 = env->active_fpu.fcr31;
    bool level = (GET_FP_ENABLE(fcr31) | 0x20) & GET_FP_CAUSE(fcr31);
    bool pending = qatomic_read(&env->CP0_Cause) &
                   (1 << (CP0Ca_IP + R3K_FPINT_IRQ));

    if (level != pending) {
        qemu_set_irq(env->irq[R3K_FPINT_IRQ], level);
    }
}
