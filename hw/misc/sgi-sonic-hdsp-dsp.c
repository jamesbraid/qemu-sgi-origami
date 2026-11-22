/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Sonic Solutions HDSP PCI audio card: the four DSP56301 processors.
 *
 * Each DSP is a PCI function on the i960's private secondary bus (its HI32
 * host port) wrapped around the DSP56300 interpreter in hw/coproc/dsp56300.
 * This file adds what the core leaves out: the bootstrap, the HI32 DSP side,
 * the ESSI serial ports, the DMA controller, the triple timer and the
 * interrupt priority registers, plus the slice timer that runs the four
 * cores and the sample clock that frames the serial ports.
 *
 * Hardware reference: docs/system/mips/sgi/hardware/sonic-hdsp.rst
 * ("The four DSP56301 processors"). Register layouts are the DSP56301 User's
 * Manual (Rev. 4) and the DSP56300 Family Manual (Rev. 5).
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/units.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "hw/pci/pci.h"
#include "hw/pci/pci_bridge.h"
#include "hw/misc/sgi-sonic-hdsp.h"
#ifdef CONFIG_DSP56300_JIT
#include "sgi-sonic-hdsp-jit.h"
#endif
#ifndef CONFIG_DSP56300_JIT
#define sonic_dsp_jit_clear_idle(...) ((void)0)
#define sonic_dsp_jit_idle_reads_ram(...) false
#define sonic_dsp_jit_idle_armed(...) false
#define sonic_dsp_jit_idle_mark(...) 0u
#define sonic_dsp_jit_cycles(...) 0u
#define sonic_dsp_jit_exit_reason(...) 0u
#define sonic_dsp_jit_idle_period(...) 0u
#define sonic_dsp_jit_set_step_below(...) ((void)0)
#endif
#ifndef CONFIG_DSP56300_JIT
#define sonic_dsp_jit_cycles(...) 0u
#define sonic_dsp_jit_exit_reason(...) 0u
#define sonic_dsp_jit_idle_period(...) 0u
#define sonic_dsp_jit_set_step_below(...) ((void)0)
#endif
#ifndef CONFIG_DSP56300_JIT
#define sonic_dsp_jit_cycles(...) 0u
#define sonic_dsp_jit_exit_reason(...) 0u
#define sonic_dsp_jit_idle_period(...) 0u
#define sonic_dsp_jit_set_step_below(...) ((void)0)
#endif
#ifndef CONFIG_DSP56300_JIT
#define sonic_dsp_jit_cycles(...) 0u
#define sonic_dsp_jit_exit_reason(...) 0u
#define sonic_dsp_jit_idle_period(...) 0u
#define sonic_dsp_jit_set_step_below(...) ((void)0)
#endif
#ifndef CONFIG_DSP56300_JIT
#define sonic_dsp_jit_cycles(...) 0u
#define sonic_dsp_jit_exit_reason(...) 0u
#endif
#include "migration/vmstate.h"
#include "migration/blocker.h"
#include "qemu/module.h"
#include "qemu/main-loop.h"
#include "exec/icount.h"
#include "system/qtest.h"
#include "system/replay.h"
#ifdef CONFIG_LINUX
#include <sys/prctl.h>
#endif

#define DSP_VENDOR_ID       0x1057      /* hardwired, DSP56301 CDID/CVID */
#define DSP_DEVICE_ID       0x1801
#define DSP_BAR_SIZE        (64 * KiB)

#define DSP_BOOT_ROM        0xff0000u   /* reset vector, mode C bootstrap */
#define DSP_PERIPH_BASE     0xffff80u

/* Host side. */
#define HSTR_TRDY           (1u << 0)
#define HSTR_HTRQ           (1u << 1)
#define HSTR_HRRQ           (1u << 2)
#define HCTR_HF0            (1u << 3)
#define HCVR_HC             (1u << 0)
#define HCVR_HNMI           (1u << 15)

/* DSP side: DCTR and DSR bits. */
#define DCTR_HCIE           (1u << 0)
#define DCTR_STIE           (1u << 1)
#define DCTR_SRIE           (1u << 2)
#define DCTR_HM_SHIFT       20
#define DCTR_HM_PCI         1u

/* ESSI. */
#define CRA_WL_SHIFT        19
#define CRA_DC_SHIFT        12
#define CRA_PSR             (1u << 11)
#define CRA_PM_MASK         0xff
#define CRB_REIE            (1u << 23)
#define CRB_TEIE            (1u << 22)
#define CRB_RIE             (1u << 19)
#define CRB_TIE             (1u << 18)
#define CRB_RE              (1u << 17)
#define CRB_TE0             (1u << 16)
#define CRB_TE1             (1u << 15)
#define CRB_TE2             (1u << 14)
#define CRB_MOD             (1u << 13)
#define CRB_SCKD            (1u << 5)
#define CRB_SYN             (1u << 12)
#define CRB_SCD2            (1u << 4)
#define SSISR_RDF           (1u << 7)
#define SSISR_TDE           (1u << 6)
#define SSISR_ROE           (1u << 5)
#define SSISR_TUE           (1u << 4)
#define SSISR_RFS           (1u << 3)
#define SSISR_TFS           (1u << 2)

/* DMA control register. */
#define DCR_DE              (1u << 23)
#define DCR_DIE             (1u << 22)

/* Timer control/status register. */
#define TCSR_TCF            (1u << 21)
#define TCSR_TOF            (1u << 20)
#define TCSR_PCE            (1u << 15)
#define TCSR_DO             (1u << 13)
#define TCSR_DIR            (1u << 11)
#define TCSR_TRM            (1u << 9)
#define TCSR_INV            (1u << 8)
#define TCSR_TCIE           (1u << 2)
#define TCSR_TOIE           (1u << 1)
#define TCSR_TE             (1u << 0)

/*
 * The slice the cores run in. Host accesses that could change what a core
 * sees are handled when they happen, so the slice only paces execution.
 */
#define DSP_SLICE_NS        (100 * 1000)
#define DSP_MAX_CATCHUP_NS  (2 * 1000 * 1000)
#define DSP_MAX_FRAMES_PER_SLICE 64
#define DSP_MAX_SLOTS_PER_SLICE 20000

/* A per-slice, per-slot or per-word condition would flood the log. */
#define LOG_UNIMP_ONCE(...) \
    do { \
        static bool once_; \
        if (!once_) { \
            once_ = true; \
            qemu_log_mask(LOG_UNIMP, __VA_ARGS__); \
        } \
    } while (0)

static inline int64_t now_ns(void)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

/* With dsp-threads a core belongs to its lock's holder; locks nest upwards. */
static bool dsp_locking(SonicHDSPDSPState *s)
{
    return s->hub->dsp_threads && !(bql_locked() && s->hub->main_holds_all);
}

/* A main-loop caller counts itself so the core's thread yields to it. */
static void dsp_lock(SonicHDSPDSPState *s)
{
    if (dsp_locking(s)) {
        qatomic_inc(&s->lock_waiters);
        qemu_mutex_lock(&s->lock);
        qatomic_dec(&s->lock_waiters);
    }
}

static void dsp_unlock(SonicHDSPDSPState *s)
{
    if (dsp_locking(s)) {
        qemu_mutex_unlock(&s->lock);
    }
}

/* The i960's view of a DSP changed: its owner updates it now, or later. */
static void dsp_hub_irq(SonicHDSPState *h)
{
    if (sonic_hdsp_card_held(h)) {
        sonic_hdsp_update_irq(h);
    } else {
        sonic_hdsp_xint_changed(h);
    }
}

/* A caller other than the core's own thread: the i960 or the host. */
static bool dsp_off_thread(SonicHDSPDSPState *s)
{
    return !s->thread_live || !qemu_thread_is_self(&s->thread);
}

static uint32_t dsp_ext_read(void *opaque, DSP56300Space space, uint32_t addr);
#ifdef CONFIG_DSP56300_JIT
static int32_t dsp_refill(void *opaque);
#endif
static void dsp_exact_sync(SonicHDSPDSPState *s);
static void dsp_exact_timers(SonicHDSPDSPState *s);
static void dsp_exact_wake_now(SonicHDSPDSPState *s);
static uint64_t dsp_exact_now(SonicHDSPDSPState *s);
static void dsp_exact_wake_word(SonicHDSPDSPState *a, unsigned word);
static void dsp_exact_watch(SonicHDSPDSPState *s, unsigned word);
#ifdef CONFIG_DSP56300_JIT
static int32_t dsp_exact_refill(SonicHDSPDSPState *s);
#endif
static void dsp_exact_sync_to(SonicHDSPDSPState *a, uint64_t t);
static int64_t frame_time(SonicHDSPState *h, uint64_t frame);
static uint64_t frames_at(SonicHDSPState *h, int64_t t);
static void dsp_ext_write(void *opaque, DSP56300Space space, uint32_t addr,
                          uint32_t val);

/* ------------------------------------------------------------------ */
/* The core: the interpreter, or the JIT from the dsp56300 crate       */
/* ------------------------------------------------------------------ */

/* The JIT runs the same X, Y and P arrays; the rest goes via dsp_ext_*. */
static void dsp_core_reset(SonicHDSPDSPState *s, uint32_t boot_pc)
{
    memset(s->irq_level, -1, sizeof(s->irq_level));     /* core state unknown */
    s->exact_parked = false;
    s->exact_ev_init = false;
    s->irq_key = 0;
#ifdef CONFIG_DSP56300_JIT
    if (s->jit) {
        sonic_dsp_jit_reset(s->jit, boot_pc);
        return;
    }
#endif
    dsp56300_reset(&s->core, boot_pc);
}

static void dsp_core_run(SonicHDSPDSPState *s, uint64_t cycles)
{
#ifdef CONFIG_DSP56300_JIT
    if (s->jit) {
        sonic_dsp_jit_run(s->jit, cycles);
        return;
    }
#endif
    dsp56300_run(&s->core, cycles);
}

static void dsp_irq_raise(SonicHDSPDSPState *s, uint32_t vector, unsigned ipl)
{
    dsp_exact_wake_now(s);
    if (s->hub->dsp_exact) {
        sonic_dsp_jit_clear_idle(s->jit);
    }
#ifdef CONFIG_DSP56300_JIT
    if (s->jit) {
        sonic_dsp_jit_irq_raise(s->jit, vector, ipl, false);
        return;
    }
#endif
    dsp56300_irq_raise(&s->core, vector, ipl);
}

static void dsp_irq_raise_level(SonicHDSPDSPState *s, uint32_t vector,
                                unsigned ipl)
{
    dsp_exact_wake_now(s);
    if (s->hub->dsp_exact) {
        sonic_dsp_jit_clear_idle(s->jit);
    }
#ifdef CONFIG_DSP56300_JIT
    if (s->jit) {
        sonic_dsp_jit_irq_raise(s->jit, vector, ipl, true);
        return;
    }
#endif
    dsp56300_irq_raise_level(&s->core, vector, ipl);
}

static void dsp_irq_lower(SonicHDSPDSPState *s, uint32_t vector)
{
    dsp_exact_wake_now(s);
    if (s->hub->dsp_exact) {
        sonic_dsp_jit_clear_idle(s->jit);
    }
#ifdef CONFIG_DSP56300_JIT
    if (s->jit) {
        sonic_dsp_jit_irq_lower(s->jit, vector);
        return;
    }
#endif
    dsp56300_irq_lower(&s->core, vector);
}

/* Raised and not yet taken by the core. */
static bool dsp_irq_pending(SonicHDSPDSPState *s, uint32_t vector)
{
#ifdef CONFIG_DSP56300_JIT
    if (s->jit) {
        return sonic_dsp_jit_irq_pending(s->jit, vector);
    }
#endif
    return s->core.irq_pending[vector >> 1];
}

/* Program memory the JIT may have translated changed behind its back. */
static void dsp_core_pmem_changed(SonicHDSPDSPState *s)
{
#ifdef CONFIG_DSP56300_JIT
    if (s->jit) {
        sonic_dsp_jit_invalidate(s->jit);
    }
#endif
}

/* A write to program space from outside the core. */
static void dsp_core_p_write(SonicHDSPDSPState *s, uint32_t addr, uint32_t val)
{
#ifdef CONFIG_DSP56300_JIT
    sonic_dsp_jit_p_write(s->jit, addr, val);
#endif
}

/* ------------------------------------------------------------------ */
/* Interrupts                                                         */
/* ------------------------------------------------------------------ */

/* The two IPL bits of a priority field: 0 disables, 1 to 3 give IPL 0 to 2. */
static void dsp_irq_level(SonicHDSPDSPState *s, uint32_t vector,
                          unsigned field, bool active)
{
    int8_t want = (active && field) ? field : 0;

    /* The core keeps a level request until it is lowered: tell it changes. */
    if (s->irq_level[vector >> 1] == want) {
        return;
    }
    s->irq_level[vector >> 1] = want;
    if (want) {
        dsp_irq_raise_level(s, vector, want - 1);
    } else {
        dsp_irq_lower(s, vector);
    }
}

static bool dsp_srrq(SonicHDSPDSPState *s)
{
    return s->tx_count > 0;
}

static bool dsp_strq(SonicHDSPDSPState *s)
{
    return s->rx_count < SONIC_DSP_FIFO_DEPTH;
}

/*
 * A timer's compare and overflow flags clear when the core services their
 * interrupt (DSP56301 manual, pp. 9-4 and 9-27): the request is raised once,
 * and the flag goes when the core has taken it.
 */
static void timer_irq(SonicHDSPDSPState *s, unsigned n, unsigned field)
{
    static const struct { uint32_t flag, enable; unsigned vec; } src[2] = {
        { TCSR_TCF, TCSR_TCIE, 0x24 }, { TCSR_TOF, TCSR_TOIE, 0x26 },
    };
    SonicDspTimer *t = &s->timer[n];

    for (unsigned k = 0; k < 2; k++) {
        uint32_t vec = src[k].vec + 4 * n;
        bool want = (t->tcsr & src[k].enable) && (t->tcsr & src[k].flag) &&
                    field;

        if (t->irq_out & (1u << k)) {
            if (!want) {
                dsp_irq_lower(s, vec);
                t->irq_out &= ~(1u << k);
            } else if (!dsp_irq_pending(s, vec)) {
                t->tcsr &= ~src[k].flag;        /* taken: the flag clears */
                t->irq_out &= ~(1u << k);
            }
        } else if (want) {
            dsp_irq_raise(s, vec, field - 1);
            t->irq_out |= 1u << k;
        }
    }
}

/*
 * Every input of the level requests below, so a repeat can be skipped. A
 * status flag counts only while its interrupt is enabled: a DMA-driven port
 * toggles them every slot without changing any request.
 */
static uint32_t irq_inputs(SonicHDSPDSPState *s)
{
    uint32_t k = (1u << 31) | (s->ipr_p & 0x3f);

    for (unsigned n = 0; n < SONIC_DSP_NESSI; n++) {
        const SonicDspEssi *e = &s->essi[n];
        uint32_t b = (((e->crb & CRB_RIE) && (e->ssisr & SSISR_RDF)) ? 1 : 0) |
                     (((e->crb & CRB_TIE) && (e->ssisr & SSISR_TDE)) ? 2 : 0) |
                     (((e->crb & CRB_REIE) && (e->ssisr & SSISR_ROE)) ? 4 : 0) |
                     (((e->crb & CRB_TEIE) && (e->ssisr & SSISR_TUE)) ? 8 : 0);

        k |= b << (6 + 4 * n);
    }
    return k | ((s->dctr & DCTR_SRIE) ? 1u << 22 : 0) |
           ((s->dctr & DCTR_STIE) ? 1u << 23 : 0) |
           (dsp_srrq(s) ? 1u << 24 : 0) | (dsp_strq(s) ? 1u << 25 : 0);
}

