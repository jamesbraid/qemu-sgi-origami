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
#include "qapi/visitor.h"
#include "hw/pci/pci.h"
#include "hw/pci/pci_bridge.h"
#include "hw/misc/sgi-sonic-hdsp.h"
#include "sgi-sonic-dsp-jit.h"
#ifndef CONFIG_DSP56300_JIT
#define sonic_dsp_jit_clear_idle(...) ((void)0)
#define sonic_dsp_jit_set_halt(...) ((void)0)
#define sonic_dsp_jit_set_clock_pub(...) ((void)0)
#define sonic_dsp_jit_set_irq_gate(...) ((void)0)
#define sonic_dsp_jit_gate_owed(...) 0u
#define sonic_dsp_jit_take_owed(...) ((void)0)
#define sonic_dsp_jit_idle_reads_ram(...) false
#define sonic_dsp_jit_idle_armed(...) false
#define sonic_dsp_jit_idle_mark(...) 0u
#define sonic_dsp_jit_cycles(...) 0u
#define sonic_dsp_jit_block_cycles(...) 0u
#define sonic_dsp_jit_steps(...) 0u
#define sonic_dsp_jit_exit_reason(...) SONIC_DSP_JIT_BUDGET
#define sonic_dsp_jit_idle_period(...) 0u
#define sonic_dsp_jit_set_step_below(...) ((void)0)
#endif
#include "migration/vmstate.h"
#include "migration/blocker.h"
#include "qemu/module.h"
#include "qemu/main-loop.h"
#include "qemu/coroutine.h"
#include "qemu/rcu.h"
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
    } else if (!h->iop_thread_live || h->card_thread) {
        /* An x-dsp-workers helper: the slice's caller applies it. */
        qatomic_set(&h->xint_deferred, true);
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
static bool dsp_exact_sync(SonicHDSPDSPState *s);
static bool dsp_exact_sync_order(SonicHDSPDSPState *s, bool strict);
static uint32_t dsp_order_read(SonicHDSPDSPState *s, unsigned word);
static void dsp_order_write(SonicHDSPDSPState *s, unsigned word, uint32_t val);
static uint64_t dsp_order_park(SonicHDSPDSPState *s);
static void dsp_exact_timers(SonicHDSPDSPState *s);
static void dsp_exact_restop(SonicHDSPDSPState *s);
static uint64_t dsp_exact_timer_due(const SonicHDSPDSPState *s, unsigned n);
static void dsp_exact_wake_now(SonicHDSPDSPState *s);
static uint64_t dsp_exact_now(SonicHDSPDSPState *s);
static void dsp_exact_wake_word(SonicHDSPDSPState *a, unsigned word);
static void dsp_exact_watch(SonicHDSPDSPState *s, unsigned word);
static uint32_t dsp_exact_cc(SonicHDSPDSPState *s);
static void dsp_exact_wake(SonicHDSPDSPState *s, uint64_t at, uint32_t off);
#ifdef CONFIG_DSP56300_JIT
static int32_t dsp_exact_refill(SonicHDSPDSPState *s);
#endif
static void dsp_sched_stop(SonicHDSPDSPState *s);
static void dsp_sched_publish(SonicHDSPDSPState *s);
static void dsp_sched_park(SonicHDSPDSPState *s, uint64_t pos);
#define SONIC_DSP_MAIL_EDGE     0xffff  /* DSP 0's TIO1 edge into IRQC */
static bool dsp_sched_post(SonicHDSPDSPState *b, uint64_t at, unsigned word);

/*
 * A (clock, core) pair as one ordered number. With slack a peer behind can
 * write after a read at a later clock, so stamps count writes in host order.
 */
static uint64_t dsp_sched_stamp(const SonicHDSPDSPState *s, uint64_t t)
{
    if (s->hub->order_slack) {
        return qatomic_load_acquire(&s->hub->io_seq);
    }
    return t << 2 | s->index;
}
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
    dsp_sched_stop(s);
    s->exact_parked = false;
    s->exact_ev_init = false;
    s->gate_at = UINT64_MAX;
    s->gate_held = s->gate_owed = s->gate_late = false;
    s->mail_n = 0;
    s->irq_key = 0;
#ifdef CONFIG_DSP56300_JIT
    if (s->jit) {
        sonic_dsp_jit_reset(s->jit, boot_pc, 0x300);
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

/* The same length in core clocks, as slot_q + slot_r / slot_den. */
static void essi_slot_clk_calc(const SonicHDSPState *h, SonicDspEssi *e)
{
    unsigned slots = ((e->cra >> CRA_DC_SHIFT) & 0x1f) + 1;
    uint64_t num, den;

    if (e->crb & CRB_SCKD) {
        num = (uint64_t)essi_wl(e) * 2 * ((e->cra & CRA_PM_MASK) + 1) *
              ((e->cra & CRA_PSR) ? 1 : 8);
        den = 1;
    } else if (essi_ondemand(e)) {
        num = (uint64_t)essi_wl(e) * h->dsp_clock;
        den = 256ull * h->sample_rate;
    } else {
        num = h->dsp_clock;
        den = (uint64_t)h->sample_rate * slots;
    }
    e->slot_q = num / den;
    e->slot_r = num % den;
    e->slot_den = den;
    if (!e->slot_q && !e->slot_r) {
        e->slot_q = 1;
    }
}

/* A slot's length changes only with these, and the division is not free. */
static void essi_slot_cache(const SonicHDSPState *h, SonicDspEssi *e)
{
    uint32_t key[4] = { e->cra, e->crb, h->sample_rate, h->dsp_clock };

    if (memcmp(key, e->slot_ns_key, sizeof(key))) {
        e->slot_ns = essi_slot_ns_calc(h, e);
        essi_slot_clk_calc(h, e);
        memcpy(e->slot_ns_key, key, sizeof(key));
    }
}

static int64_t essi_slot_ns(const SonicHDSPState *h, SonicDspEssi *e)
{
    essi_slot_cache(h, e);
    return e->slot_ns;
}

/* Whether port @k runs network slots now; a port that does not is disarmed. */
static bool essi_slot_live(SonicHDSPDSPState *s, unsigned k)
{
    SonicDspEssi *e = &s->essi[k];

    if (s->in_reset || s->boot != SONIC_DSP_BOOT_RUN ||
        !essi_net(e) || essi_idle(s, k, e) ||
        (essi_ondemand(e) && !essi_od_pending(e))) {
        e->slot_armed = 0;              /* on demand: no data, no frame */
        return false;
    }
    return true;
}

/* The earliest start of one DSP's next network slot (arming new ones at @t). */
static int64_t essi_next_slot_one(SonicHDSPDSPState *s, int64_t t)
{
    int64_t next = INT64_MAX;

    for (unsigned k = 0; k < SONIC_DSP_NESSI; k++) {
        SonicDspEssi *e = &s->essi[k];

        if (!essi_slot_live(s, k)) {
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

/*
 * x-dsp-exact keeps slots and frame syncs in core clocks with the fraction
 * carried, so finding the next one takes no 128-bit division.
 */
static uint64_t essi_slot_due(const SonicDspEssi *e)
{
    return e->slot_next + (e->slot_rem != 0);
}

static uint64_t essi_next_slot_clk(SonicHDSPDSPState *s, uint64_t pos)
{
    uint64_t next = UINT64_MAX;

    for (unsigned k = 0; k < SONIC_DSP_NESSI; k++) {
        SonicDspEssi *e = &s->essi[k];

        if (!essi_slot_live(s, k)) {
            continue;
        }
        if (!e->slot_armed) {
            essi_slot_cache(s->hub, e);
            e->slot_armed = 1;
            e->slot_idx = 0;
            e->slot_next = pos + e->slot_q;
            e->slot_rem = e->slot_r;
        }
        next = MIN(next, essi_slot_due(e));
    }
    return next;
}

static void essi_slots_fire_clk(SonicHDSPDSPState *s, uint64_t pos)
{
    for (unsigned k = 0; k < SONIC_DSP_NESSI; k++) {
        SonicDspEssi *e = &s->essi[k];

        while (e->slot_armed && essi_slot_due(e) <= pos && essi_net(e)) {
            unsigned slots = ((e->cra >> CRA_DC_SHIFT) & 0x1f) + 1;
            unsigned idx = e->slot_idx % slots;

            e->slot_idx = (idx + 1) % slots;
            essi_slot_cache(s->hub, e);
            e->slot_next += e->slot_q;
            for (e->slot_rem += e->slot_r; e->slot_rem >= e->slot_den;
                 e->slot_rem -= e->slot_den) {
                e->slot_next++;
            }
            if (essi_ondemand(e)) {
                e->slot_armed = 0;      /* the next word starts a frame */
            }
            essi_slot(s, k, idx);
        }
    }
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
    if (off == 0x5 || off == 0x6) {
        dsp_exact_restop(s);        /* a port started here slots from here */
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

/* The level IRQC's edges are raised at, or -1: what DSP 3's gate weighs. */
static void dsp_gate_ipl(SonicHDSPDSPState *s)
{
    unsigned field = (s->ipr_c >> 6) & 7;

    qatomic_set(&s->gate_ipl, (field & 3) && (field & 4) ? (field & 3) - 1 :
                                                            -1);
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

/* Whether the model counts the timer: modes 0 to 2 on CLK/2. */
static bool timer_counts(const SonicDspTimer *t)
{
    return (t->tcsr & TCSR_TE) && ((t->tcsr >> 4) & 0xf) <= 2 &&
           !(t->tcsr & TCSR_PCE);
}

/* Count events: one per two core cycles, as TCSR[PCE] = 0 selects CLK/2. */
static void timer_advance(SonicHDSPDSPState *s, unsigned n, uint64_t events)
{
    SonicDspTimer *t = &s->timer[n];

    if (!(t->tcsr & TCSR_TE)) {
        return;
    }
    if (!timer_counts(t)) {
        LOG_UNIMP_ONCE("sgi-sonic-hdsp: timer mode %u or the prescaler clock\n",
                       (t->tcsr >> 4) & 0xf);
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
            /* TIO1's rising edge is IRQC's edge (inferred, see the page). */
            if (s->hub->dsp_exact) {
                /* Slack would move the edge in DSP 3's time: wait strictly. */
                if (dsp_exact_sync_order(s, true)) {
                    dsp_sched_post(s->hub->dsp[3], dsp_exact_now(s),
                                   SONIC_DSP_MAIL_EDGE);
                }
            } else {
                dsp_lock(s->hub->dsp[3]);
                dsp_irq_pin_edge(s->hub->dsp[3], 2);
                dsp_unlock(s->hub->dsp[3]);
            }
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
    if (s->exact_running && dsp_exact_timer_due(s, n) != UINT64_MAX) {
        dsp_exact_restop(s);
    }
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

/*
 * HI32 registers a read does not change: only the host and DMA change them,
 * and a host access wakes the core itself.
 */
static bool periph_host_side(uint32_t a)
{
    return a >= 0xffffc5 && a <= 0xffffcf && a != 0xffffcb;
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

            dsp_exact_timers(s);        /* a timer it waits on counts to now */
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
            if (val & DCR_DE) {
                dsp_exact_restop(s);    /* a timer request may now be due */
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
        /* DSP 3 may be past DSP 0: its earlier edges see the old IRQC. */
        if (s->index == 3 && !dsp_exact_sync(s)) {
            return;
        }
        s->ipr_c = val;
        dsp_gate_ipl(s);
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
    dsp_gate_ipl(s);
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
        if (s->read_periph && addr != s->periph_addr) {
            s->read_periph2 = true;
            s->periph_cc2 = s->periph_cc;
        }
        s->read_periph = true;
        s->periph_addr = addr;
        s->periph_cc = dsp_exact_cc(s);
        return periph_read(s, addr);
    }
    if (off < SONIC_DSP_EXT_WORDS) {
        return s->ext[off];     /* one array for X, Y and P */
    }
    if (addr - SONIC_DSP_IO_BASE < SONIC_DSP_IO_WORDS) {
        if (s->hub->order) {
            return dsp_order_read(s, (addr - SONIC_DSP_IO_BASE) & 0x7ff);
        }
        if (!dsp_exact_sync(s)) {
            return 0;
        }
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

        if (s->hub->order) {
            dsp_order_write(s, w, val & 0xffffff);
            return;
        }
        if (!dsp_exact_sync(s)) {
            return;
        }
        if (qatomic_read(&s->hub->io_ram[w]) != (val & 0xffffff)) {
            qatomic_set(&s->hub->io_ram[w], val & 0xffffff);
            dsp_exact_wake_word(s, w);
        }
        return;
    }
    /* Log the first few off-the-end accesses only. */
    if (s->unbacked_logged++ < 64) {
        qemu_log_mask(LOG_UNIMP, "sgi-sonic-hdsp: DSP %u write of %c:0x%06x "
                      "= 0x%06x\n", s->index, "XYP"[space], addr, val);
    }
}

#ifdef CONFIG_DSP56300_JIT
/* The JIT's call outs: only inside one does the access clock hold. */
static uint32_t dsp_jit_read(void *opaque, DSP56300Space space, uint32_t addr)
{
    SonicHDSPDSPState *s = opaque;
    uint32_t val;

    s->in_access = true;
    val = dsp_ext_read(s, space, addr);
    s->in_access = false;
    return val;
}

static void dsp_jit_write(void *opaque, DSP56300Space space, uint32_t addr,
                          uint32_t val)
{
    SonicHDSPDSPState *s = opaque;

    s->in_access = true;
    dsp_ext_write(s, space, addr, val);
    s->in_access = false;
}

#define JIT_CALLBACKS(name, space) \
    static uint32_t name##_read(void *s, uint32_t addr) \
    { \
        return dsp_jit_read(s, space, addr); \
    } \
    static void name##_write(void *s, uint32_t addr, uint32_t val) \
    { \
        dsp_jit_write(s, space, addr, val); \
    }

JIT_CALLBACKS(dsp_jit_x, DSP56300_SPACE_X)
JIT_CALLBACKS(dsp_jit_y, DSP56300_SPACE_Y)
JIT_CALLBACKS(dsp_jit_p, DSP56300_SPACE_P)

/* Mirrors dsp_ext_read: X, Y and P share the one external array. */
static SonicDspJit *dsp_jit_create(SonicHDSPDSPState *s)
{
    const uint32_t ext = 0x400000, ext_end = 0x440000, end = 0x1000000;
    const SonicDspJitRegion x[] = {
        { 0, SONIC_DSP_XMEM_WORDS, s->xmem }, { SONIC_DSP_XMEM_WORDS, ext },
        { ext, ext_end, s->ext }, { ext_end, end },
    };
    const SonicDspJitRegion y[] = {
        { 0, SONIC_DSP_YMEM_WORDS, s->ymem }, { SONIC_DSP_YMEM_WORDS, ext },
        { ext, ext_end, s->ext }, { ext_end, end },
    };
    const SonicDspJitRegion p[] = {
        { 0, SONIC_DSP_PMEM_WORDS, s->pmem }, { SONIC_DSP_PMEM_WORDS, ext },
        { ext, ext_end, s->ext }, { ext_end, end },
    };
    const SonicDspJitSpace spaces[] = {
        { x, ARRAY_SIZE(x), dsp_jit_x_read, dsp_jit_x_write },
        { y, ARRAY_SIZE(y), dsp_jit_y_read, dsp_jit_y_write },
        { p, ARRAY_SIZE(p), dsp_jit_p_read, dsp_jit_p_write },
    };

    return sonic_dsp_jit_create(s, spaces);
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

    if (!h->dsp_exact) {
        dsp_exact_wake_now(s);
    }
    if (sonic_hdsp_iop_caller(h)) {
        sonic_hdsp_dsp_wait_present(h, s);
        h->cpu.insn_cycles += MAX(1, muldiv64(DSP_HOSTPORT_ACCESS_NS,
                                              h->iop_clock,
                                              NANOSECONDS_PER_SECOND));
    }
    if (h->dsp_threads) {
        dsp_advance_one(s, sonic_hdsp_local_ns(h));     /* the access cost */
    } else {
        sonic_hdsp_iop_catch_up(h);     /* a host access: the i960 first */
        dsp_catch_up_to(h);
    }
}

/*
 * After the catch-up, for a host access that changes the core's side: once
 * the peers have reached it, the pass whose read follows it.
 */
static void dsp_host_wake(SonicHDSPDSPState *s)
{
    if (s->hub->dsp_exact && s->exact_parked) {
        dsp_exact_wake(s, dsp_exact_now(s), s->park_off);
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
    if (s->hub->card_thread) {
        sonic_hdsp_card_lock(s->hub);   /* the card thread owns the cores */
    }
    dsp_lock(s);
}

static void dsp_access_end(SonicHDSPDSPState *s)
{
    dsp_unlock(s);
    if (s->hub->card_thread) {
        sonic_hdsp_card_unlock(s->hub);
    }
}

static uint64_t dsp_bar_read(void *opaque, hwaddr off, unsigned size)
{
    SonicHDSPDSPState *s = opaque;
    uint32_t v = 0;

    dsp_access_begin(s);
    if (s->in_reset) {
        dsp_access_end(s);
        return UINT32_MAX >> (32 - 8 * size);
    }
    dsp_catch_up(s);
    if (off >= 0x1c && s->rx_count) {
        dsp_host_wake(s);       /* the only read that changes it: STRQ */
    }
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
    dsp_access_end(s);
    return v >> ((off & 3) * 8);
}

static void dsp_bar_write(void *opaque, hwaddr off, uint64_t val,
                          unsigned size)
{
    SonicHDSPDSPState *s = opaque;

    dsp_access_begin(s);
    if (s->in_reset) {
        dsp_access_end(s);
        return;
    }
    dsp_catch_up(s);
    dsp_host_wake(s);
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
    dsp_access_end(s);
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
    dsp_sched_stop(s);          /* no block may run on what is cleared */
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
    } else if (!held && h->dsp_timer && !timer_pending(h->dsp_timer)) {
        /* The slice timer sleeps while every DSP is in reset: restart it. */
        int64_t now = sonic_hdsp_card_ns(h);

        h->dsp_last_ns = now;
        h->frame_epoch_ns = now;
        h->frame_count = 0;
        h->dsp_ns_rem = 0;
        timer_mod(h->dsp_timer, now + DSP_SLICE_NS);
    }
    dsp_unlock(s);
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
    qemu_spin_init(&s->mail_lock);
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
        s->jit = dsp_jit_create(s);
        if (!s->jit) {
            error_setg(errp, "sgi-sonic-hdsp: cannot create the DSP JIT");
            return;
        }
        sonic_dsp_jit_set_refill(s->jit, dsp_refill, s);
        sonic_dsp_jit_set_idle_skip(s->jit, s->hub->dsp_idle_skip);
        sonic_dsp_jit_set_keep_idle(s->jit, s->hub->dsp_exact);
        sonic_dsp_jit_set_idle_report(s->jit, s->hub->dsp_exact);
        sonic_dsp_jit_set_budget_absolute(s->jit, s->hub->dsp_exact);
        /* A run cut anywhere ends where an uncut one passes: same blocks. */
        sonic_dsp_jit_set_fit_budget(s->jit, s->hub->dsp_exact);
        s->gate_at = UINT64_MAX;
        if (s->hub->dsp_exact && s->index == 3) {
            sonic_dsp_jit_set_irq_gate(s->jit, &s->gate_at, &s->gate_ipl,
                                       &s->run_pos0, &s->run_cc0);
        }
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
    dsp_sched_stop(s);
#ifdef CONFIG_DSP56300_JIT
    sonic_dsp_jit_destroy(s->jit);
    s->jit = NULL;
#endif
}

static void dsp_reset(DeviceState *dev)
{
    SonicHDSPDSPState *s = SGI_SONIC_HDSP_DSP(dev);

    if (s->hub->card_thread) {
        sonic_hdsp_card_lock(s->hub);
    }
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
    if (s->hub->card_thread) {
        sonic_hdsp_card_unlock(s->hub);
    }
}

static int dsp_post_load(void *opaque, int version_id)
{
    SonicHDSPDSPState *s = opaque;

    dsp_gate_ipl(s);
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

static void dsp_get_blocks(Object *obj, Visitor *v, const char *name,
                           void *opaque, Error **errp)
{
    uint64_t n = 0;

#ifdef CONFIG_DSP56300_JIT
    SonicHDSPDSPState *s = SGI_SONIC_HDSP_DSP(obj);

    if (s->jit) {
        n = sonic_dsp_jit_blocks(s->jit);
    }
#endif
    visit_type_uint64(v, name, &n, errp);
}

static void dsp_get_compiles(Object *obj, Visitor *v, const char *name,
                             void *opaque, Error **errp)
{
    uint64_t n = 0;

#ifdef CONFIG_DSP56300_JIT
    SonicHDSPDSPState *s = SGI_SONIC_HDSP_DSP(obj);

    if (s->jit) {
        n = sonic_dsp_jit_compiles(s->jit);
    }
#endif
    visit_type_uint64(v, name, &n, errp);
}

static void dsp_instance_init(Object *obj)
{
    object_property_add_uint64_ptr(obj, "x-exact-clk",
                                   &SGI_SONIC_HDSP_DSP(obj)->clk_pos,
                                   OBJ_PROP_FLAG_READ);
    object_property_add(obj, "x-blocks", "uint64", NULL, dsp_get_blocks, NULL,
                        NULL, NULL);
    object_property_add(obj, "x-compiles", "uint64", NULL, dsp_get_compiles,
                        NULL, NULL, NULL);
}

static const TypeInfo dsp_info = {
    .name = TYPE_SGI_SONIC_HDSP_DSP,
    .parent = TYPE_PCI_DEVICE,
    .instance_size = sizeof(SonicHDSPDSPState),
    .instance_align = __alignof__(SonicHDSPDSPState),
    .instance_init = dsp_instance_init,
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

/*
 * The core's time in clocks: the JIT's count of finished blocks in run(),
 * plus, during an access, the cycles its block spent before it.
 */
static uint64_t dsp_pos(SonicHDSPDSPState *s)
{
    if (s->exact_running) {
        uint32_t cc = sonic_dsp_jit_cycles(s->jit);

        if (s->in_access) {
            cc += sonic_dsp_jit_block_cycles(s->jit);
        }
        return s->run_pos0 + (uint32_t)(cc - s->run_cc0);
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

/*
 * A parked poller resumes in the first pass whose read at @off clocks into
 * the pass is at or after @at; an earlier pass saw nothing new.
 */
static void dsp_exact_wake(SonicHDSPDSPState *s, uint64_t at, uint32_t off)
{
    SonicHDSPState *h = s->hub;
    uint8_t bit = 1u << (s->index & 7);
    uint64_t read = s->park_pos + off;

    if (!s->exact_parked) {
        return;
    }
    s->exact_parked = false;
    qatomic_inc(&h->dsp_wakes);
    for (unsigned i = 0; i < s->nwatch; i++) {
        qatomic_and(&h->io_watch[s->watch[i]], ~bit);
    }
    qatomic_and(&h->io_watch_all, ~bit);
    sonic_dsp_jit_clear_idle(s->jit);
    if (at > read) {
        s->clk_pos = s->park_pos + DIV_ROUND_UP(at - read, s->park_period) *
                                   s->park_period;
    }
    dsp_sched_publish(s);
}

/* Where in its pass the parked loop read @word: 0 if not known. */
static uint32_t dsp_exact_watch_off(const SonicHDSPDSPState *s, unsigned word)
{
    for (unsigned i = 0; !s->watch_all && i < s->nwatch; i++) {
        if (s->watch[i] == word) {
            return (s->watch_cc[i] - sonic_dsp_jit_idle_mark(s->jit)) %
                   s->park_period;
        }
    }
    return 0;
}

/* The caller is the earliest participant: every earlier write is done. */
static void dsp_exact_wake_now(SonicHDSPDSPState *s)
{
    if (s->hub->dsp_exact && s->exact_parked) {
        dsp_exact_wake(s, dsp_exact_now(s), s->park_off);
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
        s->read_periph2 = false;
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
    uint32_t cc = dsp_exact_cc(s);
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

/* The JIT's cycle count at the access being made, for the offsets above. */
static uint32_t dsp_exact_cc(SonicHDSPDSPState *s)
{
    if (!s->jit) {
        return 0;
    }
    return sonic_dsp_jit_cycles(s->jit) +
           (s->in_access ? sonic_dsp_jit_block_cycles(s->jit) : 0);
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

/* Checked writes on several threads come out of stamp order: only raise it. */
static void dsp_wmax_raise(SonicHDSPState *h, uint64_t st)
{
    uint64_t old = qatomic_read(&h->io_wmax);

    while (old < st) {
        uint64_t was = qatomic_cmpxchg(&h->io_wmax, old, st);

        if (was == old) {
            break;
        }
        old = was;
    }
}

/* A write that changed a word wakes the cores parked on it, and only them. */
static void dsp_exact_wake_word(SonicHDSPDSPState *a, unsigned word)
{
    SonicHDSPState *h = a->hub;
    uint8_t mask;

    if (!h->dsp_exact) {
        return;
    }
    /* A core parking on another thread finds this change itself. */
    qatomic_set(&h->io_wlast[word], h->order_slack ?
                qatomic_fetch_inc(&h->io_seq) + 1 :
                dsp_sched_stamp(a, dsp_exact_now(a)));
    dsp_wmax_raise(h, h->io_wlast[word]);
    smp_mb();               /* pairs with dsp_sched_park's */
    mask = (qatomic_read(&h->io_watch[word]) |
            qatomic_read(&h->io_watch_all)) & ~(1u << (a->index & 7));
    for (unsigned n = 0; mask && n < SONIC_HDSP_NUM_DSP; n++) {
        SonicHDSPDSPState *b = h->dsp[n];

        if ((mask & (1u << n)) && b) {
            /* A higher-numbered writer's tie goes to the reader's old read. */
            uint64_t at = dsp_exact_now(a) + (a->index > n ? 1 : 0);

            if (dsp_sched_post(b, at, word)) {
                qatomic_inc(&h->dsp_word_wakes);
            }
        }
    }
}

/*
 * The clock of the first timer event that could raise an interrupt or serve
 * a DMA channel, or ~0: a parked core wakes there. Timers count lazily from
 * timer_clk, two clocks to an event.
 */
/* Timer @n's next compare or overflow that raises or requests anything. */
static uint64_t dsp_exact_timer_due(const SonicHDSPDSPState *s, unsigned n)
{
    const SonicDspTimer *t = &s->timer[n];
    bool dma = false;
    uint64_t ev = UINT64_MAX;

    if (!timer_counts(t)) {
        return UINT64_MAX;      /* no event can come of it */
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
    return ev == UINT64_MAX ? ev : s->timer_clk + 2 * ev - s->cyc_rem;
}

static uint64_t dsp_exact_timer_deadline(const SonicHDSPDSPState *s)
{
    uint64_t best = UINT64_MAX;

    for (unsigned n = 0; n < SONIC_DSP_NTIMER; n++) {
        best = MIN(best, dsp_exact_timer_due(s, n));
    }
    return best;
}

/* Only DMA changes a parked core's RAM: its own registers cannot change. */
static bool dsp_dma_enabled(const SonicHDSPDSPState *s)
{
    for (unsigned c = 0; c < SONIC_DSP_NDMA; c++) {
        if (s->dma[c].dcr & DCR_DE) {
            return true;
        }
    }
    return false;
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

/* The core's next frame sync, frame_count + 1, from the card's epoch. */
static void dsp_exact_frame_place(SonicHDSPDSPState *s)
{
    SonicHDSPState *h = s->hub;
    uint64_t k = s->frame_count + 1;

    s->frame_clk = ns_to_clk(h, h->frame_epoch_ns) +
                   muldiv64(k, h->dsp_clock, h->sample_rate);
    s->frame_rem = (k % h->sample_rate) * h->dsp_clock % h->sample_rate;
}

static uint64_t dsp_exact_frame_due(const SonicHDSPDSPState *s)
{
    return s->frame_clk + (s->frame_rem != 0);
}

/* The clock of this core's next slot, frame sync or timer event. */
static uint64_t dsp_exact_next_stop(SonicHDSPDSPState *s, uint64_t pos)
{
    uint64_t stop = MIN(essi_next_slot_clk(s, pos), dsp_exact_frame_due(s));

    stop = MIN(stop, dsp_exact_timer_deadline(s));
    return MAX(stop, pos + 1);
}

/* The core's timers, slots and frame syncs that fall due by @pos. */
static void dsp_exact_tick(SonicHDSPDSPState *s, uint64_t pos)
{
    SonicHDSPState *h = s->hub;
    bool was = s->exact_post;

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
    if (!s->exact_ev_init) {
        s->exact_ev_init = true;
        s->frame_count = frames_at(h, clk_to_ns(h, pos));
        dsp_exact_frame_place(s);
        for (unsigned k = 0; k < SONIC_DSP_NESSI; k++) {
            s->essi[k].slot_armed = 0;
        }
    }
    essi_slots_fire_clk(s, pos);
    while (dsp_exact_frame_due(s) <= pos) {
        s->frame_count++;
        s->frame_clk += h->dsp_clock / h->sample_rate;
        s->frame_rem += h->dsp_clock % h->sample_rate;
        if (s->frame_rem >= h->sample_rate) {
            s->frame_rem -= h->sample_rate;
            s->frame_clk++;
        }
        essi_frame(s);
    }
    s->exact_post = was;
}

/*
 * The end of the next stretch, at the core's own event or the run's goal.
 * Either way it ends at the first instruction boundary at or past it.
 */
static uint64_t dsp_exact_segment(SonicHDSPDSPState *s, uint64_t pos)
{
    return MIN(dsp_exact_next_stop(s, pos), s->exact_goal);
}

/*
 * With peers on other threads, the JIT publishes its clock at each block,
 * from run_pos0 and run_cc0 as the refill moves them.
 */
static void dsp_exact_clock_pub(SonicHDSPDSPState *s)
{
    if (s->hub->dsp_workers > 1) {
        sonic_dsp_jit_set_clock_pub(s->jit, &s->sched_pub, &s->run_pos0,
                                    &s->run_cc0);
    }
}

#ifdef CONFIG_DSP56300_JIT
/*
 * The JIT spent a stretch: fire what fell due and give the next one, up to
 * the run's goal. A core in WAIT or STOP has its time pass here.
 */
static int32_t dsp_exact_refill(SonicHDSPDSPState *s)
{
    uint64_t pos = dsp_pos(s), nxt, end;
    SonicDspJitExit why = sonic_dsp_jit_exit_reason(s->jit);

    qatomic_inc(&s->hub->dsp_refills);
    dsp_exact_tick(s, pos);
    if (why == SONIC_DSP_JIT_IDLE || why == SONIC_DSP_JIT_HALT ||
        why == SONIC_DSP_JIT_GATE || pos >= s->exact_goal) {
        s->gate_held = why == SONIC_DSP_JIT_GATE;
        if (s->gate_held && sonic_dsp_jit_gate_owed(s->jit)) {
            s->gate_owed = true;
            s->gate_prev = pos - sonic_dsp_jit_gate_owed(s->jit);
        }
        return 0;
    }
    /* In WAIT or STOP an edge could wake it: its time stops at the gate. */
    end = MIN(s->exact_goal, MAX(s->gate_at, pos));
    if (why == SONIC_DSP_JIT_STOP) {
        s->run_pos0 += end - pos;
        s->gate_held = end < s->exact_goal;
        return 0;
    }
    if (why == SONIC_DSP_JIT_WAIT) {
        nxt = MIN(end, dsp_exact_next_stop(s, pos));
        s->run_pos0 += nxt - pos;
        dsp_exact_tick(s, nxt);
        if (nxt >= end) {
            s->gate_held = end < s->exact_goal;
            return 0;
        }
        pos = nxt;
    }
    /* Peers on other threads may pass what it has run. */
    qatomic_store_release(&s->sched_pub, pos << 1);
    if (why == SONIC_DSP_JIT_WAIT) {
        return 1;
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
    s->seen_stamp = dsp_sched_stamp(s, pos0);
    dsp_exact_tick(s, pos0);
    while (pos < s->exact_goal) {
        uint64_t nxt = dsp_exact_segment(s, pos);
        uint32_t cc0 = sonic_dsp_jit_cycles(s->jit);
        uint64_t steps0 = sonic_dsp_jit_steps(s->jit);
        SonicDspJitExit why;

        dsp_exact_watch_reset(s);
        s->run_pos0 = pos;
        s->run_cc0 = cc0;
        dsp_exact_clock_pub(s);
        s->exact_running = true;
        dsp_core_run(s, nxt - pos);
        pos = dsp_pos(s);
        s->exact_running = false;
        qatomic_add(&s->hub->dsp_steps, sonic_dsp_jit_steps(s->jit) - steps0);
        if (s->sched_quit) {
            break;
        }
        why = sonic_dsp_jit_exit_reason(s->jit);
        if (s->gate_held) {
            break;              /* until DSP 0 passes it */
        } else if (why == SONIC_DSP_JIT_HALT || why == SONIC_DSP_JIT_STOP) {
            pos = MAX(pos, s->exact_goal);
        } else if (why == SONIC_DSP_JIT_IDLE &&
                   !sonic_dsp_jit_idle_armed(s->jit)) {
            /* The refill changed a request: run on to arbitrate it. */
        } else if (why == SONIC_DSP_JIT_IDLE &&
                   dsp_exact_loop_read_timer(s)) {
            qatomic_inc(&s->hub->dsp_park_timer_refused);
        } else if (why == SONIC_DSP_JIT_IDLE &&
                   dsp_exact_loop_read(s, s->read_periph2, s->periph_cc2)) {
            /* Not parked: a wake cannot tell which read sees it first. */
        } else if (why == SONIC_DSP_JIT_IDLE) {
            bool periph = dsp_exact_loop_read(s, s->read_periph, s->periph_cc);
            bool dma = dsp_dma_enabled(s);

            s->exact_parked = true;     /* until something can change it */
            s->park_pos = pos;
            s->park_until = MIN(dsp_exact_timer_deadline(s),
                                dsp_exact_next_stop(s, pos));
            s->park_period = MAX(sonic_dsp_jit_idle_period(s->jit), 1);
            s->park_off = periph ? (s->periph_cc -
                                    sonic_dsp_jit_idle_mark(s->jit)) %
                                   s->park_period : 0;
            s->park_events = dma ? periph ||
                                   sonic_dsp_jit_idle_reads_ram(s->jit) :
                                   periph && !periph_host_side(s->periph_addr);
            dsp_exact_watch_loop(s);
            if (s->watch_all) {
                qatomic_inc(&s->hub->dsp_parks_all);
            }
            qatomic_inc(&s->hub->dsp_parks);
            dsp_sched_park(s, pos);
            pos = s->clk_pos;   /* a wake there may resume it at a later pass */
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

/*
 * Cores run as coroutines in (clock, core) order, past no peer's access.
 * With x-dsp-workers each thread runs its own cores so; peers on other
 * threads see a core only through sched_pub and post to its mail.
 */

typedef struct SonicDspWorker {
    SonicHDSPState *hub;
    QemuThread thread;
    QemuEvent go;
    unsigned cores;             /* bit n: this thread runs DSP n */
} SonicDspWorker;

/* How long an idle helper spins for the next slice before it sleeps. */
#define DSP_WORKER_SPIN_NS      (20 * 1000)

/* A bound as published: bound << 1 | parked; only park_until can be ~0. */
static uint64_t sched_pack(uint64_t bound, bool parked)
{
    return bound > UINT64_MAX >> 1 ? UINT64_MAX : bound << 1 | parked;
}

static uint64_t sched_unpack(uint64_t pub)
{
    return pub == UINT64_MAX ? UINT64_MAX : pub >> 1;
}

/*
 * The core's own thread publishes its bound: the earliest clock at which it
 * could next act on a peer. A parked core's is its park_until, lowered to
 * park_pos while it has mail it has not taken or is still checking, as it
 * parks, for a write it missed.
 */
static void dsp_sched_publish(SonicHDSPDSPState *s)
{
    uint64_t pub;

    if (!s->exact_parked && !(qatomic_read(&s->sched_pub) & 1)) {
        /* Peers change only a parked core's: no lock needed. */
        qatomic_store_release(&s->sched_pub,
                              sched_pack(s->sched_wait ? s->sched_want :
                                                         s->clk_pos, false));
        return;
    }
    qemu_spin_lock(&s->mail_lock);
    if (!s->exact_parked) {
        pub = sched_pack(s->sched_wait ? s->sched_want : s->clk_pos, false);
    } else {
        pub = sched_pack(s->mail_n ? s->park_pos : s->park_until, true);
    }
    qatomic_store_release(&s->sched_pub, pub);
    qemu_spin_unlock(&s->mail_lock);
}

/* x-dsp-order-hold-ns (test only): hold this thread where a peer may look. */
static void dsp_hold(SonicHDSPState *h)
{
    int64_t until;

    if (!h->order_hold_ns) {
        return;
    }
    until = get_clock() + h->order_hold_ns;
    while (get_clock() < until) {
        cpu_relax();
    }
}

/*
 * Park, seen by peers on other threads from now. On one thread no peer acts
 * between the core's last resume and its park, so a change to a watched word
 * ordered after that resume found it parked: here it wakes it at once.
 */
static void dsp_sched_park(SonicHDSPDSPState *s, uint64_t pos)
{
    SonicHDSPState *h = s->hub;
    uint8_t bit = 1u << (s->index & 7);
    bool missed = false;

    s->clk_pos = pos;
    qemu_spin_lock(&s->mail_lock);
    for (unsigned i = 0; !s->watch_all && i < s->nwatch; i++) {
        qatomic_or(&h->io_watch[s->watch[i]], bit);
    }
    if (s->watch_all) {
        qatomic_or(&h->io_watch_all, bit);
    }
    /* Bound at pos until it stays parked: peers' threads may end a slice. */
    qatomic_store_release(&s->sched_pub, sched_pack(pos, true));
    smp_mb();               /* pairs with dsp_exact_wake_word's */
    if (h->order && !s->watch_all) {
        uint64_t at;

        /* A writer posting under a word's lock takes this one after it. */
        qemu_spin_unlock(&s->mail_lock);
        dsp_hold(h);        /* test only: peers read the bound meanwhile */
        at = dsp_order_park(s);
        if (at != UINT64_MAX) {
            qatomic_inc(&h->dsp_word_wakes);
            dsp_exact_wake(s, at, 0);
        } else {
            dsp_sched_publish(s);
        }
        return;
    }
    if (s->watch_all) {
        missed = qatomic_read(&h->io_wmax) > s->seen_stamp;
    }
    for (unsigned i = 0; !s->watch_all && i < s->nwatch; i++) {
        missed |= qatomic_read(&h->io_wlast[s->watch[i]]) > s->seen_stamp;
    }
    qemu_spin_unlock(&s->mail_lock);
    if (missed) {
        qatomic_inc(&h->dsp_word_wakes);
        dsp_exact_wake(s, pos, 0);
    } else {
        dsp_sched_publish(s);
    }
}

/*
 * Mail @b from the core acting now: a wake by a change to @word, or DSP 0's
 * IRQC edge. A wake reaches only a parked core and is false otherwise. Two
 * of one kind have the effect of the first, so at most two wait.
 */
static bool dsp_sched_post(SonicHDSPDSPState *b, uint64_t at, unsigned word)
{
    SonicHDSPState *h = b->hub;
    bool wake = word != SONIC_DSP_MAIL_EDGE;
    uint64_t pub;

    qemu_spin_lock(&b->mail_lock);
    pub = qatomic_read(&b->sched_pub);
    for (unsigned i = 0; i < b->mail_n; i++) {
        if ((b->mail[i].word != SONIC_DSP_MAIL_EDGE) == wake) {
            qemu_spin_unlock(&b->mail_lock);
            return false;
        }
    }
    /* A change ordered before the parked run resumed never woke it. */
    if (wake && (!(pub & 1) ||
                 qatomic_read(&h->io_wlast[word]) <= b->seen_stamp)) {
        qemu_spin_unlock(&b->mail_lock);
        return false;
    }
    assert(b->mail_n < SONIC_DSP_MAIL_DEPTH);
    b->mail[b->mail_n] = (SonicDspMail) { .at = at, .word = word };
    qatomic_set(&b->mail_n, b->mail_n + 1);
    if (pub & 1) {
        /* It resumes no earlier than where it parked. */
        qatomic_store_release(&b->sched_pub, sched_pack(b->park_pos, true));
    }
    qatomic_inc(&h->sched_gen);
    qemu_spin_unlock(&b->mail_lock);
    return true;
}

/* The core's own thread applies its mail, in the order it was posted. */
static __attribute__((noinline)) void
dsp_sched_apply_mail(SonicHDSPDSPState *s)
{
    SonicDspMail m[SONIC_DSP_MAIL_DEPTH];
    unsigned n;

    qemu_spin_lock(&s->mail_lock);
    n = s->mail_n;
    memcpy(m, s->mail, n * sizeof(m[0]));
    qatomic_set(&s->mail_n, 0);
    qemu_spin_unlock(&s->mail_lock);
    for (unsigned i = 0; i < n; i++) {
        if (m[i].word == SONIC_DSP_MAIL_EDGE && s->gate_owed &&
            m[i].at > s->gate_prev) {
            s->gate_late = true;        /* raised after that arbitration */
            s->gate_late_at = m[i].at;
        } else if (m[i].word == SONIC_DSP_MAIL_EDGE) {
            s->exact_at = m[i].at;
            dsp_irq_pin_edge(s, 2);
            s->exact_at = 0;
        } else if (s->exact_parked) {
            /* The offset divides by park_period, set when the core parks. */
            dsp_exact_wake(s, m[i].at, dsp_exact_watch_off(s, m[i].word));
        }
    }
    if (s->exact_parked) {
        dsp_sched_publish(s);
    }
}

/* The copy above is zero-filled on entry: keep it off the empty-mail path. */
static bool dsp_sched_take_mail(SonicHDSPDSPState *s)
{
    if (!qatomic_read(&s->mail_n)) {
        return false;
    }
    dsp_sched_apply_mail(s);
    return true;
}

static bool dsp_sched_before(uint64_t bb, const SonicHDSPDSPState *b,
                             uint64_t t, const SonicHDSPDSPState *a)
{
    return bb < t || (bb == t && b->index < a->index);
}

/*
 * Whether no peer could still act before (@t, @a): bounds read as one. A
 * peer that has reached the slice's target acts only in the next slice.
 */
static bool dsp_sched_may(const SonicHDSPDSPState *a, uint64_t t)
{
    SonicHDSPState *h = a->hub;
    uint64_t gen;

    t -= MIN(t, h->order_slack);
    do {
        gen = qatomic_load_acquire(&h->sched_gen);
        for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
            SonicHDSPDSPState *b = h->dsp[n];
            uint64_t bb;

            if (!b || b == a || !dsp_alive(b)) {
                continue;
            }
            bb = sched_unpack(qatomic_load_acquire(&b->sched_pub));
            if (bb < h->exact_target && dsp_sched_before(bb, b, t, a)) {
                return false;
            }
        }
    } while (qatomic_load_acquire(&h->sched_gen) != gen);
    return true;
}

/*
 * Before an access peers can see: wait for every earlier participant. False
 * when the core is being stopped, and the access must not happen.
 */
static bool dsp_exact_wait(SonicHDSPDSPState *a, uint64_t t, uint64_t need)
{
    a->sched_want = t;
    a->sched_need = need;
    a->sched_wait = true;
    qatomic_store_release(&a->sched_pub, sched_pack(t, false));
    if (a->hub->dsp_workers > 1) {
        smp_mb();               /* this bound before the peers' are read */
    }
    if (!dsp_sched_may(a, need)) {
        /* On one thread the scheduler resumes it only once it may go. */
        do {
            qemu_coroutine_yield();
        } while (!a->sched_quit && a->hub->dsp_workers > 1 &&
                 !dsp_sched_may(a, need));
    }
    a->sched_wait = false;
    if (a->sched_quit) {
        return false;
    }
    dsp_sched_take_mail(a);
    return true;
}

/* @strict: every peer reaches the access first, whatever the slack. */
static bool dsp_exact_sync_order(SonicHDSPDSPState *a, bool strict)
{
    SonicHDSPState *h = a->hub;
    uint64_t t;

    /* Outside a core's run the scheduler serves participants in order. */
    if (!h->dsp_exact || !a->sched_entered || !qemu_in_coroutine()) {
        return true;
    }
    t = dsp_exact_now(a);
    /* dsp_sched_may takes the slack off the clock it waits for. */
    if (!dsp_exact_wait(a, t, strict ? t + h->order_slack : t)) {
        return false;
    }
    a->seen_stamp = dsp_sched_stamp(a, t);
    return true;
}

static bool dsp_exact_sync(SonicHDSPDSPState *a)
{
    return dsp_exact_sync_order(a, false);
}

/*
 * x-dsp-order-window: a checked word's accesses do not wait, and are checked
 * against stamps instead; with no slip each read returns what strict order
 * would. Polled, parked-on and slipped words stay strict until reset.
 */
#define DSP_ORDER_RUN   64
#define DSP_ORDER_NEAR  16

enum { DSP_WORD_STRICT, DSP_WORD_CHECKED, DSP_WORD_PINNED };

typedef struct SonicDspWord {
    uint64_t prev_st;           /* stamp of the value before io_ram's */
    uint64_t last_st;           /* ... of its last write, changing or not */
    uint32_t prev;
    uint16_t writes;
    uint8_t state;
    QemuSpin lock;              /* with workers: one access's check at a time */
} SonicDspWord;

typedef struct SonicDspOrder {
    SonicDspWord word[0x800];
    uint64_t read[SONIC_HDSP_NUM_DSP][0x800];   /* stamp of its last read */
    uint64_t seen[SONIC_HDSP_NUM_DSP][0x800];   /* ... of the value it got */
} SonicDspOrder;

static void dsp_order_slip(SonicHDSPDSPState *s, unsigned word)
{
    SonicHDSPState *h = s->hub;

    qatomic_set(&h->order->word[word].state, DSP_WORD_PINNED);
    if (qatomic_fetch_inc(&h->dsp_order_slips) < 64) {
        qemu_log_mask(LOG_UNIMP, "sgi-sonic-hdsp: DSP %u: shared word 0x%03x "
                      "accessed out of core-time order\n", s->index, word);
    }
}

/*
 * Workers on other threads may access the word at once: its check and update
 * must be one step, or a racing pair can each miss the other's stamp.
 */
static void dsp_order_lock(SonicHDSPState *h, SonicDspWord *d)
{
    if (h->dsp_workers > 1) {
        qemu_spin_lock(&d->lock);
    }
}

/* x-dsp-order-hold-ns (test only): widen the step a peer must not split. */
static void dsp_order_hold(SonicHDSPState *h, SonicDspWord *d)
{
    if (d->state == DSP_WORD_CHECKED) {
        dsp_hold(h);
    }
}

static void dsp_order_unlock(SonicHDSPState *h, SonicDspWord *d)
{
    if (h->dsp_workers > 1) {
        qemu_spin_unlock(&d->lock);
    }
}

/* A checked word waits only while the core is a window ahead of a peer. */
static bool dsp_order_sync(SonicHDSPDSPState *a, bool checked)
{
    SonicHDSPState *h = a->hub;
    uint64_t t;

    if (!checked) {
        return dsp_exact_sync(a);
    }
    qatomic_inc(&h->dsp_order_checked);
    if (!a->sched_entered || !qemu_in_coroutine()) {
        return true;
    }
    t = dsp_exact_now(a);
    if (t <= h->order_window || dsp_sched_may(a, t - h->order_window)) {
        return true;
    }
    return dsp_exact_wait(a, t, t - h->order_window);
}

/*
 * Wait as the word's class asks, then hold it. A peer on another thread may
 * pin it in between: the access then waits as a strict one.
 */
static bool dsp_order_begin(SonicHDSPDSPState *s, SonicDspWord *d)
{
    SonicHDSPState *h = s->hub;
    bool checked = qatomic_read(&d->state) == DSP_WORD_CHECKED;

    if (!dsp_order_sync(s, checked)) {
        return false;
    }
    dsp_order_lock(h, d);
    if (checked && h->dsp_workers > 1 &&
        qatomic_read(&d->state) != DSP_WORD_CHECKED) {
        dsp_order_unlock(h, d);
        if (!dsp_exact_sync(s)) {
            return false;
        }
        dsp_order_lock(h, d);
    }
    return true;
}

static uint32_t dsp_order_read(SonicHDSPDSPState *s, unsigned word)
{
    SonicHDSPState *h = s->hub;
    SonicDspOrder *o = h->order;
    SonicDspWord *d = &o->word[word];
    uint64_t me, st;
    uint32_t val;

    if (!dsp_order_begin(s, d)) {
        return 0;
    }
    dsp_exact_watch(s, word);
    me = dsp_sched_stamp(s, dsp_exact_now(s));
    st = h->io_wlast[word];
    val = h->io_ram[word];
    dsp_order_hold(h, d);
    if (st > me) {
        /* A writer that ran ahead: the value before was current here. */
        if (d->prev_st > me) {
            dsp_order_slip(s, word);
        }
        st = d->prev_st;
        val = d->prev;
    }
    if ((d->last_st & 3) != s->index && d->last_st < me &&
        (me >> 2) - (d->last_st >> 2) <= DSP_ORDER_NEAR) {
        qatomic_set(&d->state, DSP_WORD_PINNED);    /* a peer polls it */
    }
    o->read[s->index][word] = me;
    o->seen[s->index][word] = st;
    dsp_order_unlock(h, d);
    return val;
}

static void dsp_order_write(SonicHDSPDSPState *s, unsigned word, uint32_t val)
{
    SonicHDSPState *h = s->hub;
    SonicDspOrder *o = h->order;
    SonicDspWord *d = &o->word[word];
    uint64_t me, cur_st;
    bool slipped = false;

    if (!dsp_order_begin(s, d)) {
        return;
    }
    me = dsp_sched_stamp(s, dsp_exact_now(s));
    cur_st = h->io_wlast[word];
    if (d->state == DSP_WORD_STRICT && ++d->writes >= DSP_ORDER_RUN) {
        qatomic_set(&d->state, DSP_WORD_CHECKED);
    }
    d->last_st = MAX(d->last_st, me);
    if (cur_st <= me ? h->io_ram[word] == val :
                       d->prev_st <= me && d->prev == val) {
        dsp_order_unlock(h, d);
        return;                         /* no read sees a difference */
    }
    for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
        if (n != s->index && o->read[n][word] > me) {
            dsp_order_slip(s, word);    /* that read missed this write */
            slipped = true;
            break;
        }
    }
    dsp_order_hold(h, d);
    if (cur_st <= me) {
        d->prev = h->io_ram[word];
        d->prev_st = cur_st;
        qatomic_set(&h->io_ram[word], val);
        dsp_exact_wake_word(s, word);
        dsp_order_unlock(h, d);
        return;
    }
    /* A peer wrote it later in core time: this becomes the value before. */
    if (d->prev_st > me && !slipped) {
        dsp_order_slip(s, word);
    }
    d->prev = val;
    d->prev_st = me;
    dsp_exact_wake_word(s, word);
    h->io_wlast[word] = cur_st;
    dsp_order_unlock(h, d);
}

/*
 * A parking core pins the words its loop polls. Returns the pass that would
 * have seen a change a peer ahead already made, capped at the pass holding
 * the core's next event, or ~0.
 */
static uint64_t dsp_order_park(SonicHDSPDSPState *s)
{
    SonicHDSPState *h = s->hub;
    SonicDspOrder *o = h->order;
    uint64_t best = UINT64_MAX;

    for (unsigned i = 0; i < s->nwatch; i++) {
        unsigned w = s->watch[i];
        uint64_t seen = o->seen[s->index][w], st, at, read;

        dsp_order_lock(h, &o->word[w]);
        qatomic_set(&o->word[w].state, DSP_WORD_PINNED);
        st = o->word[w].prev_st > seen ? o->word[w].prev_st : h->io_wlast[w];
        dsp_order_unlock(h, &o->word[w]);
        if (st <= seen) {
            continue;
        }
        at = (st >> 2) + ((st & 3) > s->index ? 1 : 0);
        read = s->park_pos + dsp_exact_watch_off(s, w);
        if (at > read) {
            at = s->park_pos + DIV_ROUND_UP(at - read, s->park_period) *
                               s->park_period;
        } else {
            at = s->park_pos;
        }
        best = MIN(best, at);
    }
    if (best != UINT64_MAX && best > s->park_until) {
        best = s->park_pos + (s->park_until - s->park_pos) /
                             s->park_period * s->park_period;
    }
    return best;
}

/*
 * DSP 3's IRQC is driven by DSP 0's TIO1: DSP 3 passes DSP 0's bound, or,
 * while DSP 0 is parked, that of a core which could wake it, only while IRQC
 * cannot be taken (the JIT's gate).
 */
static uint64_t dsp_sched_limit(const SonicHDSPDSPState *s)
{
    SonicHDSPState *h = s->hub;
    SonicHDSPDSPState *drv = h->dsp[0];
    uint64_t lim, gen, pub;

    if (s->index != 3 || !drv || !dsp_alive(drv)) {
        return UINT64_MAX;
    }
    do {
        gen = qatomic_load_acquire(&h->sched_gen);
        pub = qatomic_load_acquire(&drv->sched_pub);
        lim = sched_unpack(pub);
        for (unsigned n = 1; (pub & 1) && n < 3; n++) {
            SonicHDSPDSPState *b = h->dsp[n];

            if (b && dsp_alive(b)) {
                lim = MIN(lim, sched_unpack(qatomic_load_acquire(
                                                &b->sched_pub)));
            }
        }
    } while (qatomic_load_acquire(&h->sched_gen) != gen);
    return lim;
}

static void coroutine_fn dsp_sched_co(void *opaque)
{
    SonicHDSPDSPState *s = opaque;

    while (!s->sched_quit) {
        uint64_t target = s->hub->exact_target, lim = dsp_sched_limit(s);

        s->gate_at = lim < target ? lim : UINT64_MAX;
        if (!s->exact_parked && s->clk_pos < target &&
            (s->clk_pos < lim || !s->gate_held)) {
            s->gate_held = false;
            dsp_exact_run(s, target - s->clk_pos);
        }
        if (!s->sched_quit) {
            qemu_coroutine_yield();
        }
    }
}

/* End a core's coroutine: a run suspended at an access leaves its block. */
static void dsp_sched_stop(SonicHDSPDSPState *s)
{
    if (!s->sched_co) {
        return;
    }
    assert(!qemu_in_coroutine());
    s->sched_quit = true;
    sonic_dsp_jit_set_halt(s->jit, true);
    s->sched_entered = true;
    qemu_coroutine_enter(s->sched_co);      /* runs to its end */
    s->sched_entered = false;
    sonic_dsp_jit_set_halt(s->jit, false);
    s->sched_co = NULL;
    s->sched_wait = false;
    s->sched_quit = false;
}

/* A parked core's due event: fired without entering it, or it wakes. */
static void dsp_sched_parked(SonicHDSPDSPState *s)
{
    uint64_t until = s->park_until;

    if (s->park_events) {
        dsp_exact_wake(s, until, s->park_off);
        return;
    }
    s->exact_at = until;
    dsp_exact_tick(s, until);
    s->exact_at = 0;
    if (s->exact_parked) {
        s->park_until = MIN(dsp_exact_timer_deadline(s),
                            dsp_exact_next_stop(s, until));
        dsp_sched_publish(s);
    }
}

/*
 * DSP 0 has passed where DSP 3 stopped at its gate: arbitrate there with the
 * edges raised before its last instruction, then raise the later one.
 */
static void dsp_gate_resolve(SonicHDSPDSPState *s)
{
    if (!s->gate_owed) {
        return;
    }
    s->gate_owed = false;
    sonic_dsp_jit_take_owed(s->jit);
    if (s->gate_late) {
        s->gate_late = false;
        s->exact_at = s->gate_late_at;
        dsp_irq_pin_edge(s, 2);
        s->exact_at = 0;
    }
}

/* Act for @s at its bound: its parked event, or its run until it yields. */
static void dsp_sched_act(SonicHDSPDSPState *s)
{
    if (s->exact_parked) {
        /* Mail posted before the peers moved past is taken first. */
        if (!dsp_sched_take_mail(s)) {
            dsp_sched_parked(s);
        }
        return;
    }
    if (!s->sched_wait) {
        dsp_sched_take_mail(s);
        dsp_gate_resolve(s);
    }
    if (!s->sched_co) {
        s->sched_co = qemu_coroutine_create(dsp_sched_co, s);
    }
    s->sched_entered = true;
    qemu_coroutine_enter(s->sched_co);
    s->sched_entered = false;
    if (!s->exact_parked && !s->sched_wait) {
        dsp_sched_publish(s);
    }
}

/* Whether every core has reached @target: bounds and mail read as one. */
static bool dsp_sched_done(SonicHDSPState *h, uint64_t target)
{
    uint64_t gen;

    do {
        gen = qatomic_load_acquire(&h->sched_gen);
        for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
            SonicHDSPDSPState *s = h->dsp[n];
            uint64_t pub;

            if (!s || !dsp_alive(s)) {
                continue;
            }
            pub = qatomic_load_acquire(&s->sched_pub);
            if (qatomic_read(&s->mail_n) ||
                ((pub & 1) ? sched_unpack(pub) <= target :
                             sched_unpack(pub) < target)) {
                return false;
            }
        }
    } while (qatomic_load_acquire(&h->sched_gen) != gen);
    return true;
}

static void dsp_sched_pause(unsigned *spins)
{
    if (++*spins % 65536) {
        cpu_relax();
    } else {
        g_thread_yield();
    }
}

/* The two earliest bounds that dsp_sched_may weighs, in (clock, core) order. */
typedef struct SonicDspLows {
    const SonicHDSPDSPState *core[2];
    uint64_t bound[2];
} SonicDspLows;

static void dsp_sched_lows(SonicHDSPState *h, SonicDspLows *l)
{
    *l = (SonicDspLows) { };
    for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
        SonicHDSPDSPState *b = h->dsp[n];
        uint64_t bb;

        if (!b || !dsp_alive(b)) {
            continue;
        }
        bb = sched_unpack(qatomic_read(&b->sched_pub));
        if (bb >= h->exact_target) {
            continue;
        }
        if (!l->core[0] || dsp_sched_before(bb, b, l->bound[0], l->core[0])) {
            l->core[1] = l->core[0];
            l->bound[1] = l->bound[0];
            l->core[0] = b;
            l->bound[0] = bb;
        } else if (!l->core[1] ||
                   dsp_sched_before(bb, b, l->bound[1], l->core[1])) {
            l->core[1] = b;
            l->bound[1] = bb;
        }
    }
}

/* dsp_sched_may from the lows: no peer is earlier if the earliest is not. */
static bool dsp_sched_may_low(const SonicDspLows *l,
                              const SonicHDSPDSPState *a, uint64_t t)
{
    unsigned k = l->core[0] == a;

    t -= MIN(t, a->hub->order_slack);
    return !l->core[k] || !dsp_sched_before(l->bound[k], l->core[k], t, a);
}

/* Run this thread's @cores to @target in (clock, core) order. */
static void dsp_sched_work(SonicHDSPState *h, unsigned cores,
                           uint64_t target)
{
    /* On one thread only this pass's mail moves a bound while it scans. */
    bool one = h->dsp_workers <= 1;
    unsigned spins = 0;

    for (;;) {
        SonicHDSPDSPState *best = NULL;
        uint64_t bb = 0;
        bool busy = false;
        SonicDspLows lows;

        if (one) {
            dsp_sched_lows(h, &lows);
        }
        for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
            SonicHDSPDSPState *s = h->dsp[n];
            uint64_t at;
            bool ready;

            if (!s || !(cores & (1u << n)) || !dsp_alive(s)) {
                continue;
            }
            if (dsp_sched_take_mail(s) && one) {
                dsp_sched_lows(h, &lows);
            }
            if (s->exact_parked) {
                if (s->park_until > target) {
                    continue;
                }
                at = s->park_until;
                ready = one ? dsp_sched_may_low(&lows, s, at) :
                              dsp_sched_may(s, at);
            } else if (s->sched_wait) {
                if (s->sched_want >= target) {
                    continue;
                }
                at = s->sched_want;
                ready = one ? dsp_sched_may_low(&lows, s, s->sched_need) :
                              dsp_sched_may(s, s->sched_need);
            } else {
                if (s->clk_pos >= target) {
                    continue;
                }
                at = s->clk_pos;
                ready = !s->gate_held || at < dsp_sched_limit(s);
            }
            busy = true;
            if (ready && (!best || at < bb)) {
                best = s;
                bb = at;
            }
        }
        if (best) {
            dsp_sched_act(best);
            spins = 0;
        } else if (!busy && dsp_sched_done(h, target)) {
            return;
        } else {
            dsp_sched_pause(&spins);
        }
    }
}

/* Run every core to @target; helpers run theirs, this thread the rest. */
static void dsp_sched_run(SonicHDSPState *h, uint64_t target)
{
    unsigned spins = 0;

    assert(!qemu_in_coroutine());
    for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
        SonicHDSPDSPState *s = h->dsp[n];

        if (!s) {
            continue;
        }
        if (!dsp_alive(s)) {
            s->exact_parked = false;
            s->clk_pos = s->timer_clk = MAX(s->clk_pos, target);
        }
        dsp_sched_publish(s);       /* the host may have changed it */
    }
    if (h->dsp_workers > 1) {
        qatomic_set(&h->workers_busy, h->dsp_workers - 1);
        qatomic_inc(&h->slice_seq);
        for (unsigned w = 1; w < h->dsp_workers; w++) {
            qemu_event_set(&h->workers[w].go);
        }
    }
    dsp_sched_work(h, h->dsp_workers > 1 ? h->workers[0].cores : ~0u, target);
    while (qatomic_load_acquire(&h->workers_busy)) {
        dsp_sched_pause(&spins);
    }
    for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
        if (h->dsp[n] && h->dsp[n]->gate_owed) {
            dsp_sched_take_mail(h->dsp[n]);
            dsp_gate_resolve(h->dsp[n]);    /* every edge before it is in */
        }
    }
    if (qatomic_xchg(&h->xint_deferred, false)) {
        sonic_hdsp_update_irq(h);
    }
}

/* A helper's wait for the next slice: spin a little, then sleep. */
static void dsp_worker_idle(SonicDspWorker *w, uint32_t seen)
{
    SonicHDSPState *h = w->hub;
    int64_t until = get_clock() + DSP_WORKER_SPIN_NS;

    for (unsigned k = 1;; k++) {
        if (qatomic_load_acquire(&h->slice_seq) != seen ||
            qatomic_read(&h->workers_quit)) {
            return;
        }
        if (!(k % 256) && get_clock() > until) {
            break;
        }
        cpu_relax();
    }
    qemu_event_reset(&w->go);
    if (qatomic_load_acquire(&h->slice_seq) == seen &&
        !qatomic_read(&h->workers_quit)) {
        qemu_event_wait(&w->go);
    }
}

static void *dsp_worker_thread(void *opaque)
{
    SonicDspWorker *w = opaque;
    SonicHDSPState *h = w->hub;
    uint32_t seen = 0;

    rcu_register_thread();
    while (!qatomic_read(&h->workers_quit)) {
        uint32_t seq = qatomic_load_acquire(&h->slice_seq);

        if (seq == seen) {
            dsp_worker_idle(w, seen);
            continue;
        }
        seen = seq;
        dsp_sched_work(h, w->cores, h->exact_target);
        qatomic_dec(&h->workers_busy);
    }
    rcu_unregister_thread();
    return NULL;
}

/*
 * x-dsp-worker-map, a digit per DSP ("0110"). Two workers default to {0, 3}
 * {1, 2}, keeping DSP 3 by its IRQC's driver; four take one each.
 */
static bool dsp_worker_map_parse(SonicHDSPState *h, Error **errp)
{
    const char *m = h->worker_map;
    unsigned used = 0, n = 0;

    for (unsigned k = 0; k < SONIC_HDSP_NUM_DSP; k++) {
        h->worker_of[k] = h->dsp_workers == 2 ? (k == 1 || k == 2) :
                          h->dsp_workers == 4 ? k : 0;
    }
    if (!m) {
        return true;
    }
    for (; h->dsp_exact && n < SONIC_HDSP_NUM_DSP; n++) {
        if (m[n] < '0' || m[n] >= '0' + h->dsp_workers) {
            break;
        }
        h->worker_of[n] = m[n] - '0';
        used |= 1u << h->worker_of[n];
    }
    if (n == SONIC_HDSP_NUM_DSP && !m[n] &&
        used == (1u << h->dsp_workers) - 1) {
        return true;
    }
    error_setg(errp, "sgi-sonic-hdsp: x-dsp-worker-map needs x-dsp-exact and "
               "a worker below x-dsp-workers for each DSP, each one used");
    return false;
}

static void dsp_workers_start(SonicHDSPState *h)
{
    h->workers = g_new0(SonicDspWorker, h->dsp_workers);
    for (unsigned n = 0; n < SONIC_HDSP_NUM_DSP; n++) {
        h->workers[h->worker_of[n]].cores |= 1u << n;
    }
    for (unsigned w = 0; w < h->dsp_workers; w++) {
        SonicDspWorker *k = &h->workers[w];
        g_autofree char *name = g_strdup_printf("hdsp-worker%u", w);

        k->hub = h;
        qemu_event_init(&k->go, false);
        if (w) {
            qemu_thread_create(&k->thread, name, dsp_worker_thread, k,
                               QEMU_THREAD_JOINABLE);
        }
    }
}

/* Between slices the helpers only wait: wake them to leave. */
static void dsp_workers_stop(SonicHDSPState *h)
{
    if (!h->workers) {
        return;
    }
    qatomic_set(&h->workers_quit, true);
    for (unsigned w = 1; w < h->dsp_workers; w++) {
        qemu_event_set(&h->workers[w].go);
        qemu_thread_join(&h->workers[w].thread);
    }
    for (unsigned w = 0; w < h->dsp_workers; w++) {
        qemu_event_destroy(&h->workers[w].go);
    }
    g_free(h->workers);
    h->workers = NULL;
}

/* A timer write can bring the core's next event before its stretch's end. */
static void dsp_exact_restop(SonicHDSPDSPState *s)
{
#ifdef CONFIG_DSP56300_JIT
    if (s->exact_running && s->in_access) {
        uint64_t now = dsp_pos(s);

        sonic_dsp_jit_end_budget_by(s->jit,
                                    MIN(dsp_exact_segment(s, now) - now,
                                        INT32_MAX));
    }
#endif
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
        dsp_sched_run(h, h->exact_target);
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
    int64_t t = h->dsp_last_ns, next_frame;
    unsigned ticks = 0, slots = 0, max_ticks = DSP_MAX_FRAMES_PER_SLICE;

    now = sonic_hdsp_card_step(h, t, now);
    if (!h->dsp_threads) {
        /* A step the card may run holds its frames: none are dropped. */
        max_ticks = MAX(max_ticks, muldiv64(h->card_step_ns, h->sample_rate,
                                            NANOSECONDS_PER_SECOND) + 2);
    }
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
            if (++ticks >= max_ticks) {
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

/* A slice's work, on the card thread when there is one. */
void sonic_hdsp_dsp_slice_run(SonicHDSPState *h)
{
    sonic_hdsp_iop_catch_up(h);         /* the cores never pass the i960 */
    dsp_advance(h, sonic_hdsp_card_ns(h));
}

static void dsp_slice(void *opaque)
{
    SonicHDSPState *h = opaque;
    int64_t start = now_ns(), end, rest;
    uint64_t lag = h->card_lag;

    /* Armed first: the i960's accesses below catch the cores up to them. */
    if (dsp_any_out_of_reset(h)) {
        timer_mod(h->dsp_timer, start + DSP_SLICE_NS);
    }
    if (h->card_thread) {
        sonic_hdsp_card_slice(h);
        return;
    }
    sonic_hdsp_dsp_slice_run(h);
    /* Behind, the card rests as long as it ran (to a step): the vCPU's turn. */
    end = now_ns();
    rest = end + MAX(DSP_SLICE_NS, MIN(end - start, (int64_t)h->card_step_ns));
    if (h->card_lag > lag && timer_pending(h->dsp_timer)) {
        timer_mod(h->dsp_timer, rest);
        if (timer_pending(h->iop_timer) &&
            timer_expire_time_ns(h->iop_timer) < rest) {
            timer_mod(h->iop_timer, rest);  /* the next slice runs it first */
        }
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
    if (!h->card_step_ns || h->card_step_ns > NANOSECONDS_PER_SECOND) {
        error_setg(errp, "sgi-sonic-hdsp: x-card-max-step-ns must be 1 ns "
                   "to 1 s");
        return false;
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
    if (h->dsp_workers != 1 && (!h->dsp_exact || !h->dsp_workers ||
                                h->dsp_workers > 4 ||
                                (!h->worker_map && h->dsp_workers == 3))) {
        error_setg(errp, "sgi-sonic-hdsp: x-dsp-workers must be 1, 2 or 4, "
                   "or up to 4 with x-dsp-worker-map, and more than 1 needs "
                   "x-dsp-exact");
        return false;
    }
    if (!dsp_worker_map_parse(h, errp)) {
        return false;
    }
    if (h->order_slack && (!h->dsp_exact || h->order_window)) {
        error_setg(errp, "sgi-sonic-hdsp: x-dsp-order-slack needs x-dsp-exact "
                   "and no x-dsp-order-window");
        return false;
    }
    if (h->order_slack > 1000) {
        error_setg(errp, "sgi-sonic-hdsp: x-dsp-order-slack is at most 1000 "
                   "clocks; more makes DSP 0's frame loop miss frames");
        return false;
    }
    if (h->order_window && !h->dsp_exact) {
        error_setg(errp, "sgi-sonic-hdsp: x-dsp-order-window needs "
                   "x-dsp-exact");
        return false;
    }
    if (h->dsp_exact && h->essi1_chain) {
        error_setg(errp, "sgi-sonic-hdsp: x-essi1-chain is not ordered by "
                   "x-dsp-exact");
        return false;
    }
    if (!h->dsp_exact && h->card_thread_prop == ON_OFF_AUTO_ON) {
        error_setg(errp, "sgi-sonic-hdsp: x-dsp-card-thread needs "
                   "x-dsp-exact");
        return false;
    }
    if (h->dsp_exact) {
        h->dsp_threads_prop = ON_OFF_AUTO_OFF;
        /* The thread keeps slices off the main loop; it is not replayable. */
        h->card_thread = h->card_thread_prop == ON_OFF_AUTO_ON ||
                         (h->card_thread_prop == ON_OFF_AUTO_AUTO &&
                          !icount_enabled() &&
                          replay_mode == REPLAY_MODE_NONE);
        if (h->card_thread && (icount_enabled() ||
                               replay_mode != REPLAY_MODE_NONE)) {
            error_setg(errp, "sgi-sonic-hdsp: x-dsp-card-thread=on cannot "
                       "run with icount or record/replay");
            return false;
        }
    }
    if (h->card_defer_access && !h->card_thread) {
        error_setg(errp, "sgi-sonic-hdsp: x-card-defer-access needs "
                   "x-dsp-card-thread");
        return false;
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
    if (h->order_window) {
        h->order = g_new0(SonicDspOrder, 1);
    }
    if (h->dsp_workers > 1) {
        dsp_workers_start(h);
    }
    return true;
}

void sonic_hdsp_dsp_unrealize(SonicHDSPState *h)
{
    dsp_threads_stop(h);
    dsp_workers_stop(h);
    g_free(h->order);
    h->order = NULL;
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
    int64_t now = sonic_hdsp_card_ns(h);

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
    if (h->order) {
        memset(h->order, 0, sizeof(*h->order));
    }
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
    int64_t now = sonic_hdsp_card_ns(h);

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
