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
 * user's manual, which the core takes as byte offsets from zero.
 *
 * Hardware reference: docs/system/mips/sgi/hardware/sonic-usp.rst.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "migration/vmstate.h"
#include "hw/misc/sgi-sonic-usp.h"

/* Approximation: two clocks of the 66 MHz the library holds per cycle. */
#define DSP_CYCLE_NS    30
#define DSP_SLICE_NS    25000
/* A slice under half a slot (2.08 us), so a word is read before the next. */
#define CLK_SLICE_NS    1000
#define TMR_MIN_NS      (DSP_SLICE_NS / 10)
#define DSP_SPAN_MAX_NS (4 * DSP_SLICE_NS)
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
#define X_SCCR          0xfff2
#define X_PCTL          0xfffd
#define X_BCR           0xfffe
#define X_IPR           0xffff

#define PCD_IRQ         (1u << 2)
#define IPR_HPL_SHIFT   10
#define IPR_IBL_SHIFT   3
#define IPR_SSL_SHIFT   12
#define IPR_TML_SHIFT   16
#define IPR_MASK        0x03ffff        /* bits 23:18 read zero */
#define TCSR_TE         0x01
#define TCSR_TIE        0x02
#define TCSR_TC         0x38
#define TCSR_TS         0x80
#define TCSR_DI         0x200
#define TCSR_MASK       0x77f           /* every bit but TS and the reserved */
/* Approximation: the library's DSP clock, which the timer counts by two. */
#define DSP_CLOCK_KHZ   66000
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

static int64_t now_ns(void)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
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
           (d->hc ? HSR_HCP : 0) | ((d->icr & ICR_HF0) ? HSR_HF0 : 0) |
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

/* ---- scheduling -------------------------------------------------------- */

static void dsp_arm(SonicUspDsp *d)
{
    if (d->running) {
        timer_mod(d->timer, now_ns() + DSP_CYCLE_NS);
    }
}

static int64_t clk_due_ns(const SonicUspDsp *d)
{
    return d->clk_base + d->clk_n * CLK_SLOT_NUM / CLK_SLOT_DEN;
}

/* A DSP may not run past a slot that is due but not yet sent. */
static int64_t dsp_limit_ns(const SonicUspDsp *d)
{
    int64_t now = now_ns();

    return timer_pending(d->clk_timer) ? MIN(now, clk_due_ns(d)) : now;
}

static void dsp_wake(SonicUspDsp *d, int64_t at)
{
    if (!d->running) {
        return;
    }
    if (d->core.idle) {
        d->core.idle = false;
        d->last_ns = at;
    }
    dsp_arm(d);
}

/* Something the DSP may be waiting on has changed. */
static void dsp_kick(SonicUspDsp *d)
{
    dsp_wake(d, dsp_limit_ns(d));
}

/* A DSP that waits on a cell wakes when another DSP changes it. */
static void dsp_wake_others(SonicUspDsp *d)
{
    for (unsigned int i = 0; i < SONIC_USP_DSPS; i++) {
        SonicUspDsp *o = d->shared->dsps[i];

        if (!o || o == d) {
            continue;
        }
        /* A read it made before this write must not put it to sleep. */
        o->core.idle_pc = 0xffffffff;
        if (o->core.idle) {
            dsp_kick(o);
        }
    }
}

static void dsp_run_to(SonicUspDsp *d, int64_t until)
{
    int64_t span = MIN(until - d->last_ns, DSP_SPAN_MAX_NS);
    uint64_t cycles = MAX(span / DSP_CYCLE_NS, 1);
    uint64_t used;

    if (!d->running || d->core.idle) {
        return;
    }
    d->run_cycles0 = d->core.cycles;
    used = dsp56300_run(&d->core, cycles);
    if (d->core.idle) {
        d->last_ns = until;
        return;
    }
    d->last_ns = MAX(d->last_ns + (int64_t)used * DSP_CYCLE_NS, until);
    timer_mod(d->timer, now_ns() + (timer_pending(d->clk_timer) ?
                                    CLK_SLICE_NS : DSP_SLICE_NS));
}

static void dsp_run(SonicUspDsp *d)
{
    dsp_run_to(d, dsp_limit_ns(d));
}

