/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Sonic Solutions USP audio board: one DSP.
 *
 * The page rates the processor a DSP56001-family part. This runs it on the
 * DSP56300 interpreter in hw/coproc/dsp56300, which executes the DSP56000
 * instruction subset, and adds what that core leaves out: the byte-wide host
 * interface of the DSP56001 (both sides), its host bootstrap, the on-chip
 * port and control registers the board's programs touch, and the memory map
 * the page requires. The DSP56001 interrupt vectors are the table in the
 * user's manual, which the core takes as byte offsets from zero. The JIT can
 * stand in for the interpreter; the core_*() functions hide which one runs.
 *
 * Hardware reference: docs/system/mips/sgi/hardware/sonic-usp.rst.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/main-loop.h"
#include "qemu/processor.h"
#include "qemu/rcu.h"
#include "migration/vmstate.h"
#include "hw/misc/sgi-sonic-usp.h"
#include "sgi-sonic-dsp-jit.h"

/* Approximation: two clocks of the 66 MHz the library holds per cycle. */
#define DSP_CYCLE_NS    30
#define DSP_SLICE_NS    25000
#define TMR_MIN_NS      (DSP_SLICE_NS / 10)
#define DSP_SPAN_MAX_NS (4 * DSP_SLICE_NS)
/* The most board time to run at once; time beyond it is dropped. */
#define LAG_MAX_NS      (10 * SCALE_MS)
/* With threads: how far a host access itself runs the board, and how far
 * behind the board must be for the access to leave that to them. */
#define THREAD_HOST_NS  (4 * DSP_SLICE_NS)
#define THREAD_BUSY_NS  (20 * DSP_SLICE_NS)
#define THREAD_SLEEP_US 200
#define THREAD_SPIN_NS  (100 * SCALE_US)
/*
 * For so long after a host command the threads stay awake for the next one,
 * and take up time in steps this small.
 */
#define HOST_NEAR_NS    (500 * SCALE_US)
#define HOST_SLICE_NS   2000
/* The threads hold nobody up, so they make up for a stall this long. */
#define THREAD_LAG_NS   (250 * SCALE_MS)
/* How far a DSP may run ahead of the others. */
#define AHEAD_NS        12000
/* A host port access takes this long; a repeated poll, at most so long. */
#define POLL_NS         1000
#define POLL_HOST_NS    (100 * SCALE_US)
#define THREADS_MIN_CPUS 6
#define PAUSE_SPINS     4000
#define BOOT_WORDS      512

/* Host side. */
#define HOST_ICR        0
#define HOST_CVR        1
#define HOST_ISR        2
#define HOST_IVR        3
#define HOST_TXH        5
#define HOST_TXM        6
#define HOST_TXL        7

#define ICR_RREQ        0x01
#define ICR_TREQ        0x02
#define ICR_HF0         0x08
#define ICR_HF1         0x10
#define ICR_HM          0x60
#define ICR_INIT        0x80
#define ICR_MASK        0xfb

#define ISR_RXDF        0x01
#define ISR_TXDE        0x02
#define ISR_TRDY        0x04
#define ISR_HF2         0x08
#define ISR_HF3         0x10
#define ISR_DMA         0x40
#define ISR_HREQ        0x80

#define CVR_HV          0x1f
#define CVR_HC          0x80
#define CVR_RESET       0x12
#define IVR_RESET       0x0f

/* DSP side. */
#define HCR_HRIE        0x01
#define HCR_HTIE        0x02
#define HCR_HCIE        0x04
#define HCR_HF          0x18
#define HCR_MASK        0x1f
#define HSR_HRDF        0x01
#define HSR_HTDE        0x02
#define HSR_HCP         0x04
#define HSR_HF0         0x08
#define HSR_HF1         0x10
#define HSR_DMA         0x80

#define VEC_IRQA        0x08
#define VEC_IRQB        0x0a
#define VEC_SSI_RX      0x0c
#define VEC_SSI_TX      0x10
#define VEC_SCI_TX      0x18
#define VEC_HOST_RX     0x20
#define VEC_HOST_TX     0x22
#define VEC_TIMER       0x3c

/* X:, the on-chip peripherals. */
#define X_PBC           0xffe0
#define X_PCC           0xffe1
#define X_PBDDR         0xffe2
#define X_PCDDR         0xffe3
#define X_PBD           0xffe4
#define X_PCD           0xffe5
#define X_HCR           0xffe8
#define X_HSR           0xffe9
#define X_HRX           0xffeb
#define X_TCSR          0xffde
#define X_TCR           0xffdf
#define X_CRA           0xffec
#define X_CRB           0xffed
#define X_SSISR         0xffee
#define X_SSITX         0xffef          /* the receive register when read */
#define X_SCR           0xfff0
#define X_SSR           0xfff1
#define X_SCCR          0xfff2
#define X_STXA          0xfff3
#define X_STXH          0xfff6
#define X_PCTL          0xfffd
#define X_BCR           0xfffe
#define X_IPR           0xffff

#define PCD_IRQ         (1u << 2)
#define IPR_HPL_SHIFT   10
#define IPR_IBL_SHIFT   3
#define IPR_SSL_SHIFT   12
#define IPR_SCL_SHIFT   14
#define IPR_TML_SHIFT   16
#define IPR_MASK        0x03ffff        /* bits 23:18 read zero */
#define SCR_WDS         0x0007
#define SCR_TE          0x0200
#define SCR_TIE         0x1000
#define SCR_TMIE        0x2000
#define SCCR_CD         0x0fff
#define SCCR_SCP        0x2000
#define SCCR_TCM        0x8000
#define SSR_TRNE        0x01
#define SSR_TDRE        0x02
#define TCSR_TE         0x01
#define TCSR_TIE        0x02
#define TCSR_TC         0x38
#define TCSR_TS         0x80
#define TCSR_DI         0x200
#define TCSR_MASK       0x77f           /* every bit but TS and the reserved */
/* Approximation: the library's DSP clock, which the timer counts by two. */
#define DSP_CLOCK_KHZ   66000
#define CRB_SCKD        0x0020          /* the DSP drives the bit clock */
#define CRB_MOD         0x0800          /* network mode */
#define CRB_TE          0x1000
#define CRB_RE          0x2000
#define CRB_TIE         0x4000
#define CRB_RIE         0x8000
#define SSISR_ROE       0x20
#define SSISR_TFS       0x04
#define SSISR_RFS       0x08
#define SSISR_TDE       0x40
#define SSISR_RDF       0x80
/* Approximation: a time slot on the port, and so a word, is 64 cycles. */
#define SSI_SLOT_CYCLES 64
#define SSI_WORD_NS     (SSI_SLOT_CYCLES * DSP_CYCLE_NS)
/* Approximation: the converter's side, six words a frame of 48 kHz. */
#define SSI_EXT_WORD_NS (NANOSECONDS_PER_SECOND / (6 * 48000))
/*
 * Port B pin 14 of DSP 2 is the line DSPs 0 and 1 read on their own pin 14
 * and take on IRQB. It is high until DSP 2 drives it low.
 */
#define PB_PIN14        (1u << 14)
#define PIN14_DSP       2
#define IRQB_DSPS       2
/* Approximation: one audio box answers on DSP 2's port, an 8-channel ADA8. */
#define BOX_DSP         2
/* Samples go out in frames of ten slots at 48 kHz: 6250 / 3 ns a slot. */
#define CLK_SLOTS       10
#define CLK_SLOT_NUM    6250
#define CLK_SLOT_DEN    3
#define BOX_ADDR        1
#define BOX_TYPE        144
#define BOX_ID_CMD      1
#define BOX_VERSION_CMD 2
#define BCR_MASK        0xffff

static int64_t dsp_access_ns(const SonicUspDsp *d);
static void dsp_stop(SonicUspDsp *d);

/* The DSP's own time: an access's, or that of the event being handled. */
static int64_t now_ns(const SonicUspDsp *d)
{
    return d->in_core ? dsp_access_ns(d) :
                        MAX(d->now, qatomic_read(&d->shared->now));
}

/* Find the DSP's first event; at one time, the first of the enum. */
static void ev_scan(SonicUspDsp *d)
{
    d->ev_next = 0;
    for (unsigned int ev = 1; ev < USP_EVENTS; ev++) {
        if (d->ev[ev] < d->ev[d->ev_next]) {
            d->ev_next = ev;
        }
    }
    d->ev_when = d->ev[d->ev_next];
}

static void ev_at(SonicUspDsp *d, SonicUspEvent ev, int64_t when)
{
    d->ev[ev] = when;
    if (d->in_core && when < d->run_end) {
        dsp_stop(d);            /* the run was to end at the next event */
    }
    if (when < d->ev_when || (when == d->ev_when && ev < d->ev_next)) {
        d->ev_when = when;
        d->ev_next = ev;
    } else if (ev == d->ev_next) {
        ev_scan(d);
    }
}

static void ev_off(SonicUspDsp *d, SonicUspEvent ev)
{
    d->ev[ev] = INT64_MAX;
    if (ev == d->ev_next) {
        ev_scan(d);
    }
}

static bool ev_on(const SonicUspDsp *d, SonicUspEvent ev)
{
    return d->ev[ev] != INT64_MAX;
}

static uint32_t tx_word(const SonicUspDsp *d)
{
    return (d->txb[0] << 16) | (d->txb[1] << 8) | d->txb[2];
}

/* The interrupt level the host interface has, or -1 when IPR disables it. */
static int host_ipl(const SonicUspDsp *d)
{
    return (int)((d->ipr >> IPR_HPL_SHIFT) & 3) - 1;
}

static uint8_t host_isr(const SonicUspDsp *d)
{
    uint8_t isr = (d->rxdf ? ISR_RXDF : 0) | (d->txde ? ISR_TXDE : 0) |
                  ((d->txde && !d->hrdf) ? ISR_TRDY : 0) |
                  ((d->hcr & 0x08) ? ISR_HF2 : 0) |
                  ((d->hcr & 0x10) ? ISR_HF3 : 0) |
                  ((d->icr & ICR_HM) ? ISR_DMA : 0);

    if (((d->icr & ICR_RREQ) && d->rxdf) || ((d->icr & ICR_TREQ) && d->txde)) {
        isr |= ISR_HREQ;
    }
    return isr;
}

static uint8_t dsp_hsr(const SonicUspDsp *d)
{
    return (d->hrdf ? HSR_HRDF : 0) | (d->htde ? HSR_HTDE : 0) |
           (d->hc && !d->hc_after ? HSR_HCP : 0) |
           ((d->icr & ICR_HF0) ? HSR_HF0 : 0) |
           ((d->icr & ICR_HF1) ? HSR_HF1 : 0) |
           ((d->icr & ICR_HM) ? HSR_DMA : 0);
}

static bool dsp_pin(const SonicUspDsp *d)
{
    return (d->pcddr & d->pcd & PCD_IRQ) != 0;
}

static void pin_update(SonicUspDsp *d)
{
    if (d->pin_changed) {
        d->pin_changed(d->pin_opaque);
    }
}

/* ---- the core: the interpreter, or the JIT ------------------------------ */

static void dsp_irq_taken(void *opaque, uint32_t vector);

