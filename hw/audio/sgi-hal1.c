/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The Indigo's audio block (see hardware/hal1.rst): a DSP56001 on the DSP56300
 * interpreter, the audio gate array behind its port B, and a host audio output.
 */

#include "qemu/osdep.h"
#include <math.h>
#include "qemu/host-utils.h"
#include "qemu/log.h"
#include "qemu/error-report.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "hw/audio/sgi-hal1.h"
#include "hw/coproc/dsp56300/dsp56300.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/core/resettable.h"
#include "hw/core/sysbus.h"
#include "hw/misc/sgi-hpc1.h"
#include "migration/vmstate.h"
#include "qemu/audio.h"
#include "qemu/module.h"
#include "trace.h"

#define DSP_HZ          20000000    /* approximation */
#define FRAME_HZ        48000       /* the default and the AES clock's */
#define PROBE_WINDOW_NS 50000       /* the PROM's wait after the release */
/* Short slices keep the main loop, and so its lock, busy all the time. */
#define SLICE_NS        100000
/* The most DSP time one service call runs: a late timer catches up in steps. */
#define MAX_SERVICE_NS  (8 * SLICE_NS)
#define BOOT_PC         0xe000      /* mode 2 reset vector */
#define SRAM_WORDS      32768
#define OUT_FRAMES      4096
#define ROM_WORDS       256
#define MASK24          0xffffff

#define OMR_DE          (1u << 2)   /* on-chip data ROM enabled */
#define OMR_MODE2       2           /* the mode pins' value at reset */

/* Port B, the audio gate array's bus. */
#define PB_RD_STROBE    0x2000
#define PB_WR_STROBE    0x4000
#define HAL1_REVISION_REG 5
/* Port B's address pins are five wide; only registers 0 to 15 are modelled. */
#define PB_ADDR_MASK    0x1f
#define HAL1_INT_ENABLE 7
#define HAL1_INT_STATUS 8
#define HAL1_TX_CTL     10

/* int_status, one bit per source; a source with an event reads 0. */
#define HINT_RX_BLOCK       0x01
#define HINT_RX_NONAUDIO    0x02
#define HINT_TX_BLOCK       0x04
#define HINT_TX_NONAUDIO    0x08
#define HINT_SOFT           0x10
#define HINT_ALL            0x1f
#define TX_CTL_GO           0x01
/* An AES block is 192 frames: 4 ms at 48 kHz. */
#define BLOCK_FRAMES        192
/* tx_ctl's rate fields: bit 1 scales by 2/3, 3:2 the source, 6:4 divide. */
#define TX_RATIO            0x02
#define TX_SOURCE(v)        (((v) >> 2) & 3)
#define TX_DIVIDE(v)        (((v) >> 4) & 7)
#define SRC_48K             0
#define SRC_44K1            1
#define SRC_VIDEO           2

/* Port C control: the six SSI pins. */
#define PCC_SSI         0x1f8

/* SSI control register B and status register. */
#define CRB_TE          (1u << 12)
#define CRB_RE          (1u << 13)
#define CRB_TIE         (1u << 14)
#define CRB_RIE         (1u << 15)
#define SR_TUE          0x10
#define SR_ROE          0x20
#define SR_TDE          0x40
#define SR_RDF          0x80

/* Interrupt vectors of the 56001's table. */
#define VEC_IRQA        0x08
#define VEC_IRQB        0x0a
#define VEC_SSI_RX      0x0c
#define VEC_SSI_RX_EXC  0x0e
#define VEC_SSI_TX      0x10
#define VEC_SSI_TX_EXC  0x12
#define VEC_SCI_TIMER   0x1c

/* Interrupt priority register fields; layout in hal1.rst. */
#define IPR_IRQA_SHIFT  0
#define IPR_IRQB_SHIFT  3
#define IPR_SSI_SHIFT   12
#define IPR_SCI_SHIFT   14
#define IPR_EDGE_A      (1u << 2)
#define IPR_EDGE_B      (1u << 5)

/* On-chip peripheral registers, X space. */
#define X_PBC           0xffe0
#define X_PCC           0xffe1
#define X_PBDDR         0xffe2
#define X_PCDDR         0xffe3
#define X_PBD           0xffe4
#define X_PCD           0xffe5
#define X_CRA           0xffec
#define X_CRB           0xffed
#define X_SR            0xffee
#define X_DATA          0xffef
#define X_SCI_FIRST     0xfff0
#define X_SCI_LAST      0xfff7
#define X_BCR           0xfffe
#define X_IPR           0xffff
#define X_PERIPH_FIRST  0xffc0

/* The headphone converters, on the HPC1's peripheral bus: Y space. */
#define Y_BUS_FIRST     0xffc0
/* The HPC1's registers, y:$ffe0 to $ffed; the counter is ours. */
#define Y_HPC1_FIRST    0xffe0
#define Y_HPC1_LAST     0xffed
#define Y_HPC1_COUNTER  0xffe5
#define COUNTER_HZ      25000000    /* approximation */
#define Y_CONV_LEFT     0xfffc
#define Y_CONV_RIGHT    0xfffd

struct SGIHal1State {
    SysBusDevice parent_obj;

    bool dsp_core;
    uint8_t revision;
    char *rom_file;
    AudioBackend *audio_be;
    DeviceState *hpc1;

    DSP56300State core;
    uint32_t pram[512];
    uint32_t xram[ROM_WORDS];
    uint32_t yram[ROM_WORDS];
    uint32_t xrom[ROM_WORDS];
    uint32_t yrom[ROM_WORDS];
    bool rom_loaded;

