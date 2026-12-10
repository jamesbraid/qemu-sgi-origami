/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Idle detection: park a processor that waits in a loop, the machine's side
 * of the idle-detect crate. The breakpoint hook runs without the BQL.
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/lockable.h"
#include "qemu/main-loop.h"
#include "qemu/rcu.h"
#include "qemu/thread.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "exec/icount.h"
#include "exec/target_page.h"
#include "accel/tcg/cpu-loop.h"
#include "hw/core/boards.h"
#include "hw/core/cpu.h"
#include "system/cpus.h"
#include "system/memory.h"
#include "system/ramblock.h"
#include "system/replay.h"
#include "system/runstate.h"
#include "cpu.h"
#include "internal.h"
#include "idle-detect.h"
#include "idle_detect.h"
#include "../trace.h"

/* Poll every 50 us while any processor runs, every 1 ms while none does. */
#define IDLE_POLL_RUNNING_US 50
#define IDLE_POLL_PARKED_US  1000
/* Proofs a park refused for its own reasons may repeat, per interrupt. */
#define IDLE_REPROVES        8
/* The crate's bound on the words one proof touches. */
#define IDLE_MAX_INPUTS      1024
/* Anchors remembered per processor; a collision only forgets a streak. */
#define IDLE_HOLDS_BITS      8
/* An anchor is held from this many arms in a row that end without a park, */
#define IDLE_HOLD_AFTER      4
/* and each hold skips twice the nominations of the last, up to this many. */
#define IDLE_HOLD_MAX        32
/* A park that freezes counters a peer may read ends after this (virtual). */
#define IDLE_COUNTER_PARK_NS (10 * SCALE_MS)
/* An SMP park this short costs more in host wakeups than it saves. */
#define IDLE_SHORT_PARK_NS   (1 * SCALE_MS)
/* After short parks, run the loop this long before parking, doubling. */
#define IDLE_COOLDOWN_MIN_NS (1 * SCALE_MS)
#define IDLE_COOLDOWN_MAX_NS (64 * SCALE_MS)

typedef struct MIPSIdle MIPSIdle;

/* An anchor whose arms end without a park: the streak, hold and skips left. */
typedef struct IdleHold {
    uint64_t pc;
    uint8_t fails;
    uint8_t hold;
    uint8_t skip;
} IdleHold;

typedef struct IdleInput {
    IdleDetectInput in;
    RAMBlock *block;
    ram_addr_t offset;
} IdleInput;

/* One park's words: built off the lock, read by the poller under RCU. */
typedef struct IdleSet {
    struct rcu_head rcu;
    uint64_t gen;
    int64_t deadline;       /* virtual ns the park ends at, or 0 */
    unsigned int n;
    IdleInput in[];
} IdleSet;

struct MIPSIdle {
    MIPSCPU *cpu;
    IdleDetectEngine *engine;
    IdleDetectPolicy policy;
    bool smp;
    AddressSpace *as;
    MemoryListener listener;
    bool map_touched;
    uint32_t map_gen;

    /* The vCPU thread's own. */
    bool armed;
    bool hit;
    unsigned int reproves;
    unsigned int park_n;
    uint64_t anchor;
    IdleHold holds[1 << IDLE_HOLDS_BITS];
    /* A bounded park ran out: park again only once its words moved. */
    bool refresh;
    /* Cooldown after short parks; cooled: this arm waited it out, unproved. */
    bool cooled;
    int64_t park_start;
    int64_t cooldown;
    int64_t cooldown_until;
    unsigned int prev_n;
    IdleDetectInput *prev;

    /* Under idle.lock; parked is also read without it. */
    bool parked;
    bool wake_queued;
    uint64_t gen;
    uint64_t park_pc;
    IdleSet *set;           /* RCU */
    /* The poller's own: the park it last saw run, and for how many passes. */
    uint64_t stale_gen;
    unsigned int stale_seen;

    /* Read-only QOM counters. */
    uint64_t arms;
    uint64_t parks;
    uint64_t refusals;
    uint64_t wakes_interrupt;
    uint64_t wakes_store;
    uint64_t wakes_stale;
    uint64_t wakes_timeout;
    uint32_t last_reason;
};