static void core_reset(SonicUspDsp *d)
{
    dsp56300_reset(&d->core, 0);
#ifdef CONFIG_DSP56300_JIT
    memset(d->irq_level, 0, sizeof(d->irq_level));
    if (d->jit) {
        sonic_dsp_jit_reset(d->jit, 0, 0);
    }
#endif
}

/* The JIT does not call out when it takes an interrupt, so ask it. */
static void core_irqs_taken(SonicUspDsp *d)
{
#ifdef CONFIG_DSP56300_JIT
    uint64_t taken[2];

    if (!d->jit) {
        return;
    }
    sonic_dsp_jit_take_irqs_taken(d->jit, taken);
    if (d->hc_raised && (taken[0] & BIT_ULL(d->hc_vec / 2))) {
        dsp_irq_taken(d, d->hc_vec);
    }
    if (taken[0] & BIT_ULL(VEC_TIMER / 2)) {
        dsp_irq_taken(d, VEC_TIMER);
    }
#endif
}

/* Run for @cycles or until the program waits; returns the cycles used. */
static uint64_t core_run(SonicUspDsp *d, uint64_t cycles)
{
#ifdef CONFIG_DSP56300_JIT
    if (d->jit) {
        uint32_t start = sonic_dsp_jit_cycles(d->jit);
        SonicDspJitExit why;

        d->run_cycles0 = start;
        sonic_dsp_jit_run(d->jit, cycles);
        why = sonic_dsp_jit_exit_reason(d->jit);
        /*
         * It skips the rest of a run on any loop that waits, also on one
         * whose exit wakes nobody here, so only WAIT and STOP may sleep.
         */
        d->core.idle = why == SONIC_DSP_JIT_WAIT || why == SONIC_DSP_JIT_STOP;
        d->polling = why == SONIC_DSP_JIT_IDLE;
        sonic_dsp_jit_set_halt(d->jit, false);
        core_irqs_taken(d);
        return sonic_dsp_jit_cycles(d->jit) - start;
    }
#endif
    d->run_cycles0 = d->core.cycles;
    return dsp56300_run(&d->core, cycles);
}

/* In an access of the core's: the cycles since its run began. */
static uint64_t core_access_cycles(const SonicUspDsp *d)
{
#ifdef CONFIG_DSP56300_JIT
    if (d->jit) {
        return sonic_dsp_jit_cycles(d->jit) +
               sonic_dsp_jit_block_cycles(d->jit) - (uint32_t)d->run_cycles0;
    }
#endif
    return d->core.cycles - d->run_cycles0;
}

/* What the program last read may have changed: it must read it again. */
static void core_forget_idle(SonicUspDsp *d)
{
    d->core.idle_pc = 0xffffffff;
#ifdef CONFIG_DSP56300_JIT
    if (d->jit) {
        sonic_dsp_jit_clear_idle(d->jit);
    }
#endif
}

static void core_irq_edge(SonicUspDsp *d, uint32_t vector, unsigned int ipl)
{
#ifdef CONFIG_DSP56300_JIT
    if (d->jit) {
        sonic_dsp_jit_irq_raise(d->jit, vector, ipl, false);
        return;
    }
#endif
    dsp56300_irq_raise(&d->core, vector, ipl);
}

static void core_irq_level(SonicUspDsp *d, uint32_t vector, unsigned int ipl)
{
#ifdef CONFIG_DSP56300_JIT
    if (d->jit) {
        /* Raising ends the compiled block, so only do it for a change. */
        if (d->irq_level[vector / 2] != ipl + 1) {
            d->irq_level[vector / 2] = ipl + 1;
            sonic_dsp_jit_irq_raise(d->jit, vector, ipl, true);
        }
        return;
    }
#endif
    dsp56300_irq_raise_level(&d->core, vector, ipl);
}

static void core_irq_lower(SonicUspDsp *d, uint32_t vector)
{
#ifdef CONFIG_DSP56300_JIT
    if (d->jit) {
        d->irq_level[vector / 2] = 0;
        sonic_dsp_jit_irq_lower(d->jit, vector);
        return;
    }
#endif
    dsp56300_irq_lower(&d->core, vector);
}

/*
 * The timer's request ends when the core takes it. The JIT reports that
 * late, so there it is an edge, which the core itself clears.
 */
static void core_irq_timer(SonicUspDsp *d, unsigned int ipl)
{
#ifdef CONFIG_DSP56300_JIT
    if (d->jit) {
        if (!sonic_dsp_jit_irq_pending(d->jit, VEC_TIMER)) {
            core_irq_edge(d, VEC_TIMER, ipl);
        }
        return;
    }
#endif
    core_irq_level(d, VEC_TIMER, ipl);
}

/* ---- scheduling -------------------------------------------------------- */

/* In a wait loop, or asleep: only an event or another DSP gets it on. */
static bool dsp_waits(const SonicUspDsp *d)
{
    return d->polling || d->core.idle;
}

/* End the run after this instruction. */
static void dsp_stop(SonicUspDsp *d)
{
#ifdef CONFIG_DSP56300_JIT
    if (d->jit) {
        sonic_dsp_jit_set_halt(d->jit, true);
        return;
    }
#endif
    d->core.stop = true;
}

/* Something the DSP may be waiting on has changed. */
static void dsp_kick(SonicUspDsp *d)
{
    if (!d->running) {
        return;
    }
    core_forget_idle(d);
    if (!d->in_core && dsp_waits(d)) {
        d->last_ns = MAX(d->poll_ns, now_ns(d));
        d->core.idle = d->polling = false;
    }
}

/* Have a DSP that waits look again at @ns, after its own events before then. */
static void dsp_look_at(SonicUspDsp *d, int64_t ns)
{
    if (ns < d->ev[USP_EV_RUN]) {
        ev_at(d, USP_EV_RUN, ns);
    }
    d->go_ns = MAX(d->go_ns, ns);
}

/* When @d last wrote @cell, or INT64_MAX. */
static int64_t dsp_wrote_ns(const SonicUspDsp *d, const void *cell)
{
    unsigned int n = ARRAY_SIZE(d->wrote);

    for (unsigned int i = 1; i <= MIN(d->n_wrote, n); i++) {
        if (d->wrote[(d->n_wrote - i) % n].cell == cell) {
            return d->wrote[(d->n_wrote - i) % n].ns;
        }
    }
    return INT64_MAX;
}

/* Run the DSP up to @end, or until it waits or has to stop. */
static void dsp_run(SonicUspDsp *d, int64_t end)
{
    uint64_t cycles, used;

    d->last_ns = MAX(d->last_ns, end - DSP_SPAN_MAX_NS);
    cycles = (end - d->last_ns) / DSP_CYCLE_NS;
    d->ran = true;
    d->run_end = end;
    d->in_core = true;
    used = core_run(d, cycles);
    d->in_core = false;
    d->last_ns = used ? d->last_ns + (int64_t)used * DSP_CYCLE_NS : end;
    if (!dsp_waits(d)) {
        return;
    }
    d->poll_ns = d->last_ns;
    qatomic_set(&d->waits, d->polls);
    if (d->polling) {           /* it may wait for what has no event */
        ev_at(d, USP_EV_RUN, d->poll_ns + DSP_SLICE_NS);
    }
}

static void dsp_look(void *opaque)
{
    dsp_kick(opaque);
}

/* ---- host interface ---------------------------------------------------- */

/* The two transfers between the host's byte registers and the DSP's. */
static void hi_transfer(SonicUspDsp *d)
{
    if (!d->txde && !d->hrdf) {
        d->hrx = tx_word(d);
        d->hrdf = true;
        d->txde = true;
    }
    if (!d->htde && !d->rxdf) {
        qatomic_set(&d->rxb[0], d->htx >> 16);
        qatomic_set(&d->rxb[1], d->htx >> 8);
        qatomic_set(&d->rxb[2], d->htx);
        d->rxdf = true;
        d->htde = true;
    }
}

/*
 * The interrupt core keeps one request per vector, so a command cannot be
 * told apart from a device that has its vector: it stays pending, logged.
 */
static bool hc_vec_clashes(const SonicUspDsp *d)
{
    uint32_t vec = (d->cvr & CVR_HV) * 2;

    return (vec >= VEC_IRQA && vec <= VEC_SSI_TX + 2) || vec == VEC_SCI_TX ||
           vec == VEC_HOST_RX || vec == VEC_HOST_TX || vec == VEC_TIMER;
}

/*
 * Priority within an IPL: IRQA, IRQB, host commands, host, then the SSI. The
 * host commands reach 0x3e; 0x3c is the timer's vector and ranks with it.
 */
static const uint8_t irq_order[] = {
    0x08, 0x0a, 0x24, 0x26, 0x28, 0x2a, 0x2c, 0x2e, 0x30, 0x32, 0x34, 0x36,
    0x38, 0x3a, 0x3e, VEC_HOST_RX, VEC_HOST_TX, 0x0e, VEC_SSI_RX, 0x12,
    VEC_SSI_TX, VEC_SCI_TX,
};

/* In an access of the core's: the DSP's own time. */
static int64_t dsp_access_ns(const SonicUspDsp *d)
{
    return d->last_ns + core_access_cycles(d) * DSP_CYCLE_NS;
}

/*
 * TFS is set in a frame's first slot, and in every slot in normal mode. A
 * read arms the next slot, which wakes a DSP parked on a flag loop.
 */
static bool ssi_tfs(SonicUspDsp *d)
{
    unsigned int slots = ((d->cra >> 8) & 0x1f) + 1;
    int64_t slot_ns = SSI_SLOT_CYCLES * DSP_CYCLE_NS;
    int64_t at = dsp_access_ns(d);
    int64_t slot = at / slot_ns;

    if (ev_on(d, USP_EV_CLK)) {
        return d->clk_slot == 1;        /* slot 0 is on the line */
    }
    if (!(d->crb & CRB_MOD) || slots == 1) {
        return true;
    }
    ev_at(d, USP_EV_SLOT, (slot + 1) * slot_ns);
    return slot % slots == 0;
}

static void ssi_word_sent(void *opaque);

static uint8_t ssi_sr(SonicUspDsp *d)
{
    /* A program that polls sees its word go; the event is for one that waits. */
    if (!d->tde && ev_on(d, USP_EV_SSI) &&
        dsp_access_ns(d) >= d->ev[USP_EV_SSI]) {
        ev_off(d, USP_EV_SSI);
        ssi_word_sent(d);
    }
    return (d->tde ? SSISR_TDE : 0) | (ssi_tfs(d) ? SSISR_TFS : 0) |
           (d->rdf ? SSISR_RDF : 0) | (d->rfs ? SSISR_RFS : 0) |
           (d->roe ? SSISR_ROE : 0);
}

/* The serial port's two interrupts, which IPR bits 13:12 enable. */
static void ssi_interrupts(SonicUspDsp *d)
{
    int ipl = (int)((d->ipr >> IPR_SSL_SHIFT) & 3) - 1;
    bool on = d->running && ipl >= 0;

    if (on && (d->crb & CRB_TIE) && d->tde) {
        core_irq_level(d, VEC_SSI_TX, ipl);
    } else {
        core_irq_lower(d, VEC_SSI_TX);
    }
    if (on && (d->crb & CRB_RIE) && d->rdf) {
        core_irq_level(d, VEC_SSI_RX, ipl);
    } else {
        core_irq_lower(d, VEC_SSI_RX);
    }
}

