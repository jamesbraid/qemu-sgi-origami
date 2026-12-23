/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Imported from syunnPC/qemu-system-ia64; see target/ia64/README.rst.
 */
/*
 * IA-64 Advanced Load Address Table architecture operations.
 */

#include "qemu/osdep.h"
#include "accel/tcg/cpu-loop.h"
#include "accel/tcg/cpu-mmu-index.h"
#include "accel/tcg/probe.h"
#include "exec/tlb-flags.h"
#include "exec/target_page.h"
#include "cpu.h"
#include "exec/cpu-common.h"
#include "system/memory.h"
#include "system/physmem.h"
#include "system/ramblock.h"
#include "arch/arch.h"
#include "alat-log.h"

#define IA64_ROTATING_FR_BASE 32

void ia64_store_watch_update(CPUIA64State *env)
{
    env->store_watch = (env->alat_state.alat_active_count ? 1 : 0) |
                       (env_archcpu(env)->has_peers ? 2 : 0) |
                       (env->ca_active ? 4 : 0);
}

static void ia64_alat_invalidate_entry(CPUIA64State *env, IA64AlatEntry *entry)
{
    if (!entry->valid) {
        return;
    }

    entry->valid = false;
    env->alat_state.alat_reg_slot[entry->fp][entry->reg] = 0;
    env->alat_state.alat_occupied &=
        ~(UINT32_C(1) << (entry - env->alat_state.alat));
    if (env->alat_state.alat_active_count > 0) {
        env->alat_state.alat_active_count--;
        ia64_store_watch_update(env);
    }
}

static void ia64_alat_clear(CPUIA64State *env)
{
    int i;

    memset(env->alat_state.alat_reg_slot, 0,
           sizeof(env->alat_state.alat_reg_slot));
    env->alat_state.alat_occupied = 0;
    if (env->alat_state.alat_active_count == 0) {
        return;
    }
    for (i = 0; i < IA64_ALAT_ENTRIES; i++) {
        env->alat_state.alat[i].valid = false;
    }
    env->alat_state.alat_active_count = 0;
    ia64_store_watch_update(env);
}

static bool ia64_ranges_overlap(uint64_t start, uint64_t size,
                                uint64_t other_start, uint64_t other_size);

static bool ia64_alat_invalidate_overlap(CPUIA64State *env, uint64_t pa,
                                         uint64_t size)
{
    uint32_t occupied = env->alat_state.alat_occupied;
    bool hit = false;

    while (occupied) {
        unsigned i = ctz32(occupied);

        occupied &= occupied - 1;
        if (ia64_ranges_overlap(pa, size, env->alat_state.alat[i].phys_addr,
                                env->alat_state.alat[i].size)) {
            ia64_alat_invalidate_entry(env, &env->alat_state.alat[i]);
            hit = true;
        }
    }
    return hit;
}

/* The RAM address @pa reaches in @cs's view, or RAM_ADDR_INVALID. */
static uint64_t ia64_alat_ram_addr(CPUState *cs, uint64_t pa)
{
    hwaddr xlat, len = 1;
    MemoryRegion *mr;

    RCU_READ_LOCK_GUARD();
    mr = address_space_translate(cs->as, pa, &xlat, &len, false,
                                 MEMTXATTRS_UNSPECIFIED);
    return memory_region_is_ram(mr) ? memory_region_get_ram_addr(mr) + xlat
                                    : RAM_ADDR_INVALID;
}

/* An entry not known to be RAM is lost to any store, as the safe side. */
static bool ia64_alat_invalidate_remote(CPUIA64State *env, uint64_t ram,
                                        uint64_t size)
{
    uint32_t occupied = env->alat_state.alat_occupied;
    bool hit = false;

    while (occupied) {
        unsigned i = ctz32(occupied);
        IA64AlatEntry *entry = &env->alat_state.alat[i];

        occupied &= occupied - 1;
        if (entry->ram_addr == UINT64_MAX ||
            (ram < entry->ram_addr + entry->size &&
             entry->ram_addr < ram + size)) {
            ia64_alat_invalidate_entry(env, entry);
            hit = true;
        }
    }
    return hit;
}