/* A timer has a request raised, or an enabled flag to raise one for. */
static bool timer_irq_busy(const SonicDspTimer *t)
{
    return t->irq_out || ((t->tcsr & TCSR_TCIE) && (t->tcsr & TCSR_TCF)) ||
           ((t->tcsr & TCSR_TOIE) && (t->tcsr & TCSR_TOF));
}

/* Recompute the ESSI and host port requests. */
static void dsp_update_levels(SonicHDSPDSPState *s, unsigned hpl)
{
    for (unsigned n = 0; n < SONIC_DSP_NESSI; n++) {
        SonicDspEssi *e = &s->essi[n];
        unsigned pl = (s->ipr_p >> (2 + 2 * n)) & 3;
        uint32_t base = 0x30 + 0x10 * n;

        /* With an exception pending only the exception vector is taken. */
        bool rx_exc = (e->crb & CRB_REIE) && (e->ssisr & SSISR_ROE);
        bool tx_exc = (e->crb & CRB_TEIE) && (e->ssisr & SSISR_TUE);

        dsp_irq_level(s, base + 0x00, pl, (e->crb & CRB_RIE) &&
                      (e->ssisr & SSISR_RDF) && !rx_exc);
        dsp_irq_level(s, base + 0x02, pl, rx_exc);
        dsp_irq_level(s, base + 0x06, pl, (e->crb & CRB_TIE) &&
                      (e->ssisr & SSISR_TDE) && !tx_exc);
        dsp_irq_level(s, base + 0x08, pl, tx_exc);
    }
    dsp_irq_level(s, 0x6a, hpl, (s->dctr & DCTR_SRIE) && dsp_srrq(s));
    dsp_irq_level(s, 0x6e, hpl, (s->dctr & DCTR_STIE) && dsp_strq(s));
}

/* Recompute every level-triggered request from the peripheral state. */
static void dsp_update_irqs(SonicHDSPDSPState *s)
{
    unsigned hpl = s->ipr_p & 3, tpl = (s->ipr_p >> 8) & 3;
    uint32_t key = irq_inputs(s);

    if (key != s->irq_key) {
        s->irq_key = key;
        qatomic_inc(&s->hub->dsp_level_updates);
        dsp_update_levels(s, hpl);
    }
    for (unsigned n = 0; n < SONIC_DSP_NTIMER; n++) {
        if (timer_irq_busy(&s->timer[n])) {
            timer_irq(s, n, tpl);
        }
    }
}

/*
 * A host command: HV gives the vector (twice its value), HNMI makes it
 * non-maskable and ignores HCIE. The request is taken once; the pending
 * flag clears when the core takes it, which dsp_post_run notices.
 */
static void dsp_hc_raise(SonicHDSPDSPState *s)
{
    uint32_t vec = s->hcvr & 0xfe;
    unsigned hpl = s->ipr_p & 3;

    if (!(s->hcvr & HCVR_HC) || s->hc_raised) {
        return;
    }
    if (s->hcvr & HCVR_HNMI) {
        dsp_irq_raise(s, vec, 3);
        s->hc_raised = 1;
    } else if ((s->dctr & DCTR_HCIE) && hpl) {
        dsp_irq_raise(s, vec, hpl - 1);
        s->hc_raised = 1;
    }
}

static void dsp_hc_check(SonicHDSPDSPState *s)
{
    if (s->hc_raised && !dsp_irq_pending(s, s->hcvr & 0xfe)) {
        s->hc_raised = 0;
        s->hcvr &= ~HCVR_HC;        /* cleared by the interrupt logic */
    }
}

/* ------------------------------------------------------------------ */
/* Memory                                                             */
/* ------------------------------------------------------------------ */

/* A DMA access: on-chip arrays first, then the same path the core uses. */
static uint32_t dsp_mem_read(SonicHDSPDSPState *s, unsigned space,
                             uint32_t addr)
{
    const uint32_t *mem[3] = { s->xmem, s->ymem, s->pmem };
    static const uint32_t words[3] = {
        SONIC_DSP_XMEM_WORDS, SONIC_DSP_YMEM_WORDS, SONIC_DSP_PMEM_WORDS,
    };

    if (addr < words[space]) {
        return mem[space][addr];
    }
    return dsp_ext_read(s, space, addr);
}

static void dsp_mem_write(SonicHDSPDSPState *s, unsigned space, uint32_t addr,
                          uint32_t val)
{
    uint32_t *mem[3] = { s->xmem, s->ymem, s->pmem };
    static const uint32_t words[3] = {
        SONIC_DSP_XMEM_WORDS, SONIC_DSP_YMEM_WORDS, SONIC_DSP_PMEM_WORDS,
    };

    if (s->jit && (space == DSP56300_SPACE_P ||
                   addr - SONIC_DSP_EXT_BASE < SONIC_DSP_EXT_WORDS)) {
        /*
         * Through the core, which notes the change for its code cache; X
         * and Y share the external array with P.
         */
        dsp_core_p_write(s, addr, val);
        return;
    }
    if (addr < words[space]) {
        mem[space][addr] = val & 0xffffff;
        return;
    }
    dsp_ext_write(s, space, addr, val);
}

/* ------------------------------------------------------------------ */
/* ESSI                                                               */
/* ------------------------------------------------------------------ */

static unsigned essi_wl(const SonicDspEssi *e)
{
    switch ((e->cra >> CRA_WL_SHIFT) & 7) {
    case 0:
        return 8;
    case 1:
        return 12;
    case 2:
        return 16;
    case 4:
        LOG_UNIMP_ONCE("sgi-sonic-hdsp: ESSI 32-bit words\n");
        /* fall through */
    default:
        return 24;
    }
}

/* Bit n of the result: transmitter n is enabled. */
static uint32_t essi_te(const SonicDspEssi *e)
{
    return ((e->crb & CRB_TE0) ? 1 : 0) | ((e->crb & CRB_TE1) ? 2 : 0) |
           ((e->crb & CRB_TE2) ? 4 : 0);
}

/* Where a word an ESSI shifts out goes, and where its input comes from. */
static void essi_link_tx(SonicHDSPDSPState *s, unsigned essi, uint32_t word,
                         unsigned wl, int slot)
{
    SonicHDSPState *h = s->hub;

    if (s->index == 2 && essi == 0 && h->box) {
        sonic_ada8824_tx(h->box, word, wl, slot);
    } else if (essi == 1 && h->essi1_chain &&
               s->index + 1 < SONIC_HDSP_NUM_DSP) {
        SonicHDSPDSPState *next = h->dsp[s->index + 1];

        dsp_lock(next);
        next->essi[1].in_word = word << (24 - wl);
        next->essi[1].in_valid = 1;
        dsp_unlock(next);
    }
}

static bool essi_link_rx(SonicHDSPDSPState *s, unsigned essi, uint32_t *word,
                         unsigned wl)
{
    SonicHDSPState *h = s->hub;
    SonicDspEssi *e = &s->essi[essi];

    if (s->index == 2 && essi == 0 && h->box) {
        return sonic_ada8824_rx(h->box, word, wl);
    }
    if (essi == 1 && h->essi1_chain) {
        dsp_exact_sync(s);      /* the neighbour's frame at this time first */
        if (e->in_valid) {
            e->in_valid = 0;
            *word = e->in_word >> (24 - wl);
            return true;
        }
        return false;       /* chained: only what the neighbour sent */
    }
    if (wl == 24) {
        /*
         * Audio clocks come from the board and never stop; unlinked input
         * is silence.
         */
        *word = 0;
        return true;
    }
    return false;
}

static void dma_service(SonicHDSPDSPState *s);

static void essi_slot(SonicHDSPDSPState *s, unsigned n, unsigned slot)
{
    dsp_exact_wake_now(s);
    SonicDspEssi *e = &s->essi[n];
    unsigned wl = essi_wl(e);
    bool network = e->crb & CRB_MOD;
    uint32_t mask = (e->tsma & 0xffff) | ((e->tsmb & 0xffff) << 16);
    uint32_t rmask = (e->rsma & 0xffff) | ((e->rsmb & 0xffff) << 16);
    uint32_t te = essi_te(e);

    if (te) {
        e->ssisr &= ~SSISR_TFS;
        if (slot == 0) {
            e->ssisr |= SSISR_TFS;
        }
        if (network && !((mask >> slot) & 1)) {
            e->ssisr |= SSISR_TDE;          /* an inactive slot */
        } else if (e->tsr_skip) {
            e->tsr_skip = 0;
            e->ssisr |= SSISR_TDE;
        } else {
            if ((e->tx_written & te) != te) {
                e->ssisr |= SSISR_TUE;      /* the old word goes out again */
                e->sr_read = 0;
            }
            if (te & ~1u) {
                LOG_UNIMP_ONCE("sgi-sonic-hdsp: ESSI transmitters 1 and 2 "
                               "are not modelled\n");
            }
            essi_link_tx(s, n, (e->tx[0] >> (24 - wl)) & ((1u << wl) - 1), wl,
                         network ? (int)slot : -1);
            e->tx_written = 0;
            e->ssisr |= SSISR_TDE;
        }
    }
    if ((e->crb & CRB_RE) && (!network || ((rmask >> slot) & 1))) {
        uint32_t w;

        if (essi_link_rx(s, n, &w, wl)) {
            if (e->ssisr & SSISR_RDF) {
                e->ssisr |= SSISR_ROE;
                e->sr_read = 0;
            } else {
                e->rx = (w << (24 - wl)) & 0xffffff;
                e->ssisr |= SSISR_RDF;
            }
            e->ssisr = (e->ssisr & ~SSISR_RFS) | (slot ? 0 : SSISR_RFS);
        }
    }
    dsp_update_irqs(s);
    dma_service(s);
}

/* A port clocked from outside with nothing linked transfers nothing. */
static bool essi_idle(const SonicHDSPDSPState *s, unsigned n,
                      const SonicDspEssi *e)
{
    return s->index != 2 && !(n == 1 && s->hub->essi1_chain) &&
           !(e->crb & (CRB_SCKD | CRB_SCD2));
}

/* One frame sync: every active slot of both ports. */
static void essi_frame(SonicHDSPDSPState *s)
{
    for (unsigned n = 0; n < SONIC_DSP_NESSI; n++) {
        SonicDspEssi *e = &s->essi[n];

        if (!essi_te(e) && !(e->crb & CRB_RE)) {
            continue;
        }
        if (essi_idle(s, n, e)) {
            continue;
        }
        if (e->crb & CRB_MOD) {
            continue;       /* network mode runs slot by slot, essi_slot_due */
        }
        essi_slot(s, n, 0);
    }
}

/* Network mode: DC+1 slots a frame, TFS/RFS in slot 0 (UM 7.3). */
static bool essi_net(const SonicDspEssi *e)
{
    return (e->crb & CRB_MOD) && (essi_te(e) || (e->crb & CRB_RE));
}

/*
 * On-demand mode (DC = 0), synchronous or not: a frame starts on a transmit
 * write and an empty transmitter never underruns (UM 7.4.1).
 */
static bool essi_ondemand(const SonicDspEssi *e)
{
    return (e->crb & CRB_MOD) && !((e->cra >> CRA_DC_SHIFT) & 0x1f) &&
           essi_te(e);
}

static bool essi_od_pending(const SonicDspEssi *e)
{
    return (e->tx_written & essi_te(e)) || e->tsr_skip;
}

static int64_t essi_slot_ns_calc(const SonicHDSPState *h,
                                 const SonicDspEssi *e)
{
    unsigned slots = ((e->cra >> CRA_DC_SHIFT) & 0x1f) + 1;
    int64_t ns;

    if (e->crb & CRB_SCKD) {
        unsigned div = 2 * ((e->cra & CRA_PM_MASK) + 1) *
                       ((e->cra & CRA_PSR) ? 1 : 8);

        ns = muldiv64((uint64_t)essi_wl(e) * div, NANOSECONDS_PER_SECOND,
                      h->dsp_clock);
    } else if (essi_ondemand(e)) {
        /* A word clocks out at the board's bit clock, 256 * fs (inferred). */
        ns = muldiv64(essi_wl(e), NANOSECONDS_PER_SECOND,
                      256ull * h->sample_rate);
    } else {
        ns = muldiv64(1, NANOSECONDS_PER_SECOND,
                      (uint64_t)h->sample_rate * slots);
    }
    return MAX(ns, 1);
}

/* A slot's length changes only with these, and the division is not free. */
static int64_t essi_slot_ns(const SonicHDSPState *h, SonicDspEssi *e)
{
    uint32_t key[4] = { e->cra, e->crb, h->sample_rate, h->dsp_clock };

    if (memcmp(key, e->slot_ns_key, sizeof(key))) {
        e->slot_ns = essi_slot_ns_calc(h, e);
        memcpy(e->slot_ns_key, key, sizeof(key));
    }
    return e->slot_ns;
}

/* The earliest start of one DSP's next network slot (arming new ones at @t). */
static int64_t essi_next_slot_one(SonicHDSPDSPState *s, int64_t t)
{
    int64_t next = INT64_MAX;

    for (unsigned k = 0; k < SONIC_DSP_NESSI; k++) {
        SonicDspEssi *e = &s->essi[k];

        if (s->in_reset || s->boot != SONIC_DSP_BOOT_RUN ||
            !essi_net(e) || essi_idle(s, k, e)) {
            e->slot_armed = 0;
            continue;
        }
        if (essi_ondemand(e) && !essi_od_pending(e)) {
            e->slot_armed = 0;          /* no data written, no frame */
            continue;
        }
        if (!e->slot_armed) {
            e->slot_armed = 1;
            e->slot_idx = 0;
            e->slot_next = t + essi_slot_ns(s->hub, e);
        }
        next = MIN(next, e->slot_next);
    }
    return next;
}

static int64_t essi_next_slot(SonicHDSPState *h, int64_t t)
{
    int64_t next = INT64_MAX;

    for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
        if (h->dsp[n]) {
            next = MIN(next, essi_next_slot_one(h->dsp[n], t));
        }
    }
    return next;
}

/* Start every network slot of one DSP due by @t; returns how many. */
static unsigned essi_slots_fire_one(SonicHDSPDSPState *s, int64_t t)
{
    unsigned fired = 0;

    for (unsigned k = 0; k < SONIC_DSP_NESSI; k++) {
        SonicDspEssi *e = &s->essi[k];

        while (e->slot_armed && e->slot_next <= t && essi_net(e)) {
            unsigned slots = ((e->cra >> CRA_DC_SHIFT) & 0x1f) + 1;
            unsigned idx = e->slot_idx % slots;

            e->slot_idx = (idx + 1) % slots;
            e->slot_next += essi_slot_ns(s->hub, e);
            if (essi_ondemand(e)) {
                e->slot_armed = 0;      /* the next word starts a frame */
            }
            essi_slot(s, k, idx);
            fired++;
        }
    }
    return fired;
}

static unsigned essi_slots_fire(SonicHDSPState *h, int64_t t)
{
    unsigned fired = 0;

    for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
        if (h->dsp[n]) {
            fired += essi_slots_fire_one(h->dsp[n], t);
        }
    }
    return fired;
}

/* Port C data (UM p. 7-33); ESSI0's PC1 reads high, its driver is unknown. */
#define ESSI_PC1_PIN    0x02

static uint32_t essi_pdr_read(SonicHDSPDSPState *s, unsigned n,
                              const SonicDspEssi *e)
{
    uint32_t gpio = ~e->pcr & 0x3f, in = gpio & ~e->prr;

    return (e->pdr & ~in) | (n == 0 ? (ESSI_PC1_PIN & in) : 0);
}