/*
 * DSP 2's port reaches the audio boxes: a word is address, command and data.
 * In command mode identify and version are answered, the rest taken silently.
 */
static bool ssi_reply(SonicUspDsp *d, uint32_t word, uint32_t *reply)
{
    unsigned int w = (word >> 8) & 0xffff;
    unsigned int addr = w >> 11, cmd = (w >> 8) & 7;

    if (d->index != BOX_DSP || !d->box_cmd) {
        return false;
    }
    switch (cmd) {
    case BOX_ID_CMD:
        *reply = (addr == BOX_ADDR ? BOX_TYPE << 1 : 0) << 8;
        return true;
    case BOX_VERSION_CMD:
        *reply = 0;
        return true;
    default:
        return false;
    }
}

static void ssi_clock_update(SonicUspDsp *d);

void sonic_usp_dsp_set_command_mode(SonicUspDsp *d, bool on)
{
    d->box_cmd = on;
    ssi_clock_update(d);
}

/* RFS goes with the word in RX and stays until the next word replaces it. */
static void ssi_receive(SonicUspDsp *d, uint32_t word, bool first)
{
    if (d->rdf) {
        d->roe = true;          /* the new word is dropped */
        return;
    }
    d->ssi_rx = word;
    d->rfs = first;
    d->rdf = true;
}

static void ssi_slot(void *opaque)
{
    dsp_kick(opaque);
}

static int32_t sext24(uint32_t v)
{
    return (int32_t)(v << 8) >> 8;
}

/*
 * DSP 2's port sends and receives one slot per tick while it is in network
 * mode with ten slots and not in command mode. A word the DSP has not
 * written in time goes out as silence, and the received word is zero.
 */
static void ssi_clock_tick(void *opaque)
{
    SonicUspDsp *d = opaque;
    unsigned int slot = d->clk_slot;

    if (slot < 8) {
        d->clk_out[slot] = d->tde ? 0 : sext24(d->ssi_tx);
    }
    d->tde = true;
    if (d->crb & CRB_RE) {
        ssi_receive(d, 0, slot == 1);   /* the word of the slot before */
    }
    if (slot == 7 && d->shared->audio_out) {
        d->shared->audio_out(d->shared->audio_opaque, d->clk_out);
    }
    d->clk_slot = (slot + 1) % CLK_SLOTS;
    d->clk_n++;
    ev_at(d, USP_EV_CLK,
              d->clk_base + d->clk_n * CLK_SLOT_NUM / CLK_SLOT_DEN);
    ssi_interrupts(d);
    dsp_kick(d);
}

static void ssi_clock_update(SonicUspDsp *d)
{
    bool want = d->index == BOX_DSP && d->running && !d->box_cmd &&
                (d->crb & CRB_MOD) && (d->crb & (CRB_TE | CRB_RE)) &&
                ((d->cra >> 8) & 0x1f) + 1 == CLK_SLOTS;

    if (!want) {
        ev_off(d, USP_EV_CLK);
    } else if (!ev_on(d, USP_EV_CLK)) {
        d->clk_base = now_ns(d);
        d->clk_n = 1;
        d->clk_slot = 0;
        ev_at(d, USP_EV_CLK,
                  d->clk_base + CLK_SLOT_NUM / CLK_SLOT_DEN);
    }
}

static void ssi_word_sent(void *opaque)
{
    SonicUspDsp *d = opaque;
    uint32_t reply;

    d->tde = true;
    if (ssi_reply(d, d->ssi_tx, &reply) && (d->crb & CRB_RE)) {
        ssi_receive(d, reply, true);
    }
    ssi_interrupts(d);
    dsp_kick(d);
}

static void ssi_crb_write(SonicUspDsp *d, uint32_t val)
{
    d->crb = val & 0xffff;
    ssi_clock_update(d);
    ssi_interrupts(d);
    dsp_kick(d);
}

/* In normal mode with the clock from the pin the converter sets the pace. */
static int64_t ssi_word_ns(const SonicUspDsp *d)
{
    return d->crb & (CRB_SCKD | CRB_MOD) ? SSI_WORD_NS : SSI_EXT_WORD_NS;
}

static void ssi_tx_write(SonicUspDsp *d, uint32_t val)
{
    d->ssi_tx = val & 0xffffff;
    d->tde = false;
    if (!ev_on(d, USP_EV_CLK) && !ev_on(d, USP_EV_SSI)) {
        int64_t at = dsp_access_ns(d), word = ssi_word_ns(d);

        /* A word that is in time for the next slot follows the last one. */
        if (at >= d->ssi_due + word) {
            d->ssi_due = at;
        }
        d->ssi_due += word;
        ev_at(d, USP_EV_SSI, d->ssi_due);
    }
    ssi_interrupts(d);
}

static uint32_t ssi_rx_read(SonicUspDsp *d)
{
    d->rdf = d->roe = false;
    ssi_interrupts(d);
    return d->ssi_rx;
}

static void ssi_reset(SonicUspDsp *d)
{
    d->cra = d->crb = d->ssi_tx = d->ssi_rx = 0;
    d->sci_scr = d->sci_sccr = 0;
    d->sci_tdre = true;
    d->sci_shift = d->sci_taken = false;
    ev_off(d, USP_EV_SCI);
    d->tde = true;              /* a reset sets TDE */
    d->rdf = d->roe = d->rfs = false;
    d->ssi_due = 0;
    ev_off(d, USP_EV_SSI);
    ev_off(d, USP_EV_SLOT);
    ev_off(d, USP_EV_CLK);
}

/* ---- the serial communication interface's transmitter ------------------- */

static void sci_interrupts(SonicUspDsp *d)
{
    int ipl = (int)((d->ipr >> IPR_SCL_SHIFT) & 3) - 1;

    if (d->running && ipl >= 0 && (d->sci_scr & SCR_TIE) && d->sci_tdre) {
        core_irq_level(d, VEC_SCI_TX, ipl);
    } else {
        core_irq_lower(d, VEC_SCI_TX);
    }
}

static int64_t sci_bits_ns(const SonicUspDsp *d, unsigned int sixteenths)
{
    int64_t clocks = ((d->sci_sccr & SCCR_CD) + 1) *
                     (d->sci_sccr & SCCR_SCP ? 8 : 1) *
                     (d->sci_scr & SCR_WDS ? 64 : 8);

    return clocks * sixteenths * 1000000 / 16 / DSP_CLOCK_KHZ;
}

/* Send the byte that waits. TDRE is next set in the second bit's middle. */
static void sci_send(SonicUspDsp *d)
{
    if (d->sci_shift || d->sci_tdre || !(d->sci_scr & SCR_TE)) {
        return;
    }
    if (d->sci_sccr & SCCR_TCM) {
        qemu_log_mask(LOG_UNIMP, "sgi-sonic-usp: DSP %u: the SCI's clock pin "
                      "is unmodelled\n", d->index);
        return;
    }
    d->sci_shift = true;
    d->sci_taken = false;
    ev_at(d, USP_EV_SCI,
          now_ns(d) + sci_bits_ns(d, d->sci_scr & SCR_WDS ? 18 : 24));
}

static void sci_tick(void *opaque)
{
    SonicUspDsp *d = opaque;
    unsigned int wds = d->sci_scr & SCR_WDS;

    if (!d->sci_taken) {
        d->sci_taken = d->sci_tdre = true;
        ev_at(d, USP_EV_SCI, now_ns(d) +
              (wds ? sci_bits_ns(d, (wds == 2 ? 160 : 176) - 18) :
                     sci_bits_ns(d, 128 - 24)));
    } else {
        d->sci_shift = false;
        sci_send(d);
    }
    sci_interrupts(d);
    dsp_kick(d);
}

static void sci_scr_write(SonicUspDsp *d, uint32_t val)
{
    d->sci_scr = val & 0xbfff;
    if (val & SCR_TMIE) {
        qemu_log_mask(LOG_UNIMP, "sgi-sonic-usp: DSP %u: the SCI timer is "
                      "unmodelled\n", d->index);
    }
    sci_send(d);
    sci_interrupts(d);
}

static uint32_t sci_ssr(const SonicUspDsp *d)
{
    return (d->sci_tdre ? SSR_TDRE : 0) |
           (d->sci_tdre && !d->sci_shift ? SSR_TRNE : 0);
}

/* What is sent goes nowhere: no source shows what the pin is wired to. */
static void sci_tx_write(SonicUspDsp *d)
{
    d->sci_tdre = false;
    sci_send(d);
    sci_interrupts(d);
}

/* ---- the on-chip timer -------------------------------------------------- */

static void tmr_interrupts(SonicUspDsp *d)
{
    int ipl = (int)((d->ipr >> IPR_TML_SHIFT) & 3) - 1;

    if (d->running && ipl >= 0 && (d->tcsr & TCSR_TIE) && d->ts) {
        core_irq_timer(d, ipl);
    } else {
        core_irq_lower(d, VEC_TIMER);
    }
}

/* Mode 0 counts the DSP clock by two: TCR + 1 counts between interrupts. */
static void tmr_arm(SonicUspDsp *d)
{
    int64_t ns = (int64_t)(d->tcr + 1) * 2 * 1000000 / DSP_CLOCK_KHZ;

    /* A period below the floor would starve the main loop. */
    ev_at(d, USP_EV_TIMER, now_ns(d) + MAX(ns, TMR_MIN_NS));
}

static void tmr_tick(void *opaque)
{
    SonicUspDsp *d = opaque;

    d->ts = true;
    tmr_arm(d);
    tmr_interrupts(d);
    dsp_kick(d);
}

static void tmr_write(SonicUspDsp *d, uint32_t val)
{
    d->tcsr = val & TCSR_MASK;
    if (!(d->tcsr & TCSR_TE)) {
        ev_off(d, USP_EV_TIMER);
    } else if (d->tcsr & TCSR_TC) {
        ev_off(d, USP_EV_TIMER);
        qemu_log_mask(LOG_UNIMP, "sgi-sonic-usp: DSP %u: timer mode %u is "
                      "unmodelled\n", d->index, (d->tcsr & TCSR_TC) >> 3);
    } else if (!ev_on(d, USP_EV_TIMER)) {
        tmr_arm(d);
    }
}

static void tmr_reset(SonicUspDsp *d)
{
    d->tcsr = TCSR_DI;
    d->tcr = 0;
    d->ts = false;
    ev_off(d, USP_EV_TIMER);
    tmr_interrupts(d);
}

/* The SCSI FIFO holds IRQA of DSP 0 while it wants a burst. */
static void irqa_update(SonicUspDsp *d)
{
    int ipl = (int)(d->ipr & 3) - 1;

    if (d->index == 0 && d->shared->irqa && ipl >= 0) {
        core_irq_level(d, VEC_IRQA, ipl);
    } else {
        core_irq_lower(d, VEC_IRQA);
    }
}

/* A fall of the line is an IRQB edge, taken once the DSP has run up to it. */
static void edge_tick(void *opaque)
{
    SonicUspDsp *d = opaque;
    int ipl;

    d->edge_pending = false;
    if (!d->running) {
        return;
    }
    ipl = (int)((d->ipr >> IPR_IBL_SHIFT) & 3) - 1;
    if (ipl >= 0) {
        core_irq_edge(d, VEC_IRQB, ipl);
    }
    dsp_kick(d);
}