/* Drop the entries in a granule a lapped log says the writer touched. */
static bool ia64_alat_sink_lapped(void *opaque, const IA64AlatLog *log,
                                  uint64_t seen)
{
    CPUIA64State *env = opaque;
    uint32_t occupied = env->alat_state.alat_occupied;
    bool hit = false;

    while (occupied) {
        unsigned i = ctz32(occupied);
        IA64AlatEntry *entry = &env->alat_state.alat[i];

        occupied &= occupied - 1;
        if (ia64_alat_log_touched(log, seen, entry->ram_addr, entry->size)) {
            ia64_alat_invalidate_entry(env, entry);
            hit = true;
        }
    }
    return hit;
}

/* The log's sink: drop what another CPU's store to [ram, ram + size) hits. */
static bool ia64_alat_sink_store(void *opaque, uint64_t ram, uint64_t size)
{
    CPUIA64State *env = opaque;

    return env->alat_state.alat_active_count != 0 &&
           ia64_alat_invalidate_remote(env, ram, size);
}

/* Apply other CPUs' stores; true if any entry was lost. */
static bool ia64_alat_sync_remote(CPUIA64State *env)
{
    const IA64AlatSink sink = {
        env, ia64_alat_sink_store, ia64_alat_sink_lapped
    };
    CPUState *self = env_cpu(env);
    CPUState *cs;
    bool lost = false;

    /* Order the load or entry write above before the sequence reads. */
    smp_mb();

    CPU_FOREACH(cs) {
        IA64CPU *cpu = ia64_cpu_from_cpu_state(cs);

        if (cs != self &&
            ia64_alat_log_replay(&cpu->alat_log,
                                 &env_archcpu(env)->alat_seen_sequence[
                                     cs->cpu_index], &sink, &lost)) {
            if (env->alat_state.alat_active_count != 0) {
                lost = true;
            }
            ia64_alat_clear(env);
        }
    }
    return lost;
}

static bool ia64_alat_sync_memory_writes(CPUIA64State *env)
{
    return ia64_alat_sync_remote(env);
}

void ia64_invalidate_alat_reg_range(CPUIA64State *env, uint32_t first,
                                    uint32_t last, bool fp)
{
    uint32_t occupied = env->alat_state.alat_occupied;

    while (occupied) {
        unsigned i = ctz32(occupied);

        occupied &= occupied - 1;
        if (env->alat_state.alat[i].fp == fp &&
            env->alat_state.alat[i].reg >= first &&
            env->alat_state.alat[i].reg < last) {
            ia64_alat_invalidate_entry(env, &env->alat_state.alat[i]);
        }
    }
}

/* The ALAT compares stores on physical address bits 19:0 (reference manual 5.1). */
#define IA64_ALAT_ADDR_MASK 0xfffffULL

static bool ia64_ranges_overlap(uint64_t start, uint64_t size,
                                uint64_t other_start, uint64_t other_size)
{
    if (size == 0 || other_size == 0) {
        return false;
    }
    if (size > IA64_ALAT_ADDR_MASK || other_size > IA64_ALAT_ADDR_MASK) {
        return true;
    }
    return ((start - other_start) & IA64_ALAT_ADDR_MASK) < other_size ||
           ((other_start - start) & IA64_ALAT_ADDR_MASK) < size;
}

void ia64_invalidate_alat_phys_range(CPUIA64State *env, uint64_t pa,
                                     uint64_t size)
{
    if (env->alat_state.alat_active_count == 0) {
        return;
    }
    if (ia64_alat_sync_memory_writes(env)) {
        return;
    }
    ia64_alat_invalidate_overlap(env, pa, size);
}