static void dsp_timer(void *opaque)
{
    dsp_run(opaque);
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
        d->rxb[0] = d->htx >> 16;
        d->rxb[1] = d->htx >> 8;
        d->rxb[2] = d->htx;
        d->rxdf = true;
        d->htde = true;
    }
}

/*
 * Host vectors 0x10 and 0x11 are the receive and transmit interrupts' own.
 * The interrupt core keeps one request per vector, so the two cannot be told
 * apart; the command is left pending and logged.
 */
static bool hc_vec_clashes(const SonicUspDsp *d)
{
    uint32_t vec = (d->cvr & CVR_HV) * 2;

    return vec == VEC_HOST_RX || vec == VEC_HOST_TX;
}

/*
 * Priority within an IPL: IRQA, IRQB, host commands, host, then the SSI. The
 * host commands reach 0x3e; 0x3c is the timer's vector and ranks with it.
 */
static const uint8_t irq_order[] = {
    0x08, 0x0a, 0x24, 0x26, 0x28, 0x2a, 0x2c, 0x2e, 0x30, 0x32, 0x34, 0x36,
    0x38, 0x3a, 0x3e, VEC_HOST_RX, VEC_HOST_TX, 0x0e, VEC_SSI_RX, 0x12,
    VEC_SSI_TX,
};

/*
 * TFS is set in a frame's first slot, and in every slot in normal mode. A
 * read arms the next slot, which wakes a DSP parked on a flag loop.
 */
static bool ssi_tfs(SonicUspDsp *d)
{
    unsigned int slots = ((d->cra >> 8) & 0x1f) + 1;
    int64_t slot_ns = SSI_SLOT_CYCLES * DSP_CYCLE_NS;
    int64_t at = d->last_ns + (int64_t)(d->core.cycles - d->run_cycles0) *
                 DSP_CYCLE_NS;
    int64_t slot = at / slot_ns;

    if (timer_pending(d->clk_timer)) {
        return d->clk_slot == 0;
    }
    if (!(d->crb & CRB_MOD) || slots == 1) {
        return true;
    }
    timer_mod(d->slot_timer, now_ns() + (slot + 1) * slot_ns - at);
    return slot % slots == 0;
}

static uint8_t ssi_sr(SonicUspDsp *d)
{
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
        dsp56300_irq_raise_level(&d->core, VEC_SSI_TX, ipl);
    } else {
        dsp56300_irq_lower(&d->core, VEC_SSI_TX);
    }
    if (on && (d->crb & CRB_RIE) && d->rdf) {
        dsp56300_irq_raise_level(&d->core, VEC_SSI_RX, ipl);
    } else {
        dsp56300_irq_lower(&d->core, VEC_SSI_RX);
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
    int64_t due = clk_due_ns(d);

    d->clk_n++;
    timer_mod(d->clk_timer, clk_due_ns(d));
    /* When ticks are late, the DSP still gets the time between two slots. */
    if (due > d->last_ns) {
        dsp_run_to(d, due);
        if (!timer_pending(d->clk_timer) || d->clk_n == 1) {
            return;             /* the program stopped or restarted the port */
        }
    }
    if (slot < 8) {
        d->clk_out[slot] = d->tde ? 0 : sext24(d->ssi_tx);
    }
    d->tde = true;
    if (d->crb & CRB_RE) {
        ssi_receive(d, 0, slot == 0);
    }
    if (slot == 7 && d->shared->audio_out) {
        d->shared->audio_out(d->shared->audio_opaque, d->clk_out);
    }
    d->clk_slot = (slot + 1) % CLK_SLOTS;
    ssi_interrupts(d);
    dsp_wake(d, due);
}