/* The others are told after this run, but learn when it was. */
static void dsp_wrote(SonicUspDsp *d, const void *cell, int64_t ns)
{
    unsigned int i = d->n_wrote++ % ARRAY_SIZE(d->wrote);

    d->wrote[i].cell = cell;
    d->wrote[i].ns = ns;
    d->wakes = true;
}

/*
 * A DSP may set a cell and clear it again a microsecond later. The others
 * must see both, so a write to a cell one has still to look at comes late.
 */
static bool dsp_too_soon(const SonicUspDsp *d, const uint32_t *cell)
{
    uint8_t hold = qatomic_read(&d->link.hold);

    for (unsigned int i = 0; hold && i < SONIC_USP_DSPS; i++) {
        if ((hold & BIT(i)) &&
            (d->showed[i] == cell ||
             qatomic_read(&d->shared->dsps[i]->waits) == cell)) {
            return true;
        }
    }
    return false;
}

static void board_write(SonicUspDsp *d, uint32_t *cell, uint32_t val,
                        int64_t ns)
{
    if (qatomic_read(cell) == val) {
        return;
    }
    qatomic_store_release(cell, val);   /* it may say that others are there */
    dsp_wrote(d, cell, ns);
    for (unsigned int i = 0; i < SONIC_USP_DSPS; i++) {
        SonicUspDsp *o = d->shared->dsps[i];

        if (o && o != d && qatomic_read(&o->waits) == cell) {
            d->shows |= BIT(i);
            d->showed[i] = cell;
        }
    }
}

/* The writes that came too soon, as far as they can be made now. */
static void dsp_late_writes(SonicUspDsp *d)
{
    unsigned int n = 0;

    while (n < d->n_late && !d->shows &&
           !dsp_too_soon(d, d->late[n].cell)) {
        board_write(d, d->late[n].cell, d->late[n].val, d->last_ns);
        n++;
    }
    d->n_late -= n;
    memmove(d->late, d->late + n, d->n_late * sizeof(d->late[0]));
}

/* DSP 2 drives the line from its latch when its direction bit is set. */
static void pin14_update(SonicUspDsp *d)
{
    SonicUspShared *sh = d->shared;
    bool level = !(d->pbddr & PB_PIN14) || (d->pbd & PB_PIN14);

    if (d->index != PIN14_DSP || level == sh->pb14) {
        return;
    }
    qatomic_set(&sh->pb14, level);
    dsp_wrote(d, &sh->pb14, dsp_access_ns(d));
    if (!level) {
        d->fell = true;
        d->fell_at = dsp_access_ns(d);
    }
}

static uint8_t host_cvr(const SonicUspDsp *d)
{
    return (d->hc ? CVR_HC : 0) | (d->cvr & CVR_HV);
}

/* What sonic_usp_dsp_host_peek() may read while the DSP runs. */
static void host_show(SonicUspDsp *d)
{
    qatomic_store_release(&d->host_shown, host_isr(d) | host_cvr(d) << 8);
}

/* Whether @d's own thread is running it, with the BQL held. */
static bool thread_busy(const SonicUspDsp *d)
{
    SonicUspShared *sh = d->shared;

    return sh->threaded && !sh->depth && sh->n_threads == SONIC_USP_DSPS &&
           d->running && !qatomic_read(&sh->threads[d->index].parked);
}

/* Raise or lower the DSP interrupts the host interface requests. */
static void hi_interrupts(SonicUspDsp *d)
{
    int ipl = host_ipl(d);
    bool on = d->running && ipl >= 0;
    bool want;

    if (on && (d->hcr & HCR_HRIE) && d->hrdf) {
        core_irq_level(d, VEC_HOST_RX, ipl);
    } else {
        core_irq_lower(d, VEC_HOST_RX);
    }
    if (on && (d->hcr & HCR_HTIE) && d->htde) {
        core_irq_level(d, VEC_HOST_TX, ipl);
    } else {
        core_irq_lower(d, VEC_HOST_TX);
    }
    want = on && d->hc && (d->hcr & HCR_HCIE) && !hc_vec_clashes(d) &&
           !d->hc_after;
    if (want && !d->hc_raised) {
        d->hc_vec = (d->cvr & CVR_HV) * 2;
        d->hc_raised = true;
        core_irq_edge(d, d->hc_vec, ipl);
    } else if (!want && d->hc_raised) {
        d->hc_raised = false;
        core_irq_lower(d, d->hc_vec);
    }
    host_show(d);
    dsp_kick(d);
}

static void hc_tick(void *opaque)
{
    SonicUspDsp *d = opaque;

    d->hc_after = false;
    hi_interrupts(d);
}

static void hi_changed(SonicUspDsp *d)
{
    hi_transfer(d);
    hi_interrupts(d);
}

/* What hardware, software and individual resets share. */
static void hi_reset_common(SonicUspDsp *d)
{
    d->icr = 0;
    d->cvr = CVR_RESET;
    d->txde = true;
    d->rxdf = false;
    d->hrdf = false;
    d->htde = true;
    d->hc = false;
    d->hc_raised = d->hc_after = false;
    ev_off(d, USP_EV_HC);
}

/* The individual reset, from clearing PBC bits 1:0, keeps HCR and IVR. */
static void hi_reset_individual(SonicUspDsp *d)
{
    hi_reset_common(d);
    hi_interrupts(d);
}

/* The reset the RESET instruction and the reset pin give. */
static void hi_reset_full(SonicUspDsp *d)
{
    hi_reset_common(d);
    d->ivr = IVR_RESET;
    d->hcr = 0;
    host_show(d);
}

static void periph_reset(void *opaque)
{
    SonicUspDsp *d = opaque;

    hi_reset_full(d);
    d->pbc = d->pcc = d->pbddr = d->pcddr = d->pbd = d->pcd = d->ipr = 0;
    ssi_reset(d);
    ssi_interrupts(d);
    tmr_reset(d);
    hi_interrupts(d);
    pin_update(d);
}

static void dsp_start(SonicUspDsp *d)
{
    d->boot = false;
    core_reset(d);
    d->pbc = 1;                 /* the bootstrap enabled the host interface */
    d->running = true;
    d->last_ns = now_ns(d);
    hi_interrupts(d);
}

static void boot_word(SonicUspDsp *d, uint32_t word)
{
    d->pram[d->boot_count++] = word;
    if (d->boot_count == BOOT_WORDS) {
        dsp_start(d);
    }
}

static void host_init(SonicUspDsp *d)
{
    /* Table 10-4: INIT sets what the request bits select. */
    if (d->icr & ICR_RREQ) {
        d->rxdf = false;
        d->htde = true;
    }
    if (d->icr & ICR_TREQ) {
        d->txde = true;
        d->hrdf = false;
    }
}

/*
 * Smoke counts its polls and then goes on without. Have each last a bus read,
 * and until a DSP whose thread runs late is where it was due.
 */
void sonic_usp_dsp_host_wait(SonicUspDsp *d, unsigned int reg)
{
    int64_t from, due;
    bool again = d->host_polled;
    uint32_t mask, was;

    d->host_polled = reg == HOST_ISR;
    if (!d->shared->threaded || d->shared->depth) {
        return;
    }
    was = qatomic_load_acquire(&d->host_shown);
    if (reg == HOST_CVR && (was & CVR_HC << 8)) {
        mask = CVR_HC << 8;
    } else if (reg == HOST_ISR && again) {
        mask = 0xff;
    } else {
        return;
    }
    from = get_clock();
    due = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) -
          qatomic_read(&d->shared->slip);
    while (!((qatomic_load_acquire(&d->host_shown) ^ was) & mask)) {
        int64_t spent = get_clock() - from;

        if (spent > POLL_HOST_NS ||
            (spent >= POLL_NS && qatomic_read(&d->link.bound) >= due)) {
            break;
        }
        cpu_relax();
    }
}

/*
 * What needs no DSP to stop while its thread is at work: the host polls the
 * status far more often than it moves a word, and of a word's three bytes
 * only the last one tells the DSP.
 */
bool sonic_usp_dsp_host_peek(SonicUspDsp *d, unsigned int reg, uint8_t *val)
{
    if (!thread_busy(d)) {
        return false;
    }
    switch (reg) {
    case HOST_ISR:
        *val = qatomic_load_acquire(&d->host_shown);
        return true;
    case HOST_CVR:
        *val = qatomic_load_acquire(&d->host_shown) >> 8;
        return true;
    case HOST_TXH:
    case HOST_TXM:
        *val = qatomic_read(&d->rxb[reg - HOST_TXH]);
        return true;
    default:
        return false;
    }
}

bool sonic_usp_dsp_host_poke(SonicUspDsp *d, unsigned int reg, uint8_t val)
{
    if (!thread_busy(d) || (reg != HOST_TXH && reg != HOST_TXM)) {
        return false;
    }
    qatomic_set(&d->txb[reg - HOST_TXH], val);
    return true;
}

uint8_t sonic_usp_dsp_host_read(SonicUspDsp *d, unsigned int reg)
{
    uint8_t val = 0;

    switch (reg) {
    case HOST_ICR:
        return d->icr;
    case HOST_CVR:
        return host_cvr(d);
    case HOST_ISR:
        return host_isr(d);
    case HOST_IVR:
        return d->ivr;
    case HOST_TXH:
    case HOST_TXM:
        return d->rxb[reg - HOST_TXH];
    case HOST_TXL:
        val = d->rxb[2];
        d->rxdf = false;
        hi_changed(d);
        return val;
    default:
        return 0;
    }
}

void sonic_usp_dsp_host_write(SonicUspDsp *d, unsigned int reg, uint8_t val)
{
    switch (reg) {
    case HOST_ICR:
        d->icr = val & ICR_MASK;
        if (d->icr & ICR_HM) {
            qemu_log_mask(LOG_UNIMP, "sgi-sonic-usp: DSP %u: host interface "
                          "DMA mode (ICR 0x%02x)\n", d->index, val);
        }
        if (val & ICR_INIT) {
            host_init(d);
            d->icr &= ~ICR_INIT;        /* cleared when executed */
        }
        if (d->boot && (d->icr & ICR_HF0)) {
            dsp_start(d);
        }
        hi_changed(d);
        break;
    case HOST_CVR:
        d->cvr = (d->cvr & ~CVR_HV) | (val & CVR_HV);
        d->hc = !!(val & CVR_HC);
        qatomic_set(&d->shared->host_ns, get_clock());
        /*
         * It ranks above a received word, so one that came with a word still
         * to be taken would go first. A DSP has a bus write's time for that.
         */
        d->hc_after = d->hc && (d->hrdf || !d->txde);
        ev_off(d, USP_EV_HC);
        if (d->hc_after) {
            ev_at(d, USP_EV_HC, MAX(now_ns(d), d->last_ns) + POLL_NS);
        }
        if (d->hc && hc_vec_clashes(d)) {
            qemu_log_mask(LOG_UNIMP, "sgi-sonic-usp: DSP %u: host command "
                          "vector 0x%02x shares another interrupt's\n",
                          d->index, (d->cvr & CVR_HV) * 2);
        }
        hi_interrupts(d);
        break;
    case HOST_ISR:
        break;                  /* a write is harmless */
    case HOST_IVR:
        d->ivr = val;
        break;
    case HOST_TXH:
    case HOST_TXM:
        d->txb[reg - HOST_TXH] = val;
        break;
    case HOST_TXL:
        d->txb[2] = val;
        if (d->boot) {
            boot_word(d, tx_word(d));
            break;
        }
        d->txde = false;
        hi_changed(d);
        break;
    default:
        break;
    }
}