/* One word the poller compares, for one park. */
typedef struct IdleWatch {
    const uint64_t *host;
    uint64_t img;
    uint64_t lanes;
    MIPSIdle *s;
    uint64_t gen;
    bool stale;
    bool timeout;
} IdleWatch;

static struct {
    QemuMutex lock;
    QemuCond cond;
    QemuThread thread;
    GPtrArray *all;
    unsigned int parked;
    unsigned int epoch;     /* bumped when any park's words change */
    IdleWatch *watch;
    size_t nwatch;
    size_t nwatch_cap;
} idle;

static uint64_t idle_lanes(uint8_t mask)
{
    uint64_t lanes = 0;

    for (int i = 0; i < 8; i++) {
        if (mask & (1u << i)) {
            lanes |= 0xffull << (8 * i);
        }
    }
    return lanes;
}

/* The aligned 8 bytes at @pa, if they are plain RAM in the CPU's view. */
static uint8_t *idle_ram(MIPSIdle *s, hwaddr pa)
{
    hwaddr xlat, len = 8;
    MemoryRegion *mr;

    RCU_READ_LOCK_GUARD();
    mr = address_space_translate(s->as, pa & ~7ull, &xlat, &len, false,
                                 MEMTXATTRS_UNSPECIFIED);
    /* Flash is a ROM device, never mr->ram, so is_ram alone refuses it. */
    if (len < 8 || !memory_region_is_ram(mr) ||
        memory_region_is_ram_device(mr) || memory_region_is_rom(mr)) {
        return NULL;
    }
    return (uint8_t *)memory_region_get_ram_ptr(mr) + xlat;
}

static uint64_t idle_load(const void *host)
{
    return le64_to_cpu(qatomic_read__nocheck((const uint64_t *)host));
}

static bool idle_uncached(CPUMIPSState *env, uint64_t va, MemTxAttrs attrs)
{
    unsigned int cca;

    if (attrs.mips_uncached || attrs.mips_kseg1) {
        return true;
    }
    if (va >= 0x8000000000000000ull && va < 0xc000000000000000ull) {
        cca = extract64(va, 59, 3);
    } else if (va >= KSEG0_BASE && va < KSEG1_BASE) {
        cca = env->CP0_Config0 & 7;
    } else {
        cca = attrs.mips_cca;
    }
    return cca == 2 || cca == 7;
}

static uint8_t idle_translate(void *ctx, uint64_t va, uint32_t kind,
                              uint64_t *pa, uint32_t *why)
{
    MIPSIdle *s = ctx;
    CPUMIPSState *env = &s->cpu->env;
    MemTxAttrs attrs = MEMTXATTRS_UNSPECIFIED;
    MMUAccessType access = kind == IDLE_DETECT_FETCH ? MMU_INST_FETCH :
                           kind == IDLE_DETECT_STORE ? MMU_DATA_STORE :
                           MMU_DATA_LOAD;
    hwaddr phys;
    int prot;

    /* The hit-path memos this updates are host-side; the guest sees none. */
    if (get_physical_address(env, &phys, &prot, va, access,
                             mips_env_mmu_index(env), &attrs) != TLBRET_MATCH) {
        *why = IDLE_DETECT_FAULT;
        return 0;
    }
    if (idle_uncached(env, va, attrs)) {
        *why = IDLE_DETECT_UNCACHED;
        return 0;
    }
    if ((env->r10k && r10k_staged_page(env, phys, attrs)) ||
        cpu_asidx_from_attrs(CPU(s->cpu), attrs) != MIPSASIdx_CACHED ||
        !idle_ram(s, phys)) {
        *why = IDLE_DETECT_DEVICE;
        return 0;
    }
    *pa = phys;
    return 1;
}

static uint8_t idle_word(void *ctx, uint64_t pa, uint64_t *out)
{
    uint8_t *host = idle_ram(ctx, pa);

    if (!host) {
        return 0;
    }
    *out = idle_load(host);
    return 1;
}