static void ssi_clock_update(SonicUspDsp *d)
{
    bool want = d->index == BOX_DSP && d->running && !d->box_cmd &&
                (d->crb & CRB_MOD) && (d->crb & (CRB_TE | CRB_RE)) &&
                ((d->cra >> 8) & 0x1f) + 1 == CLK_SLOTS;

    if (!want) {
        timer_del(d->clk_timer);
    } else if (!timer_pending(d->clk_timer)) {
        d->clk_base = now_ns();
        d->clk_n = 1;
        d->clk_slot = 0;
        timer_mod(d->clk_timer, clk_due_ns(d));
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

static void ssi_tx_write(SonicUspDsp *d, uint32_t val)
{
    d->ssi_tx = val & 0xffffff;
    d->tde = false;
    if (!timer_pending(d->clk_timer)) {
        timer_mod(d->ssi_timer, now_ns() + SSI_WORD_NS);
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
    d->tde = true;              /* a reset sets TDE */
    d->rdf = d->roe = d->rfs = false;
    timer_del(d->ssi_timer);
    timer_del(d->slot_timer);
    timer_del(d->clk_timer);
}

/* ---- the on-chip timer -------------------------------------------------- */

static void tmr_interrupts(SonicUspDsp *d)
{
    int ipl = (int)((d->ipr >> IPR_TML_SHIFT) & 3) - 1;

    if (d->running && ipl >= 0 && (d->tcsr & TCSR_TIE) && d->ts) {
        dsp56300_irq_raise_level(&d->core, VEC_TIMER, ipl);
    } else {
        dsp56300_irq_lower(&d->core, VEC_TIMER);
    }
}

/* Mode 0 counts the DSP clock by two: TCR + 1 counts between interrupts. */
static void tmr_arm(SonicUspDsp *d)
{
    int64_t ns = (int64_t)(d->tcr + 1) * 2 * 1000000 / DSP_CLOCK_KHZ;

    /* A period below the floor would starve the main loop. */
    timer_mod(d->tmr_timer, now_ns() + MAX(ns, TMR_MIN_NS));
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
        timer_del(d->tmr_timer);
    } else if (d->tcsr & TCSR_TC) {
        timer_del(d->tmr_timer);
        qemu_log_mask(LOG_UNIMP, "sgi-sonic-usp: DSP %u: timer mode %u is "
                      "unmodelled\n", d->index, (d->tcsr & TCSR_TC) >> 3);
    } else if (!timer_pending(d->tmr_timer)) {
        tmr_arm(d);
    }
}

static void tmr_reset(SonicUspDsp *d)
{
    d->tcsr = TCSR_DI;
    d->tcr = 0;
    d->ts = false;
    timer_del(d->tmr_timer);
    tmr_interrupts(d);
}

/* The controller's DMA request is IRQA on DSP 0, held while it is asserted. */
static void irqa_update(SonicUspDsp *d)
{
    int ipl = (int)(d->ipr & 3) - 1;

    if (d->index == 0 && d->shared->drq && ipl >= 0) {
        dsp56300_irq_raise_level(&d->core, VEC_IRQA, ipl);
    } else {
        dsp56300_irq_lower(&d->core, VEC_IRQA);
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
    dsp_run(d);
    ipl = (int)((d->ipr >> IPR_IBL_SHIFT) & 3) - 1;
    if (ipl >= 0) {
        dsp56300_irq_raise(&d->core, VEC_IRQB, ipl);
    }
    dsp_kick(d);
}

/* DSP 2 drives the line from its latch when its direction bit is set. */
static void pin14_update(SonicUspDsp *d)
{
    SonicUspShared *sh = d->shared;
    bool level = !(d->pbddr & PB_PIN14) || (d->pbd & PB_PIN14);

    if (d->index != PIN14_DSP || level == sh->pb14) {
        return;
    }
    sh->pb14 = level;
    for (unsigned int i = 0; !level && i < IRQB_DSPS; i++) {
        if (sh->dsps[i]) {
            sh->dsps[i]->edge_pending = true;
            timer_mod(sh->dsps[i]->edge_timer, now_ns());
        }
    }
}

/* Raise or lower the DSP interrupts the host interface requests. */
static void hi_interrupts(SonicUspDsp *d)
{
    int ipl = host_ipl(d);
    bool on = d->running && ipl >= 0;
    bool want;

    if (on && (d->hcr & HCR_HRIE) && d->hrdf) {
        dsp56300_irq_raise_level(&d->core, VEC_HOST_RX, ipl);
    } else {
        dsp56300_irq_lower(&d->core, VEC_HOST_RX);
    }
    if (on && (d->hcr & HCR_HTIE) && d->htde) {
        dsp56300_irq_raise_level(&d->core, VEC_HOST_TX, ipl);
    } else {
        dsp56300_irq_lower(&d->core, VEC_HOST_TX);
    }
    want = on && d->hc && (d->hcr & HCR_HCIE) && !hc_vec_clashes(d);
    if (want && !d->hc_raised) {
        d->hc_vec = (d->cvr & CVR_HV) * 2;
        d->hc_raised = true;
        dsp56300_irq_raise(&d->core, d->hc_vec, ipl);
    } else if (!want && d->hc_raised) {
        d->hc_raised = false;
        dsp56300_irq_lower(&d->core, d->hc_vec);
    }
    dsp_kick(d);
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
    d->hc_raised = false;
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
    dsp56300_reset(&d->core, 0);
    d->pbc = 1;                 /* the bootstrap enabled the host interface */
    d->running = true;
    d->last_ns = now_ns();
    hi_interrupts(d);
    dsp_arm(d);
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

uint8_t sonic_usp_dsp_host_read(SonicUspDsp *d, unsigned int reg)
{
    uint8_t val = 0;

    switch (reg) {
    case HOST_ICR:
        return d->icr;
    case HOST_CVR:
        return (d->hc ? CVR_HC : 0) | (d->cvr & CVR_HV);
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
        if (d->hc && hc_vec_clashes(d)) {
            qemu_log_mask(LOG_UNIMP, "sgi-sonic-usp: DSP %u: host command "
                          "vector 0x%02x shares the host receive or transmit "
                          "interrupt\n", d->index, (d->cvr & CVR_HV) * 2);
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
        return (d->pbd & d->pbddr) |
               ((d->shared->pb14 && !(d->pbddr & PB_PIN14)) ? PB_PIN14 : 0);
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
        log_unimp(d, DSP56300_SPACE_X, addr, false);
        return d->sci_scr;
    case X_SCCR:
        log_unimp(d, DSP56300_SPACE_X, addr, false);
        return d->sci_sccr;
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
        log_unimp(d, DSP56300_SPACE_X, addr, true);
        d->sci_scr = val & 0xffff;      /* the SCI is not modelled */
        break;
    case X_SCCR:
        log_unimp(d, DSP56300_SPACE_X, addr, true);
        d->sci_sccr = val & 0xffff;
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
        tmr_interrupts(d);
        hi_interrupts(d);
        irqa_update(d);
        break;
    default:
        log_unimp(d, DSP56300_SPACE_X, addr, true);
        break;
    }
}

/* The memory the DSPs share and the dynamic RAM, or NULL. */
static uint32_t *board_word(SonicUspDsp *d, DSP56300Space sp, uint32_t addr,
                            bool write)
{
    SonicUspShared *sh = d->shared;
    uint32_t dim = sh->dram_dim;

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
    if (addr >= USP_DRAM_COL_BASE && addr < USP_DRAM_COL_BASE + 0x1000) {
        uint32_t col = (addr - USP_DRAM_COL_BASE) & (dim - 1);

        return &sh->dram[(d->dram_row & (dim - 1)) * dim + col];
    }
    return NULL;
}

/* Data cells the host fills with update code that the DSP then runs from P. */
static const struct {
    uint32_t base, words;
} upd_range[] = {
    { 0xb000, 0x800 }, { 0x7a00, 0x500 }, { 0x9800, 0x400 }, { 0x9800, 0x400 },
};

/*
 * One 32K word RAM seen at 0x4000-0xbfff in X and Y; below it X folds up
 * by 0x8000 and Y by 0x4000, keeping the spaces apart at 0x3000.
 */
static uint32_t *ext_word(SonicUspDsp *d, DSP56300Space sp, uint32_t addr)
{
    switch (sp) {
    case DSP56300_SPACE_P:
        if (addr - upd_range[d->index].base < upd_range[d->index].words) {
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
    return d->index == 0 && sp == DSP56300_SPACE_X && addr == USP_SCSI_DATA &&
           d->shared->scsi_read;
}

static uint32_t dsp_read(void *opaque, DSP56300Space sp, uint32_t addr)
{
    SonicUspDsp *d = opaque;
    uint32_t *word;

    if (sp == DSP56300_SPACE_X && addr >= X_TCSR) {
        return periph_read(d, addr);
    }
    if (scsi_port(d, sp, addr)) {
        /* The first byte is in bits 23:16 and the third byte is not moved. */
        return d->shared->scsi_read(d->shared->scsi_opaque) << 8;
    }
    word = board_word(d, sp, addr, false);
    if (word && d->index == 0 && sp != DSP56300_SPACE_P &&
        addr - USP_DRAM_COL_BASE < 0x1000 && d->shared->scsi_dram) {
        d->shared->scsi_dram(d->shared->scsi_opaque, word);
    }
    if (!word) {
        word = ext_word(d, sp, addr);
    }
    if (word) {
        return *word;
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
        bool changed = *word != (val & 0xffffff);

        *word = val & 0xffffff;
        if (changed) {
            dsp_wake_others(d);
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

/* ---- board interface --------------------------------------------------- */

bool sonic_usp_dsp_irq(const SonicUspDsp *d)
{
    return d->running && dsp_pin(d);
}

void sonic_usp_dsp_irqa(SonicUspDsp *d)
{
    irqa_update(d);
    dsp_kick(d);
}

void sonic_usp_dsp_set_reset(SonicUspDsp *d, bool held)
{
    timer_del(d->timer);
    d->running = false;
    d->boot = false;
    d->boot_count = 0;
    dsp56300_reset(&d->core, 0);
    hi_reset_full(d);
    d->pbc = d->pcc = d->pbddr = d->pcddr = d->pbd = d->pcd = 0;
    d->ipr = d->pctl = 0;
    ssi_reset(d);
    tmr_reset(d);
    timer_del(d->edge_timer);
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
                        SonicUspShared *shared,
                        void (*pin_changed)(void *opaque), void *opaque)
{
    d->index = index;
    d->shared = shared;
    shared->dsps[index] = d;
    d->pin_changed = pin_changed;
    d->pin_opaque = opaque;
    d->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, dsp_timer, d);
    d->ssi_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, ssi_word_sent, d);
    d->slot_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, ssi_slot, d);
    d->clk_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, ssi_clock_tick, d);
    d->edge_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, edge_tick, d);
    d->tmr_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, tmr_tick, d);
    dsp56300_init(&d->core, &dsp_ops, d);
    dsp56300_irq_set_order(&d->core, irq_order, sizeof(irq_order));
    /* The DSP56001's address registers are 16 bits; the programs rely on it. */
    dsp56300_set_address_mask(&d->core, 0xffff);
    dsp56300_set_memory(&d->core, DSP56300_SPACE_P, d->pram, USP_PRAM_WORDS);
    dsp56300_set_memory(&d->core, DSP56300_SPACE_X, d->xram, USP_XYRAM_WORDS);
    dsp56300_set_memory(&d->core, DSP56300_SPACE_Y, d->yram, USP_XYRAM_WORDS);
    sonic_usp_dsp_set_reset(d, false);
}

void sonic_usp_dsp_finalize(SonicUspDsp *d)
{
    d->shared->dsps[d->index] = NULL;
    timer_free(d->timer);
    timer_free(d->ssi_timer);
    timer_free(d->slot_timer);
    timer_free(d->clk_timer);
    timer_free(d->edge_timer);
    timer_free(d->tmr_timer);
}

static int dsp_post_load(void *opaque, int version_id)
{
    SonicUspDsp *d = opaque;

    /* boot_word() stores into pram[boot_count]. */
    if (d->boot_count > BOOT_WORDS ||
        (d->boot && d->boot_count >= BOOT_WORDS)) {
        return -EINVAL;
    }
    d->last_ns = now_ns();
    if (d->edge_pending) {
        timer_mod(d->edge_timer, now_ns());
    }
    irqa_update(d);
    ssi_clock_update(d);
    dsp_arm(d);
    if (!d->tde && !timer_pending(d->clk_timer)) {
        timer_mod(d->ssi_timer, now_ns() + SSI_WORD_NS);
    }
    if ((d->tcsr & (TCSR_TE | TCSR_TC)) == TCSR_TE) {
        tmr_arm(d);
    }
    return 0;
}

const VMStateDescription vmstate_sonic_usp_dsp = {
    .name = "sgi-sonic-usp-dsp",
    .version_id = 1,
    .minimum_version_id = 1,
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