/* ---- the DSP's own side ------------------------------------------------ */

static void log_unimp(const SonicUspDsp *d, DSP56300Space sp, uint32_t addr,
                      bool write)
{
    qemu_log_mask(LOG_UNIMP, "sgi-sonic-usp: DSP %u: %s of unmodelled %c:0x%04x"
                  "\n", d->index, write ? "write" : "read", "XYP"[sp], addr);
}

static uint32_t periph_read(SonicUspDsp *d, uint32_t addr)
{
    uint32_t val;

    core_irqs_taken(d);
    switch (addr) {
    case X_PBC:
        return d->pbc;
    case X_PCC:
        return d->pcc;
    case X_PBDDR:
        return d->pbddr;
    case X_PCDDR:
        return d->pcddr;
    case X_PBD:
        /* Output pins read back what is written, pin 14 as input the line. */
        qatomic_set(&d->polls, &d->shared->pb14);
        val = d->pbd & d->pbddr;
        if (!(d->pbddr & PB_PIN14) && qatomic_read(&d->shared->pb14)) {
            val |= PB_PIN14;
        }
        return val;
    case X_PCD:
        return d->pcd & d->pcddr;
    case X_HCR:
        return d->hcr;
    case X_HSR:
        return dsp_hsr(d);
    case X_HRX:
        val = d->hrx;
        d->hrdf = false;
        hi_changed(d);
        return val;
    case X_TCSR:
        val = d->tcsr | (d->ts ? TCSR_TS : 0);
        d->ts = false;          /* a read clears TS */
        tmr_interrupts(d);
        return val;
    case X_TCR:
        return d->tcr;
    case X_CRA:
        return d->cra;
    case X_CRB:
        return d->crb;
    case X_SSISR:
        return ssi_sr(d);
    case X_SSITX:
        return ssi_rx_read(d);
    case X_SCR:
        return d->sci_scr;
    case X_SSR:
        return sci_ssr(d);
    case X_SCCR:
        return d->sci_sccr;
    case X_STXA + 1 ... X_STXH:
        return 0;               /* nothing is ever received */
    case X_PCTL:
        return d->pctl;
    case X_BCR:
        return d->bcr;
    case X_IPR:
        return d->ipr;
    default:
        log_unimp(d, DSP56300_SPACE_X, addr, false);
        return 0;
    }
}

static void periph_write(SonicUspDsp *d, uint32_t addr, uint32_t val)
{
    uint32_t old;

    core_irqs_taken(d);
    switch (addr) {
    case X_PBC:
        old = d->pbc;
        d->pbc = val & 0xffff;
        if ((old & 3) && !(d->pbc & 3)) {
            hi_reset_individual(d);
        }
        break;
    case X_PCC:
        d->pcc = val & 0xffff;
        break;
    case X_PBDDR:
        d->pbddr = val & 0xffff;
        pin14_update(d);
        break;
    case X_PCDDR:
        d->pcddr = val & 0xffff;
        pin_update(d);
        break;
    case X_PBD:
        d->pbd = val & 0xffff;
        pin14_update(d);
        break;
    case X_PCD:
        d->pcd = val & 0xffff;
        pin_update(d);
        break;
    case X_HCR:
        d->hcr = val & HCR_MASK;
        hi_changed(d);
        break;
    case X_HRX:
        d->htx = val & 0xffffff;
        d->htde = false;
        hi_changed(d);
        break;
    case X_TCSR:
        tmr_write(d, val);
        tmr_interrupts(d);
        break;
    case X_TCR:
        d->tcr = val & 0xffffff;
        break;
    case X_CRA:
        d->cra = val & 0xffff;
        ssi_clock_update(d);
        break;
    case X_CRB:
        ssi_crb_write(d, val);
        break;
    case X_SSITX:
        ssi_tx_write(d, val);
        break;
    case X_SCR:
        sci_scr_write(d, val);
        break;
    case X_SCCR:
        d->sci_sccr = val & 0xffff;
        sci_send(d);
        break;
    case X_STXA ... X_STXH:
        sci_tx_write(d);
        break;
    case X_PCTL:
        /* Probably a DSP56002 PLL control register; stored and not acted on. */
        if (!d->pctl_logged) {
            d->pctl_logged = true;
            qemu_log_mask(LOG_UNIMP, "sgi-sonic-usp: DSP %u: write of 0x%06x "
                          "to X:0xfffd, which the DSP56001 does not define\n",
                          d->index, val);
        }
        d->pctl = val & 0xffffff;
        break;
    case X_BCR:
        d->bcr = val & BCR_MASK;    /* wait states are not timed */
        break;
    case X_IPR:
        d->ipr = val & IPR_MASK;
        ssi_interrupts(d);
        sci_interrupts(d);
        tmr_interrupts(d);
        hi_interrupts(d);
        irqa_update(d);
        break;
    default:
        log_unimp(d, DSP56300_SPACE_X, addr, true);
        break;
    }
}

static uint32_t *dram_cell(SonicUspDsp *d, uint32_t col)
{
    uint32_t dim = d->shared->dram_dim;

    return &d->shared->dram[(d->dram_row & (dim - 1)) * dim +
                            (col & (dim - 1))];
}

/* The memory the DSPs share and the dynamic RAM, or NULL. */
static uint32_t *board_word(SonicUspDsp *d, DSP56300Space sp, uint32_t addr,
                            bool write)
{
    SonicUspShared *sh = d->shared;

    if (sp == DSP56300_SPACE_P) {
        return NULL;
    }
    if (addr >= USP_SHARED_BASE && addr < USP_SHARED_BASE + USP_SHARED_WORDS) {
        return &sh->ram[addr - USP_SHARED_BASE];
    }
    if (sp == DSP56300_SPACE_Y && addr <= 0xffff) {
        /*
         * Y:0xffc0 up repeats the shared RAM for every DSP. DSP 3 also reads
         * Y:0xf800 up, which its diagnostic tests.
         */
        bool diag = d->index == 3 && !write &&
                    addr >= USP_SHARED_BASE + USP_SHARED_WORDS;

        if (addr >= 0xffc0 || diag) {
            return &sh->ram[addr - USP_SHARED_BASE - USP_SHARED_WORDS];
        }
    }
    if (addr >= USP_DRAM_COL_BASE && addr < USP_DRAM_COL_BASE + USP_DRAM_COLS) {
        return dram_cell(d, addr - USP_DRAM_COL_BASE);
    }
    return NULL;
}

/*
 * One 32K word RAM seen at 0x4000-0xbfff in P, X and Y; below it X folds up
 * by 0x8000 and Y by 0x4000, keeping the spaces apart at 0x3000.
 */
static uint32_t *ext_word(SonicUspDsp *d, DSP56300Space sp, uint32_t addr)
{
    switch (sp) {
    case DSP56300_SPACE_P:
        if (addr >= USP_SRAM_BASE && addr < USP_SRAM_BASE + USP_SRAM_WORDS) {
            return &d->sram[addr - USP_SRAM_BASE];
        }
        if (addr >= USP_PEXT_BASE) {
            return &d->pext[addr - USP_PEXT_BASE];
        }
        break;
    case DSP56300_SPACE_X:
    case DSP56300_SPACE_Y:
        if (d->index == 0 && addr - USP_SSRAM_BASE < USP_SSRAM_WORDS) {
            return &d->shared->ssram[addr - USP_SSRAM_BASE];
        }
        if (addr >= USP_SRAM_BASE && addr < USP_SRAM_BASE + USP_SRAM_WORDS) {
            return &d->sram[addr - USP_SRAM_BASE];
        }
        if (addr >= USP_SRAM_FOLD && addr < USP_SRAM_BASE) {
            return &d->sram[addr + (sp == DSP56300_SPACE_X ?
                                    0x8000 : 0x4000) - USP_SRAM_BASE];
        }
        break;
    }
    return NULL;
}

/* Only DSP 0's final program uses the controller's data port. */
static bool scsi_port(SonicUspDsp *d, DSP56300Space sp, uint32_t addr)
{
    return d->index == 0 && sp == DSP56300_SPACE_X &&
           (addr == USP_SCSI_DATA || addr == USP_SCSI_DATA_HI) &&
           d->shared->scsi_read;
}

static uint32_t dsp_read(void *opaque, DSP56300Space sp, uint32_t addr)
{
    SonicUspDsp *d = opaque;
    uint32_t *word;

    if (sp == DSP56300_SPACE_X && addr >= X_TCSR) {
        return periph_read(d, addr);
    }
    if (d->index == 0 && sp == DSP56300_SPACE_X &&
        addr - USP_SCSI_DATA < USP_DRAM_COLS && d->shared->scsi_dram) {
        word = dram_cell(d, addr - USP_SCSI_DATA);
        if (d->shared->scsi_dram(d->shared->scsi_opaque, word)) {
            return qatomic_load_acquire(word);
        }
    }
    if (scsi_port(d, sp, addr)) {
        /* The first byte is in bits 23:16 and the third byte is not moved. */
        return d->shared->scsi_read(d->shared->scsi_opaque) << 8;
    }
    word = board_word(d, sp, addr, false);
    if (word) {
        qatomic_set(&d->polls, word);
    } else {
        word = ext_word(d, sp, addr);
    }
    for (unsigned int i = d->n_late; i-- > 0;) {
        if (d->late[i].cell == word) {
            return d->late[i].val;
        }
    }
    if (word) {
        return qatomic_load_acquire(word);
    }
    if (sp == DSP56300_SPACE_X && (addr == 0x0100 || addr == 0xc800)) {
        return 0;       /* look-ahead reads of the diagnostic program */
    }
    log_unimp(d, sp, addr, false);
    return 0;
}

static void dsp_write(void *opaque, DSP56300Space sp, uint32_t addr,
                      uint32_t val)
{
    SonicUspDsp *d = opaque;
    uint32_t *word;

    if (sp == DSP56300_SPACE_X && addr >= X_TCSR) {
        periph_write(d, addr, val);
        return;
    }
    if (scsi_port(d, sp, addr)) {
        d->shared->scsi_write(d->shared->scsi_opaque, (val >> 8) & 0xffff);
        return;
    }
    if (sp != DSP56300_SPACE_P && addr >= USP_DRAM_ROW_BASE &&
        addr < USP_DRAM_ROW_BASE + 0x1000) {
        d->dram_row = addr - USP_DRAM_ROW_BASE;
        return;
    }
    word = board_word(d, sp, addr, true);
    if (word) {
        if (d->n_late || dsp_too_soon(d, word)) {
            if (d->n_late == ARRAY_SIZE(d->late)) {     /* keep the order */
                board_write(d, d->late[0].cell, d->late[0].val,
                            dsp_access_ns(d));
                memmove(d->late, d->late + 1,
                        --d->n_late * sizeof(d->late[0]));
            }
            d->late[d->n_late].cell = word;
            d->late[d->n_late++].val = val & 0xffffff;
            dsp_stop(d);
            return;
        }
        board_write(d, word, val & 0xffffff, dsp_access_ns(d));
        if (d->shows) {
            dsp_stop(d);        /* so that the others are told now */
        }
        return;
    }
    word = ext_word(d, sp, addr);
    if (word) {
        *word = val & 0xffffff;
        return;
    }
    log_unimp(d, sp, addr, true);
}