static uint8_t idle_allow_park(void *ctx, const IdleDetectSnapshot *snap)
{
    MIPSIdle *s = ctx;
    CPUState *cs = CPU(s->cpu);
    CPUBreakpoint *bp;

    if (icount_enabled() || replay_mode != REPLAY_MODE_NONE ||
        cpu_single_stepping(cs) ||
        (s->cpu->env.hflags & (MIPS_HFLAG_DM | MIPS_HFLAG_M16)) ||
        !extract32(s->cpu->env.CP0_Config0, CP0C0_BE, 1) ||
        (cs->interrupt_request & ~CPU_INTERRUPT_HARD)) {
        return 0;
    }
    QTAILQ_FOREACH(bp, &cs->breakpoints, entry) {
        if ((bp->flags & BP_GDB) &&
            !((bp->pc ^ snap->pc) & TARGET_PAGE_MASK)) {
            return 0;
        }
    }
    return 1;
}

static void idle_snapshot(MIPSCPU *cpu, uint64_t pc, IdleDetectSnapshot *o)
{
    CPUMIPSState *env = &cpu->env;
    uint32_t status = env->CP0_Status;
    bool watch = !QTAILQ_EMPTY(&CPU(cpu)->watchpoints);

    for (unsigned int i = 0; i < ARRAY_SIZE(env->CP0_WatchLo); i++) {
        if (env->CP0_WatchLo[i] & 7) {
            watch = true;
        }
    }
    *o = (IdleDetectSnapshot) {
        .pc = pc,
        .kernel = (env->hflags & MIPS_HFLAG_KSU) == MIPS_HFLAG_KM,
        .ie = extract32(status, CP0St_IE, 1),
        .im = extract32(status, CP0St_IM, 8),
        .pending = extract32(qatomic_read(&env->CP0_Cause), CP0Ca_IP, 8),
        .exl = extract32(status, CP0St_EXL, 1),
        .erl = extract32(status, CP0St_ERL, 1),
        .delay_slot = !!(env->hflags & MIPS_HFLAG_BMASK),
        .watch = watch,
        .status = status,
    };
}

/* The second breakpoint makes every block on the page one instruction. */
static void idle_arm(MIPSIdle *s, uint64_t pc)
{
    cpu_breakpoint_insert(CPU(s->cpu), pc, BP_CPU, NULL);
    cpu_breakpoint_insert(CPU(s->cpu), pc ^ 4, BP_CPU, NULL);
    s->armed = true;
    s->hit = false;
    s->anchor = pc;
}

static void idle_disarm(MIPSIdle *s)
{
    cpu_breakpoint_remove(CPU(s->cpu), s->anchor ^ 4, BP_CPU);
    cpu_breakpoint_remove(CPU(s->cpu), s->anchor, BP_CPU);
    s->armed = false;
}

/* The poller stops reading this park's words; the caller holds idle.lock. */
static void idle_set_drop_locked(MIPSIdle *s)
{
    IdleSet *old = s->set;

    if (old) {
        qatomic_rcu_set(&s->set, NULL);
        g_free_rcu(old, rcu);
    }
    idle.epoch++;
}

/* Hash the whole PC: anchors in different functions share low bits. */
static IdleHold *idle_hold(MIPSIdle *s, uint64_t pc)
{
    return &s->holds[((pc >> 2) * 0x9e3779b97f4a7c15ull) >>
                     (64 - IDLE_HOLDS_BITS)];
}

/* An arm ended with no park: past the streak, skip 1, 2, 4 ... nominations. */
static void idle_fruitless(MIPSIdle *s)
{
    IdleHold *h = idle_hold(s, s->anchor);

    if (h->pc != s->anchor) {
        *h = (IdleHold) { .pc = s->anchor };
    }
    if (h->fails < IDLE_HOLD_AFTER) {
        h->fails++;
    }
    if (h->fails == IDLE_HOLD_AFTER) {
        h->hold = h->hold ? MIN(h->hold * 2, IDLE_HOLD_MAX) : 1;
        h->skip = h->hold;
    }
}

/* A park ended on the vCPU thread: after a short one, wait before the next. */
static void idle_parked_for(MIPSIdle *s)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (!s->smp || now - s->park_start >= IDLE_SHORT_PARK_NS) {
        s->cooldown = 0;
        return;
    }
    s->cooldown = MIN(MAX(s->cooldown * 2, IDLE_COOLDOWN_MIN_NS),
                      IDLE_COOLDOWN_MAX_NS);
    s->cooldown_until = now + s->cooldown;
}

/* End a park; the caller holds idle.lock. */
static bool idle_unpark_locked(MIPSIdle *s)
{
    if (!s->parked) {
        return false;
    }
    qatomic_set(&s->parked, false);
    qatomic_set(&s->gen, s->gen + 1);
    idle_set_drop_locked(s);
    idle.parked--;
    return true;
}