    uint32_t pbc, pcc, pbddr, pcddr, pbd, pcd, bcr, ipr;
    uint32_t cra, crb, sr, tx, rx;
    bool roe_read;              /* the last status read saw an overrun */
    uint8_t hal1[16];
    uint8_t hal1_status;        /* int_status as the DSP reads it */
    bool tx_on;
    int64_t blk_t0;             /* DSP time the transmitter started */
    uint64_t blk_n;             /* the next block event */
    uint32_t conv[2];

    bool held;                  /* the HPC1 holds the DSP in reset */
    bool in_reset;              /* machine reset: the line is not a release */
    bool running;
    bool parked;                /* idle with nothing that can wake it */
    int64_t t_start;            /* virtual ns of the release */
    int64_t skipped_ns;         /* time the core spent waiting, not running */
    QEMUTimer *timer;

    bool ssi_on;
    int64_t ssi_t0;             /* DSP time of the first word clock */
    uint64_t ssi_n;             /* the next word clock to process */
    uint32_t frame_hz;          /* the sample rate tx_ctl selects */
    bool ssi_right;             /* the next transmitted word is the right one */
    int32_t ssi_left;

    GHashTable *logged;         /* unimplemented accesses already logged */
    bool irqa_level;            /* the HPC1's request line */
    uint32_t irq_on;            /* vectors raised to the core, as a bit mask */

    SWVoiceOut *voice;
    int16_t out[OUT_FRAMES * 2];
    uint32_t out_head;
    uint32_t out_count;

    uint64_t frames_out;
    uint64_t underruns;
    uint64_t frames_dropped;
};

static void dsp_arm(SGIHal1State *s);
static void irq_sync(SGIHal1State *s);
static void irq_reset(SGIHal1State *s);

#define LOG_ONCE_MAX    64

/* True the first time @key is seen, and not at all past a cap. */
static bool log_new(SGIHal1State *s, int mask, uint32_t key)
{
    gpointer k = GUINT_TO_POINTER(key);
    guint n = g_hash_table_size(s->logged);

    if (n >= LOG_ONCE_MAX || g_hash_table_contains(s->logged, k)) {
        if (n == LOG_ONCE_MAX) {
            g_hash_table_add(s->logged, GUINT_TO_POINTER(UINT32_MAX));
            qemu_log_mask(mask, "sgi-hal1: further refused accesses are "
                          "not logged\n");
        }
        return false;
    }
    g_hash_table_add(s->logged, k);
    return true;
}