static void dsp_irq_taken(void *opaque, uint32_t vector)
{
    SonicUspDsp *d = opaque;

    if (d->hc_raised && vector == d->hc_vec) {
        d->hc_raised = false;
        d->hc = false;
        host_show(d);
    }
    if (vector == VEC_TIMER) {
        d->ts = false;          /* the acknowledge clears TS */
        tmr_interrupts(d);
    }
}

static const DSP56300Ops dsp_ops = {
    .read = dsp_read,
    .write = dsp_write,
    .peripheral_reset = periph_reset,
    .irq_taken = dsp_irq_taken,
};

#ifdef CONFIG_DSP56300_JIT
#define JIT_CALLBACKS(name, space) \
    static uint32_t name##_read(void *d, uint32_t addr) \
    { \
        return dsp_read(d, space, addr); \
    } \
    static void name##_write(void *d, uint32_t addr, uint32_t val) \
    { \
        dsp_write(d, space, addr, val); \
    }

JIT_CALLBACKS(jit_x, DSP56300_SPACE_X)
JIT_CALLBACKS(jit_y, DSP56300_SPACE_Y)
JIT_CALLBACKS(jit_p, DSP56300_SPACE_P)

/* The map dsp_read() decodes: the DSP's own RAM in place, the rest by call. */
static SonicDspJit *jit_create(SonicUspDsp *d)
{
    const uint32_t sram_end = USP_SRAM_BASE + USP_SRAM_WORDS;
    const uint32_t ssram_end = USP_SSRAM_BASE + USP_SSRAM_WORDS;
    uint32_t *ssram = d->index == 0 ? d->shared->ssram : NULL;
    const SonicDspJitRegion x[] = {
        { 0, USP_XYRAM_WORDS, d->xram }, { USP_XYRAM_WORDS, USP_SRAM_FOLD },
        { USP_SRAM_FOLD, USP_SRAM_BASE,
          &d->sram[USP_SRAM_FOLD + 0x8000 - USP_SRAM_BASE] },
        { USP_SRAM_BASE, sram_end, d->sram },
        { USP_SCSI_DATA, 0x10000 },
    };
    const SonicDspJitRegion y[] = {
        { 0, USP_XYRAM_WORDS, d->yram }, { USP_XYRAM_WORDS, USP_SRAM_FOLD },
        { USP_SRAM_FOLD, USP_SRAM_BASE,
          &d->sram[USP_SRAM_FOLD + 0x4000 - USP_SRAM_BASE] },
        { USP_SRAM_BASE, sram_end, d->sram },
        { USP_SSRAM_BASE, ssram_end, ssram },
        { ssram_end, 0x10000 },
    };
    const SonicDspJitRegion p[] = {
        { 0, USP_PRAM_WORDS, d->pram },
        { USP_PEXT_BASE, USP_SRAM_BASE, d->pext },
        { USP_SRAM_BASE, sram_end, d->sram },
        { sram_end, 0x10000, &d->pext[sram_end - USP_PEXT_BASE] },
    };
    const SonicDspJitSpace spaces[] = {
        { x, ARRAY_SIZE(x), jit_x_read, jit_x_write },
        { y, ARRAY_SIZE(y), jit_y_read, jit_y_write },
        { p, ARRAY_SIZE(p), jit_p_read, jit_p_write },
    };
    SonicDspJit *jit = sonic_dsp_jit_create(d, spaces);

    sonic_dsp_jit_set_address_mask(jit, 0xffff);
    sonic_dsp_jit_set_irq_order(jit, irq_order, sizeof(irq_order));
    sonic_dsp_jit_set_reset_hook(jit, periph_reset, d);
    /* dsp_run() counts time from the cycles used. */
    sonic_dsp_jit_set_budget_absolute(jit, true);
    sonic_dsp_jit_set_keep_idle(jit, true);
    sonic_dsp_jit_set_idle_report(jit, true);
    return jit;
}
#endif

/* ---- the board's clock ------------------------------------------------- */

static void (*const ev_handler[USP_EVENTS])(void *opaque) = {
    [USP_EV_CLK] = ssi_clock_tick,
    [USP_EV_SSI] = ssi_word_sent,
    [USP_EV_SLOT] = ssi_slot,
    [USP_EV_SCI] = sci_tick,
    [USP_EV_TIMER] = tmr_tick,
    [USP_EV_EDGE] = edge_tick,
    [USP_EV_HC] = hc_tick,
    [USP_EV_RUN] = dsp_look,
};

/*
 * Each DSP runs on its own up to AHEAD_NS past the slowest of the others, and
 * one that waits keeps its events until the others have come that far. The
 * same steps run on one thread or on four. @sched covers what one DSP tells
 * another, its @link; the rest of a DSP belongs to the thread that steps it.
 */

/* It has instructions to run, or a write to make. */
static bool dsp_busy(const SonicUspDsp *d)
{
    return d->running && (!dsp_waits(d) || d->n_late);
}

/* Before this the DSP does nothing another one could see. */
static int64_t dsp_bound(const SonicUspDsp *d)
{
    return dsp_busy(d) ? d->last_ns : d->ev_when;
}

/* When the DSP has something to do next, or INT64_MAX. */
static int64_t dsp_next(const SonicUspDsp *d)
{
    return dsp_busy(d) ? MIN(d->ev_when, d->last_ns + DSP_CYCLE_NS) :
                         d->ev_when;
}

static int64_t board_next(SonicUspShared *sh)
{
    int64_t first = INT64_MAX;

    for (unsigned int i = 0; i < SONIC_USP_DSPS; i++) {
        if (sh->dsps[i]) {
            first = MIN(first, dsp_next(sh->dsps[i]));
        }
    }
    return first;
}

/* The least bound of every DSP but @d. Exact only with @sched held. */
static int64_t others_bound(SonicUspShared *sh, const SonicUspDsp *d)
{
    int64_t low = INT64_MAX;

    for (unsigned int i = 0; i < SONIC_USP_DSPS; i++) {
        if (sh->dsps[i] && sh->dsps[i] != d) {
            low = MIN(low, qatomic_read(&sh->dsps[i]->link.bound));
        }
    }
    return low;
}

static int64_t ahead_of(int64_t low)
{
    return low > INT64_MAX - AHEAD_NS ? INT64_MAX : low + AHEAD_NS;
}

/* Whether another DSP has still to see what @d wrote, with @sched held. */
static bool dsp_held(SonicUspDsp *d)
{
    SonicUspShared *sh = d->shared;

    for (unsigned int i = 0; d->link.hold && i < SONIC_USP_DSPS; i++) {
        SonicUspDsp *o = sh->dsps[i];

        /* One that is held itself, or too far ahead of @d, cannot look. */
        if ((d->link.hold & BIT(i)) && o->running &&
            !(o->link.hold && o->link.late) &&
            (o->link.stepping || o->link.told || o->link.waits ||
             o->link.bound + DSP_CYCLE_NS <= ahead_of(d->link.bound))) {
            return true;
        }
    }
    for (unsigned int i = 0; d->link.hold && i < SONIC_USP_DSPS; i++) {
        if (d->link.hold & BIT(i)) {
            sh->dsps[i]->link.owes &= ~BIT(d->index);
        }
    }
    qatomic_set(&d->link.hold, 0);
    return false;
}

/* Say where @d is, with @sched held. */
static void dsp_place(SonicUspDsp *d)
{
    int64_t bound = dsp_bound(d);

    d->link.waits = d->running && !dsp_busy(d);
    d->link.late = d->n_late;
    if (d->link.waits && d->link.told) {
        bound = MIN(bound, MIN(d->link.told_ns, d->link.fell_ns));
    }
    qatomic_set(&d->link.bound, bound);
}

/* Take what the others told @d, with @sched held. */
static void dsp_take_told(SonicUspDsp *d)
{
    SonicUspLink *l = &d->link;

    if (!l->told) {
        return;
    }
    if (l->told_ns != INT64_MAX) {
        /* A read it made before this write must not put it to sleep. */
        core_forget_idle(d);
        if (dsp_waits(d)) {
            dsp_look_at(d, l->told_ns);
        }
        l->told_ns = INT64_MAX;
    }
    if (l->fell_ns != INT64_MAX) {
        d->edge_pending = true;
        ev_at(d, USP_EV_EDGE, l->fell_ns);
        d->go_ns = MAX(d->go_ns, l->fell_ns);
        l->fell_ns = INT64_MAX;
    }
    qatomic_set(&l->told, false);
}

/* Tell the other DSPs what @d did in its step, with @sched held. */
static void dsp_tell(SonicUspDsp *d)
{
    for (unsigned int i = 0; i < SONIC_USP_DSPS; i++) {
        SonicUspDsp *o = d->shared->dsps[i];
        SonicUspLink *l;
        int64_t ns = INT64_MAX;

        if (!o || o == d || !o->running) {
            continue;
        }
        l = &o->link;
        if (d->wakes) {
            ns = MIN(dsp_wrote_ns(d, qatomic_read(&o->polls)),
                     dsp_wrote_ns(d, qatomic_read(&o->waits)));
            if (d->shows & BIT(i)) {
                l->owes |= BIT(d->index);
                qatomic_set(&d->link.hold, d->link.hold | BIT(i));
            }
            ns = MIN(ns, d->wrote[(d->n_wrote - 1) %
                                  ARRAY_SIZE(d->wrote)].ns);
            l->told_ns = MIN(l->told_ns, ns);
        }
        if (d->fell && i < IRQB_DSPS) {
            l->fell_ns = d->fell_at;
            ns = MIN(ns, d->fell_at);
        }
        if (ns != INT64_MAX) {
            if (ns < l->bound && l->waits) {
                qatomic_set(&l->bound, ns);
            }
            qatomic_set(&l->told, true);
        }
    }
    if (d->wakes) {
        d->n_wrote = 0;
    }
    d->wakes = d->fell = false;
    d->shows = 0;
}

/* Run one DSP and its events up to @end. It touches no other DSP. */
static void dsp_go(SonicUspDsp *d, int64_t end, int64_t free)
{
    /* Each change the others wait for is theirs as soon as the run ends. */
    while (!d->wakes && !d->fell) {
        if (d->n_late) {
            dsp_late_writes(d);
            if (d->n_late || d->wakes) {
                return;
            }
        }
        bool waits = d->running && dsp_waits(d);
        SonicUspEvent ev = d->ev_next;
        int64_t to = MIN(d->ev_when, end);

        if (d->running && !waits && to - d->last_ns >= DSP_CYCLE_NS) {
            dsp_run(d, to);
            continue;
        }
        if (d->ev_when > (waits ? MIN(end, MAX(free, d->go_ns)) : end)) {
            return;
        }
        d->now = d->running ? MAX(d->ev_when, waits ? d->poll_ns : d->last_ns) :
                              d->ev_when;
        ev_off(d, ev);
        ev_handler[ev](d);
    }
}