static bool idle_unpark(MIPSIdle *s)
{
    QEMU_LOCK_GUARD(&idle.lock);
    return idle_unpark_locked(s);
}

/* Clear a halt that is still this park's own. BQL held. */
static void idle_unhalt(MIPSIdle *s, uint64_t pc)
{
    CPUState *cs = CPU(s->cpu);

    if (cs->halted && s->cpu->env.active_tc.PC == pc &&
        !cpu_test_interrupt(cs, CPU_INTERRUPT_HALT)) {
        cs->halted = 0;
    }
}

static void idle_wake_work(CPUState *cs, run_on_cpu_data data)
{
    MIPSIdle *s = MIPS_CPU(cs)->idle;
    bool ours;

    WITH_QEMU_LOCK_GUARD(&idle.lock) {
        ours = s->gen == data.host_ulong && idle_unpark_locked(s);
    }
    if (ours) {
        trace_mips_idle_detect_wake(cs->cpu_index, s->park_pc);
        idle_parked_for(s);
        idle_unhalt(s, s->park_pc);
    }
}

static bool idle_same_park(MIPSIdle *s)
{
    const IdleDetectInput *in;
    size_t n = idle_detect_park_inputs(s->engine, &in);

    if (n != s->prev_n) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (in[i].word != s->prev[i].word || in[i].img != s->prev[i].img ||
            in[i].mask != s->prev[i].mask) {
            return false;
        }
    }
    return true;
}

/* A bounded park ran out: resume and arm again, to park after a pass. */
static void idle_timeout_work(CPUState *cs, run_on_cpu_data data)
{
    MIPSIdle *s = MIPS_CPU(cs)->idle;
    IdleDetectSnapshot snap;
    bool ours;

    WITH_QEMU_LOCK_GUARD(&idle.lock) {
        IdleSet *set = s->set;

        ours = s->gen == data.host_ulong && set;
        if (ours) {
            s->prev_n = set->n;
            s->prev = g_renew(IdleDetectInput, s->prev, set->n);
            for (unsigned int i = 0; i < set->n; i++) {
                s->prev[i] = set->in[i].in;
            }
        }
        ours = ours && idle_unpark_locked(s);
    }
    if (!ours) {
        return;
    }
    trace_mips_idle_detect_wake(cs->cpu_index, s->park_pc);
    idle_parked_for(s);
    idle_unhalt(s, s->park_pc);
    if (cs->halted || s->armed) {
        return;
    }
    idle_snapshot(s->cpu, s->park_pc, &snap);
    if (idle_detect_nominate(s->engine, &s->policy, &snap)) {
        idle_arm(s, s->park_pc);
        s->reproves = 0;
        s->refresh = true;
    }
}

/* Queue a wake of the current park; the caller holds idle.lock. */
static bool idle_want_wake_locked(MIPSIdle *s, uint64_t *gen)
{
    if (!s->parked || s->wake_queued) {
        return false;
    }
    s->wake_queued = true;
    *gen = s->gen;
    return true;
}

/*
 * Publish the park, then recheck all that would end it (SPEC.md, "Sleep and
 * wake"), so a later store or interrupt reaches the poller or cpu_has_work().
 */