static uint32_t essi_read(SonicHDSPDSPState *s, unsigned n, unsigned off)
{
    SonicDspEssi *e = &s->essi[n];
    uint32_t v;

    switch (off) {
    case 0x8:
        v = e->rx;
        e->ssisr &= ~SSISR_RDF;
        if (e->sr_read) {
            e->ssisr &= ~SSISR_ROE;
        }
        dsp_update_irqs(s);
        return v;
    case 0x7:
        e->sr_read = 1;
        return e->ssisr;
    case 0xc:
    case 0xb:
    case 0xa:
        return e->tx[0xc - off];
    case 0x9:
        return 0;                       /* TSR is write-only */
    case 0x6:
        return e->crb;
    case 0x5:
        return e->cra;
    case 0x4:
        return e->tsma;
    case 0x3:
        return e->tsmb;
    case 0x2:
        return e->rsma;
    case 0x1:
        return e->rsmb;
    case 0xf:
        return e->pcr;
    case 0xe:
        return e->prr;
    case 0xd:
        return essi_pdr_read(s, n, e);
    default:
        qemu_log_mask(LOG_UNIMP, "sgi-sonic-hdsp: DSP %u ESSI%u read of "
                      "offset 0x%x\n", s->index, n, off);
        return 0;
    }
}

static void essi_write(SonicHDSPDSPState *s, unsigned n, unsigned off,
                       uint32_t val)
{
    SonicDspEssi *e = &s->essi[n];
    uint32_t old_te = essi_te(e);

    val &= 0xffffff;
    switch (off) {
    case 0xc:
    case 0xb:
    case 0xa:
        e->tx[0xc - off] = val;
        e->tx_written |= 1u << (0xc - off);
        if ((e->tx_written & essi_te(e)) == essi_te(e)) {
            e->ssisr &= ~SSISR_TDE;
            if (e->sr_read) {
                e->ssisr &= ~SSISR_TUE;
            }
        }
        break;
    case 0x9:
        e->tsr_skip = 1;
        e->ssisr &= ~SSISR_TDE;
        if (e->sr_read) {
            e->ssisr &= ~SSISR_TUE;
        }
        break;
    case 0x6:
        e->crb = val;
        if (essi_te(e) && !old_te) {
            e->ssisr |= SSISR_TDE;          /* an empty register to fill */
        } else if (!essi_te(e)) {
            e->ssisr &= ~(SSISR_TDE | SSISR_TUE | SSISR_TFS);
            e->tx_written = 0;
        }
        if (!(e->crb & CRB_RE)) {
            e->ssisr &= ~(SSISR_RDF | SSISR_ROE | SSISR_RFS);
        }
        break;
    case 0x5:
        e->cra = val;
        break;
    case 0x4:
        e->tsma = val;
        break;
    case 0x3:
        e->tsmb = val;
        break;
    case 0x2:
        e->rsma = val;
        break;
    case 0x1:
        e->rsmb = val;
        break;
    case 0xf:
        e->pcr = val;
        break;
    case 0xe:
        e->prr = val;
        break;
    case 0xd:
        e->pdr = val;
        break;
    case 0x8:
    case 0x7:
        break;                              /* read-only */
    default:
        qemu_log_mask(LOG_UNIMP, "sgi-sonic-hdsp: DSP %u ESSI%u write of "
                      "offset 0x%x\n", s->index, n, off);
        break;
    }
    dsp_update_irqs(s);
    dma_service(s);
}

/* ------------------------------------------------------------------ */
/* DMA                                                                */
/* ------------------------------------------------------------------ */

/* Whether the request source in a DRS field is asserting. */
static bool dma_request(SonicHDSPDSPState *s, unsigned drs)
{
    switch (drs) {
    case 0x0a:
        return s->essi[0].ssisr & SSISR_RDF;
    case 0x0b:
        return s->essi[0].ssisr & SSISR_TDE;
    case 0x0c:
        return s->essi[1].ssisr & SSISR_RDF;
    case 0x0d:
        return s->essi[1].ssisr & SSISR_TDE;
    case 0x10:
    case 0x11:
    case 0x12:
        return s->timer[drs - 0x10].tcsr & TCSR_TCF;
    case 0x1c:
        return dsp_srrq(s);
    case 0x1e:
        return dsp_strq(s);
    default:
        LOG_UNIMP_ONCE("sgi-sonic-hdsp: DMA request source 0x%x\n", drs);
        return false;
    }
}

static void dma_done(SonicHDSPDSPState *s, unsigned ch)
{
    SonicDspDma *d = &s->dma[ch];
    unsigned dtm = (d->dcr >> 19) & 7;
    unsigned field = (s->ipr_c >> (12 + 2 * ch)) & 3;

    d->blk_active = 0;
    s->dtd |= 1u << ch;
    if (dtm < 4) {
        d->dcr &= ~DCR_DE;
    }
    if ((d->dcr & DCR_DIE) && field) {
        dsp_irq_raise(s, 0x18 + 2 * ch, field - 1);
    }
}

/*
 * Counter mode B (FM 10.5.3.2): a block is (DCOH + 1) * (DCOL + 1)
 * transfers.
 */
static void dma_word_2d(SonicHDSPDSPState *s, unsigned ch, unsigned smode,
                        unsigned dmode)
{
    SonicDspDma *d = &s->dma[ch];
    uint32_t dcol = d->dco & 0xfff, dcoh = d->dco >> 12;
    bool step_one = dcol > 0;

    if (smode < 4) {
        d->dsr = (d->dsr + (step_one ? 1 : s->dor[smode])) & 0xffffff;
    } else if (smode == 5) {
        d->dsr = (d->dsr + 1) & 0xffffff;
    }
    if (dmode < 4) {
        d->ddr = (d->ddr + (step_one ? 1 : s->dor[dmode])) & 0xffffff;
    } else if (dmode == 5) {
        d->ddr = (d->ddr + 1) & 0xffffff;
    }
    if (dcol) {
        d->dco--;
    } else if (dcoh) {
        d->dco = ((dcoh - 1) << 12) | (d->dco_init & 0xfff);
    } else {
        d->dco = d->dco_init;
        dma_done(s, ch);
    }
}

static void dma_word(SonicHDSPDSPState *s, unsigned ch)
{
    SonicDspDma *d = &s->dma[ch];
    unsigned sspace = d->dcr & 3, dspace = (d->dcr >> 2) & 3;
    unsigned dam = (d->dcr >> 4) & 0x3f;
    unsigned smode = dam & 7, dmode = (dam >> 3) & 7;
    uint32_t val;

    if (sspace == 3 || dspace == 3) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-sonic-hdsp: DSP %u DMA channel "
                      "%u uses a reserved memory space\n", s->index, ch);
        d->dcr &= ~DCR_DE;
        return;
    }
    if (d->dcr & (1u << 10)) {
        LOG_UNIMP_ONCE("sgi-sonic-hdsp: DMA three-dimensional addressing\n");
    }
    if (smode > 5 || dmode > 5) {
        LOG_UNIMP_ONCE("sgi-sonic-hdsp: reserved DMA address mode\n");
    }
    val = dsp_mem_read(s, sspace, d->dsr);
    dsp_mem_write(s, dspace, d->ddr, val);
    if (smode < 4 || dmode < 4) {
        dma_word_2d(s, ch, smode, dmode);
        return;
    }
    /* Counter mode A: no update (4) and postincrement by 1 (5). */
    if (smode == 5) {
        d->dsr = (d->dsr + 1) & 0xffffff;
    }
    if (dmode == 5) {
        d->ddr = (d->ddr + 1) & 0xffffff;
    }
    if (d->dco) {
        d->dco--;
    } else {
        d->dco = d->dco_init;
        dma_done(s, ch);
    }
}

/* Move words for every channel whose trigger is asserting. */
static void dma_service(SonicHDSPDSPState *s)
{
    bool moved = false;

    if (s->dma_busy) {
        return;             /* a write made by DMA: the loop sees it */
    }
    s->dma_busy = 1;
    for (unsigned guard = 0; guard < 1u << 16; guard++) {
        bool progress = false;

        for (unsigned ch = 0; ch < SONIC_DSP_NDMA; ch++) {
            SonicDspDma *d = &s->dma[ch];
            unsigned dtm = (d->dcr >> 19) & 7;
            bool go;

            if (!(d->dcr & DCR_DE)) {
                continue;
            }
            if (dtm == 3 || d->blk_active) {
                go = true;
            } else {
                go = dma_request(s, (d->dcr >> 11) & 0x1f);
            }
            if (!go) {
                continue;
            }
            if (dtm == 0 || dtm == 4) {
                d->blk_active = 1;
            }
            if (!d->blk_active && ((d->dcr >> 11) & 0x1f) >= 0x10 &&
                ((d->dcr >> 11) & 0x1f) <= 0x12) {
                /* A timer's compare flag is the request; serving clears it. */
                s->timer[((d->dcr >> 11) & 0x1f) - 0x10].tcsr &= ~TCSR_TCF;
            }
            if (dtm == 6 || dtm == 7) {
                d->dcr &= ~DCR_DE;      /* reserved transfer mode */
                continue;
            }
            dma_word(s, ch);
            progress = true;
            moved = true;
        }
        if (!progress) {
            break;
        }
    }
    s->dma_busy = 0;
    if (moved) {
        dsp_update_irqs(s);     /* a transfer changed flags and counts */
    }
}

/* ------------------------------------------------------------------ */
/* Timers                                                             */
/* ------------------------------------------------------------------ */

/* An edge on IRQA to IRQD: only negative-edge pins are driven (UM p. 4-15). */
static void dsp_irq_pin_edge(SonicHDSPDSPState *s, unsigned pin)
{
    unsigned field = (s->ipr_c >> (3 * pin)) & 7;

    if (!(field & 3)) {
        return;
    }
    if (!(field & 4)) {
        LOG_UNIMP_ONCE("sgi-sonic-hdsp: level-triggered external interrupt\n");
        return;
    }
    dsp_irq_raise(s, 0x10 + 2 * pin, (field & 3) - 1);
}

/* A timer in GPIO output mode drives its pin from the data bit. */
static bool timer_tio_level(uint32_t tcsr)
{
    bool gpio_out = !((tcsr >> 4) & 0xf) && (tcsr & TCSR_DIR);

    return gpio_out && (!!(tcsr & TCSR_DO) != !!(tcsr & TCSR_INV));
}

static void timer_line(SonicDspTimer *t, SonicHDSPDSPState *s, unsigned n)
{
    SonicHDSPState *h = s->hub;
    bool gpio_out = !((t->tcsr >> 4) & 0xf) && (t->tcsr & TCSR_DIR);
    bool level;
    uint8_t old;

    /* Only timer 0's output reaches the board: the interrupt-out line. */
    if (n != 0 || !gpio_out) {
        return;
    }
    level = !!(t->tcsr & TCSR_DO) != !!(t->tcsr & TCSR_INV);
    if (level) {
        old = qatomic_fetch_or(&h->glue_intreq, 1u << s->index);
    } else {
        old = qatomic_fetch_and(&h->glue_intreq, ~(1u << s->index));
    }
    if (!!(old & (1u << s->index)) != level) {
        dsp_hub_irq(h);
    }
}

/* Count events: one per two core cycles, as TCSR[PCE] = 0 selects CLK/2. */
static void timer_advance(SonicHDSPDSPState *s, unsigned n, uint64_t events)
{
    SonicDspTimer *t = &s->timer[n];
    unsigned mode = (t->tcsr >> 4) & 0xf;

    if (!(t->tcsr & TCSR_TE)) {
        return;
    }
    if (mode > 2 || (t->tcsr & TCSR_PCE)) {
        LOG_UNIMP_ONCE("sgi-sonic-hdsp: timer mode %u or the prescaler clock\n",
                       mode);
        return;
    }
    for (unsigned guard = 0; events && guard < 1u << 20; guard++) {
        uint64_t to_cmp = ((t->tcpr - t->tcr) & 0xffffff) + 1;
        uint64_t to_ovf = (0xffffff - t->tcr) + 1;
        uint64_t e = MIN(events, MIN(to_cmp, to_ovf));

        events -= e;
        if (e < to_cmp && e < to_ovf) {
            t->tcr = (t->tcr + e) & 0xffffff;
            break;
        }
        if (e == to_cmp) {
            t->tcsr |= TCSR_TCF;
            t->tcr = (t->tcsr & TCSR_TRM) ? t->tlr : (t->tcr + e) & 0xffffff;
            dsp_update_irqs(s);
            dma_service(s);     /* a request lasts until it is served */
        }
        if (e == to_ovf) {
            t->tcsr |= TCSR_TOF;
            t->tcr = 0;
        }
    }
}

static uint32_t timer_read(SonicHDSPDSPState *s, unsigned n, unsigned reg)
{
    SonicDspTimer *t = &s->timer[n];

    dsp_exact_timers(s);
    s->exact_timer_read = true;
    s->timer_read_cc = s->jit ? sonic_dsp_jit_cycles(s->jit) : 0;

    switch (reg) {
    case 0:
        return t->tcsr;
    case 1:
        return t->tlr;
    case 2:
        return t->tcpr;
    default:
        return t->tcr;
    }
}

static void timer_write(SonicHDSPDSPState *s, unsigned n, unsigned reg,
                        uint32_t val)
{
    SonicDspTimer *t = &s->timer[n];

    dsp_exact_timers(s);
    val &= 0xffffff;
    switch (reg) {
    case 0: {
        uint32_t old = t->tcsr;
        uint32_t flags = old & (TCSR_TCF | TCSR_TOF);

        flags &= ~(val & (TCSR_TCF | TCSR_TOF));    /* write one to clear */
        t->tcsr = (val & ~(TCSR_TCF | TCSR_TOF)) | flags;
        if ((t->tcsr & TCSR_TE) && !(old & TCSR_TE)) {
            t->tcr = t->tlr;                        /* enabling clears */
        } else if (!(t->tcsr & TCSR_TE)) {
            t->tcsr &= ~(TCSR_TCF | TCSR_TOF);
        }
        timer_line(t, s, n);
        if (n == 1 && s->index == 0 && !timer_tio_level(old) &&
            timer_tio_level(t->tcsr) && s->hub->dsp[3]) {
            /* TIO1's rising edge is taken as IRQC's edge (inferred, see */
            /* the page). */
            dsp_exact_sync(s);
            dsp_lock(s->hub->dsp[3]);
            s->hub->dsp[3]->exact_at = dsp_exact_now(s);    /* DSP 0's time */
            dsp_irq_pin_edge(s->hub->dsp[3], 2);
            s->hub->dsp[3]->exact_at = 0;
            dsp_unlock(s->hub->dsp[3]);
        }
        break;
    }
    case 1:
        t->tlr = val;
        break;
    case 2:
        t->tcpr = val;
        break;
    default:
        t->tcr = val;
        break;
    }
    dsp_update_irqs(s);
    dma_service(s);
}

/* ------------------------------------------------------------------ */
/* HI32, DSP side                                                     */
/* ------------------------------------------------------------------ */

static uint32_t dsp_hstr(SonicHDSPDSPState *s)
{
    uint32_t v = 0;

    if (!s->tx_count) {
        v |= HSTR_TRDY;
    }
    if (s->tx_count < SONIC_DSP_FIFO_DEPTH) {
        v |= HSTR_HTRQ;
    }
    if (s->rx_count) {
        v |= HSTR_HRRQ;
    }
    v |= s->dctr & 0x78;        /* HINT, then HF5 to HF3 */
    return v;
}