/* Whether the others have come far enough for @d, as far as it can see. */
static bool dsp_free(const SonicUspDsp *d, int64_t low)
{
    int64_t next = dsp_next(d);

    return next <= ahead_of(low) &&
           (!d->running || dsp_busy(d) || next <= MAX(low, d->go_ns));
}

typedef enum { STEP_RAN, STEP_PEER, STEP_TIME } StepResult;

/*
 * Run @d until the others, @until or a host that wants it or @t, the thread
 * this is, stop it. Returns STEP_RAN if it ran at all, or which of them did.
 */
static StepResult dsp_step(SonicUspDsp *d, int64_t until,
                           const SonicUspThread *t)
{
    SonicUspShared *sh = d->shared;
    StepResult result = STEP_RAN;
    bool ran = false;

    qemu_spin_lock(&sh->sched);
    for (;;) {
        int64_t low, end;
        uint8_t owes;

        dsp_take_told(d);
        dsp_place(d);
        low = others_bound(sh, d);
        if (dsp_next(d) > until) {
            result = STEP_TIME;
            break;
        }
        if (!dsp_free(d, low) || (d->n_late && dsp_held(d))) {
            result = STEP_PEER;
            break;
        }
        if (ran && (qatomic_read(&sh->pause) || (t && qatomic_read(&t->pause)) ||
                    qatomic_read(&sh->threads[d->index].pause))) {
            break;
        }
        d->link.stepping = true;
        owes = d->link.owes;
        qemu_spin_unlock(&sh->sched);

        d->ran = false;
        end = MIN(until, ahead_of(low));
        if (sh->threaded) {     /* whoever wants the board must not wait long */
            end = MIN(end, dsp_next(d) + DSP_SPAN_MAX_NS);
        }
        dsp_go(d, end, low);
        ran = true;

        qemu_spin_lock(&sh->sched);
        d->link.stepping = false;
        dsp_tell(d);
        for (unsigned int i = 0; d->ran && owes && i < SONIC_USP_DSPS; i++) {
            if (owes & BIT(i)) {
                qatomic_and(&sh->dsps[i]->link.hold, ~BIT(d->index));
                d->link.owes &= ~BIT(i);
            }
        }
    }
    qemu_spin_unlock(&sh->sched);
    return ran ? STEP_RAN : result;
}

/* The host may have changed anything: work out the bounds again. */
static void board_bounds(SonicUspShared *sh)
{
    for (unsigned int i = 0; i < SONIC_USP_DSPS; i++) {
        if (sh->dsps[i]) {
            dsp_place(sh->dsps[i]);
        }
    }
}

/* Run the whole board up to @until on this thread. */
static void board_run(SonicUspShared *sh, int64_t until)
{
    bool ran;

    sh->busy = true;
    board_bounds(sh);
    do {
        ran = false;
        for (unsigned int i = 0; i < SONIC_USP_DSPS; i++) {
            if (sh->dsps[i]) {
                ran |= dsp_step(sh->dsps[i], until, NULL) == STEP_RAN;
            }
        }
    } while (ran);
    /* One that is held, or a cycle short, is not there yet. */
    sh->now = MAX(sh->now, MIN(until, others_bound(sh, NULL)));
    sh->busy = false;
}

/*
 * Bring the board to the present, with every event at its own time. When it
 * is too far behind, its clock slips, so as not to hold the machine for long.
 */
static void board_sync(SonicUspShared *sh)
{
    int64_t until = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - sh->slip;
    int64_t first;

    if (sh->busy) {
        return;
    }
    first = MAX(board_next(sh), sh->now);
    if (sh->threaded && first < until) {    /* the threads do the rest */
        if (until - first > THREAD_BUSY_NS) {
            sh->now = first;
            return;
        }
        until = MIN(until, first + THREAD_HOST_NS);
    }
    if (first < until && until - first > LAG_MAX_NS) {
        qatomic_set(&sh->slip, sh->slip + until - first - LAG_MAX_NS);
        until = first + LAG_MAX_NS;
    }
    board_run(sh, until);
}

void sonic_usp_sync(SonicUspShared *sh)
{
    board_sync(sh);
}

/*
 * Wake the board for its next event. Call after anything that may set one.
 * Close events share a wake: one each would starve the main loop.
 */
void sonic_usp_arm(SonicUspShared *sh)
{
    int64_t first;

    if (sh->busy || sh->threaded) {
        return;
    }
    first = board_next(sh);
    if (first == INT64_MAX) {
        timer_del(sh->timer);
    } else {
        timer_mod(sh->timer, MAX(first, sh->now + DSP_SLICE_NS) + sh->slip);
    }
}

static void board_timer(void *opaque)
{
    board_sync(opaque);
    sonic_usp_arm(opaque);
}

static bool host_near(SonicUspShared *sh)
{
    return get_clock() - qatomic_read(&sh->host_ns) < HOST_NEAR_NS;
}

/* Move the time the threads run up to. Returns whether it is well past. */
static bool threads_more_time(SonicUspShared *sh)
{
    int64_t slice = host_near(sh) ? HOST_SLICE_NS : DSP_SLICE_NS;
    int64_t until, first;
    bool more;

    if (qatomic_read(&sh->halted)) {
        return false;
    }
    qemu_spin_lock(&sh->sched);
    until = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - sh->slip;
    first = MIN(others_bound(sh, NULL), until);
    if (until - first > THREAD_LAG_NS) {
        qatomic_set(&sh->slip, sh->slip + until - first - THREAD_LAG_NS);
        until = first + THREAD_LAG_NS;
    }
    more = until - sh->until >= slice;
    if (more) {
        qatomic_set(&sh->until, until);
    }
    /* Everybody is past this, so nobody's own time is behind it. */
    qatomic_set(&sh->now, MAX(sh->now, first));
    qemu_spin_unlock(&sh->sched);
    return more;
}

static bool thread_wanted(const SonicUspThread *t)
{
    return qatomic_load_acquire(&t->shared->pause) ||
           qatomic_load_acquire(&t->pause);
}

/* Let a host access have the board, for @us or while it wants it. */
static void thread_park(SonicUspThread *t, unsigned int us)
{
    do {
        qatomic_store_release(&t->parked, true);
        if (us) {
            g_usleep(us);
            us = 0;
        }
        for (int i = 0; thread_wanted(t); i++) {
            if (i < PAUSE_SPINS) {
                cpu_relax();
            } else {
                g_thread_yield();
            }
        }
        qatomic_set(&t->parked, false);
        smp_mb();               /* either we see @pause or it sees us run */
    } while (thread_wanted(t));
}

/*
 * Step @d unless another thread has it. Any thread may, so that one that
 * sleeps or that the host has set aside does not hold up the others' DSPs.
 */
static StepResult thread_step(const SonicUspThread *t, SonicUspDsp *d)
{
    StepResult r;

    if (qatomic_read(&d->link.taken) ||
        qatomic_xchg(&d->link.taken, true)) {
        return STEP_PEER;
    }
    r = dsp_step(d, qatomic_read(&d->shared->until), t);
    qatomic_store_release(&d->link.taken, false);
    return r;
}

/* Step what another thread has left standing. Returns whether any ran. */
static bool thread_help(SonicUspThread *t)
{
    bool ran = false;

    for (unsigned int i = 0; i < SONIC_USP_DSPS && !thread_wanted(t); i++) {
        SonicUspDsp *d = t->shared->dsps[i];

        ran |= d && i != t->first && thread_step(t, d) == STEP_RAN;
    }
    return ran;
}

/* Wait until @d may be able to go. Returns false when it takes long. */
static bool thread_spin(SonicUspThread *t, SonicUspDsp *d)
{
    SonicUspShared *sh = d->shared;
    int64_t end = get_clock() + THREAD_SPIN_NS;

    for (unsigned int i = 1; !thread_wanted(t); i++) {
        /* A hold ends here, or when the other one turns out to be stuck. */
        if (qatomic_read(&d->link.taken)) {
            ;                   /* a helper has it */
        } else if (qatomic_read(&d->link.told) ||
            (dsp_free(d, others_bound(sh, d)) &&
             (!d->n_late || !qatomic_read(&d->link.hold) ||
              i % 64 == 0))) {
            return true;
        }
        if (i % 256 == 0) {
            if (thread_help(t)) {
                return true;
            }
            if (get_clock() > end) {
                return false;
            }
        }
        cpu_relax();
    }
    return true;
}

static void *dsp_thread(void *opaque)
{
    SonicUspThread *t = opaque;
    SonicUspShared *sh = t->shared;

    rcu_register_thread();
    thread_park(t, 0);
    while (!qatomic_read(&sh->stop)) {
        bool ran = false, late = true;

        for (unsigned int i = t->first; i < t->first + t->n; i++) {
            StepResult r = thread_step(t, sh->dsps[i]);

            ran |= r == STEP_RAN;
            late &= r == STEP_TIME;
        }
        if (thread_wanted(t)) {
            thread_park(t, 0);
        } else if (ran) {
            continue;
        } else if (late || t->n > 1) {
            if (threads_more_time(sh)) {
                continue;
            } else if (host_near(sh)) {
                cpu_relax();
            } else {
                thread_park(t, THREAD_SLEEP_US);
            }
        } else if (!thread_spin(t, sh->dsps[t->first])) {
            thread_park(t, THREAD_SLEEP_US / 4);
        }
    }
    rcu_unregister_thread();
    return NULL;
}

static void thread_wait_parked(SonicUspThread *t)
{
    for (int n = 0; !qatomic_load_acquire(&t->parked); n++) {
        if (n < PAUSE_SPINS) {
            cpu_relax();
        } else {
            g_thread_yield();
        }
    }
}

/* Stop @d alone, to move a word. Not when the host runs the board itself. */
bool sonic_usp_dsp_lock(SonicUspDsp *d, unsigned int reg)
{
    SonicUspShared *sh = d->shared;
    int64_t first;

    if (reg != HOST_TXL || !thread_busy(d)) {
        return false;
    }
    qatomic_set(&sh->threads[d->index].pause, true);
    smp_mb();                   /* pairs with thread_park() */
    thread_wait_parked(&sh->threads[d->index]);
    while (qatomic_xchg(&d->link.taken, true)) {    /* one that helps */
        cpu_relax();
    }
    /* A DSP that waits goes on from the board's time: bring that up. */
    qemu_spin_lock(&sh->sched);
    first = MIN(others_bound(sh, NULL), sh->until);
    qatomic_set(&sh->now, MAX(sh->now, first));
    qemu_spin_unlock(&sh->sched);
    return true;
}

void sonic_usp_dsp_unlock(SonicUspDsp *d)
{
    SonicUspShared *sh = d->shared;

    qemu_spin_lock(&sh->sched);
    dsp_place(d);
    qemu_spin_unlock(&sh->sched);
    qatomic_store_release(&d->link.taken, false);
    qatomic_store_release(&sh->threads[d->index].pause, false);
}