void ia64_invalidate_stacked_alat(CPUIA64State *env)
{
    ia64_invalidate_alat_reg_range(env, IA64_STACKED_GR_BASE, IA64_GR_COUNT,
                                   false);
}

void ia64_invalidate_rotating_fp_alat(CPUIA64State *env)
{
    ia64_invalidate_alat_reg_range(env, IA64_ROTATING_FR_BASE, IA64_FR_COUNT,
                                   true);
}

/* ---- Advanced Load Address Table check ---- */

uint64_t ia64_alat_chk_a(CPUIA64State *env, uint64_t va, uint32_t reg)
{
    bool found = false;

    if (env->alat_state.alat_active_count != 0 &&
        !ia64_alat_sync_memory_writes(env)) {
        /* This API intentionally accepts either integer or FP entries. */
        found = reg < IA64_GR_COUNT && (env->alat_state.alat_reg_slot[0][reg] ||
                                        env->alat_state.alat_reg_slot[1][reg]);
    }
    if (found) {
        return 0;
    }
    env->cr_ifa = va;
    CPUState *cs = env_cpu(env);
    cs->exception_index = IA64_EXCP_GENERAL;
    cpu_loop_exit(cs);
    return 1;
}

void ia64_alat_invala(CPUIA64State *env)
{
    ia64_alat_clear(env);
}

uint64_t ia64_alat_load_begin(CPUIA64State *env)
{
    ia64_alat_sync_memory_writes(env);
    return 0;
}

static void ia64_set_alat(CPUIA64State *env, uint32_t reg, uint64_t addr,
                          uint32_t size, bool fp, uint64_t generation,
                          uint64_t pa)
{
    IA64MemorySpeculation spec;
    int i;

    if (reg >= IA64_GR_COUNT) {
        return;
    }
    if (pa == UINT64_MAX &&
        (!ia64_data_address_to_phys_attr(env, addr, &pa, &spec) ||
         !ia64_memory_allows_advanced_load(spec))) {
        return;
    }

    /* Registration always replaces the unique entry for this register. */
    i = env->alat_state.alat_reg_slot[fp][reg] - 1;
    if (i < 0) {
        if (env->alat_state.alat_occupied == UINT32_MAX) {
            /*
             * A full table replaces an entry round robin: an approximation
             * of the manual's advancing pointers (251110-003 5.1.1).
             */
            i = env->alat_state.alat_victim++ % IA64_ALAT_ENTRIES;
            ia64_alat_invalidate_entry(env, &env->alat_state.alat[i]);
        } else {
            i = ctz32(~env->alat_state.alat_occupied);
        }
    }
    if (!env->alat_state.alat[i].valid) {
        env->alat_state.alat_active_count++;
        ia64_store_watch_update(env);
    }
    env->alat_state.alat[i].phys_addr = pa;
    /* Only another CPU reads it, so a lone CPU skips the lookup. */
    env->alat_state.alat[i].ram_addr = env_archcpu(env)->has_peers ?
        ia64_alat_ram_addr(env_cpu(env), pa) : UINT64_MAX;
    env->alat_state.alat[i].size = size;
    env->alat_state.alat[i].reg = reg;
    env->alat_state.alat[i].fp = fp;
    env->alat_state.alat[i].valid = true;
    env->alat_state.alat_reg_slot[fp][reg] = i + 1;
    env->alat_state.alat_occupied |= UINT32_C(1) << i;

    /* Stores since the load began that overlap the new entry remove it. */
    ia64_alat_sync_remote(env);
}

void ia64_alat_set(CPUIA64State *env, uint32_t reg, uint64_t addr,
                   uint32_t size, uint64_t generation)
{
    ia64_set_alat(env, reg, addr, size, false, generation, UINT64_MAX);
}

void ia64_alat_set_fp(CPUIA64State *env, uint32_t reg, uint64_t addr,
                      uint32_t size, uint64_t generation)
{
    if (reg > 1) {
        ia64_set_alat(env, reg, addr, size, true, generation, UINT64_MAX);
    }
}