#define log_once(s, mask, key, fmt, ...)                                  \
    do {                                                                  \
        if (log_new(s, mask, key)) {                                      \
            qemu_log_mask(mask, "sgi-hal1: " fmt, ##__VA_ARGS__);         \
        }                                                                 \
    } while (0)

/* ---- output -------------------------------------------------------------- */

static void out_flush(SGIHal1State *s)
{
    while (s->voice && s->out_count) {
        uint32_t n = MIN(s->out_count, OUT_FRAMES - s->out_head);
        size_t took = audio_be_write(s->audio_be, s->voice,
                                     &s->out[2 * s->out_head], n * 4) / 4;

        s->out_head = (s->out_head + took) % OUT_FRAMES;
        s->out_count -= took;
        if (!took) {
            break;
        }
    }
}

static void out_callback(void *opaque, int avail)
{
    out_flush(opaque);
}

static void out_frame(SGIHal1State *s, int32_t left, int32_t right)
{
    s->frames_out++;
    if (s->out_count == OUT_FRAMES) {
        s->frames_dropped++;
        return;
    }
    uint32_t tail = (s->out_head + s->out_count++) % OUT_FRAMES;

    /* The 24-bit words go out as their top 16 bits. */
    s->out[2 * tail] = left >> 8;
    s->out[2 * tail + 1] = right >> 8;
    out_flush(s);
}

/* ---- DSP time and the SSI ------------------------------------------------ */

static int64_t dsp_now(SGIHal1State *s)
{
    return s->t_start + s->skipped_ns +
           muldiv64(s->core.cycles, NANOSECONDS_PER_SECOND, DSP_HZ);
}

static int64_t ssi_clock(SGIHal1State *s, uint64_t n)
{
    return s->ssi_t0 + muldiv64(n, NANOSECONDS_PER_SECOND,
                                2 * s->frame_hz);
}

static int32_t sext24(uint32_t w)
{
    return (int32_t)(w << 8) >> 8;
}

static void ssi_word_clock(SGIHal1State *s)
{
    if (s->crb & CRB_TE) {
        uint32_t word = 0;

        if (s->sr & SR_TDE) {
            s->sr |= SR_TUE;
            s->underruns++;
        } else {
            word = s->tx;
            s->sr |= SR_TDE;
        }
        if ((s->pcc & PCC_SSI) == PCC_SSI) {
            if (s->ssi_right) {
                out_frame(s, s->ssi_left, sext24(word));
            } else {
                s->ssi_left = sext24(word);
            }
            s->ssi_right = !s->ssi_right;
        }
    }
    if (s->crb & CRB_RE) {
        if (s->sr & SR_RDF) {
            s->sr |= SR_ROE;
        } else {
            s->rx = 0;
            s->sr |= SR_RDF;
        }
    }
}

static int64_t blk_clock(SGIHal1State *s)
{
    return s->tx_on ? s->blk_t0 + muldiv64(s->blk_n * BLOCK_FRAMES,
                                           NANOSECONDS_PER_SECOND,
                                           s->frame_hz) : INT64_MAX;
}

/* The earliest word clock or block event, or INT64_MAX. */
static int64_t next_event(SGIHal1State *s)
{
    return MIN(s->ssi_on ? ssi_clock(s, s->ssi_n) : INT64_MAX, blk_clock(s));
}

/* Each completed AES block sets the transmit block and non-audio events. */
static void hal1_block_event(SGIHal1State *s)
{
    s->hal1_status &= ~(HINT_TX_BLOCK | HINT_TX_NONAUDIO);
}

/* Run the word clocks and block events at or before DSP time @t, in order. */
static void events_sync(SGIHal1State *s, int64_t t)
{
    bool ran = false;

    for (;;) {
        int64_t ssi = s->ssi_on ? ssi_clock(s, s->ssi_n) : INT64_MAX;
        int64_t blk = blk_clock(s);

        if (MIN(ssi, blk) > t) {
            break;
        }
        ran = true;
        if (ssi <= blk) {
            ssi_word_clock(s);
            s->ssi_n++;
        } else {
            hal1_block_event(s);
            s->blk_n++;
        }
    }
    if (ran) {
        irq_sync(s);
    }
}

/* The IPL a source's priority field gives, or -1 when it is disabled. */
static int ipr_level(SGIHal1State *s, unsigned shift)
{
    return (int)((s->ipr >> shift) & 3) - 1;
}

/* HAL1's interrupt output: an enabled source (enable is active low) pending. */
static bool hal1_irqb(SGIHal1State *s)
{
    return (~s->hal1_status & ~s->hal1[HAL1_INT_ENABLE] & HINT_ALL) != 0;
}

/* Drop every request, so the next sync raises them at the new priorities. */
static void irq_reset(SGIHal1State *s)
{
    static const uint8_t vecs[] = {
        VEC_IRQA, VEC_IRQB, VEC_SSI_RX, VEC_SSI_RX_EXC, VEC_SSI_TX,
        VEC_SSI_TX_EXC,
    };

    for (unsigned i = 0; i < ARRAY_SIZE(vecs); i++) {
        if (s->irq_on & (1u << (vecs[i] >> 1))) {
            dsp56300_irq_lower(&s->core, vecs[i]);
        }
    }
    s->irq_on = 0;
}

/* Raise the enabled, asserted requests and lower the rest. */
static void irq_sync(SGIHal1State *s)
{
    uint32_t want = 0;
    int ipl_a = ipr_level(s, IPR_IRQA_SHIFT);
    int ipl_b = ipr_level(s, IPR_IRQB_SHIFT);
    int ipl_ssi = ipr_level(s, IPR_SSI_SHIFT);
    struct { uint32_t vec; int ipl; bool on; } src[] = {
        { VEC_IRQA, ipl_a, s->irqa_level },
        { VEC_IRQB, ipl_b, hal1_irqb(s) },
        { VEC_SSI_RX, ipl_ssi, (s->crb & CRB_RIE) && (s->crb & CRB_RE) &&
                                (s->sr & SR_RDF) && !(s->sr & SR_ROE) },
        /* An overrun picks the vector; only a full register interrupts. */
        { VEC_SSI_RX_EXC, ipl_ssi, (s->crb & CRB_RIE) && (s->crb & CRB_RE) &&
                                   (s->sr & SR_RDF) && (s->sr & SR_ROE) },
        { VEC_SSI_TX, ipl_ssi, (s->crb & CRB_TIE) && (s->crb & CRB_TE) &&
                               (s->sr & SR_TDE) && !(s->sr & SR_TUE) },
        { VEC_SSI_TX_EXC, ipl_ssi, (s->crb & CRB_TIE) && (s->crb & CRB_TE) &&
                                   (s->sr & SR_TUE) },
    };

    if (s->ipr & (IPR_EDGE_A | IPR_EDGE_B)) {
        log_once(s, LOG_UNIMP, 0x08000000, "IRQA or IRQB set edge-triggered: "
                 "treated as level\n");
    }
    for (unsigned i = 0; i < ARRAY_SIZE(src); i++) {
        if (src[i].on && src[i].ipl >= 0) {
            want |= 1u << (src[i].vec >> 1);
        }
    }
    for (unsigned i = 0; i < ARRAY_SIZE(src); i++) {
        uint32_t bit = 1u << (src[i].vec >> 1);

        if ((want & bit) && !(s->irq_on & bit)) {
            dsp56300_irq_raise_level(&s->core, src[i].vec, src[i].ipl);
        } else if (!(want & bit) && (s->irq_on & bit)) {
            dsp56300_irq_lower(&s->core, src[i].vec);
        }
    }
    s->irq_on = want;
}

static void ssi_set_crb(SGIHal1State *s, uint32_t val)
{
    bool was_on = s->ssi_on;
    bool tx_was = s->crb & CRB_TE;

    events_sync(s, dsp_now(s));
    trace_sgi_hal1_ssi_control(dsp_now(s), val & 0xffff);
    s->crb = val & 0xffff;
    s->ssi_on = s->crb & (CRB_TE | CRB_RE);
    if (!tx_was && (s->crb & CRB_TE)) {
        s->ssi_right = false;
    }
    if (s->ssi_on && !was_on) {
        s->ssi_t0 = dsp_now(s);
        s->ssi_n = 1;
    }
    irq_sync(s);
}

/* ---- HAL1 and port B ----------------------------------------------------- */

static uint32_t pb_pins(SGIHal1State *s)
{
    return s->pbd & s->pbddr;
}

static void open_voice(SGIHal1State *s)
{
    struct audsettings as = {
        .freq = s->frame_hz,
        .nchannels = 2,
        .fmt = AUDIO_FORMAT_S16,
        .big_endian = HOST_BIG_ENDIAN,
    };

    if (!s->audio_be) {
        return;
    }
    s->voice = audio_be_open_out(s->audio_be, s->voice, "Indigo audio output",
                                 s, out_callback, &as);
    if (s->voice) {
        audio_be_set_active_out(s->audio_be, s->voice, true);
    }
}

/* The rate tx_ctl selects. The video and AES sources have no known rate. */
static uint32_t tx_rate(SGIHal1State *s, uint8_t ctl)
{
    uint32_t hz = FRAME_HZ;

    switch (TX_SOURCE(ctl)) {
    case SRC_48K:
        break;
    case SRC_44K1:
        hz = 44100;
        break;
    case SRC_VIDEO:
        log_once(s, LOG_UNIMP, 0x09000000, "the video clock source has no "
                 "known rate: 48 kHz\n");
        break;
    default:
        log_once(s, LOG_UNIMP, 0x09000001, "the AES receive clock source has "
                 "no input: 48 kHz\n");
        break;
    }
    if (ctl & TX_RATIO) {
        hz = hz * 2 / 3;
    }
    return hz / (TX_DIVIDE(ctl) + 1);
}

/* Move the clocks to a new frame rate without a jump in time. */
static void set_frame_rate(SGIHal1State *s, uint32_t hz)
{
    if (hz == s->frame_hz) {
        return;
    }
    events_sync(s, dsp_now(s));
    if (s->ssi_on) {
        s->ssi_t0 = ssi_clock(s, s->ssi_n);
        s->ssi_n = 0;
    }
    if (s->tx_on) {
        s->blk_t0 = blk_clock(s);
        s->blk_n = 0;
    }
    s->frame_hz = hz;
    out_flush(s);
    open_voice(s);
}

/* The effect of a byte stored to HAL1 register @reg. */
static void hal1_store(SGIHal1State *s, unsigned reg, uint8_t val)
{
    switch (reg) {
    case HAL1_INT_STATUS:
        /* A one returns a source to idle; a zero forces only the soft one. */
        s->hal1_status |= val & HINT_ALL;
        if (!(val & HINT_SOFT)) {
            s->hal1_status &= ~HINT_SOFT;
        }
        break;
    case HAL1_TX_CTL:
        set_frame_rate(s, tx_rate(s, val));
        if ((val & TX_CTL_GO) && !s->tx_on) {
            s->tx_on = true;
            s->blk_t0 = dsp_now(s);
            s->blk_n = 1;
        } else if (!(val & TX_CTL_GO)) {
            s->tx_on = false;
        }
        break;
    default:
        break;
    }
    irq_sync(s);
}

static void pb_write(SGIHal1State *s, uint32_t val)
{
    uint32_t before = pb_pins(s);
    uint32_t after;

    s->pbd = val & 0x7fff;
    after = pb_pins(s);
    /* The byte is taken when the write strobe rises. */
    if (!(before & PB_WR_STROBE) && (after & PB_WR_STROBE)) {
        unsigned reg = (after >> 8) & PB_ADDR_MASK;

        if (reg >= ARRAY_SIZE(s->hal1)) {
            log_once(s, LOG_UNIMP, 0x02000000 | reg, "HAL1 register %u "
                     "write: only registers 0 to 15 are modelled\n", reg);
            return;
        }
        s->hal1[reg] = after & 0xff;
        trace_sgi_hal1_write(dsp_now(s), reg, after & 0xff);
        hal1_store(s, reg, after & 0xff);
    }
}

static uint32_t pb_read(SGIHal1State *s)
{
    uint32_t val = s->pbd & s->pbddr;

    /* Inputs read the selected register while the read strobe is low. */
    if (!(s->pbd & PB_RD_STROBE) && (s->pbddr & PB_RD_STROBE)) {
        unsigned reg = (s->pbd >> 8) & PB_ADDR_MASK;
        uint32_t byte = 0;

        if (reg == HAL1_REVISION_REG) {
            byte = s->revision;
        } else if (reg == HAL1_INT_STATUS) {
            byte = s->hal1_status;
        } else {
            log_once(s, LOG_UNIMP, 0x01000000 | reg,
                     "HAL1 register %u read\n", reg);
        }
        trace_sgi_hal1_read(dsp_now(s), reg, byte);
        val |= byte & ~s->pbddr & 0xff;
    }
    return val;
}

/* ---- the DSP's address map ----------------------------------------------- */

/* The counter ticks with virtual time (approximation: its rate is unknown). */
static uint32_t hpc1_counter(SGIHal1State *s)
{
    return muldiv64(dsp_now(s), COUNTER_HZ, NANOSECONDS_PER_SECOND) & MASK24;
}

static uint32_t sram_load(SGIHal1State *s, uint32_t word)
{
    return sgi_hpc1_dsp_sram_load(s->hpc1, word) & MASK24;
}

static bool rom_enabled(SGIHal1State *s)
{
    return dsp56300_get_reg(&s->core, DSP56300_REG_OMR) & OMR_DE;
}

static uint32_t rom_read(SGIHal1State *s, DSP56300Space sp, uint32_t addr)
{
    bool y = sp == DSP56300_SPACE_Y;

    /* Once per space and reading instruction: the tune loops over the table. */
    if (log_new(s, LOG_UNIMP, 0x0a000000 | y << 16 | s->core.ipc)) {
        trace_sgi_hal1_rom_read(dsp_now(s), "XY"[y], addr, s->core.ipc);
    }
    return (y ? s->yrom : s->xrom)[addr - ROM_WORDS];
}

/* mu-law then A-law expansions in the X ROM, one sine cycle in the Y ROM. */
static void roms_generate(SGIHal1State *s)
{
    for (unsigned n = 0; n < ROM_WORDS; n++) {
        s->yrom[n] = MIN(lround(8388608.0 * sin(2 * M_PI * n / ROM_WORDS)),
                         0x7fffff) & MASK24;
    }
    for (unsigned n = 0; n < ROM_WORDS / 2; n++) {
        unsigned b = ~n & 0x7f;
        unsigned x = (0x80 + n) ^ 0x55;
        unsigned seg = (x >> 4) & 7;
        unsigned t = (x & 15) << 4;
        unsigned alaw = seg == 0 ? t + 8 : (t + 0x108) << (seg - 1);

        s->xrom[n] = (((((b & 15) << 3) + 0x84) << (b >> 4)) - 0x84) << 8;
        s->xrom[ROM_WORDS / 2 + n] = alaw << 8;
    }
}

static uint32_t periph_read_reg(SGIHal1State *s, uint32_t addr)
{
    switch (addr) {
    case X_PBC:
        return s->pbc;
    case X_PCC:
        return s->pcc;
    case X_PBDDR:
        return s->pbddr;
    case X_PCDDR:
        return s->pcddr;
    case X_PBD:
        return pb_read(s);
    case X_PCD:
        return s->pcd;
    case X_CRA:
        return s->cra;
    case X_CRB:
        return s->crb;
    case X_SR:
        s->roe_read = s->sr & SR_ROE;
        return s->sr;
    case X_DATA:
        s->sr &= ~SR_RDF;
        /* A read of the status with the overrun set, then this, clears it. */
        if (s->roe_read) {
            s->sr &= ~SR_ROE;
            s->roe_read = false;
        }
        return s->rx;
    case X_BCR:
        return s->bcr;
    case X_IPR:
        return s->ipr;
    default:
        log_once(s, LOG_UNIMP, 0x02000000 | addr, "DSP read of x:$%04x\n",
                 addr);
        return 0;
    }
}

static uint32_t periph_read(SGIHal1State *s, uint32_t addr)
{
    uint32_t val;

    events_sync(s, dsp_now(s));
    val = periph_read_reg(s, addr);
    irq_sync(s);
    return val;
}

static void periph_write_reg(SGIHal1State *s, uint32_t addr, uint32_t val)
{
    switch (addr) {
    case X_PBC:
        s->pbc = val & 0xffff;
        break;
    case X_PCC:
        s->pcc = val & 0xfff;
        break;
    case X_PBDDR:
        s->pbddr = val & 0x7fff;
        break;
    case X_PCDDR:
        s->pcddr = val & 0xfff;
        break;
    case X_PBD:
        pb_write(s, val);
        break;
    case X_PCD:
        s->pcd = val & 0xfff;
        break;
    case X_CRA:
        s->cra = val & 0xffff;
        break;
    case X_CRB:
        ssi_set_crb(s, val);
        break;
    case X_SR:
        break;
    case X_DATA:
        s->tx = val & MASK24;
        s->sr &= ~(SR_TDE | SR_TUE);
        break;
    case X_BCR:
        s->bcr = val & 0xffff;
        break;
    case X_IPR:
        s->ipr = val & 0xffff;
        irq_reset(s);
        break;
    case X_SCI_FIRST ... X_SCI_LAST:
        /* The microcode sets up the SCI timer once and nothing uses it. */
        break;
    default:
        log_once(s, LOG_UNIMP, 0x03000000 | addr,
                 "DSP write of x:$%04x = 0x%06x\n", addr, val);
        break;
    }
}

static void periph_write(SGIHal1State *s, uint32_t addr, uint32_t val)
{
    events_sync(s, dsp_now(s));
    periph_write_reg(s, addr, val);
    irq_sync(s);
}

static uint32_t dsp_read(void *opaque, DSP56300Space sp, uint32_t addr)
{
    SGIHal1State *s = opaque;

    addr &= 0xffff;
    switch (sp) {
    case DSP56300_SPACE_P:
        if (addr < ARRAY_SIZE(s->pram)) {
            return s->pram[addr];
        }
        if (addr >= 0x8000) {
            return sram_load(s, (addr ^ 0x4000) & 0x7fff);
        }
        break;
    case DSP56300_SPACE_X:
        if (addr < ROM_WORDS) {
            return s->xram[addr];
        }
        if (addr < 2 * ROM_WORDS && rom_enabled(s)) {
            return rom_read(s, sp, addr);
        }
        if (addr >= X_PERIPH_FIRST) {
            return periph_read(s, addr);
        }
        if (addr >= 0x8000) {
            return sram_load(s, (addr ^ 0x4000) & 0x7fff);
        }
        break;
    case DSP56300_SPACE_Y:
        if (addr < ROM_WORDS) {
            return s->yram[addr];
        }
        if (addr < 2 * ROM_WORDS && rom_enabled(s)) {
            return rom_read(s, sp, addr);
        }
        if (addr >= Y_BUS_FIRST) {
            if (addr == Y_HPC1_COUNTER) {
                return hpc1_counter(s);
            }
            if (addr >= Y_HPC1_FIRST && addr <= Y_HPC1_LAST) {
                uint32_t val = sgi_hpc1_dsp_reg_read(s->hpc1,
                                                     addr - Y_HPC1_FIRST);

                trace_sgi_hal1_hpc1_read(dsp_now(s), addr - Y_HPC1_FIRST,
                                         val);
                return val & MASK24;
            }
            if (addr == Y_CONV_LEFT || addr == Y_CONV_RIGHT) {
                return s->conv[addr - Y_CONV_LEFT];
            }
            log_once(s, LOG_UNIMP, 0x04000000 | addr, "DSP read of the "
                     "peripheral bus at y:$%04x\n", addr);
            return 0;
        }
        if (addr >= 0x8000) {
            return sram_load(s, addr - 0x8000);
        }
        break;
    }
    log_once(s, LOG_GUEST_ERROR, 0x06000000 | sp << 16 | addr,
             "DSP read of unmapped %c:$%04x\n", "xyp"[sp], addr);
    return 0;
}

static void sram_store(SGIHal1State *s, uint32_t word, uint32_t val)
{
    trace_sgi_hal1_sram_store(dsp_now(s), word, val);
    sgi_hpc1_dsp_sram_store(s->hpc1, word, val);
}

static void dsp_write(void *opaque, DSP56300Space sp, uint32_t addr,
                      uint32_t val)
{
    SGIHal1State *s = opaque;

    addr &= 0xffff;
    val &= MASK24;
    switch (sp) {
    case DSP56300_SPACE_P:
        if (addr < ARRAY_SIZE(s->pram)) {
            s->pram[addr] = val;
            return;
        }
        if (addr >= 0x8000) {
            sram_store(s, (addr ^ 0x4000) & 0x7fff, val);
            return;
        }
        break;
    case DSP56300_SPACE_X:
        if (addr < ROM_WORDS) {
            s->xram[addr] = val;
            return;
        }
        if (addr >= X_PERIPH_FIRST) {
            periph_write(s, addr, val);
            return;
        }
        if (addr >= 0x8000) {
            sram_store(s, (addr ^ 0x4000) & 0x7fff, val);
            return;
        }
        break;
    case DSP56300_SPACE_Y:
        if (addr < ROM_WORDS) {
            s->yram[addr] = val;
            return;
        }
        if (addr >= Y_BUS_FIRST) {
            if (addr >= Y_HPC1_FIRST && addr <= Y_HPC1_LAST &&
                addr != Y_HPC1_COUNTER) {
                trace_sgi_hal1_hpc1_write(dsp_now(s), addr - Y_HPC1_FIRST,
                                          val);
                sgi_hpc1_dsp_reg_write(s->hpc1, addr - Y_HPC1_FIRST, val);
                return;
            }
            if (addr == Y_CONV_LEFT || addr == Y_CONV_RIGHT) {
                s->conv[addr - Y_CONV_LEFT] = val;
                trace_sgi_hal1_converter(dsp_now(s), addr - Y_CONV_LEFT,
                                         val);
                return;
            }
            log_once(s, LOG_UNIMP, 0x05000000 | addr, "DSP write of the "
                     "peripheral bus at y:$%04x = 0x%06x\n", addr, val);
            return;
        }
        if (addr >= 0x8000) {
            sram_store(s, addr - 0x8000, val);
            return;
        }
        break;
    }
    log_once(s, LOG_GUEST_ERROR, 0x07000000 | sp << 16 | addr,
             "DSP write of unmapped %c:$%04x = 0x%06x\n", "xyp"[sp], addr,
             val);
}

/* ---- running the core ---------------------------------------------------- */

/* Run the core up to DSP time @until, skipping its waits for a word clock. */
static void dsp_service(SGIHal1State *s, int64_t until)
{
    s->parked = false;
    until = MIN(until, dsp_now(s) + MAX_SERVICE_NS);
    while (s->running && dsp_now(s) < until) {
        int64_t start = dsp_now(s);
        /* Stop at each event: a run that starts the SSI is one word at most. */
        int64_t stop = MIN(MIN(until, next_event(s)),
                           start + NANOSECONDS_PER_SECOND / (2 * s->frame_hz));
        uint64_t budget = MAX(1, muldiv64(MAX(stop - start, 0), DSP_HZ,
                                          NANOSECONDS_PER_SECOND));
        uint64_t used = dsp56300_run(&s->core, budget);

        events_sync(s, dsp_now(s));
        if (s->core.idle) {
            int64_t now = dsp_now(s);
            int64_t next = next_event(s);

            if (next == INT64_MAX) {
                s->parked = true;
                break;
            }
            if (MIN(next, until) > now) {
                s->skipped_ns += MIN(next, until) - now;
            }
            events_sync(s, dsp_now(s));
        } else if (!used) {
            break;
        }
    }
}

static void dsp_timer(void *opaque)
{
    SGIHal1State *s = opaque;

    dsp_service(s, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + SLICE_NS);
    dsp_arm(s);
}

static void dsp_arm(SGIHal1State *s)
{
    if (!s->running || s->parked) {
        timer_del(s->timer);
        return;
    }
    timer_mod(s->timer, MAX(dsp_now(s) - SLICE_NS / 2,
                            qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 1));
}

static void ssi_reset(SGIHal1State *s)
{
    s->pbc = s->pcc = s->pbddr = s->pcddr = s->pbd = s->pcd = 0;
    s->bcr = 0xffff;
    s->ipr = 0;
    s->cra = s->crb = 0;
    s->sr = SR_TDE;
    s->roe_read = false;
    s->tx = s->rx = 0;
    s->ssi_on = false;
    s->ssi_right = false;
    s->ssi_n = 0;
}

static void dsp_hold(SGIHal1State *s)
{
    s->running = false;
    timer_del(s->timer);
    ssi_reset(s);
    s->hal1_status = HINT_ALL;
    s->hal1[HAL1_INT_ENABLE] = HINT_ALL;
    s->tx_on = false;
    s->irq_on = 0;
    if (s->frame_hz != FRAME_HZ) {
        s->frame_hz = FRAME_HZ;
        open_voice(s);
    }
}

static void dsp_release(SGIHal1State *s)
{
    ssi_reset(s);
    dsp56300_reset(&s->core, BOOT_PC);
    /* A reset undoes the previous program's OMR: DE clear, mode 2. */
    dsp56300_set_reg(&s->core, DSP56300_REG_OMR, OMR_MODE2);
    s->irq_on = 0;
    s->t_start = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    s->skipped_ns = 0;
    s->running = true;
    irq_sync(s);
    trace_sgi_hal1_release(s->t_start);
    /* The PROM waits 50 us on this store, so the program gets that first. */
    dsp_service(s, s->t_start + PROBE_WINDOW_NS);
    dsp_arm(s);
}

/* The HPC1 changed something the DSP can poll: give a parked DSP a turn. */
static void wake_line(SGIHal1State *s)
{
    if (s->running && s->parked) {
        int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

        /* The parked time was idle: skip it rather than owe it as work. */
        if (now > dsp_now(s)) {
            s->skipped_ns += now - dsp_now(s);
        }
        s->parked = false;
        dsp_arm(s);
    }
}

static void gpio_in(void *opaque, int n, int level)
{
    SGIHal1State *s = opaque;
    bool was = s->held;

    if (n == SGI_HAL1_GPIO_WAKE) {
        wake_line(s);
        return;
    }
    if (n == SGI_HAL1_GPIO_IRQA) {
        s->irqa_level = level;
        if (s->running) {
            irq_sync(s);
            wake_line(s);
        }
        return;
    }

    s->held = level;
    if (!s->dsp_core || s->in_reset || !level == !was) {
        return;
    }
    if (level) {
        dsp_hold(s);
    } else {
        dsp_release(s);
    }
}

/* ---- the device ---------------------------------------------------------- */

void sgi_hal1_set_hpc1(SGIHal1State *s, DeviceState *hpc1)
{
    s->hpc1 = hpc1;
}

static void hal1_reset_enter(Object *obj, ResetType type)
{
    SGI_HAL1(obj)->in_reset = true;
}

static void hal1_reset_exit(Object *obj, ResetType type)
{
    SGI_HAL1(obj)->in_reset = false;
}

static void hal1_reset_hold(Object *obj, ResetType type)
{
    SGIHal1State *s = SGI_HAL1(obj);

    dsp_hold(s);
    memset(s->pram, 0, sizeof(s->pram));
    memset(s->xram, 0, sizeof(s->xram));
    memset(s->yram, 0, sizeof(s->yram));
    memset(s->hal1, 0, sizeof(s->hal1));
    s->hal1_status = HINT_ALL;
    s->hal1[HAL1_INT_ENABLE] = HINT_ALL;
    s->conv[0] = s->conv[1] = 0;
    s->out_head = s->out_count = 0;
}

static bool load_rom(SGIHal1State *s, Error **errp)
{
    g_autofree char *data = NULL;
    gsize len;

    if (!g_file_get_contents(s->rom_file, &data, &len, NULL) ||
        len != 2 * ROM_WORDS * 4) {
        error_setg(errp, "sgi-hal1: data-rom-file must be %d bytes: "
                   "the X ROM then the Y ROM, 256 little-endian 32-bit words "
                   "each", 2 * ROM_WORDS * 4);
        return false;
    }
    for (unsigned i = 0; i < ROM_WORDS; i++) {
        s->xrom[i] = ldl_le_p(data + 4 * i) & MASK24;
        s->yrom[i] = ldl_le_p(data + 4 * (ROM_WORDS + i)) & MASK24;
    }
    s->rom_loaded = true;
    return true;
}

static void hal1_realize(DeviceState *dev, Error **errp)
{
    SGIHal1State *s = SGI_HAL1(dev);
    static const DSP56300Ops ops = { .read = dsp_read, .write = dsp_write };
    Error *audio_err = NULL;

    if (s->revision != SGI_HAL1_REVISION_HAL1 &&
        s->revision != SGI_HAL1_REVISION_AUD1) {
        error_setg(errp, "sgi-hal1: audio-revision must be %u (HAL1) or %u "
                   "(AUD1)", SGI_HAL1_REVISION_HAL1, SGI_HAL1_REVISION_AUD1);
        return;
    }
    s->frame_hz = FRAME_HZ;
    qdev_init_gpio_in(dev, gpio_in, 3);
    dsp56300_init(&s->core, &ops, s);
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, dsp_timer, s);
    object_property_add_uint64_ptr(OBJECT(dev), "frames-out", &s->frames_out,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(OBJECT(dev), "underruns", &s->underruns,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(OBJECT(dev), "frames-dropped",
                                   &s->frames_dropped, OBJ_PROP_FLAG_READ);
    object_property_add_uint8_ptr(OBJECT(dev), "hal1-int-status",
                                  &s->hal1_status, OBJ_PROP_FLAG_READ);
    s->logged = g_hash_table_new(g_direct_hash, g_direct_equal);
    for (unsigned i = 0; i < ARRAY_SIZE(s->hal1); i++) {
        g_autofree char *name = g_strdup_printf("hal1-reg%u", i);

        object_property_add_uint8_ptr(OBJECT(dev), name, &s->hal1[i],
                                      OBJ_PROP_FLAG_READ);
    }
    if (!s->dsp_core) {
        return;
    }
    if (!s->hpc1) {
        error_setg(errp, "sgi-hal1: dsp-core needs the HPC1");
        return;
    }
    if (s->rom_file) {
        if (!load_rom(s, errp)) {
            return;
        }
    } else {
        roms_generate(s);
    }
    sgi_hpc1_dsp_attach(s->hpc1);
    if (!audio_be_check(&s->audio_be, &audio_err)) {
        warn_report_err(audio_err);
        s->audio_be = NULL;
    } else {
        open_voice(s);
    }
}

static void hal1_unrealize(DeviceState *dev)
{
    SGIHal1State *s = SGI_HAL1(dev);

    if (s->voice) {
        audio_be_close_out(s->audio_be, s->voice);
        s->voice = NULL;
    }
    timer_free(s->timer);
    s->timer = NULL;
    g_hash_table_destroy(s->logged);
    s->logged = NULL;
}

static int hal1_post_load(void *opaque, int version_id)
{
    SGIHal1State *s = opaque;

    s->out_head = s->out_count = 0;
    if (s->frame_hz != FRAME_HZ) {
        open_voice(s);
    }
    if (s->running) {
        dsp_arm(s);
    }
    return 0;
}

static const VMStateDescription vmstate_hal1 = {
    .name = "sgi-hal1",
    .version_id = 2,
    .minimum_version_id = 1,
    .post_load = hal1_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_DSP56300(core, SGIHal1State),
        VMSTATE_UINT32_ARRAY(pram, SGIHal1State, 512),
        VMSTATE_UINT32_ARRAY(xram, SGIHal1State, ROM_WORDS),
        VMSTATE_UINT32_ARRAY(yram, SGIHal1State, ROM_WORDS),
        VMSTATE_UINT32(pbc, SGIHal1State),
        VMSTATE_UINT32(pcc, SGIHal1State),
        VMSTATE_UINT32(pbddr, SGIHal1State),
        VMSTATE_UINT32(pcddr, SGIHal1State),
        VMSTATE_UINT32(pbd, SGIHal1State),
        VMSTATE_UINT32(pcd, SGIHal1State),
        VMSTATE_UINT32(bcr, SGIHal1State),
        VMSTATE_UINT32(ipr, SGIHal1State),
        VMSTATE_UINT32(cra, SGIHal1State),
        VMSTATE_UINT32(crb, SGIHal1State),
        VMSTATE_UINT32(sr, SGIHal1State),
        VMSTATE_UINT32(tx, SGIHal1State),
        VMSTATE_UINT32(rx, SGIHal1State),
        VMSTATE_UINT8_ARRAY(hal1, SGIHal1State, 16),
        VMSTATE_UINT8(hal1_status, SGIHal1State),
        VMSTATE_BOOL(irqa_level, SGIHal1State),
        VMSTATE_UINT32(irq_on, SGIHal1State),
        VMSTATE_BOOL(tx_on, SGIHal1State),
        VMSTATE_UINT32(frame_hz, SGIHal1State),
        VMSTATE_INT64(blk_t0, SGIHal1State),
        VMSTATE_UINT64(blk_n, SGIHal1State),
        VMSTATE_UINT32_ARRAY(conv, SGIHal1State, 2),
        VMSTATE_BOOL(held, SGIHal1State),
        VMSTATE_BOOL(running, SGIHal1State),
        VMSTATE_BOOL(parked, SGIHal1State),
        VMSTATE_INT64(t_start, SGIHal1State),
        VMSTATE_INT64(skipped_ns, SGIHal1State),
        VMSTATE_BOOL(ssi_on, SGIHal1State),
        VMSTATE_INT64(ssi_t0, SGIHal1State),
        VMSTATE_UINT64(ssi_n, SGIHal1State),
        VMSTATE_BOOL(ssi_right, SGIHal1State),
        VMSTATE_INT32(ssi_left, SGIHal1State),
        VMSTATE_UINT64(frames_out, SGIHal1State),
        VMSTATE_UINT64(underruns, SGIHal1State),
        VMSTATE_UINT64(frames_dropped, SGIHal1State),
        VMSTATE_BOOL_V(roe_read, SGIHal1State, 2),
        VMSTATE_END_OF_LIST()
    },
};

static const Property hal1_properties[] = {
    DEFINE_PROP_BOOL("dsp-core", SGIHal1State, dsp_core, false),
    DEFINE_PROP_UINT8("audio-revision", SGIHal1State, revision,
                      SGI_HAL1_REVISION_AUD1),
    DEFINE_PROP_STRING("data-rom-file", SGIHal1State, rom_file),
    DEFINE_AUDIO_PROPERTIES(SGIHal1State, audio_be),
};

static void hal1_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->realize = hal1_realize;
    dc->unrealize = hal1_unrealize;
    dc->vmsd = &vmstate_hal1;
    dc->desc = "SGI Indigo DSP56001 audio block";
    dc->user_creatable = false;
    set_bit(DEVICE_CATEGORY_SOUND, dc->categories);
    device_class_set_props(dc, hal1_properties);
    rc->phases.enter = hal1_reset_enter;
    rc->phases.hold = hal1_reset_hold;
    rc->phases.exit = hal1_reset_exit;
}

static const TypeInfo hal1_types[] = {
    {
        .name = TYPE_SGI_HAL1,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(SGIHal1State),
        .class_init = hal1_class_init,
    },
};

DEFINE_TYPES(hal1_types)