static bool idle_park(MIPSIdle *s)
{
    CPUState *cs = CPU(s->cpu);
    const IdleDetectInput *in;
    size_t n = idle_detect_park_inputs(s->engine, &in);
    uint32_t map_gen = qatomic_read(&s->map_gen);
    /* A peer may wait for a frozen counter to move: bound the stall. */
    int64_t bound = s->smp && idle_detect_park_counters(s->engine) ?
                    IDLE_COUNTER_PARK_NS : 0;
    IdleSet *set;
    bool ok = true;

    if (!n || n > IDLE_MAX_INPUTS) {
        return false;
    }
    set = g_malloc(sizeof(*set) + n * sizeof(set->in[0]));
    set->n = n;
    set->deadline = bound ? qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + bound : 0;
    for (size_t i = 0; i < n; i++) {
        uint8_t *host = idle_ram(s, in[i].word);

        if (!host) {
            g_free(set);
            return false;
        }
        set->in[i].in = in[i];
        set->in[i].block = qemu_ram_block_from_host(host, false,
                                                    &set->in[i].offset);
    }
    /* Our set may be dropped by a wake the moment it is published. */
    WITH_RCU_READ_LOCK_GUARD() {
        WITH_QEMU_LOCK_GUARD(&idle.lock) {
            qatomic_set(&s->gen, s->gen + 1);
            set->gen = s->gen;
            s->park_pc = s->cpu->env.active_tc.PC;
            s->wake_queued = false;
            qatomic_rcu_set(&s->set, set);
            qatomic_set(&s->parked, true);
            idle.parked++;
            idle.epoch++;
            qemu_cond_signal(&idle.cond);
        }
        /* The recheck's loads must not pass the publication (store-load). */
        smp_mb();

        for (size_t i = 0; i < n && ok; i++) {
            const IdleInput *w = &set->in[i];
            const void *host = ramblock_ptr(w->block, w->offset);

            ok = !idle_detect_input_differs(&w->in, idle_load(host));
        }
    }
    s->park_n = n;
    /* A kick alone (exit_request) is no reason: the halt leaves the loop. */
    if (!ok || qatomic_read(&s->map_gen) != map_gen || cpu_has_work(cs) ||
        !cpu_work_list_empty(cs) || cs->stop ||
        (cs->interrupt_request & ~CPU_INTERRUPT_HARD)) {
        idle_unpark(s);
        return false;
    }
    return true;
}

void mips_idle_detect_exception(MIPSCPU *cpu, uint64_t pc)
{
    MIPSIdle *s = cpu->idle;
    CPUState *cs = CPU(cpu);
    CPUMIPSState *env = &cpu->env;
    IdleDetectSnapshot snap;
    IdleHold *h;
    uint64_t vector;

    if (qatomic_read(&s->parked) && idle_unpark(s)) {
        s->wakes_interrupt++;
        idle_parked_for(s);
    }
    s->refresh = false;
    if (s->armed) {
        idle_disarm(s);
        /* A cooldown arm is no refusal: it must not feed the hold table. */
        if (!s->cooled) {
            idle_fruitless(s);
        }
        s->cooled = false;
        if (!s->hit) {
            idle_detect_breakpoint_not_hit(s->engine);
        }
    }
    if (cs->exception_index != EXCP_EXT_INTERRUPT) {
        return;
    }
    idle_snapshot(cpu, pc, &snap);
    /* Entry to the anchor page must be a lookup, which checks breakpoints. */
    vector = env->CP0_Status & (1 << CP0St_BEV) ?
             env->exception_base + 0x200 : env->CP0_EBase & ~0xfffull;
    if (snap.delay_slot || !((pc ^ vector) & TARGET_PAGE_MASK) ||
        !idle_detect_nominate(s->engine, &s->policy, &snap)) {
        return;
    }
    h = idle_hold(s, pc);
    if (h->pc == pc && h->skip) {
        h->skip--;
        return;
    }
    idle_arm(s, pc);
    s->reproves = 0;
    s->arms++;
    trace_mips_idle_detect_arm(cs->cpu_index, pc);
}