/*
 * The caller samples generation before qualification and passes this PA only
 * across the immediately following RAM load, with no intervening instruction.
 * The two sequence checks still protect translation and publication.  A
 * missing qualified PA retains the architectural translation fallback.
 */
void ia64_alat_set_pa(CPUIA64State *env, uint32_t reg, uint64_t addr,
                      uint32_t size, uint64_t generation, uint64_t pa, bool fp)
{
    if (!fp || reg > 1) {
        ia64_set_alat(env, reg, addr, size, fp, generation, pa);
    }
}

static int ia64_find_alat_reg(CPUIA64State *env, uint32_t reg, bool fp,
                              uint64_t *generation, bool close_window)
{
    int found;

    if (reg >= IA64_GR_COUNT || env->alat_state.alat_active_count == 0) {
        return -1;
    }
    if (ia64_alat_sync_memory_writes(env)) {
        return -1;
    }
    *generation = 0;

    found = env->alat_state.alat_reg_slot[fp][reg] - 1;

    if (found >= 0 && close_window) {
        ia64_alat_sync_remote(env);
        found = env->alat_state.alat_reg_slot[fp][reg] - 1;
    }
    return found;
}

static bool ia64_alat_matches_addr(CPUIA64State *env,
                                   const IA64AlatEntry *entry, uint64_t addr,
                                   uint32_t size)
{
    uint64_t pa;

    if (entry->size != size) {
        return false;
    }
    if (!ia64_data_address_to_phys(env, addr, &pa)) {
        return false;
    }
    return entry->phys_addr == pa;
}

static uint64_t ia64_check_load_alat(CPUIA64State *env, uint32_t reg, bool fp,
                                     bool verify_addr, uint64_t addr,
                                     uint32_t size, uint32_t clear)
{
    uint64_t generation;
    int i;

    if (fp && reg <= 1) {
        return 0;
    }

    /* Addressless checks need only the final acquire sample below. */
    i = ia64_find_alat_reg(env, reg, fp, &generation, verify_addr);
    if (i < 0) {
        return 0;
    }
    if (verify_addr &&
        !ia64_alat_matches_addr(env, &env->alat_state.alat[i], addr, size)) {
        if (clear) {
            ia64_alat_invalidate_entry(env, &env->alat_state.alat[i]);
        }
        return 0;
    }
    ia64_alat_sync_remote(env);
    if (!env->alat_state.alat[i].valid) {
        return 0;
    }
    if (clear) {
        ia64_alat_invalidate_entry(env, &env->alat_state.alat[i]);
    }
    return 1;
}

static void ia64_alat_invalidate_register(CPUIA64State *env, uint32_t reg,
                                          bool fp)
{
    int i;

    if (reg >= IA64_GR_COUNT) {
        return;
    }
    i = env->alat_state.alat_reg_slot[fp][reg] - 1;

    if (i >= 0) {
        ia64_alat_invalidate_entry(env, &env->alat_state.alat[i]);
    }
}

void ia64_alat_invalidate_reg(CPUIA64State *env, uint32_t reg)
{
    ia64_alat_invalidate_register(env, reg, false);
}

void ia64_alat_invalidate_fp_reg(CPUIA64State *env, uint32_t reg)
{
    ia64_alat_invalidate_register(env, reg, true);
}

uint64_t ia64_alat_check_load(CPUIA64State *env, uint32_t reg, uint32_t clear)
{
    return ia64_check_load_alat(env, reg, false, false, 0, 0, clear);
}

uint64_t ia64_alat_check_load_addr(CPUIA64State *env, uint32_t reg,
                                   uint64_t addr, uint32_t size, uint32_t clear)
{
    return ia64_check_load_alat(env, reg, false, true, addr, size, clear);
}

uint64_t ia64_alat_check_load_fp(CPUIA64State *env, uint32_t reg,
                                 uint32_t clear)
{
    return ia64_check_load_alat(env, reg, true, false, 0, 0, clear);
}