static uint32_t dsp_dsr(SonicHDSPDSPState *s)
{
    uint32_t v = 0;

    if ((s->dctr >> DCTR_HM_SHIFT) & 7) {
        v |= 1u << 23;                      /* HACT */
    }
    v |= s->hctr & 0x38;                    /* HF2 to HF0 */
    if (dsp_srrq(s)) {
        v |= 1u << 2;
    }
    if (dsp_strq(s)) {
        v |= 1u << 1;
    }
    if (s->hcvr & HCVR_HC) {
        v |= 1u << 0;                       /* HCP */
    }
    return v;
}

static uint32_t dsp_host_to_dsp_pop(SonicHDSPDSPState *s)
{
    uint32_t v = 0;

    if (s->tx_count) {
        v = s->tx_fifo[0];
        memmove(s->tx_fifo, s->tx_fifo + 1,
                (--s->tx_count) * sizeof(uint32_t));
        if (s->tx_hold_count) {
            /* A held host write goes in as soon as the FIFO has room. */
            s->tx_fifo[s->tx_count++] = s->tx_hold[0];
            memmove(s->tx_hold, s->tx_hold + 1,
                    (--s->tx_hold_count) * sizeof(uint32_t));
        }
    } else if (s->boot == SONIC_DSP_BOOT_RUN) {
        /* The manual also sets SRRQ here; the model does not (the page). */
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-sonic-hdsp: DSP %u read DRXR "
                      "with the receive FIFO empty\n", s->index);
    }
    return v;
}

static void dsp_dsp_to_host_push(SonicHDSPDSPState *s, uint32_t val)
{
    if (s->rx_count < SONIC_DSP_FIFO_DEPTH) {
        s->rx_fifo[s->rx_count++] = val & 0xffffff;
    } else {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-sonic-hdsp: DSP %u wrote DTXS "
                      "with the transmit FIFO full\n", s->index);
    }
}

/* ------------------------------------------------------------------ */
/* Bootstrap                                                          */
/* ------------------------------------------------------------------ */

static void dsp_boot_finish(SonicHDSPDSPState *s)
{
    uint32_t dctr = s->dctr;

    s->boot = SONIC_DSP_BOOT_RUN;
    dsp_core_reset(s, s->boot_start);
    qatomic_set(&s->dctr, dctr);
    if (s->hub->dsp_threads) {
        qatomic_set(&s->parked, false);     /* the i960 waits for it now */
        qemu_cond_signal(&s->wake);
    }
}

/*
 * Mode C, as the bootstrap listing in the DSP56301 manual (appendix A) does
 * it: a word count, a start address, then one program word per host word
 * into program memory from that address; HF0 set with the FIFO empty ends
 * the load early. It runs as the host's words arrive, which is faster than
 * the ROM loop could take them.
 */