void mips_idle_detect_breakpoint(MIPSCPU *cpu)
{
    MIPSIdle *s = cpu->idle;
    CPUState *cs = CPU(cpu);
    CPUMIPSState *env = &cpu->env;
    IdleDetectSnapshot snap;
    IdleDetectRegs regs;
    uint32_t reason = 0;
    uint32_t r;
    bool same;

    if (!s->armed || env->active_tc.PC != s->anchor) {
        return;
    }
    s->hit = true;
    /* Soon after a short park: run the pass, stay armed, park after. */
    s->cooled = s->cooldown &&
                qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) < s->cooldown_until;
    if (s->cooled) {
        return;
    }
    for (int i = 0; i < 32; i++) {
        regs.gpr[i] = env->active_tc.gpr[i];
    }
    regs.hi = env->active_tc.HI[0];
    regs.lo = env->active_tc.LO[0];
    idle_snapshot(cpu, s->anchor, &snap);
    r = idle_detect_prove(s->engine, &s->policy, &regs, &snap, &reason);
    if (r == IDLE_DETECT_RETRY) {
        s->last_reason = reason;
        return;
    }
    /* Nothing moved since the bounded park ran out: run a pass, stay armed. */
    same = r == IDLE_DETECT_PARK && s->refresh && idle_same_park(s);
    if (same && s->reproves++ < IDLE_REPROVES) {
        return;
    }
    s->refresh = false;
    /* Removing the breakpoint frees the entry the caller is walking. */
    idle_disarm(s);
    if (r == IDLE_DETECT_PARK && !same && idle_park(s)) {
        *idle_hold(s, s->anchor) = (IdleHold) {};
        s->parks++;
        s->park_start = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
        trace_mips_idle_detect_park(cs->cpu_index, s->anchor, s->park_n);
        cs->halted = 1;
        cs->exception_index = EXCP_HLT;
    } else if (r == IDLE_DETECT_PARK && !same &&
               s->reproves++ < IDLE_REPROVES) {
        /* The engine said park and the machine was busy: prove again. */
        idle_arm(s, s->anchor);
        cs->exception_index = EXCP_NONE;
    } else {
        idle_fruitless(s);
        s->refusals++;
        if (r == IDLE_DETECT_STOP) {
            s->last_reason = reason;
        } else {
            /* The machine kept refusing a park the engine allowed. */
            idle_detect_breakpoint_not_hit(s->engine);
        }
        trace_mips_idle_detect_refuse(cs->cpu_index, s->anchor,
                                      r == IDLE_DETECT_STOP ?
                                      idle_detect_reason_name(reason) : "");
        cs->exception_index = EXCP_NONE;
    }
    cpu_loop_exit(cs);
}

void mips_idle_detect_reset(MIPSCPU *cpu)
{
    MIPSIdle *s = cpu->idle;

    idle_unpark(s);
    if (s->armed) {
        idle_disarm(s);
    }
    memset(s->holds, 0, sizeof(s->holds));
    s->refresh = false;
    s->cooled = false;
    s->cooldown = 0;
    idle_detect_reset(s->engine);
}

bool mips_idle_detect_parked(MIPSCPU *cpu)
{
    return cpu->idle && qatomic_read(&cpu->idle->parked);
}

static int idle_watch_cmp(const void *a, const void *b)
{
    const IdleWatch *x = a, *y = b;

    return x->host < y->host ? -1 : x->host > y->host;
}

/* Rebuild the poller's table, sorted so parks sharing a word load it once. */
static void idle_rebuild(void)
{
    size_t n = 0;

    for (guint i = 0; i < idle.all->len; i++) {
        MIPSIdle *s = g_ptr_array_index(idle.all, i);
        IdleSet *set = qatomic_rcu_read(&s->set);

        for (unsigned int j = 0; set && j < set->n; j++) {
            if (idle.nwatch_cap <= n) {
                idle.nwatch_cap = MAX(64, idle.nwatch_cap * 2);
                idle.watch = g_renew(IdleWatch, idle.watch,
                                     idle.nwatch_cap);
            }
            idle.watch[n++] = (IdleWatch) {
                .host = ramblock_ptr(set->in[j].block, set->in[j].offset),
                .img = set->in[j].in.img,
                .lanes = idle_lanes(set->in[j].in.mask),
                .s = s,
                .gen = set->gen,
            };
        }
    }
    idle.nwatch = n;
    qsort(idle.watch, n, sizeof(*idle.watch), idle_watch_cmp);
}

static bool idle_any_running(void)
{
    for (guint i = 0; i < idle.all->len; i++) {
        MIPSIdle *s = g_ptr_array_index(idle.all, i);

        if (!qatomic_read(&CPU(s->cpu)->halted)) {
            return true;
        }
    }
    return false;
}

/*
 * A halt ended without an exception entry (a Hub enable, a dropped line)
 * leaves a running processor parked: two sightings in a row end that park.
 */
static void idle_find_stale(GArray *wakes)
{
    for (guint i = 0; i < idle.all->len; i++) {
        MIPSIdle *s = g_ptr_array_index(idle.all, i);
        uint64_t gen = qatomic_read(&s->gen);

        if (!qatomic_read(&s->parked) || qatomic_read(&CPU(s->cpu)->halted)) {
            s->stale_seen = 0;
        } else if (s->stale_gen != gen || !s->stale_seen) {
            s->stale_gen = gen;
            s->stale_seen = 1;
        } else {
            IdleWatch w = { .s = s, .gen = gen, .stale = true };

            g_array_append_val(wakes, w);
        }
    }
}