uint64_t ia64_alat_check_load_fp_addr(CPUIA64State *env, uint32_t reg,
                                      uint64_t addr, uint32_t size,
                                      uint32_t clear)
{
    return ia64_check_load_alat(env, reg, true, true, addr, size, clear);
}

void ia64_alat_notify_store(CPUIA64State *env)
{
    g_assert(!env->alat_state.write_active);
    ia64_alat_invala(env);
}

/* The RAM @addr hits (NONE if not RAM); false if the page would fault. */
static bool ia64_alat_store_ram(CPUIA64State *env, uint64_t addr,
                                uint32_t size, int mmu_idx, uint64_t *ram)
{
    CPUTLBEntryFull *full;
    void *host;

    if (probe_access_full(env, addr, size, MMU_DATA_STORE, mmu_idx, true,
                          &host, &full, 0) & TLB_INVALID_MASK) {
        return false;
    }
    /* A plugin's memory callbacks hide the host pointer of RAM. */
    *ram = host ? qemu_ram_addr_from_host(host) :
           ia64_alat_ram_addr(env_cpu(env), full->phys_addr |
                              (addr & ~TARGET_PAGE_MASK));
    if (*ram == RAM_ADDR_INVALID) {
        *ram = IA64_ALAT_LOG_NONE;
    }
    return true;
}

void ia64_alat_write_begin(CPUIA64State *env, uint64_t addr, uint32_t size,
                           int mmu_idx)
{
    IA64CPU *cpu = ia64_cpu_from_cpu_state(env_cpu(env));
    uint64_t ram = 0;
    bool probed;

    /*
     * An I/O store under icount restarts its instruction in a new block
     * before it completes, so the earlier attempt never reached its end.
     */
    ia64_alat_write_abort(env);
    env->alat_state.write_active = true;
    /* Only another CPU reads the log, so a lone CPU skips the translation. */
    probed = cpu->has_peers && size &&
             ia64_alat_store_ram(env, addr, size, mmu_idx, &ram);
    ia64_alat_log_begin(&cpu->alat_log, cpu->has_peers, probed, ram, size);
}

/* Close the log entry; a canceled scope changed no memory. */
static void ia64_alat_write_take_token(CPUIA64State *env, bool changed)
{
    IA64CPU *cpu = ia64_cpu_from_cpu_state(env_cpu(env));

    g_assert(env->alat_state.write_active);
    env->alat_state.write_active = false;
    ia64_alat_log_end(&cpu->alat_log, changed);
}

static void ia64_alat_write_finish(CPUIA64State *env, uint64_t addr,
                                   uint32_t size, bool precise)
{
    ia64_alat_write_take_token(env, true);
    if (env->alat_state.alat_active_count != 0) {
        if (!precise) {
            ia64_alat_invala(env);
            return;
        }
        ia64_alat_sync_remote(env);
        ia64_invalidate_alat_store(env, addr, size);
    }
}

void ia64_alat_write_end(CPUIA64State *env, uint64_t addr, uint32_t size)
{
    ia64_alat_write_finish(env, addr, size, true);
}

void ia64_alat_write_cancel(CPUIA64State *env)
{
    /* No RAM changed, so others keep their entries. */
    ia64_alat_write_take_token(env, false);
}

void ia64_alat_write_abort(CPUIA64State *env)
{
    if (env->alat_state.write_active) {
        /* Faulted stores clear the local ALAT. */
        ia64_alat_write_finish(env, 0, 0, false);
    }
}

void ia64_invalidate_alat_store(CPUIA64State *env, uint64_t addr, uint32_t size)
{
    uint64_t pa;

    if (env->alat_state.alat_active_count == 0) {
        return;
    }
    if (!ia64_data_address_to_phys(env, addr, &pa)) {
        return;
    }

    ia64_invalidate_alat_phys_range(env, pa, size);
}