static void dsp_boot_step(SonicHDSPDSPState *s)
{
    while (s->boot != SONIC_DSP_BOOT_RUN) {
        uint32_t w;

        if (!s->tx_count) {
            if (s->boot == SONIC_DSP_BOOT_DATA && (s->hctr & HCTR_HF0)) {
                dsp_boot_finish(s);
            }
            return;
        }
        w = dsp_host_to_dsp_pop(s) & 0xffffff;
        switch (s->boot) {
        case SONIC_DSP_BOOT_COUNT:
            s->boot_count = w;
            s->boot = SONIC_DSP_BOOT_ADDR;
            break;
        case SONIC_DSP_BOOT_ADDR:
            s->boot_next = s->boot_start = w;
            s->boot = SONIC_DSP_BOOT_DATA;
            if (!s->boot_count) {
                dsp_boot_finish(s);
            }
            break;
        default:
            dsp_mem_write(s, DSP56300_SPACE_P, s->boot_next, w);
            s->boot_next = (s->boot_next + 1) & 0xffffff;
            if (!--s->boot_count) {
                dsp_boot_finish(s);
            }
            break;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Peripheral registers (X:$FFFF80 and up)                            */
/* ------------------------------------------------------------------ */

/* Registers that only store, because nothing on the card depends on them. */
static bool periph_stored(uint32_t a)
{
    return (a >= 0xffff82 && a <= 0xffff83) ||      /* timer prescaler */
           (a >= 0xffff93 && a <= 0xffff9f) ||      /* SCI and port E */
           (a >= 0xffffc6 && a <= 0xffffc8) ||      /* DPCR, DPMC, DPAR */
           a == 0xffffca ||                         /* DPSR */
           a == 0xffffce || a == 0xffffcf ||        /* host port GPIO */
           (a >= 0xfffff5 && a <= 0xfffffd);        /* IDR, BIU, PLL */
}

static uint32_t periph_read(SonicHDSPDSPState *s, uint32_t a)
{
    if (a >= 0xffffa1 && a <= 0xffffaf) {
        return essi_read(s, 1, a - 0xffffa0);
    }
    if (a >= 0xffffb1 && a <= 0xffffbf) {
        return essi_read(s, 0, a - 0xffffb0);
    }
    if (a >= 0xffff84 && a <= 0xffff8f) {
        return timer_read(s, (0xffff8f - a) / 4, (0xffff8f - a) % 4);
    }
    if (a >= 0xffffd8 && a <= 0xffffef) {
        SonicDspDma *d = &s->dma[(0xffffef - a) / 4];

        switch ((a - 0xffffd8) % 4) {
        case 0:
            return d->dcr;
        case 1:
            return d->dco;
        case 2:
            return d->ddr;
        default:
            return d->dsr;
        }
    }
    switch (a) {
    case 0xfffff4:
        return s->dtd;                  /* DSTR: no transfer in progress */
    case 0xfffff3:
    case 0xfffff2:
    case 0xfffff1:
    case 0xfffff0:
        return s->dor[0xfffff3 - a];
    case 0xffffc5:
        return s->dctr;
    case 0xffffc9:
        return dsp_dsr(s);
    case 0xffffcb: {
        uint32_t v = dsp_host_to_dsp_pop(s);

        dsp_update_irqs(s);
        dma_service(s);
        return v;
    }
    case 0xffffff:
        return s->ipr_c;
    case 0xfffffe:
        return s->ipr_p;
    default:
        break;
    }
    if (periph_stored(a)) {
        return s->periph[a - DSP_PERIPH_BASE];
    }
    qemu_log_mask(LOG_UNIMP, "sgi-sonic-hdsp: DSP %u read of X:0x%06x\n",
                  s->index, a);
    return 0;
}

static void periph_write(SonicHDSPDSPState *s, uint32_t a, uint32_t val)
{
    val &= 0xffffff;
    if (a >= 0xffffa1 && a <= 0xffffaf) {
        essi_write(s, 1, a - 0xffffa0, val);
        return;
    }
    if (a >= 0xffffb1 && a <= 0xffffbf) {
        essi_write(s, 0, a - 0xffffb0, val);
        return;
    }
    if (a >= 0xffff84 && a <= 0xffff8f) {
        timer_write(s, (0xffff8f - a) / 4, (0xffff8f - a) % 4, val);
        return;
    }
    if (a >= 0xffffd8 && a <= 0xffffef) {
        unsigned ch = (0xffffef - a) / 4;
        SonicDspDma *d = &s->dma[ch];

        switch ((a - 0xffffd8) % 4) {
        case 0: {
            uint32_t old = d->dcr;

            d->dcr = val;
            if ((val & DCR_DE) && !(old & DCR_DE)) {
                s->dtd &= ~(1u << ch);
                d->blk_active = 0;
            } else if ((old & DCR_DE) && !(val & DCR_DE) && (val & DCR_DIE)) {
                /* Software stopping a channel interrupts too (DIE). */
                unsigned field = (s->ipr_c >> (12 + 2 * ch)) & 3;

                d->blk_active = 0;
                if (field) {
                    dsp_irq_raise(s, 0x18 + 2 * ch, field - 1);
                }
            }
            break;
        }
        case 1:
            d->dco = d->dco_init = val;
            break;
        case 2:
            d->ddr = val;
            break;
        default:
            d->dsr = val;
            break;
        }
        dma_service(s);
        return;
    }
    switch (a) {
    case 0xfffff3:
    case 0xfffff2:
    case 0xfffff1:
    case 0xfffff0:
        s->dor[0xfffff3 - a] = val;
        return;
    case 0xffffc5:
        qatomic_set(&s->dctr, val & 0x7ff0ff);  /* the i960 reads HINTA */
        qatomic_set(&s->pci_mode,
                    ((s->dctr >> DCTR_HM_SHIFT) & 7) == DCTR_HM_PCI);
        dsp_hc_raise(s);
        dsp_update_irqs(s);
        dma_service(s);
        dsp_hub_irq(s->hub);                /* HINTA goes to the i960 */
        return;
    case 0xffffcd:
        dsp_dsp_to_host_push(s, val);
        dsp_update_irqs(s);
        dma_service(s);
        return;
    case 0xffffcc:
        qemu_log_mask(LOG_UNIMP, "sgi-sonic-hdsp: DSP %u HI32 master "
                      "transmit not modelled\n", s->index);
        return;
    case 0xffffff:
        s->ipr_c = val;
        dsp_update_irqs(s);
        return;
    case 0xfffffe:
        s->ipr_p = val;
        dsp_hc_raise(s);
        dsp_update_irqs(s);
        return;
    default:
        break;
    }
    if (periph_stored(a)) {
        if (a >= 0xffff93 && a <= 0xffff9c) {
            LOG_UNIMP_ONCE("sgi-sonic-hdsp: SCI write of X:0x%06x not "
                           "modelled\n", a);
        }
        s->periph[a - DSP_PERIPH_BASE] = val;
        return;
    }
    qemu_log_mask(LOG_UNIMP, "sgi-sonic-hdsp: DSP %u write of X:0x%06x = "
                  "0x%06x\n", s->index, a, val);
}

static void dsp_periph_reset(void *opaque)
{
    SonicHDSPDSPState *s = opaque;

    s->ipr_c = s->ipr_p = 0;
    memset(s->dma, 0, sizeof(s->dma));
    memset(s->timer, 0, sizeof(s->timer));
    s->dtd = 0x3f;
    for (unsigned n = 0; n < SONIC_DSP_NESSI; n++) {
        SonicDspEssi *e = &s->essi[n];

        memset(e, 0, sizeof(*e));
        e->tsma = e->tsmb = e->rsma = e->rsmb = 0xffff;
    }
    dsp_update_irqs(s);
}

/* ------------------------------------------------------------------ */
/* The core's view of memory                                          */
/* ------------------------------------------------------------------ */

static uint32_t dsp_ext_read(void *opaque, DSP56300Space space, uint32_t addr)
{
    SonicHDSPDSPState *s = opaque;
    uint32_t off = addr - SONIC_DSP_EXT_BASE;

    if (space == DSP56300_SPACE_X && addr >= DSP_PERIPH_BASE) {
        s->read_periph = true;
        s->periph_cc = s->jit ? sonic_dsp_jit_cycles(s->jit) : 0;
        return periph_read(s, addr);
    }
    if (off < SONIC_DSP_EXT_WORDS) {
        return s->ext[off];     /* one array for X, Y and P */
    }
    if (addr - SONIC_DSP_IO_BASE < SONIC_DSP_IO_WORDS) {
        dsp_exact_sync(s);
        dsp_exact_watch(s, (addr - SONIC_DSP_IO_BASE) & 0x7ff);
        /* The card decodes 11 bits: every 0x800 words is the same RAM. */
        return qatomic_read(&s->hub->io_ram[(addr - SONIC_DSP_IO_BASE) &
                                            0x7ff]);
    }
    if (space == DSP56300_SPACE_P && addr >= DSP_BOOT_ROM &&
        addr < DSP_BOOT_ROM + 0xc00) {
        return 0;               /* the ROM's code is the model's own */
    }
    if (s->unbacked_logged++ < 64) {
        qemu_log_mask(LOG_UNIMP, "sgi-sonic-hdsp: DSP %u read of %c:0x%06x\n",
                      s->index, "XYP"[space], addr);
    }
    return 0;
}

static void dsp_ext_write(void *opaque, DSP56300Space space, uint32_t addr,
                          uint32_t val)
{
    SonicHDSPDSPState *s = opaque;
    uint32_t off = addr - SONIC_DSP_EXT_BASE;

    if (space == DSP56300_SPACE_X && addr >= DSP_PERIPH_BASE) {
        periph_write(s, addr, val);
        return;
    }
    if (off < SONIC_DSP_EXT_WORDS) {
        s->ext[off] = val & 0xffffff;
        return;
    }
    if (addr - SONIC_DSP_IO_BASE < SONIC_DSP_IO_WORDS) {
        unsigned w = (addr - SONIC_DSP_IO_BASE) & 0x7ff;

        dsp_exact_sync(s);
        if (qatomic_read(&s->hub->io_ram[w]) != (val & 0xffffff)) {
            dsp_exact_wake_word(s, w);
        }
        qatomic_set(&s->hub->io_ram[w], val & 0xffffff);
        return;
    }
    /* Log the first few off-the-end accesses only. */
    if (s->unbacked_logged++ < 64) {
        qemu_log_mask(LOG_UNIMP, "sgi-sonic-hdsp: DSP %u write of %c:0x%06x "
                      "= 0x%06x\n", s->index, "XYP"[space], addr, val);
    }
}

#ifdef CONFIG_DSP56300_JIT
uint32_t sonic_dsp_ext_read(void *s, unsigned space, uint32_t addr)
{
    return dsp_ext_read(s, space, addr);
}

void sonic_dsp_ext_write(void *s, unsigned space, uint32_t addr, uint32_t val)
{
    dsp_ext_write(s, space, addr, val);
}
#endif

static const DSP56300Ops dsp_ops = {
    .read = dsp_ext_read,
    .write = dsp_ext_write,
    .peripheral_reset = dsp_periph_reset,
};

/* ------------------------------------------------------------------ */
/* The host port on the secondary bus                                 */
/* ------------------------------------------------------------------ */

static void dsp_catch_up_to(SonicHDSPState *h);
static void dsp_run_all_to(SonicHDSPState *h, int64_t until);
static void dsp_advance_one(SonicHDSPDSPState *s, int64_t until);
static int64_t dsp_horizon_raise(SonicHDSPState *h, int64_t t);

/*
 * A host-port access crosses the secondary bus: charge the i960 ~10 PCI
 * clocks.
 */
#define DSP_HOSTPORT_ACCESS_NS  300
/* How long DMA channel 2 waits on a core's FIFO before retrying next slice. */
#define DSP_DMA_WAIT_NS         (50 * 1000)
/* How long an access waits for a core's thread before running it itself. */
#define DSP_WAIT_NS             (500 * 1000)
/* Core time a threaded core runs inline after the i960's host command. */
#define DSP_HC_TAKE_NS          1000
/* How long the i960 waits for the cores before ending its slice. */
#define DSP_BOUND_WAIT_NS       (50 * 1000)
/* Under x-iop-sync the clock outruns the host: never give up on a core. */
#define DSP_BOUND_SYNC_WAIT_NS  (2000LL * 1000 * 1000)

/*
 * Run the cores up to now before a host access, so a bounded poll sees the
 * DSP.
 */
static void dsp_catch_up(SonicHDSPDSPState *s)
{
    SonicHDSPState *h = s->hub;

    dsp_exact_wake_now(s);      /* a host access: wake a parked poller */
    if (sonic_hdsp_iop_caller(h)) {
        sonic_hdsp_dsp_wait_present(h, s);
        h->cpu.insn_cycles += MAX(1, muldiv64(DSP_HOSTPORT_ACCESS_NS,
                                              h->iop_clock,
                                              NANOSECONDS_PER_SECOND));
    }
    if (h->dsp_threads) {
        dsp_advance_one(s, sonic_hdsp_local_ns(h));     /* the access cost */
    } else {
        dsp_catch_up_to(h);
    }
}

/*
 * Let the cores' own threads reach @t, not the main loop: @only, or all.
 * False if one is still behind after @wait_ns of host time.
 */
static bool dsp_wait_threads(SonicHDSPState *h, SonicHDSPDSPState *only,
                             int64_t t, int64_t wait_ns)
{
    int64_t deadline = 0;

    dsp_horizon_raise(h, t);
    for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
        SonicHDSPDSPState *s = only ? only : h->dsp[n];

        if (only && s && !qatomic_read(&s->parked) &&
            qatomic_read(&s->t_ns) < t) {
            qatomic_inc(&h->dsp_access_waits);
        }
        for (unsigned k = 1; s && !qatomic_read(&s->parked) &&
             qatomic_read(&s->t_ns) < t; k++) {
            if (!(k % 64)) {
                int64_t now = get_clock();

                /* The clock can be a system call: read it only once waiting. */
                if (!deadline) {
                    deadline = now + wait_ns;
                } else if (now > deadline) {
                    return false;
                }
            }
            g_thread_yield();
        }
        if (only) {
            break;
        }
    }
    return true;
}

/* Whether every running core has reached @t, waiting a little if not. */
bool sonic_hdsp_dsp_bound(SonicHDSPState *h, int64_t t)
{
    return dsp_wait_threads(h, NULL, t, h->iop_sync ? DSP_BOUND_SYNC_WAIT_NS :
                                                      DSP_BOUND_WAIT_NS);
}

/* How far @t is past the slowest running core. */
int64_t sonic_hdsp_dsp_lead(SonicHDSPState *h, int64_t t)
{
    int64_t lead = 0;

    for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
        SonicHDSPDSPState *s = h->dsp[n];

        if (s && !qatomic_read(&s->parked)) {
            lead = MAX(lead, t - qatomic_read(&s->t_ns));
        }
    }
    return lead;
}

/* A host-port access from the i960, which dsp_catch_up then times. */
static void dsp_access_begin(SonicHDSPDSPState *s)
{
    if (s->hub->dsp_threads) {
        dsp_wait_threads(s->hub, s, sonic_hdsp_local_ns(s->hub), DSP_WAIT_NS);
    }
    dsp_lock(s);
}

static uint64_t dsp_bar_read(void *opaque, hwaddr off, unsigned size)
{
    SonicHDSPDSPState *s = opaque;
    uint32_t v = 0;

    dsp_access_begin(s);
    if (s->in_reset) {
        dsp_unlock(s);
        return UINT32_MAX >> (32 - 8 * size);
    }
    dsp_catch_up(s);
    switch (off & ~3) {
    case 0x10:
        v = s->hctr;
        break;
    case 0x14:
        v = dsp_hstr(s);
        break;
    case 0x18:
        v = s->hcvr;
        break;
    default:
        if (off >= 0x1c) {
            /* Receive data port: the oldest word the DSP wrote. */
            if (s->rx_count) {
                v = s->rx_fifo[0];
                memmove(s->rx_fifo, s->rx_fifo + 1,
                        (--s->rx_count) * sizeof(uint32_t));
                dsp_update_irqs(s);
                dma_service(s);
            } else {
                qemu_log_mask(LOG_GUEST_ERROR, "sgi-sonic-hdsp: host read of "
                              "DSP %u's data port with nothing queued\n",
                              s->index);
            }
        }
        break;
    }
    dsp_unlock(s);
    return v >> ((off & 3) * 8);
}

static void dsp_bar_write(void *opaque, hwaddr off, uint64_t val,
                          unsigned size)
{
    SonicHDSPDSPState *s = opaque;

    dsp_access_begin(s);
    if (s->in_reset) {
        dsp_unlock(s);
        return;
    }
    dsp_catch_up(s);
    switch (off & ~3) {
    case 0x10:
        s->hctr = val;
        dsp_boot_step(s);
        break;
    case 0x14:
        break;                  /* HSTR is read-only from the host */
    case 0x18:
        s->hcvr = (val & 0x80ff);   /* HC, HV and HNMI */
        s->hc_raised = 0;
        dsp_hc_raise(s);
        if (s->hub->dsp_threads) {
            /* Take it now, so the i960 sees what its handler changes. */
            dsp_advance_one(s, s->t_ns + DSP_HC_TAKE_NS);
        }
        break;
    default:
        if (off >= 0x1c && s->tx_count < SONIC_DSP_FIFO_DEPTH) {
            s->tx_fifo[s->tx_count++] = val & 0xffffff;
            dsp_boot_step(s);
        } else if (off >= 0x1c && s->tx_hold_count < SONIC_DSP_HOLD_DEPTH) {
            /*
             * FIFO full (UM pp. 6-62, 6-63): queue the write
             * (approximation).
             */
            s->tx_hold[s->tx_hold_count++] = val & 0xffffff;
        } else if (off >= 0x1c) {
            qemu_log_mask(LOG_GUEST_ERROR, "sgi-sonic-hdsp: host write to "
                          "DSP %u's data port dropped, %u words held\n",
                          s->index, SONIC_DSP_HOLD_DEPTH);
        }
        break;
    }
    dsp_update_irqs(s);
    dma_service(s);
    dsp_unlock(s);
}

static const MemoryRegionOps dsp_bar_ops = {
    .read = dsp_bar_read,
    .write = dsp_bar_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

/* A held-in-reset or hidden chip does not answer a configuration cycle. */
static bool dsp_answers(SonicHDSPDSPState *s)
{
    if (qatomic_read(&s->in_reset) || !qatomic_read(&s->pci_mode)) {
        return false;       /* in reset, or the HI32 is not yet in PCI mode */
    }
    return s->hub->iop_access ||
           sonic_hdsp_dsp_visible(s->hub, PCI_SLOT(PCI_DEVICE(s)->devfn));
}

static uint32_t dsp_config_read(PCIDevice *d, uint32_t addr, int len)
{
    if (!dsp_answers(SGI_SONIC_HDSP_DSP(d))) {
        return UINT32_MAX >> (32 - 8 * len);
    }
    return pci_default_read_config(d, addr, len);
}

static void dsp_config_write(PCIDevice *d, uint32_t addr, uint32_t val,
                             int len)
{
    if (!dsp_answers(SGI_SONIC_HDSP_DSP(d))) {
        return;
    }
    pci_default_write_config(d, addr, val, len);
}

static void dsp_clear(SonicHDSPDSPState *s)
{
    memset(s->pmem, 0, sizeof(s->pmem));
    memset(s->xmem, 0, sizeof(s->xmem));
    memset(s->ymem, 0, sizeof(s->ymem));
    memset(s->ext, 0, sizeof(s->ext));
    dsp_core_pmem_changed(s);
    memset(s->periph, 0, sizeof(s->periph));
    memset(s->dor, 0, sizeof(s->dor));
    s->hctr = 0;
    s->hcvr = 0;
    s->hc_raised = 0;
    qatomic_set(&s->dctr, 0);
    s->tx_count = 0;
    s->tx_hold_count = 0;
    s->rx_count = 0;
    s->boot = SONIC_DSP_BOOT_RUN;
    s->boot_count = s->boot_next = s->boot_start = 0;
    s->cyc_rem = 0;
    s->dma_busy = 0;
    dsp_periph_reset(s);
}

/*
 * The glue's reset byte: entering reset clears the core, its memories and its
 * peripherals; leaving it starts the bootstrap, which puts the HI32 in PCI
 * target mode and waits for the host's program.
 */
static void dsp_thread_restart(SonicHDSPDSPState *s, int64_t now);

void sonic_hdsp_dsp_reset_line(SonicHDSPState *h, unsigned n, bool held)
{
    SonicHDSPDSPState *s = h->dsp[n];

    if (!s) {
        return;
    }
    dsp_lock(s);
    if (held) {
        dsp_clear(s);
        dsp_core_reset(s, DSP_BOOT_ROM);
        qatomic_set(&s->pci_mode, false);
        qatomic_fetch_and(&h->glue_intreq, ~(1u << n));  /* pin released */
        sonic_hdsp_update_irq(h);
    } else if (s->in_reset) {
        qatomic_set(&s->dctr, DCTR_HM_PCI << DCTR_HM_SHIFT);
        qatomic_set(&s->pci_mode, true);
        s->boot = SONIC_DSP_BOOT_COUNT;
    }
    qatomic_set(&s->in_reset, held);
    if (h->dsp_threads) {
        if (!held) {
            dsp_thread_restart(s, sonic_hdsp_local_ns(h));
        }
        dsp_unlock(s);
        return;
    }
    if (!held && h->dsp_timer && !timer_pending(h->dsp_timer)) {
        /* The slice timer sleeps while every DSP is in reset: restart it. */
        int64_t now = now_ns();

        h->dsp_last_ns = now;
        h->frame_epoch_ns = now;
        h->frame_count = 0;
        h->dsp_ns_rem = 0;
        timer_mod(h->dsp_timer, now + DSP_SLICE_NS);
    }
}

static void dsp_thread_start(SonicHDSPDSPState *s);
static void dsp_threads_stop(SonicHDSPState *h);

static void dsp_realize(PCIDevice *d, Error **errp)
{
    SonicHDSPDSPState *s = SGI_SONIC_HDSP_DSP(d);

    if (!s->hub) {
        error_setg(errp, "%s is created by %s", TYPE_SGI_SONIC_HDSP_DSP,
                   TYPE_SGI_SONIC_HDSP);
        return;
    }
    memory_region_init_io(&s->bar0, OBJECT(d), &dsp_bar_ops, s,
                          "sgi-sonic-hdsp.dsp-host-port", DSP_BAR_SIZE);
    if (s->hub->dsp_threads) {
        /* The core's lock covers it: the i960's thread needs no BQL here. */
        memory_region_enable_lockless_io(&s->bar0);
    }
    pci_register_bar(d, 0, PCI_BASE_ADDRESS_SPACE_MEMORY, &s->bar0);
    pci_config_set_interrupt_pin(d->config, 1);
    /* CSID reads 0 until the DSP's own boot program writes it. */
    pci_set_word(d->config + PCI_SUBSYSTEM_VENDOR_ID, 0);
    pci_set_word(d->config + PCI_SUBSYSTEM_ID, 0);
    if (s->hub->dsp_jit) {
#ifdef CONFIG_DSP56300_JIT
        s->jit = sonic_dsp_jit_create(s, s->xmem, s->ymem, s->pmem,
                                      s->ext);
        if (!s->jit) {
            error_setg(errp, "sgi-sonic-hdsp: cannot create the DSP JIT");
            return;
        }
        sonic_dsp_jit_set_refill(s->jit, dsp_refill, s);
        sonic_dsp_jit_set_idle_skip(s->jit, true);
        sonic_dsp_jit_set_keep_idle(s->jit, s->hub->dsp_exact);
        sonic_dsp_jit_set_idle_report(s->jit, s->hub->dsp_exact);
        /* Ends within an instruction of a deadline; a block is under 64. */
        sonic_dsp_jit_set_step_below(s->jit, s->hub->dsp_exact ? 64 : 0);
        /* The core's registers live in the JIT, outside vmstate. */
        error_setg(&s->migration_blocker, "sgi-sonic-hdsp: dsp-engine=jit "
                   "does not support migration");
        if (migrate_add_blocker(&s->migration_blocker, errp) < 0) {
            sonic_dsp_jit_destroy(s->jit);
            s->jit = NULL;
            return;
        }
#endif
    }
    dsp56300_init(&s->core, &dsp_ops, s);
    dsp56300_set_memory(&s->core, DSP56300_SPACE_P, s->pmem,
                        SONIC_DSP_PMEM_WORDS);
    dsp56300_set_memory(&s->core, DSP56300_SPACE_X, s->xmem,
                        SONIC_DSP_XMEM_WORDS);
    dsp56300_set_memory(&s->core, DSP56300_SPACE_Y, s->ymem,
                        SONIC_DSP_YMEM_WORDS);
    qatomic_set(&s->in_reset, true);
    if (s->hub->dsp_threads) {
        dsp_thread_start(s);
    }
}

static void dsp_exit(PCIDevice *d)
{
    SonicHDSPDSPState *s = SGI_SONIC_HDSP_DSP(d);

    dsp_threads_stop(s->hub);

    if (s->migration_blocker) {
        migrate_del_blocker(&s->migration_blocker);
    }
#ifdef CONFIG_DSP56300_JIT
    sonic_dsp_jit_destroy(s->jit);
    s->jit = NULL;
#endif
}

static void dsp_reset(DeviceState *dev)
{
    SonicHDSPDSPState *s = SGI_SONIC_HDSP_DSP(dev);

    dsp_lock(s);
    dsp_clear(s);
    dsp_core_reset(s, DSP_BOOT_ROM);
    /* Out of reset in PCI target mode, as after the glue's reset byte. */
    qatomic_set(&s->dctr, DCTR_HM_PCI << DCTR_HM_SHIFT);
    qatomic_set(&s->pci_mode, true);
    s->boot = SONIC_DSP_BOOT_COUNT;
    qatomic_set(&s->in_reset, false);
    if (s->hub->dsp_threads) {
        dsp_thread_restart(s, now_ns());
    }
    dsp_unlock(s);
}

static int dsp_post_load(void *opaque, int version_id)
{
    SonicHDSPDSPState *s = opaque;

    if (s->tx_count > SONIC_DSP_FIFO_DEPTH ||
        s->tx_hold_count > SONIC_DSP_HOLD_DEPTH ||
        s->rx_count > SONIC_DSP_FIFO_DEPTH ||
        s->boot > SONIC_DSP_BOOT_DATA || s->hc_raised > 1 ||
        s->dma_busy > 1) {
        return -EINVAL;
    }
    for (unsigned n = 0; n < SONIC_DSP_NDMA; n++) {
        if (s->dma[n].blk_active > 1) {
            return -EINVAL;
        }
    }
    s->dma_busy = 0;
    memset(s->irq_level, -1, sizeof(s->irq_level));
    s->irq_key = 0;
    /* Network-mode slot timing is runtime state: start the ports over. */
    for (unsigned n = 0; n < SONIC_DSP_NESSI; n++) {
        s->essi[n].slot_armed = 0;
    }
    /* The board's own load ran first and saw this DSP still in reset. */
    if (!s->in_reset && s->hub && s->hub->dsp_timer &&
        !s->hub->dsp_threads && !timer_pending(s->hub->dsp_timer)) {
        timer_mod(s->hub->dsp_timer, now_ns() + DSP_SLICE_NS);
    }
    return 0;
}

static const VMStateDescription vmstate_sonic_dsp_essi = {
    .name = "sgi-sonic-hdsp-dsp/essi",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(cra, SonicDspEssi),
        VMSTATE_UINT32(crb, SonicDspEssi),
        VMSTATE_UINT32(tsma, SonicDspEssi),
        VMSTATE_UINT32(tsmb, SonicDspEssi),
        VMSTATE_UINT32(rsma, SonicDspEssi),
        VMSTATE_UINT32(rsmb, SonicDspEssi),
        VMSTATE_UINT32(ssisr, SonicDspEssi),
        VMSTATE_UINT32_ARRAY(tx, SonicDspEssi, 3),
        VMSTATE_UINT32(rx, SonicDspEssi),
        VMSTATE_UINT32(tx_written, SonicDspEssi),
        VMSTATE_UINT32(tsr_skip, SonicDspEssi),
        VMSTATE_UINT32(sr_read, SonicDspEssi),
        VMSTATE_UINT32(pcr, SonicDspEssi),
        VMSTATE_UINT32(prr, SonicDspEssi),
        VMSTATE_UINT32(pdr, SonicDspEssi),
        VMSTATE_UINT32(in_word, SonicDspEssi),
        VMSTATE_UINT32(in_valid, SonicDspEssi),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_sonic_dsp_dma = {
    .name = "sgi-sonic-hdsp-dsp/dma",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(dsr, SonicDspDma),
        VMSTATE_UINT32(ddr, SonicDspDma),
        VMSTATE_UINT32(dco, SonicDspDma),
        VMSTATE_UINT32(dco_init, SonicDspDma),
        VMSTATE_UINT32(dcr, SonicDspDma),
        VMSTATE_UINT32(blk_active, SonicDspDma),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_sonic_dsp_timer = {
    .name = "sgi-sonic-hdsp-dsp/timer",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(tcsr, SonicDspTimer),
        VMSTATE_UINT32(tlr, SonicDspTimer),
        VMSTATE_UINT32(tcpr, SonicDspTimer),
        VMSTATE_UINT32(tcr, SonicDspTimer),
        VMSTATE_UINT32(irq_out, SonicDspTimer),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_sonic_hdsp_dsp = {
    .name = "sgi-sonic-hdsp-dsp",
    .version_id = 2,
    .minimum_version_id = 2,
    .post_load = dsp_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_PCI_DEVICE(parent_obj, SonicHDSPDSPState),
        VMSTATE_DSP56300(core, SonicHDSPDSPState),
        VMSTATE_UINT32_ARRAY(pmem, SonicHDSPDSPState, SONIC_DSP_PMEM_WORDS),
        VMSTATE_UINT32_ARRAY(xmem, SonicHDSPDSPState, SONIC_DSP_XMEM_WORDS),
        VMSTATE_UINT32_ARRAY(ymem, SonicHDSPDSPState, SONIC_DSP_YMEM_WORDS),
        VMSTATE_UINT32_ARRAY(ext, SonicHDSPDSPState, SONIC_DSP_EXT_WORDS),
        VMSTATE_UINT32(hctr, SonicHDSPDSPState),
        VMSTATE_UINT32(hcvr, SonicHDSPDSPState),
        VMSTATE_UINT32_ARRAY(tx_fifo, SonicHDSPDSPState,
                             SONIC_DSP_FIFO_DEPTH),
        VMSTATE_UINT32(tx_count, SonicHDSPDSPState),
        VMSTATE_UINT32_ARRAY(tx_hold, SonicHDSPDSPState,
                             SONIC_DSP_HOLD_DEPTH),
        VMSTATE_UINT32(tx_hold_count, SonicHDSPDSPState),
        VMSTATE_UINT32_ARRAY(rx_fifo, SonicHDSPDSPState,
                             SONIC_DSP_FIFO_DEPTH),
        VMSTATE_UINT32(rx_count, SonicHDSPDSPState),
        VMSTATE_BOOL(in_reset, SonicHDSPDSPState),
        VMSTATE_BOOL(pci_mode, SonicHDSPDSPState),
        VMSTATE_UINT32(ipr_c, SonicHDSPDSPState),
        VMSTATE_UINT32(ipr_p, SonicHDSPDSPState),
        VMSTATE_UINT32(dctr, SonicHDSPDSPState),
        VMSTATE_UINT32_ARRAY(dor, SonicHDSPDSPState, 4),
        VMSTATE_UINT32(dtd, SonicHDSPDSPState),
        VMSTATE_UINT32(boot, SonicHDSPDSPState),
        VMSTATE_UINT32(boot_count, SonicHDSPDSPState),
        VMSTATE_UINT32(boot_next, SonicHDSPDSPState),
        VMSTATE_UINT32(boot_start, SonicHDSPDSPState),
        VMSTATE_UINT32(hc_raised, SonicHDSPDSPState),
        VMSTATE_UINT32(cyc_rem, SonicHDSPDSPState),
        VMSTATE_STRUCT_ARRAY(dma, SonicHDSPDSPState, SONIC_DSP_NDMA, 1,
                             vmstate_sonic_dsp_dma, SonicDspDma),
        VMSTATE_STRUCT_ARRAY(essi, SonicHDSPDSPState, SONIC_DSP_NESSI, 1,
                             vmstate_sonic_dsp_essi, SonicDspEssi),
        VMSTATE_STRUCT_ARRAY(timer, SonicHDSPDSPState, SONIC_DSP_NTIMER, 1,
                             vmstate_sonic_dsp_timer, SonicDspTimer),
        VMSTATE_UINT32_ARRAY(periph, SonicHDSPDSPState,
                             SONIC_DSP_PERIPH_WORDS),
        VMSTATE_END_OF_LIST()
    }
};

static void dsp_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    PCIDeviceClass *k = PCI_DEVICE_CLASS(klass);

    k->realize = dsp_realize;
    k->exit = dsp_exit;
    k->config_read = dsp_config_read;
    k->config_write = dsp_config_write;
    k->vendor_id = DSP_VENDOR_ID;
    k->device_id = DSP_DEVICE_ID;
    dc->desc = "Sonic HDSP DSP56301 (secondary bus)";
    dc->vmsd = &vmstate_sonic_hdsp_dsp;
    device_class_set_legacy_reset(dc, dsp_reset);
    dc->user_creatable = false;
    set_bit(DEVICE_CATEGORY_MISC, dc->categories);
}

static const TypeInfo dsp_info = {
    .name = TYPE_SGI_SONIC_HDSP_DSP,
    .parent = TYPE_PCI_DEVICE,
    .instance_size = sizeof(SonicHDSPDSPState),
    .class_init = dsp_class_init,
    .interfaces = (const InterfaceInfo[]) {
        { INTERFACE_CONVENTIONAL_PCI_DEVICE },
        { },
    },
};

static void sonic_hdsp_dsp_register_types(void)
{
    type_register_static(&dsp_info);
}

type_init(sonic_hdsp_dsp_register_types)

/* ------------------------------------------------------------------ */
/* Scheduling: the cores and the sample clock                         */
/* ------------------------------------------------------------------ */

/* Count @cycles of core time on the three timers. */
static void dsp_timers_advance(SonicHDSPDSPState *s, uint64_t cycles)
{
    uint64_t events;

    cycles += s->cyc_rem;
    events = cycles / 2;
    s->cyc_rem = cycles & 1;
    if ((s->timer[0].tcsr | s->timer[1].tcsr | s->timer[2].tcsr) & TCSR_TE) {
        for (unsigned n = 0; n < SONIC_DSP_NTIMER; n++) {
            timer_advance(s, n, events);
        }
    }
}

/* After a stretch of core time: the peripherals that count it. */
static void dsp_post_run(SonicHDSPDSPState *s, uint64_t cycles)
{
    dsp_timers_advance(s, cycles);
    if (s->hc_raised) {
        dsp_hc_check(s);
    }
    /*
     * Register accesses, slots, timer compares and host accesses recompute
     * the levels and serve DMA themselves; only a timer request the core may
     * have taken since changes with nothing else.
     */
    if (timer_irq_busy(&s->timer[0]) || timer_irq_busy(&s->timer[1]) ||
        timer_irq_busy(&s->timer[2])) {
        dsp_update_irqs(s);
    }
}

/* An idle core is waiting on the world: its time still passes. */
static void dsp_run_core(SonicHDSPDSPState *s, uint64_t cycles)
{
    if (cycles && !s->in_reset && s->boot == SONIC_DSP_BOOT_RUN) {
        dsp_core_run(s, cycles);
        dsp_post_run(s, cycles);
    }
}

/* ------------------------------------------------------------------ */
/* x-dsp-exact: shared accesses in core time                          */
/* ------------------------------------------------------------------ */

static bool dsp_alive(const SonicHDSPDSPState *s)
{
    return !s->in_reset && s->boot == SONIC_DSP_BOOT_RUN;
}

/* The core's time in clocks: the JIT's count of finished blocks in run(). */
static uint64_t dsp_pos(SonicHDSPDSPState *s)
{
    if (s->exact_running) {
        return s->run_pos0 +
               (uint32_t)(sonic_dsp_jit_cycles(s->jit) - s->run_cc0);
    }
    return s->clk_pos;
}

/* Time for an access: the core's own while it runs, else the event's. */
static uint64_t dsp_exact_now(SonicHDSPDSPState *s)
{
    if (s->exact_running) {
        return dsp_pos(s);
    }
    if (s->exact_at) {
        return s->exact_at;
    }
    return s->exact_post ? s->clk_pos : s->hub->exact_target;
}

/* A parked poller resumes in the pass it would have been in at @at. */
static void dsp_exact_wake(SonicHDSPDSPState *s, uint64_t at)
{
    SonicHDSPState *h = s->hub;
    uint8_t bit = 1u << (s->index & 7);

    if (!s->exact_parked) {
        return;
    }
    s->exact_parked = false;
    qatomic_inc(&h->dsp_wakes);
    for (unsigned i = 0; i < s->nwatch; i++) {
        h->io_watch[s->watch[i]] &= ~bit;
    }
    h->io_watch_all &= ~bit;
    sonic_dsp_jit_clear_idle(s->jit);
    if (at > s->park_pos) {
        s->clk_pos = s->park_pos +
                     (at - s->park_pos) / s->park_period * s->park_period;
    }
}

static void dsp_exact_wake_now(SonicHDSPDSPState *s)
{
    if (s->hub->dsp_exact && s->exact_parked) {
        uint64_t now = dsp_exact_now(s);

        if (!s->exact_busy) {
            /* A peer's earlier write wakes it first. */
            s->exact_busy = true;
            dsp_exact_sync_to(s, now);
            s->exact_busy = false;
        }
        dsp_exact_wake(s, now);
    }
}

/*
 * What a core's loop reads is gathered over the whole pass, which a peer's
 * sync may cut into several runs: it starts again only when the crate has
 * no idle record armed.
 */
static void dsp_exact_watch_reset(SonicHDSPDSPState *s)
{
    if (!sonic_dsp_jit_idle_armed(s->jit)) {
        s->nwatch = 0;
        s->watch_all = false;
        s->read_periph = false;
        s->exact_timer_read = false;
    }
}

/*
 * The shared words a core's loop reads, up to eight, each with the core cycle
 * count of its last read: the crate says where the loop's first pass began
 * (idle_mark), and only reads from there on belong to it. Words read before
 * it are dropped when the list is full or when the core parks.
 */
static void dsp_exact_watch(SonicHDSPDSPState *s, unsigned word)
{
    uint32_t cc = s->jit ? sonic_dsp_jit_cycles(s->jit) : 0;
    unsigned victim = 0;

    if (!s->hub->dsp_exact || s->watch_all) {
        return;
    }
    for (unsigned i = 0; i < s->nwatch; i++) {
        if (s->watch[i] == word) {
            s->watch_cc[i] = cc;
            return;
        }
        if ((int32_t)(s->watch_cc[i] - s->watch_cc[victim]) < 0) {
            victim = i;
        }
    }
    if (s->nwatch < ARRAY_SIZE(s->watch)) {
        victim = s->nwatch++;
    } else if (sonic_dsp_jit_idle_armed(s->jit) &&
               (int32_t)(s->watch_cc[victim] -
                         sonic_dsp_jit_idle_mark(s->jit)) >= 0) {
        s->watch_all = true;            /* every one belongs to the loop */
        return;
    }
    s->watch[victim] = word;
    s->watch_cc[victim] = cc;
}

/* Whether a read at core cycle count @cc belongs to the loop being parked. */
static bool dsp_exact_loop_read(const SonicHDSPDSPState *s, bool any,
                                uint32_t cc)
{
    return any && (int32_t)(cc - sonic_dsp_jit_idle_mark(s->jit)) >= 0;
}

static bool dsp_exact_loop_read_timer(const SonicHDSPDSPState *s)
{
    return dsp_exact_loop_read(s, s->exact_timer_read, s->timer_read_cc);
}

/* Keep only the words the loop read. */
static void dsp_exact_watch_loop(SonicHDSPDSPState *s)
{
    uint32_t mark = sonic_dsp_jit_idle_mark(s->jit);
    unsigned n = 0;

    for (unsigned i = 0; i < s->nwatch; i++) {
        if ((int32_t)(s->watch_cc[i] - mark) >= 0) {
            s->watch[n] = s->watch[i];
            s->watch_cc[n++] = s->watch_cc[i];
        }
    }
    s->nwatch = n;
}

/* A write that changed a word wakes the cores parked on it, and only them. */
static void dsp_exact_wake_word(SonicHDSPDSPState *a, unsigned word)
{
    SonicHDSPState *h = a->hub;
    uint8_t mask;

    if (!h->dsp_exact) {
        return;
    }
    mask = (h->io_watch[word] | h->io_watch_all) & ~(1u << (a->index & 7));
    for (unsigned n = 0; mask && n < SONIC_HDSP_NUM_DSP; n++) {
        if ((mask & (1u << n)) && h->dsp[n]) {
            if (h->dsp[n]->exact_parked) {
                qatomic_inc(&h->dsp_word_wakes);
            }
            dsp_exact_wake(h->dsp[n], dsp_exact_now(a));
        }
    }
}

/*
 * The clock of the first timer event that could raise an interrupt or serve
 * a DMA channel, or ~0: a parked core wakes there. Timers count lazily from
 * timer_clk, two clocks to an event.
 */
static uint64_t dsp_exact_timer_deadline(const SonicHDSPDSPState *s)
{
    uint64_t best = UINT64_MAX;

    for (unsigned n = 0; n < SONIC_DSP_NTIMER; n++) {
        const SonicDspTimer *t = &s->timer[n];
        bool dma = false;
        uint64_t ev = UINT64_MAX;

        if (!(t->tcsr & TCSR_TE)) {
            continue;
        }
        for (unsigned c = 0; c < SONIC_DSP_NDMA; c++) {
            dma |= (s->dma[c].dcr & DCR_DE) &&
                   ((s->dma[c].dcr >> 11) & 0x1f) == 0x10 + n;
        }
        if ((t->tcsr & TCSR_TCIE) || dma) {
            ev = ((t->tcpr - t->tcr) & 0xffffff) + 1;
        }
        if (t->tcsr & TCSR_TOIE) {
            ev = MIN(ev, (0xffffff - t->tcr) + 1);
        }
        if (ev != UINT64_MAX) {
            best = MIN(best, s->timer_clk + 2 * ev - s->cyc_rem);
        }
    }
    return best;
}

static bool dsp_exact_can_park(const SonicHDSPDSPState *s)
{
    return !s->hc_raised;
}

/* Core clocks to nanoseconds and back (rounding up), for the slot clock. */
static int64_t clk_to_ns(const SonicHDSPState *h, uint64_t clk)
{
    return muldiv64(clk, NANOSECONDS_PER_SECOND, h->dsp_clock);
}

static uint64_t ns_to_clk(const SonicHDSPState *h, int64_t ns)
{
    uint64_t c = muldiv64(ns, h->dsp_clock, NANOSECONDS_PER_SECOND);

    return clk_to_ns(h, c) < ns ? c + 1 : c;
}

/* The clock of this core's next slot, frame sync or timer event. */
static uint64_t dsp_exact_next_stop(SonicHDSPDSPState *s, uint64_t pos)
{
    SonicHDSPState *h = s->hub;
    int64_t tns = clk_to_ns(h, pos);
    int64_t slot = essi_next_slot_one(s, tns);
    int64_t frame = frame_time(h, s->frame_count + 1);
    uint64_t stop = ns_to_clk(h, MIN(slot, frame));

    stop = MIN(stop, dsp_exact_timer_deadline(s));
    return MAX(stop, pos + 1);
}

/* The core's timers, slots and frame syncs that fall due by @pos. */
static void dsp_exact_tick(SonicHDSPDSPState *s, uint64_t pos)
{
    SonicHDSPState *h = s->hub;
    bool was = s->exact_post;
    int64_t tns;

    if (!dsp_alive(s)) {
        return;
    }
    if (!s->exact_running) {
        s->exact_post = true;
    }
    if (pos > s->timer_clk) {
        uint64_t c = pos - s->timer_clk;

        s->timer_clk = pos;
        dsp_post_run(s, c);
    }
    tns = clk_to_ns(h, pos);
    if (!s->exact_ev_init) {
        s->exact_ev_init = true;
        s->frame_count = frames_at(h, tns);
        for (unsigned k = 0; k < SONIC_DSP_NESSI; k++) {
            s->essi[k].slot_armed = 0;
        }
    }
    essi_slots_fire_one(s, tns);
    while (frame_time(h, s->frame_count + 1) <= tns) {
        s->frame_count++;
        essi_frame(s);
    }
    s->exact_post = was;
}

/*
 * The end of the next stretch, and whether it stops at one of the core's own
 * events (stepped, so the event is on time) or only at the run's goal (a
 * block may overrun it: the overrun is private work, and a poller keeps its
 * idle proof).
 */
static uint64_t dsp_exact_segment(SonicHDSPDSPState *s, uint64_t pos)
{
    uint64_t stop = dsp_exact_next_stop(s, pos);

    sonic_dsp_jit_set_step_below(s->jit, stop <= s->exact_goal ? 64 : 0);
    return MIN(stop, s->exact_goal);
}

#ifdef CONFIG_DSP56300_JIT
/*
 * The JIT spent a stretch: fire what fell due and give the next one, up to
 * the run's goal. A core in WAIT or STOP has its time pass here.
 */
static int32_t dsp_exact_refill(SonicHDSPDSPState *s)
{
    uint64_t pos = dsp_pos(s), nxt;
    unsigned why = sonic_dsp_jit_exit_reason(s->jit);

    qatomic_inc(&s->hub->dsp_refills);
    dsp_exact_tick(s, pos);
    if (why == 1 || why == 4 || pos >= s->exact_goal) {
        return 0;
    }
    if (why == 3) {
        s->run_pos0 += s->exact_goal - pos;
        return 0;
    }
    if (why == 2) {
        nxt = MIN(s->exact_goal, dsp_exact_next_stop(s, pos));
        s->run_pos0 += nxt - pos;
        dsp_exact_tick(s, nxt);
        return nxt >= s->exact_goal ? 0 : 1;
    }
    dsp_exact_watch_reset(s);
    nxt = dsp_exact_segment(s, pos);
    return MIN(nxt - pos, INT32_MAX);
}
#endif

static void dsp_exact_run(SonicHDSPDSPState *s, uint64_t cycles)
{
    uint64_t pos0 = s->clk_pos, pos = pos0;

    s->exact_goal = pos0 + cycles;
    dsp_exact_tick(s, pos0);
    while (pos < s->exact_goal) {
        uint64_t nxt = dsp_exact_segment(s, pos);
        uint32_t cc0 = sonic_dsp_jit_cycles(s->jit);
        unsigned why;

        dsp_exact_watch_reset(s);
        s->run_pos0 = pos;
        s->run_cc0 = cc0;
        s->exact_running = true;
        dsp_core_run(s, nxt - pos);
        pos = dsp_pos(s);
        s->exact_running = false;
        why = sonic_dsp_jit_exit_reason(s->jit);
        if (why == 4 || why == 3) {
            pos = MAX(pos, s->exact_goal);
        } else if (why == 1 && dsp_exact_loop_read_timer(s)) {
            qatomic_inc(&s->hub->dsp_park_timer_refused);
        } else if (why == 1 && dsp_exact_can_park(s)) {
            s->exact_parked = true;     /* until something can change it */
            s->park_pos = pos;
            s->park_until = MIN(dsp_exact_timer_deadline(s),
                                dsp_exact_next_stop(s, pos));
            s->park_period = MAX(sonic_dsp_jit_idle_period(s->jit), 1);
            s->park_events = dsp_exact_loop_read(s, s->read_periph,
                                                 s->periph_cc) ||
                             sonic_dsp_jit_idle_reads_ram(s->jit);
            dsp_exact_watch_loop(s);
            for (unsigned i = 0; !s->watch_all && i < s->nwatch; i++) {
                s->hub->io_watch[s->watch[i]] |= 1u << (s->index & 7);
            }
            if (s->watch_all) {
                s->hub->io_watch_all |= 1u << (s->index & 7);
                qatomic_inc(&s->hub->dsp_parks_all);
            }
            qatomic_inc(&s->hub->dsp_parks);
            break;
        }
    }
    s->clk_pos = pos;
    if (pos > s->timer_clk) {
        uint64_t c = pos - s->timer_clk;

        s->timer_clk = pos;
        s->exact_post = true;
        dsp_post_run(s, c);
        s->exact_post = false;
    }
}

/* Bring a core to @target; a parked one wakes at its timer event first. */
static void dsp_exact_catch(SonicHDSPDSPState *s, uint64_t target)
{
    for (;;) {
        if (s->exact_parked) {
            uint64_t until = s->park_until;

            if (until > target) {
                return;
            }
            if (!s->park_events) {
                /*
                 * Its events happen on time without entering the core, once
                 * the peers are at that time: a write before it wakes the
                 * core first.
                 */
                s->exact_busy = true;
                dsp_exact_sync_to(s, until);
                s->exact_busy = false;
                if (s->exact_parked) {
                    s->exact_at = until;
                    dsp_exact_tick(s, until);
                    s->exact_at = 0;
                }
                if (s->exact_parked) {
                    s->park_until = MIN(dsp_exact_timer_deadline(s),
                                        dsp_exact_next_stop(s, until));
                    continue;
                }
            }
        }
        if (s->exact_parked) {
            uint64_t until = s->park_until;

            /* What a peer writes before @until wakes it there, not later. */
            s->exact_busy = true;
            dsp_exact_sync_to(s, until);
            s->exact_busy = false;
            if (s->exact_parked) {
                dsp_exact_wake(s, until);
                dsp_exact_run(s, until > s->clk_pos ? until - s->clk_pos : 0);
            }
        }
        if (s->clk_pos < target) {
            dsp_exact_run(s, target - s->clk_pos);
        }
        if (!s->exact_parked || s->park_until > target) {
            return;
        }
    }
}

static void dsp_exact_run_to(SonicHDSPDSPState *s, uint64_t target)
{
    if (!dsp_alive(s)) {
        s->exact_parked = false;
        s->clk_pos = s->timer_clk = MAX(s->clk_pos, target);
    } else {
        dsp_exact_catch(s, target);
    }
}

/*
 * Before an access that other cores can see, bring them to this core's
 * time: lower-numbered cores past it (they go first on a tie). A core
 * already inside run() is ahead of everything it waits for; a parked one
 * does nothing a peer can see.
 */
static void dsp_exact_sync_to(SonicHDSPDSPState *a, uint64_t t)
{
    SonicHDSPState *h = a->hub;

    for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
        SonicHDSPDSPState *b = h->dsp[n];
        uint64_t need = t + (n < a->index ? 1 : 0);

        if (b && b != a && !b->exact_running && !b->exact_busy &&
            dsp_alive(b) &&
            (b->exact_parked ? b->park_until <= need : b->clk_pos < need)) {
            dsp_exact_catch(b, need);
        }
    }
}

static void dsp_exact_sync(SonicHDSPDSPState *a)
{
    if (a->hub->dsp_exact) {
        dsp_exact_sync_to(a, dsp_exact_now(a));
    }
}

/* Timers are counted lazily: up to the core's time when one is touched. */
static void dsp_exact_timers(SonicHDSPDSPState *s)
{
    uint64_t pos;

    if (!s->hub->dsp_exact || !dsp_alive(s)) {
        return;
    }
    pos = dsp_exact_now(s);
    if (pos > s->timer_clk) {
        uint64_t c = pos - s->timer_clk;

        s->timer_clk = pos;
        dsp_timers_advance(s, c);
    }
}

static void dsp_run_cores(SonicHDSPState *h, int64_t ns)
{
    uint64_t total = (uint64_t)ns * h->dsp_clock + h->dsp_ns_rem;

    h->dsp_ns_rem = total % NANOSECONDS_PER_SECOND;
    if (h->dsp_exact) {
        h->exact_target += total / NANOSECONDS_PER_SECOND;
        for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
            if (h->dsp[n]) {
                dsp_exact_run_to(h->dsp[n], h->exact_target);
            }
        }
        return;
    }
    for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
        if (h->dsp[n]) {
            dsp_run_core(h->dsp[n], total / NANOSECONDS_PER_SECOND);
        }
    }
}