/* A bounded park that has run out: its processor is to resume and re-arm. */
static void idle_find_timeouts(GArray *wakes)
{
    int64_t now = 0;

    for (guint i = 0; i < idle.all->len; i++) {
        MIPSIdle *s = g_ptr_array_index(idle.all, i);
        IdleSet *set = qatomic_rcu_read(&s->set);

        if (!set || !set->deadline) {
            continue;
        }
        if (!now) {
            now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
        }
        if (now >= set->deadline && qatomic_read(&s->gen) == set->gen) {
            IdleWatch w = { .s = s, .gen = set->gen, .timeout = true };

            g_array_append_val(wakes, w);
        }
    }
}

static void *idle_poller(void *opaque)
{
    g_autoptr(GArray) wakes = g_array_new(false, false, sizeof(IdleWatch));
    unsigned int built = 0;

    rcu_register_thread();
    for (;;) {
        unsigned int epoch;
        bool running;

        qemu_mutex_lock(&idle.lock);
        while (!idle.parked) {
            qemu_cond_wait(&idle.cond, &idle.lock);
        }
        qemu_mutex_unlock(&idle.lock);

        WITH_RCU_READ_LOCK_GUARD() {
            const uint64_t *last = NULL;
            uint64_t now = 0;

            /* In the section: a table at this epoch has no freed block. */
            WITH_QEMU_LOCK_GUARD(&idle.lock) {
                epoch = idle.epoch;
            }
            if (epoch != built) {
                idle_rebuild();
                built = epoch;
            }
            for (size_t i = 0; i < idle.nwatch; i++) {
                IdleWatch *w = &idle.watch[i];

                if (w->host != last) {
                    last = w->host;
                    now = idle_load(last);
                }
                if (((now ^ w->img) & w->lanes) &&
                    qatomic_read(&w->s->gen) == w->gen) {
                    g_array_append_val(wakes, *w);
                }
            }
            idle_find_stale(wakes);
            idle_find_timeouts(wakes);
        }
        running = idle_any_running();

        /* The table may be a park behind: each wake checks its own. */
        WITH_QEMU_LOCK_GUARD(&idle.lock) {
            guint kept = 0;

            for (guint i = 0; i < wakes->len; i++) {
                IdleWatch *w = &g_array_index(wakes, IdleWatch, i);

                if (w->s->gen == w->gen &&
                    idle_want_wake_locked(w->s, &w->gen)) {
                    if (w->stale) {
                        w->s->wakes_stale++;
                    } else if (w->timeout) {
                        w->s->wakes_timeout++;
                    } else {
                        w->s->wakes_store++;
                    }
                    g_array_index(wakes, IdleWatch, kept++) = *w;
                }
            }
            g_array_set_size(wakes, kept);
        }
        if (wakes->len) {
            /* Under the BQL, so the vCPU cannot miss halt_cond's broadcast. */
            bql_lock();
            for (guint i = 0; i < wakes->len; i++) {
                IdleWatch *w = &g_array_index(wakes, IdleWatch, i);

                async_run_on_cpu(CPU(w->s->cpu),
                                 w->timeout ? idle_timeout_work :
                                              idle_wake_work,
                                 RUN_ON_CPU_HOST_ULONG(w->gen));
            }
            bql_unlock();
            g_array_set_size(wakes, 0);
        }
        g_usleep(running ? IDLE_POLL_RUNNING_US : IDLE_POLL_PARKED_US);
    }
    return NULL;
}

static void idle_map_touched(MemoryListener *l, MemoryRegionSection *sec)
{
    container_of(l, MIPSIdle, listener)->map_touched = true;
}

/* The CPU's view moved: what the park resolved may be stale. BQL held. */
static void idle_map_commit(MemoryListener *l)
{
    MIPSIdle *s = container_of(l, MIPSIdle, listener);
    uint64_t gen;
    bool wake;

    if (!s->map_touched) {
        return;
    }
    s->map_touched = false;
    qatomic_inc(&s->map_gen);
    WITH_QEMU_LOCK_GUARD(&idle.lock) {
        wake = idle_want_wake_locked(s, &gen);
        idle_set_drop_locked(s);
    }
    if (wake) {
        async_run_on_cpu(CPU(s->cpu), idle_wake_work,
                         RUN_ON_CPU_HOST_ULONG(gen));
    }
}