void sonic_usp_lock(SonicUspShared *sh)
{
    if (!sh->threaded) {
        return;
    }
    g_assert(bql_locked());
    if (sh->depth++) {
        return;
    }
    qatomic_set(&sh->pause, true);
    smp_mb();                   /* pairs with thread_park() */
    for (unsigned int i = 0; i < sh->n_threads; i++) {
        thread_wait_parked(&sh->threads[i]);
    }
}

void sonic_usp_unlock(SonicUspShared *sh)
{
    if (sh->threaded && --sh->depth == 0) {
        board_bounds(sh);
        qatomic_store_release(&sh->pause, false);
    }
}

/* With the board locked: have the threads stand still, or go on. */
void sonic_usp_halt(SonicUspShared *sh, bool halt)
{
    qatomic_set(&sh->halted, halt);
    if (sh->threaded && halt) {
        /* Nobody has anything to do before this. */
        sh->until = MIN(others_bound(sh, NULL), sh->until) - 1;
    }
}

void sonic_usp_thread_start(SonicUspShared *sh)
{
    /* The threads spin, so leave a small host alone. */
    sh->n_threads = g_get_num_processors() >= THREADS_MIN_CPUS ?
                    SONIC_USP_DSPS : 1;
    sh->threaded = true;
    sh->stop = false;
    sh->until = sh->now;
    board_bounds(sh);
    timer_del(sh->timer);
    for (unsigned int i = 0; i < sh->n_threads; i++) {
        SonicUspThread *t = &sh->threads[i];

        t->shared = sh;
        t->first = i;
        t->n = SONIC_USP_DSPS / sh->n_threads;
        t->parked = t->pause = false;
        qemu_thread_create(&t->thread, "sonic-usp", dsp_thread, t,
                           QEMU_THREAD_JOINABLE);
    }
}

void sonic_usp_thread_stop(SonicUspShared *sh)
{
    if (!sh->threaded) {
        return;
    }
    qatomic_set(&sh->stop, true);
    for (unsigned int i = 0; i < sh->n_threads; i++) {
        qemu_thread_join(&sh->threads[i].thread);
    }
    sh->n_threads = 0;
    sh->threaded = false;
}

void sonic_usp_shared_init(SonicUspShared *sh)
{
    qemu_spin_init(&sh->sched);
    sh->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, board_timer, sh);
}

void sonic_usp_shared_finalize(SonicUspShared *sh)
{
    timer_free(sh->timer);
}

/* ---- board interface --------------------------------------------------- */

bool sonic_usp_dsp_irq(const SonicUspDsp *d)
{
    return d->running && dsp_pin(d);
}

void sonic_usp_dsp_irqa(SonicUspDsp *d)
{
    irqa_update(d);
    dsp_kick(d);
    sonic_usp_arm(d->shared);
}

void sonic_usp_dsp_set_reset(SonicUspDsp *d, bool held)
{
    ev_off(d, USP_EV_RUN);
    d->running = false;
    d->polling = d->wakes = d->fell = false;
    d->shows = d->n_late = 0;
    d->link.told = false;
    d->link.told_ns = d->link.fell_ns = INT64_MAX;
    d->link.hold = d->link.owes = 0;
    d->polls = d->waits = NULL;
    d->boot = false;
    d->boot_count = 0;
    core_reset(d);
    hi_reset_full(d);
    d->pbc = d->pcc = d->pbddr = d->pcddr = d->pbd = d->pcd = 0;
    d->ipr = d->pctl = 0;
    ssi_reset(d);
    tmr_reset(d);
    ev_off(d, USP_EV_EDGE);
    d->edge_pending = false;
    if (d->index == PIN14_DSP) {
        d->shared->pb14 = true;
    }
    d->bcr = BCR_MASK;          /* 15 wait states until a program sets it */
    memset(d->txb, 0, sizeof(d->txb));
    memset(d->rxb, 0, sizeof(d->rxb));
    d->hrx = d->htx = 0;
    d->dram_row = 0;
    pin_update(d);
    if (!held) {
        d->boot = true;         /* the host bootstrap waits for words */
    }
}

void sonic_usp_dsp_init(SonicUspDsp *d, unsigned int index,
                        SonicUspShared *shared, bool jit,
                        void (*pin_changed)(void *opaque), void *opaque)
{
    d->index = index;
    d->shared = shared;
    shared->dsps[index] = d;
    for (unsigned int ev = 0; ev < USP_EVENTS; ev++) {
        ev_off(d, ev);
    }
    d->pin_changed = pin_changed;
    d->pin_opaque = opaque;
    dsp56300_init(&d->core, &dsp_ops, d);
    dsp56300_irq_set_order(&d->core, irq_order, sizeof(irq_order));
    /* The DSP56001's address registers are 16 bits; the programs rely on it. */
    dsp56300_set_address_mask(&d->core, 0xffff);
    dsp56300_set_memory(&d->core, DSP56300_SPACE_P, d->pram, USP_PRAM_WORDS);
    dsp56300_set_memory(&d->core, DSP56300_SPACE_X, d->xram, USP_XYRAM_WORDS);
    dsp56300_set_memory(&d->core, DSP56300_SPACE_Y, d->yram, USP_XYRAM_WORDS);
#ifdef CONFIG_DSP56300_JIT
    if (jit) {
        d->jit = jit_create(d);
    }
#endif
    sonic_usp_dsp_set_reset(d, false);
}

void sonic_usp_dsp_finalize(SonicUspDsp *d)
{
    d->shared->dsps[d->index] = NULL;
#ifdef CONFIG_DSP56300_JIT
    sonic_dsp_jit_destroy(d->jit);
    d->jit = NULL;
#endif
}

/* Make the writes that wait for other DSPs: they are in no stream. */
void sonic_usp_dsp_flush(SonicUspDsp *d)
{
    if (d->shared->threaded) {
        return;                 /* the JIT has no stream to save */
    }
    for (unsigned int i = 0; i < d->n_late; i++) {
        *d->late[i].cell = d->late[i].val;
    }
    d->n_late = 0;
}

static int dsp_post_load(void *opaque, int version_id)
{
    SonicUspDsp *d = opaque;

    /* boot_word() stores into pram[boot_count]. */
    if (d->boot_count > BOOT_WORDS ||
        (d->boot && d->boot_count >= BOOT_WORDS)) {
        return -EINVAL;
    }
    d->shared->now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    d->shared->slip = 0;
    d->now = d->poll_ns = d->go_ns = 0;     /* the clock may have gone back */
    d->last_ns = now_ns(d);
    if (d->edge_pending) {
        ev_at(d, USP_EV_EDGE, now_ns(d));
    }
    if (d->hc_after) {
        ev_at(d, USP_EV_HC, now_ns(d));
    }
    irqa_update(d);
    ssi_clock_update(d);
    d->ssi_due = 0;
    if (!d->tde && !ev_on(d, USP_EV_CLK)) {
        d->ssi_due = now_ns(d) + ssi_word_ns(d);
        ev_at(d, USP_EV_SSI, d->ssi_due);
    }
    if (d->sci_shift) {
        ev_at(d, USP_EV_SCI, now_ns(d) + sci_bits_ns(d, 16));
    }
    if ((d->tcsr & (TCSR_TE | TCSR_TC)) == TCSR_TE) {
        tmr_arm(d);
    }
    sonic_usp_arm(d->shared);
    return 0;
}

const VMStateDescription vmstate_sonic_usp_dsp = {
    .name = "sgi-sonic-usp-dsp",
    .version_id = 3,
    .minimum_version_id = 2,
    .post_load = dsp_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8(icr, SonicUspDsp),
        VMSTATE_UINT8(cvr, SonicUspDsp),
        VMSTATE_UINT8(ivr, SonicUspDsp),
        VMSTATE_UINT8_ARRAY(txb, SonicUspDsp, 3),
        VMSTATE_UINT8_ARRAY(rxb, SonicUspDsp, 3),
        VMSTATE_BOOL(rxdf, SonicUspDsp),
        VMSTATE_BOOL(txde, SonicUspDsp),
        VMSTATE_UINT8(hcr, SonicUspDsp),
        VMSTATE_BOOL(hrdf, SonicUspDsp),
        VMSTATE_BOOL(htde, SonicUspDsp),
        VMSTATE_BOOL(hc, SonicUspDsp),
        VMSTATE_UINT32(hrx, SonicUspDsp),
        VMSTATE_UINT32(htx, SonicUspDsp),
        VMSTATE_BOOL(hc_raised, SonicUspDsp),
        VMSTATE_BOOL_V(hc_after, SonicUspDsp, 3),
        VMSTATE_UINT32(hc_vec, SonicUspDsp),
        VMSTATE_BOOL(boot, SonicUspDsp),
        VMSTATE_BOOL(running, SonicUspDsp),
        VMSTATE_UINT32(boot_count, SonicUspDsp),
        VMSTATE_UINT32(pbc, SonicUspDsp),
        VMSTATE_UINT32(pcc, SonicUspDsp),
        VMSTATE_UINT32(pbddr, SonicUspDsp),
        VMSTATE_UINT32(pcddr, SonicUspDsp),
        VMSTATE_UINT32(pbd, SonicUspDsp),
        VMSTATE_UINT32(pcd, SonicUspDsp),
        VMSTATE_UINT32(ipr, SonicUspDsp),
        VMSTATE_BOOL(edge_pending, SonicUspDsp),
        VMSTATE_UINT32(bcr, SonicUspDsp),
        VMSTATE_UINT32(pctl, SonicUspDsp),
        VMSTATE_UINT32(cra, SonicUspDsp),
        VMSTATE_UINT32(crb, SonicUspDsp),
        VMSTATE_UINT32(ssi_tx, SonicUspDsp),
        VMSTATE_UINT32(ssi_rx, SonicUspDsp),
        VMSTATE_UINT32(sci_scr, SonicUspDsp),
        VMSTATE_UINT32(sci_sccr, SonicUspDsp),
        VMSTATE_BOOL(sci_tdre, SonicUspDsp),
        VMSTATE_BOOL(sci_shift, SonicUspDsp),
        VMSTATE_BOOL(sci_taken, SonicUspDsp),
        VMSTATE_BOOL(tde, SonicUspDsp),
        VMSTATE_BOOL(rdf, SonicUspDsp),
        VMSTATE_BOOL(roe, SonicUspDsp),
        VMSTATE_BOOL(rfs, SonicUspDsp),
        VMSTATE_BOOL(box_cmd, SonicUspDsp),
        VMSTATE_UINT32(tcsr, SonicUspDsp),
        VMSTATE_UINT32(tcr, SonicUspDsp),
        VMSTATE_BOOL(ts, SonicUspDsp),
        VMSTATE_UINT32(dram_row, SonicUspDsp),
        VMSTATE_DSP56300(core, SonicUspDsp),
        VMSTATE_UINT32_ARRAY(pram, SonicUspDsp, USP_PRAM_WORDS),
        VMSTATE_UINT32_ARRAY(xram, SonicUspDsp, USP_XYRAM_WORDS),
        VMSTATE_UINT32_ARRAY(yram, SonicUspDsp, USP_XYRAM_WORDS),
        VMSTATE_UINT32_ARRAY(pext, SonicUspDsp, USP_PEXT_WORDS),
        VMSTATE_UINT32_ARRAY(sram, SonicUspDsp, USP_SRAM_WORDS),
        VMSTATE_END_OF_LIST()
    }
};