static int64_t frame_time(SonicHDSPState *h, uint64_t frame)
{
    return h->frame_epoch_ns +
           muldiv64(frame, NANOSECONDS_PER_SECOND, h->sample_rate);
}

static void dsp_frame_tick(SonicHDSPState *h)
{
    for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
        SonicHDSPDSPState *s = h->dsp[n];

        if (s && !s->in_reset && s->boot == SONIC_DSP_BOOT_RUN) {
            essi_frame(s);
        }
    }
}

static bool dsp_any_out_of_reset(SonicHDSPState *h)
{
    for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
        if (h->dsp[n] && !h->dsp[n]->in_reset) {
            return true;
        }
    }
    return false;
}

/* Run the DSPs up to @now, which may be ahead of the virtual clock. */
static void dsp_advance(SonicHDSPState *h, int64_t now)
{
    int64_t t = MAX(h->dsp_last_ns, now - DSP_MAX_CATCHUP_NS);
    int64_t next_frame;
    unsigned ticks = 0, slots = 0;

    if (h->dsp_exact) {
        /* The cores fire their own slots and frame syncs as they run. */
        if (now > t) {
            dsp_run_cores(h, now - t);
        }
        h->dsp_last_ns = MAX(h->dsp_last_ns, now);
        return;
    }

    while (t < now) {
        int64_t t1, slot_t;

        next_frame = frame_time(h, h->frame_count + 1);
        slot_t = essi_next_slot(h, t);
        t1 = MIN(MIN(now, MAX(next_frame, t)), MAX(slot_t, t));
        if (t1 > t) {
            dsp_run_cores(h, t1 - t);
        }
        t = t1;
        slots += essi_slots_fire(h, t);
        if (slots >= DSP_MAX_SLOTS_PER_SLICE) {
            /* A stall: start the ports over rather than replay the slots. */
            for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
                for (unsigned k = 0; h->dsp[n] && k < SONIC_DSP_NESSI; k++) {
                    h->dsp[n]->essi[k].slot_armed = 0;
                }
            }
            slots = 0;
            t = now;
        }
        if (t >= next_frame) {
            h->frame_count++;
            dsp_frame_tick(h);
            if (++ticks >= DSP_MAX_FRAMES_PER_SLICE) {
                /* A stall: drop the frames missed rather than replay them. */
                h->frame_epoch_ns = now - muldiv64(h->frame_count,
                                                   NANOSECONDS_PER_SECOND,
                                                   h->sample_rate);
                t = now;
            }
        }
    }
    h->dsp_last_ns = MAX(h->dsp_last_ns, now);
}