/* Snapshots and migration carry halted but not the park: end them all. */
static void idle_vm_state(void *opaque, bool running, RunState state)
{
    if (running) {
        return;
    }
    for (guint i = 0; i < idle.all->len; i++) {
        MIPSIdle *s = g_ptr_array_index(idle.all, i);

        if (idle_unpark(s)) {
            idle_unhalt(s, s->park_pc);
        }
        /* A loadvm may put the clock back behind cooldown_until. */
        s->cooldown = 0;
        idle_detect_reset(s->engine);
    }
}

static char *idle_get_last_reason(Object *obj, Error **errp)
{
    MIPSIdle *s = MIPS_CPU(obj)->idle;
    const char *name = idle_detect_reason_name(s->last_reason);

    return g_strdup(name ? name : "");
}

static bool idle_get_parked(Object *obj, Error **errp)
{
    return mips_idle_detect_parked(MIPS_CPU(obj));
}

bool mips_idle_detect_attach(MIPSCPU *cpu, Error **errp)
{
    Object *obj = OBJECT(cpu);
    IdleDetectConfig cfg;
    MIPSIdle *s;

    if (icount_enabled() || replay_mode != REPLAY_MODE_NONE) {
        error_setg(errp, "idle-detect cannot be used with -icount or "
                   "record/replay");
        return false;
    }
    if (!cpu->is_big_endian) {
        error_setg(errp, "idle-detect supports big-endian processors only");
        return false;
    }
    idle_detect_config_default(&cfg);
    /*
     * A lock taken and released in the pass may park, and so may a counter
     * it bumps: a peer that reads one sees a stall, which idle_park bounds.
     */
    cfg.transient_stores = 1;
    cfg.counters = 1;
    s = g_new0(MIPSIdle, 1);
    /* The engine needs a large stack to build: this is the main thread. */
    s->engine = idle_detect_engine_new(&cfg);
    if (!s->engine) {
        g_free(s);
        error_setg(errp, "idle-detect: the library refused its configuration");
        return false;
    }
    s->cpu = cpu;
    s->smp = MACHINE(qdev_get_machine())->smp.cpus > 1;
    s->policy = (IdleDetectPolicy) {
        .abi_version = IDLE_DETECT_ABI_VERSION,
        .struct_size = sizeof(IdleDetectPolicy),
        .ctx = s,
        .translate = idle_translate,
        .word = idle_word,
        .allow_park = idle_allow_park,
    };
    if (!idle.all) {
        qemu_mutex_init(&idle.lock);
        qemu_cond_init(&idle.cond);
        idle.all = g_ptr_array_new();
        qemu_add_vm_change_state_handler(idle_vm_state, NULL);
        qemu_thread_create(&idle.thread, "idle-detect", idle_poller, NULL,
                           QEMU_THREAD_DETACHED);
    }
    s->as = cpu_get_address_space(CPU(cpu), MIPSASIdx_CACHED);
    s->listener = (MemoryListener) {
        .name = "mips-idle-detect",
        .region_add = idle_map_touched,
        .region_del = idle_map_touched,
        .commit = idle_map_commit,
    };
    memory_listener_register(&s->listener, s->as);
    s->map_touched = false;
    WITH_QEMU_LOCK_GUARD(&idle.lock) {
        g_ptr_array_add(idle.all, s);
    }

    object_property_add_bool(obj, "idle-detect-parked", idle_get_parked,
                             NULL);
    object_property_add_str(obj, "idle-detect-last-refusal",
                            idle_get_last_reason, NULL);
    object_property_add_uint64_ptr(obj, "idle-detect-arms", &s->arms,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "idle-detect-parks", &s->parks,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "idle-detect-refusals", &s->refusals,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "idle-detect-wakes-interrupt",
                                   &s->wakes_interrupt, OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "idle-detect-wakes-store",
                                   &s->wakes_store, OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "idle-detect-wakes-stale",
                                   &s->wakes_stale, OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "idle-detect-wakes-timeout",
                                   &s->wakes_timeout, OBJ_PROP_FLAG_READ);
    cpu->idle = s;
    return true;
}