static void dsp_slice(void *opaque)
{
    SonicHDSPState *h = opaque;
    int64_t now = now_ns();

    dsp_advance(h, now);
    if (dsp_any_out_of_reset(h)) {
        timer_mod(h->dsp_timer, now + DSP_SLICE_NS);
    }
}

static void dsp_catch_up_to(SonicHDSPState *h)
{
    if (h->dsp_timer && timer_pending(h->dsp_timer)) {
        dsp_advance(h, sonic_hdsp_local_ns(h));
    }
}

/* ------------------------------------------------------------------ */
/* One host thread per core (dsp-threads)                             */
/* ------------------------------------------------------------------ */

/* A thread's chunk between looks at its lock, and its sleep when caught up. */
#define DSP_THREAD_STEP_NS      (20 * 1000)

static uint64_t frames_at(SonicHDSPState *h, int64_t t)
{
    return t > h->frame_epoch_ns ?
           muldiv64(t - h->frame_epoch_ns, h->sample_rate,
                    NANOSECONDS_PER_SECOND) : 0;
}

/* Put a core on the sample clock at @now without waking its thread. */
static void dsp_thread_place(SonicHDSPDSPState *s, int64_t now)
{
    qatomic_set(&s->t_ns, now);
    s->t_ns_rem = 0;
    s->frame_count = frames_at(s->hub, now);
    for (unsigned k = 0; k < SONIC_DSP_NESSI; k++) {
        s->essi[k].slot_armed = 0;
    }
}

/* A core joins the sample clock at @now, from reset or after a stall. */
static void dsp_thread_restart(SonicHDSPDSPState *s, int64_t now)
{
    dsp_thread_place(s, now);
    qatomic_set(&s->parked, false);     /* the i960 waits for it from here */
    qemu_cond_signal(&s->wake);
}

/* One advance of a core: its slots and frame syncs fall between stretches. */
typedef struct DspAdv {
    int64_t until, t, t1, next_frame;
    uint64_t pending;           /* cycles of the stretch being run */
    unsigned slots;
    bool event;                 /* the stretch ends at an event at t1 */
} DspAdv;

/*
 * The event that ended the last stretch, then the next stretch's cycles;
 * zero when the advance is done. A stretch the core cannot run still
 * passes its time.
 */
static uint64_t dsp_adv_next(SonicHDSPDSPState *s, DspAdv *a)
{
    SonicHDSPState *h = s->hub;

    for (;;) {
        int64_t slot_t;

        if (a->event) {
            a->event = false;
            a->t = a->t1;
            qatomic_set(&s->t_ns, a->t);
            a->slots += essi_slots_fire_one(s, a->t);
            if (a->slots >= DSP_MAX_SLOTS_PER_SLICE) {
                dsp_thread_restart(s, a->until);
                return 0;
            }
            if (a->t >= a->next_frame) {
                s->frame_count++;
                a->next_frame = frame_time(h, s->frame_count + 1);
                if (!s->in_reset && s->boot == SONIC_DSP_BOOT_RUN) {
                    essi_frame(s);
                }
            }
        }
        if (a->t >= a->until) {
            return 0;
        }
        slot_t = essi_next_slot_one(s, a->t);
        a->t1 = MIN(MIN(a->until, MAX(a->next_frame, a->t)),
                    MAX(slot_t, a->t));
        a->event = true;
        if (a->t1 > a->t) {
            uint64_t total = (uint64_t)(a->t1 - a->t) * h->dsp_clock +
                             s->t_ns_rem;

            if (dsp_off_thread(s)) {
                qatomic_add(&h->dsp_inline_cycles,
                            total / NANOSECONDS_PER_SECOND);
            }
            s->t_ns_rem = total % NANOSECONDS_PER_SECOND;
            if (total / NANOSECONDS_PER_SECOND && !s->in_reset &&
                s->boot == SONIC_DSP_BOOT_RUN) {
                a->pending = total / NANOSECONDS_PER_SECOND;
                return a->pending;
            }
        }
    }
}

#ifdef CONFIG_DSP56300_JIT
/* The JIT spent a stretch inside run(): its peripherals, its events, more. */
static int32_t dsp_refill(void *opaque)
{
    SonicHDSPDSPState *s = opaque;
    DspAdv *a = s->adv;
    uint64_t next;

    if (s->hub->dsp_exact) {
        return dsp_exact_refill(s);
    }
    if (!a) {
        return 0;
    }
    qatomic_inc(&s->hub->dsp_refills);
    dsp_post_run(s, a->pending);
    a->pending = 0;
    next = dsp_adv_next(s, a);
    return MIN(next, INT32_MAX);
}
#endif

/* dsp_advance for one core on its own timeline; the caller holds its lock. */
static void dsp_advance_one(SonicHDSPDSPState *s, int64_t until)
{
    SonicHDSPState *h = s->hub;
    DspAdv a = { .until = until, .t = s->t_ns };
    uint64_t cycles;

    if (a.t < until && (s->in_reset || s->boot != SONIC_DSP_BOOT_RUN)) {
        dsp_thread_place(s, until);         /* no work: its thread sleeps on */
        return;
    }
    if (dsp_off_thread(s) && a.t < until - DSP_MAX_CATCHUP_NS) {
        /* Other threads run 2 ms of a late core at most; no frame is lost. */
        qatomic_inc(&h->dsp_catchup_caps);
        a.until = a.t + DSP_MAX_CATCHUP_NS;
    }
    a.next_frame = frame_time(h, s->frame_count + 1);
    s->adv = &a;
    for (cycles = dsp_adv_next(s, &a); cycles; ) {
        dsp_core_run(s, cycles);
        if (!a.pending) {
            break;                  /* the JIT ran every stretch itself */
        }
        dsp_post_run(s, a.pending); /* an engine that returns per stretch */
        a.pending = 0;
        cycles = dsp_adv_next(s, &a);
    }
    s->adv = NULL;
}

/* Where a core may run to: the earliest running peer plus dsp-skew-ns. */
static int64_t dsp_peer_limit(SonicHDSPDSPState *s)
{
    SonicHDSPState *h = s->hub;
    int64_t limit = INT64_MAX;

    if (!h->dsp_skew_ns) {
        return limit;
    }
    for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
        SonicHDSPDSPState *p = h->dsp[n];

        if (p && p != s && !qatomic_read(&p->parked)) {
            limit = MIN(limit, qatomic_read(&p->t_ns) +
                               (int64_t)h->dsp_skew_ns);
        }
    }
    return limit;
}

/* Move the cores' shared horizon up to @t; returns the new horizon. */
static int64_t dsp_horizon_raise(SonicHDSPState *h, int64_t t)
{
    int64_t old = qatomic_read(&h->dsp_horizon);

    while (old < t) {
        int64_t seen = qatomic_cmpxchg(&h->dsp_horizon, old, t);

        if (seen == old) {
            return t;
        }
        old = seen;
    }
    return old;
}

/* Run to the horizon; read the clock (maybe a system call) only there. */
static void *dsp_thread(void *opaque)
{
    SonicHDSPDSPState *s = opaque;
    SonicHDSPState *h = s->hub;

#ifdef CONFIG_LINUX
    prctl(PR_SET_TIMERSLACK, 1000UL);   /* short sleeps stay short */
#endif
    qemu_mutex_lock(&s->lock);
    while (!h->threads_quit) {
        int64_t horizon, target, t = s->t_ns;

        if (!qatomic_read(&h->threads_run) || s->in_reset || h->dsp_sync ||
            s->boot != SONIC_DSP_BOOT_RUN) {
            qatomic_set(&s->parked, true);  /* a loading core has no work */
            qemu_cond_wait(&s->wake, &s->lock);
            qatomic_set(&s->parked, false);
            continue;
        }
        horizon = qatomic_read(&h->dsp_horizon);
        if (t >= horizon) {
            horizon = dsp_horizon_raise(h, now_ns());
            if (horizon - t < DSP_THREAD_STEP_NS) {
                qemu_mutex_unlock(&s->lock);
                g_usleep(DSP_THREAD_STEP_NS / 1000);
                qemu_mutex_lock(&s->lock);
            }
            continue;
        }
        target = MIN(MIN(horizon, dsp_peer_limit(s)), t + DSP_THREAD_STEP_NS);
        if (target > t) {
            dsp_advance_one(s, target);
        }
        if (qatomic_read(&s->lock_waiters) || target <= t) {
            qemu_mutex_unlock(&s->lock);
            if (target > t) {
                while (qatomic_read(&s->lock_waiters)) {
                    cpu_relax();        /* a main-loop access goes first */
                }
            } else {
                g_thread_yield();       /* a running peer is behind */
            }
            qemu_mutex_lock(&s->lock);
        }
    }
    qemu_mutex_unlock(&s->lock);
    return NULL;
}

/* The main loop runs every core to @until, frame by frame in index order. */
static void dsp_run_all_to(SonicHDSPState *h, int64_t until)
{
    int64_t t = until;

    for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
        if (h->dsp[n]) {
            dsp_lock(h->dsp[n]);
            if (!h->dsp[n]->in_reset) {
                t = MIN(t, h->dsp[n]->t_ns);
            }
        }
    }
    h->main_holds_all = true;
    while (t < until) {
        t = MIN(until, MAX(t + 1, frame_time(h, frames_at(h, t) + 1)));
        for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
            if (h->dsp[n] && !h->dsp[n]->in_reset) {
                dsp_advance_one(h->dsp[n], t);
            }
        }
    }
    h->main_holds_all = false;
    for (unsigned n = SONIC_HDSP_NUM_DSP; n-- > 0;) {
        if (h->dsp[n]) {
            dsp_unlock(h->dsp[n]);
        }
    }
}

/* x-dsp-sync, for tests: threads parked, this timer runs the cores. */
static void dsp_sync_slice(void *opaque)
{
    SonicHDSPState *h = opaque;
    int64_t now = now_ns();

    dsp_run_all_to(h, now);
    timer_mod(h->dsp_timer, now + DSP_SLICE_NS);
}

/* A stopped VM parks every core, so nothing moves while it is saved. */
static void dsp_vm_state(void *opaque, bool running, RunState state)
{
    SonicHDSPState *h = opaque;

    qatomic_set(&h->threads_run, running);
    for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
        if (h->dsp[n] && h->dsp[n]->thread_live) {
            dsp_lock(h->dsp[n]);
            qemu_cond_signal(&h->dsp[n]->wake);
            dsp_unlock(h->dsp[n]);
        }
    }
}

static void dsp_thread_start(SonicHDSPDSPState *s)
{
    g_autofree char *name = g_strdup_printf("hdsp-dsp%u", s->index);

    qemu_mutex_init(&s->lock);
    qemu_cond_init(&s->wake);
    qemu_thread_create(&s->thread, name, dsp_thread, s, QEMU_THREAD_JOINABLE);
    s->thread_live = true;
}

/* Stop every core's thread: the first DSP to go takes its peers' with it. */
static void dsp_threads_stop(SonicHDSPState *h)
{
    if (!h->dsp_threads || h->threads_quit) {
        return;
    }
    qatomic_set(&h->threads_quit, true);
    for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
        SonicHDSPDSPState *s = h->dsp[n];

        if (s && s->thread_live) {
            qemu_mutex_lock(&s->lock);
            qemu_cond_signal(&s->wake);
            qemu_mutex_unlock(&s->lock);
            qemu_thread_join(&s->thread);
            s->thread_live = false;
        }
    }
}

/* Make the core wait out any lead @only (all DSPs if NULL) has on it. */
void sonic_hdsp_dsp_wait_present(SonicHDSPState *h, SonicHDSPDSPState *only)
{
    int64_t lead = h->dsp_last_ns, ahead;

    for (unsigned n = 0; h->dsp_threads && n < SONIC_HDSP_NUM_DSP; n++) {
        SonicHDSPDSPState *s = h->dsp[n];

        if (s && (!only || s == only) && !qatomic_read(&s->in_reset)) {
            lead = MAX(lead, qatomic_read(&s->t_ns));
        }
    }
    ahead = lead - sonic_hdsp_local_ns(h);
    if (sonic_hdsp_iop_caller(h) && ahead > 0) {
        h->cpu.insn_cycles += muldiv64(ahead, h->iop_clock,
                                       NANOSECONDS_PER_SECOND) + 1;
    }
}

/* Bring the DSPs up to the i960's present, for a DMA that waits on them. */
void sonic_hdsp_dsp_sync(SonicHDSPState *h)
{
    if (h->dsp_threads) {
        /* The threads move on their own; a full FIFO waits in dsp_dma_poll. */
        dsp_horizon_raise(h, sonic_hdsp_local_ns(h));
        return;
    }
    dsp_catch_up_to(h);
}

/*
 * Whether DMA channel 2 can move a word to (@tx) or from a core's FIFO. With
 * dsp-threads it gives the core's thread a moment to make room first.
 */
static bool dsp_dma_poll(SonicHDSPDSPState *s, bool tx)
{
    int64_t deadline = get_clock() + DSP_DMA_WAIT_NS;

    for (;;) {
        bool ok;

        dsp_lock(s);
        ok = tx ? s->tx_count < SONIC_DSP_FIFO_DEPTH : s->rx_count > 0;
        dsp_unlock(s);
        if (ok || !s->hub->dsp_threads || qatomic_read(&s->parked) ||
            get_clock() > deadline) {
            return ok;
        }
        g_thread_yield();
    }
}

bool sonic_hdsp_dsp_tx_room(SonicHDSPDSPState *s)
{
    return dsp_dma_poll(s, true);
}

bool sonic_hdsp_dsp_rx_ready(SonicHDSPDSPState *s)
{
    return dsp_dma_poll(s, false);
}

/* The DSP whose host data window holds secondary address @addr, or NULL. */
SonicHDSPDSPState *sonic_hdsp_dsp_at(SonicHDSPState *h, uint64_t addr)
{
    for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
        SonicHDSPDSPState *s = h->dsp[n];
        uint64_t base;

        if (!s || s->in_reset) {
            continue;
        }
        base = pci_get_bar_addr(PCI_DEVICE(s), 0);
        if (base != PCI_BAR_UNMAPPED && addr >= base + 0x1c &&
            addr < base + memory_region_size(&s->bar0)) {
            return s;
        }
    }
    return NULL;
}

bool sonic_hdsp_dsp_realize(SonicHDSPState *h, Error **errp)
{
    static const uint32_t rates[] = {
        44100, 48000, 88200, 96000, 176400, 192000,
    };
    const char *engine = h->dsp_engine ?: "interp";
    bool ok = false;

    for (unsigned i = 0; i < ARRAY_SIZE(rates); i++) {
        ok |= h->sample_rate == rates[i];
    }
    if (!ok) {
        error_setg(errp, "sgi-sonic-hdsp: sample-rate must be 44100, 48000, "
                   "88200, 96000, 176400 or 192000");
        return false;
    }
    if (!strcmp(engine, "jit")) {
#ifdef CONFIG_DSP56300_JIT
        h->dsp_jit = true;
#else
        error_setg(errp, "sgi-sonic-hdsp: this build has no DSP JIT");
        return false;
#endif
    } else if (strcmp(engine, "interp")) {
        error_setg(errp, "sgi-sonic-hdsp: dsp-engine must be interp or jit");
        return false;
    }
    if (h->box) {
        sonic_ada8824_set_rate(h->box, h->sample_rate);
    }
    if (h->dsp_skew_ns > NANOSECONDS_PER_SECOND) {
        error_setg(errp, "sgi-sonic-hdsp: x-dsp-skew-ns must be at most 1 s");
        return false;
    }
    if (h->dsp_exact &&
        (!h->dsp_jit || h->dsp_threads_prop == ON_OFF_AUTO_ON)) {
        error_setg(errp, "sgi-sonic-hdsp: x-dsp-exact needs dsp-engine=jit "
                   "and dsp-threads=off");
        return false;
    }
    if (h->dsp_exact && h->essi1_chain) {
        error_setg(errp, "sgi-sonic-hdsp: x-essi1-chain is not ordered by "
                   "x-dsp-exact");
        return false;
    }
    if (h->dsp_exact) {
        h->dsp_threads_prop = ON_OFF_AUTO_OFF;
    }
    /* Threads would make icount and record/replay nondeterministic. */
    if (h->dsp_threads_prop == ON_OFF_AUTO_AUTO) {
        h->dsp_threads = !icount_enabled() && !qtest_enabled() &&
                         replay_mode == REPLAY_MODE_NONE;
    } else if (h->dsp_threads_prop == ON_OFF_AUTO_ON) {
        if (icount_enabled() || replay_mode != REPLAY_MODE_NONE) {
            error_setg(errp, "sgi-sonic-hdsp: dsp-threads=on cannot run "
                       "with icount or record/replay");
            return false;
        }
        h->dsp_threads = true;
    }
    if (h->dsp_threads) {
        error_setg(&h->threads_blocker, "sgi-sonic-hdsp: dsp-threads does "
                   "not support migration");
        if (migrate_add_blocker(&h->threads_blocker, errp) < 0) {
            return false;
        }
        h->vmse = qemu_add_vm_change_state_handler(dsp_vm_state, h);
        h->threads_run = runstate_is_running();
        if (h->dsp_sync) {
            h->dsp_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, dsp_sync_slice, h);
        }
        return true;
    }
    h->dsp_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, dsp_slice, h);
    return true;
}

void sonic_hdsp_dsp_unrealize(SonicHDSPState *h)
{
    dsp_threads_stop(h);
    if (h->vmse) {
        qemu_del_vm_change_state_handler(h->vmse);
        h->vmse = NULL;
    }
    if (h->threads_blocker) {
        migrate_del_blocker(&h->threads_blocker);
    }
    if (h->dsp_timer) {
        timer_free(h->dsp_timer);
        h->dsp_timer = NULL;
    }
}

void sonic_hdsp_dsp_board_reset(SonicHDSPState *h)
{
    int64_t now = now_ns();

    /* The epoch and shared RAM are every core's: hold them all, in order. */
    for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
        if (h->dsp[n]) {
            dsp_lock(h->dsp[n]);
        }
    }
    h->dsp_last_ns = now;
    h->frame_epoch_ns = now;
    h->frame_count = 0;
    h->dsp_ns_rem = 0;
    memset(h->io_ram, 0, sizeof(h->io_ram));
    for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
        if (h->dsp[n]) {
            if (h->dsp_threads) {
                dsp_thread_restart(h->dsp[n], now);
            }
            dsp_unlock(h->dsp[n]);
        }
    }
    if (h->dsp_threads) {
        if (h->dsp_timer) {
            timer_mod(h->dsp_timer, now + DSP_SLICE_NS);
        }
        return;
    }
    timer_del(h->dsp_timer);
    if (dsp_any_out_of_reset(h)) {
        timer_mod(h->dsp_timer, now + DSP_SLICE_NS);
    }
}

/* Virtual-time stamps travel as ages: the destination's clock may differ. */
void sonic_hdsp_dsp_pre_save(SonicHDSPState *h)
{
    int64_t now = now_ns();

    h->mig_dsp_age = now - h->dsp_last_ns;
    h->mig_frame_epoch_age = now - h->frame_epoch_ns;
}

void sonic_hdsp_dsp_post_load(SonicHDSPState *h)
{
    int64_t now = now_ns();

    if (h->dsp_threads) {
        return;             /* migration is blocked */
    }
    h->dsp_last_ns = now - h->mig_dsp_age;
    h->frame_epoch_ns = now - h->mig_frame_epoch_age;
    h->dsp_ns_rem %= NANOSECONDS_PER_SECOND;
    if (dsp_any_out_of_reset(h)) {
        timer_mod(h->dsp_timer, now + DSP_SLICE_NS);
    }
}
