/*
 * SPDX-License-Identifier: BSD-3-Clause
 * SGI Arsenic, the Visual Workstation display back end.
 *
 * Rated in docs/system/i386/sgi/arsenic.rst. The registers the PROM and the
 * Windows drivers poll or test are modelled and every other register in the
 * 0x81000-byte block is plain storage. The frame buffer is scanned out to a
 * console by rust/hw/i386/sgi-arsenic, which reads the registers as stored.
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "migration/vmstate.h"
#include "qemu/rcu.h"
#include "qemu/error-report.h"
#include "qemu/thread.h"
#include "system/runstate.h"
#include "system/memory.h"
#include "ui/console.h"
#include "ui/surface.h"
#include "hw/display/sgi/gpu-lend.h"
#include "hw/display/sgi/scanout.h"
#include "trace.h"
#include "hw/core/registerfields.h"
#include "sgi-arsenic.h"
#include "sgi-arsenic-regs.h"

/*
 * Register definitions: sgi-arsenic-regs.h, generated and copied unedited from
 * the cobalt repository. Not in the generated file: the block size this model
 * allocates.
 */
#define BLOCK_SIZE 0x81000
/* Bit n of the retrace word latches at scan-line interrupt n's line. */
#define ARS_RETRACE_LINE_BITS 0xf
#define ARS_VT_INTR_PARKED 0xffffff
#define ARS_MODE_SETTLE_MS 10
/* The event kind of a flat-panel bus byte nothing describes. */
#define ARS_PANEL_EV_UNIMP 5
/* The panel id of the 1600SW, the only one with a sensor port. */
#define ARS_PANEL_ID_1600SW 5

struct SGIArsenicState {
    SysBusDevice parent_obj;

    MemoryRegion regs_mr;
    MemoryRegion retrace_mr;
    MemoryRegion *dma_mr;
    AddressSpace dma_as;
    /* The console and the display-shm head: what the registers describe. */
    SGIScanout scanout;
    /* The CPU's compose (rust/hw/i386/sgi-arsenic), the reference in every mode. */
    void *sc;
    uint32_t *frame;
    uint32_t frame_w, frame_h;
    uint32_t shown;
    bool bad_fetch;
    /* A GPU that composes the plane, and the frame it is read back into. */
    SgiGpuLend *lend;
    const SGIArsenicGpu *gpu_ops;
    void *gpu_opaque;
    /* Called before a CPU compose: pixels the engine has queued land first. */
    void (*settle)(void *opaque);
    void *settle_opaque;
    /* Set with the GPU and kept when it goes: the CPU never draws the plane. */
    bool gpu_mode;
    uint32_t *gpu_frame;
    /* Guest RAM reads of a CPU compose in gpu mode: stays 0. */
    uint64_t cpu_reads;
    /* The qtest's CPU reference frame, made afresh, and its uncounted reads. */
    uint32_t *ref_frame;
    bool reference;
    /* The GPU failed: said once. */
    bool gpu_failed;
    qemu_irq irq;
    QEMUTimer *frame_timer;
    /* Takes the plane the registers describe, a moment after the last write. */
    QEMUTimer *mode_timer;
    uint32_t reg[BLOCK_SIZE / 4];
    /* The flat panel's status device, present when panel_id is not 0. */
    SGIArsenicPanel panel;
    uint8_t panel_id;
    bool panel_sensor;
    uint32_t retrace;
    uint32_t frozen_line;
    int64_t epoch_ns;
    uint64_t mark_frame;
};

static SGIArsenicTiming arsenic_timing(SGIArsenicState *s)
{
    SGIArsenicTiming t;

    sgi_arsenic_timing(s->reg, &t);
    return t;
}

static uint32_t arsenic_line(SGIArsenicState *s)
{
    SGIArsenicTiming t = arsenic_timing(s);
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    return (now - s->epoch_ns) / t.line_ns % t.lines;
}

/* The line of scan-line interrupt n; one at or past the total is parked. */
static uint32_t arsenic_intr_y(SGIArsenicState *s, unsigned n)
{
    uint32_t r = s->reg[(n < 2 ? A_ARS_VT_INTR01 : A_ARS_VT_INTR23) / 4];

    return n & 1 ? FIELD_EX32(r, ARS_VT_INTR01, INTR1_Y) :
                   FIELD_EX32(r, ARS_VT_INTR01, INTR0_Y);
}

/* The retrace bits that latch at a line: interrupt 1 parked ends the frame. */
static uint32_t arsenic_line_bits(SGIArsenicState *s, uint32_t line,
                                  uint32_t lines)
{
    uint32_t bits = 0;

    for (unsigned n = 0; n < 4; n++) {
        if (arsenic_intr_y(s, n) == line) {
            bits |= BIT(n);
        }
    }
    if (line == 0 && arsenic_intr_y(s, 1) >= lines) {
        bits |= R_ARS_RETRACE_STATUS_FRAME_END_MASK;
    }
    return bits;
}

/* Arm the timer for the next line that latches a retrace bit. */
static void arsenic_frame_arm(SGIArsenicState *s)
{
    SGIArsenicTiming t = arsenic_timing(s);
    int64_t pos = (qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - s->epoch_ns) /
                  (int64_t)t.line_ns;
    int64_t next = pos + 1;

    while (!arsenic_line_bits(s, next % t.lines, t.lines)) {
        next++;
    }
    timer_mod(s->frame_timer, s->epoch_ns + next * (int64_t)t.line_ns);
}

/* A new dot clock or frame size starts the frame over. */
static void arsenic_frame_restart(SGIArsenicState *s)
{
    s->epoch_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    s->mark_frame = UINT64_MAX;
    arsenic_frame_arm(s);
}

static void arsenic_retrace_update(SGIArsenicState *s)
{
    qemu_set_irq(s->irq, !!(s->retrace & ARS_RETRACE_LINE_BITS));
}

/* A retrace bit latches at its line until software clears it. */
static void arsenic_frame_end(void *opaque)
{
    SGIArsenicState *s = opaque;
    SGIArsenicTiming t = arsenic_timing(s);
    int64_t pos = (qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - s->epoch_ns) /
                  (int64_t)t.line_ns;
    uint32_t bits = 0;

    /* A late timer latches the line it was armed for, the last one passed. */
    for (int64_t k = pos; !bits && k > pos - t.lines; k--) {
        bits = arsenic_line_bits(s, k % t.lines, t.lines);
    }
    /* The driver connects line 24 latched: each new bit is a new edge. */
    if (bits & ~s->retrace) {
        qemu_irq_lower(s->irq);
    }
    s->retrace |= bits;
    arsenic_retrace_update(s);
    /*
     * Guest RAM stores leave no mark of their own, and a sample takes the
     * marks: raise them once per frame period for a plain request and let
     * the sample compose and report only the rows that differ.
     */
    if (dshm_head_active(s->scanout.dshm) && t.lines) {
        uint64_t frame = pos > 0 ? (uint64_t)pos / t.lines : 0;

        if (frame != s->mark_frame) {
            s->mark_frame = frame;
            dshm_head_marked(s->scanout.dshm);
        }
    }
    arsenic_frame_arm(s);
}

/* What the plane registers describe, for a trace of the guest's mode sets. */
static void arsenic_trace_plane(SGIArsenicState *s)
{
    SGIArsenicMode m;
    uint32_t code;

    if (!trace_event_get_state_backends(TRACE_SGI_ARSENIC_PLANE)) {
        return;
    }
    code = sgi_arsenic_scanout_mode(s->reg, &m);
    trace_sgi_arsenic_plane(s->reg[A_ARS_FRM_SIZE_TILE / 4],
                            s->reg[A_ARS_FRM_SIZE_PIXEL / 4],
                            s->reg[A_ARS_FRM_CONTROL / 4],
                            m.mode_word, code, m.width, m.height, m.bits,
                            m.linear, m.address);
}

static void arsenic_unimp(hwaddr addr, unsigned size, bool write)
{
    qemu_log_mask(LOG_UNIMP, "sgi-arsenic: %s of %u bytes at 0x%" HWADDR_PRIx
                  " is not modelled\n", write ? "write" : "read", size, addr);
}

static uint64_t arsenic_read(void *opaque, hwaddr addr, unsigned size)
{
    SGIArsenicState *s = opaque;
    uint32_t val;

    /* 32-bit loads, and the byte loads that read a freeze or live bit. */
    if (!(size == 4 && !(addr & 3)) &&
        !(size == 1 && (addr == A_ARS_VT_XY + 3 ||
                        addr == A_ARS_OVR_INHWCTRL ||
                        addr == A_ARS_FRM_INHWCTRL ||
                        addr == A_ARS_DID_INHWCTRL + 2))) {
        arsenic_unimp(addr, size, false);
        return 0;
    }
    val = s->reg[addr / 4];
    switch (addr & ~3) {
    case A_ARS_CTRLSTAT:
        val = (val & ~R_ARS_CTRLSTAT_CHIPID_MASK) | ARS_CHIPID_REAL_320 |
              R_ARS_CTRLSTAT_BIT25_MASK;
        break;
    case A_ARS_ID:
        val = ARS_ID_VALUE;
        break;
    case A_ARS_BIST:
        val = (val & ~R_ARS_BIST_FAIL_MASK) | R_ARS_BIST_DONE_MASK;
        break;
    case A_ARS_I2C:
        /* No device: both lines read low. */
        val = 0;
        break;
    case A_ARS_I2CFP:
        val = sgi_arsenic_panel_read(&s->panel);
        break;
    case A_ARS_VT_XY:
        val = (val & R_ARS_VT_XY_VT_FREEZE_MASK) |
              ((val & R_ARS_VT_XY_VT_FREEZE_MASK ? s->frozen_line :
                arsenic_line(s)) << R_ARS_VT_XY_Y_SHIFT);
        break;
    case A_ARS_CM_FIFO:
        val = ARS_COLOR_MAP_FIFO_FREE;
        break;
    }
    return extract32(val, (addr & 3) * 8, size * 8);
}

/* A live copy of a control bit takes the shadow's value at once. */
static void arsenic_follow(SGIArsenicState *s, hwaddr live, unsigned live_bit,
                           hwaddr shadow, unsigned shadow_bit)
{
    s->reg[live / 4] = deposit32(s->reg[live / 4], live_bit, 1,
                                 extract32(s->reg[shadow / 4], shadow_bit, 1));
}

/* The glyph's corner once shown; the driver writes either register first. */
static void arsenic_report_cursor(SGIArsenicState *s)
{
    uint32_t pos = s->reg[A_ARS_CRS_POS / 4];

    if (FIELD_EX32(s->reg[A_ARS_CRS_CTL / 4], ARS_CRS_CTL, SHOW)) {
        sgi_scanout_cursor_report(&s->scanout,
            sextract32(FIELD_EX32(pos, ARS_CRS_POS, X), 0, 12),
            sextract32(FIELD_EX32(pos, ARS_CRS_POS, Y), 0, 12));
    } else {
        sgi_scanout_cursor_hide(&s->scanout);
    }
}

static void arsenic_write(void *opaque, hwaddr addr, uint64_t val,
                          unsigned size)
{
    SGIArsenicState *s = opaque;

    if (size != 4 || (addr & 3)) {
        arsenic_unimp(addr, size, true);
        return;
    }
    switch (addr) {
    case A_ARS_VT_XY:
        if ((val & R_ARS_VT_XY_VT_FREEZE_MASK) &&
            !(s->reg[addr / 4] & R_ARS_VT_XY_VT_FREEZE_MASK)) {
            s->frozen_line = arsenic_line(s);
        }
        val &= R_ARS_VT_XY_VT_FREEZE_MASK;
        break;
    case A_ARS_ID:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-arsenic: write to the identification word\n");
        return;
    }
    s->reg[addr / 4] = val;
    switch (addr) {
    case A_ARS_OVR_CONTROL:
        arsenic_follow(s, A_ARS_OVR_INHWCTRL,
                       R_ARS_OVR_INHWCTRL_OVR_DMA_ENABLE_SHIFT,
                       A_ARS_OVR_CONTROL,
                       R_ARS_OVR_CONTROL_OVR_DMA_ENABLE_SHIFT);
        break;
    case A_ARS_FRM_CONTROL:
        arsenic_follow(s, A_ARS_FRM_INHWCTRL,
                       R_ARS_FRM_INHWCTRL_FRM_DMA_ENABLE_SHIFT,
                       A_ARS_FRM_CONTROL,
                       R_ARS_FRM_CONTROL_FRM_DMA_ENABLE_SHIFT);
        arsenic_trace_plane(s);
        break;
    case A_ARS_DID_CONTROL:
        arsenic_follow(s, A_ARS_DID_INHWCTRL,
                       R_ARS_DID_INHWCTRL_DID_DMA_ENABLE_SHIFT,
                       A_ARS_DID_CONTROL,
                       R_ARS_DID_CONTROL_DID_DMA_ENABLE_SHIFT);
        break;
    case A_ARS_DOTCLOCK:
    case A_ARS_VT_XYMAX:
        arsenic_frame_restart(s);
        break;
    case A_ARS_VT_INTR01:
    case A_ARS_VT_INTR23:
        arsenic_frame_arm(s);
        break;
    case A_ARS_FRM_SIZE_TILE:
    case A_ARS_FRM_SIZE_PIXEL:
        arsenic_trace_plane(s);
        break;
    case A_ARS_CRS_POS:
    case A_ARS_CRS_CTL:
        arsenic_report_cursor(s);
        break;
    }
    if (addr == A_ARS_I2CFP) {
        uint32_t ev;

        sgi_arsenic_panel_write(&s->panel, val);
        ev = sgi_arsenic_panel_take_event(&s->panel);
        if (ev) {
            trace_sgi_arsenic_panel(ev >> 8, ev & 0xff);
            if ((ev >> 8) == ARS_PANEL_EV_UNIMP) {
                qemu_log_mask(LOG_UNIMP,
                              "sgi-arsenic: flat-panel bus byte 0x%02x "
                              "refused: no record describes it\n", ev & 0xff);
            }
        }
    }
    switch (addr) {
    case A_ARS_FRM_SIZE_TILE:
    case A_ARS_FRM_SIZE_PIXEL:
    case A_ARS_FRM_CONTROL:
    case A_ARS_VT_XYMAX:
    case A_ARS_VT_HPIXEN:
    case A_ARS_VT_VPIXEN:
        /* A mode set is a burst of writes: a viewer sees the plane they leave. */
        timer_mod(s->mode_timer,
                  qemu_clock_get_ms(QEMU_CLOCK_REALTIME) + ARS_MODE_SETTLE_MS);
        break;
    }
}

static const MemoryRegionOps arsenic_ops = {
    .read = arsenic_read,
    .write = arsenic_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 4, .unaligned = true },
};

/* Reading it clears nothing. A 0 written to a bit clears it, a 1 leaves it. */
static uint64_t retrace_read(void *opaque, hwaddr addr, unsigned size)
{
    SGIArsenicState *s = opaque;

    return s->retrace;
}

static void retrace_write(void *opaque, hwaddr addr, uint64_t val,
                          unsigned size)
{
    SGIArsenicState *s = opaque;

    s->retrace &= val;
    arsenic_retrace_update(s);
}

static const MemoryRegionOps retrace_ops = {
    .read = retrace_read,
    .write = retrace_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static bool arsenic_read_ram(void *opaque, uint64_t addr, uint8_t *buf,
                             size_t len)
{
    SGIArsenicState *s = opaque;
    hwaddr l = len, off;
    MemoryRegion *mr;
    bool ok;

    /* Every CPU compose reads here, so one in gpu mode shows in the count. */
    s->cpu_reads += s->gpu_mode && !s->reference;
    /* Only RAM is scanned: an address nothing claims shows as black. */
    RCU_READ_LOCK_GUARD();
    mr = address_space_translate(&s->dma_as, addr, &off, &l, false,
                                 MEMTXATTRS_UNSPECIFIED);
    ok = memory_region_is_ram(mr) && l == len;
    if (!ok && !s->bad_fetch) {
        s->bad_fetch = true;
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-arsenic: scan-out of 0x%"
                      HWADDR_PRIx " is not RAM\n", (hwaddr)addr);
    }
    return ok && address_space_read(&s->dma_as, addr, MEMTXATTRS_UNSPECIFIED,
                                    buf, len) == MEMTX_OK;
}

static void arsenic_blank(SGIArsenicState *s, const char *why)
{
    qemu_console_set_surface(s->scanout.con,
                             qemu_create_placeholder_surface(640, 480, why));
}

/*
 * What the plane registers say now, and a scan-out mode that shows it. False
 * where no plane is drawn: a placeholder stands in.
 */
static bool arsenic_sync_mode(SGIArsenicState *s)
{
    SGIArsenicMode mode;
    uint32_t code = sgi_arsenic_scanout_mode(s->reg, &mode);
    uint32_t state = code | mode.flags << 8;

    if (state != s->shown) {
        if (mode.flags & SGI_ARSENIC_FLAG_OVERLAY) {
            qemu_log_mask(LOG_UNIMP, "sgi-arsenic: the overlay plane is not "
                          "scanned out\n");
        }
        if (mode.flags & SGI_ARSENIC_FLAG_DID) {
            qemu_log_mask(LOG_UNIMP, "sgi-arsenic: the window ID plane is not "
                          "scanned out\n");
        }
        if (code == SGI_ARSENIC_MODE_BAD_DEPTH ||
            code == SGI_ARSENIC_MODE_BAD_WORD) {
            qemu_log_mask(LOG_UNIMP, "sgi-arsenic: %u by %u plane with a "
                          "pixel format that is not scanned out (%u)\n",
                          mode.width, mode.height, code);
        } else if (code == SGI_ARSENIC_MODE_BAD_SIZE &&
                   mode.width && mode.height) {
            qemu_log_mask(LOG_UNIMP, "sgi-arsenic: %u by %u plane is too "
                          "large to scan out\n", mode.width, mode.height);
        }
    }
    if (code != SGI_ARSENIC_MODE_OK) {
        if (state != s->shown) {
            /* A mode set writes the totals as 0 first: a size, not a format. */
            sgi_scanout_set_mode(&s->scanout, &(SGIScanoutMode) { });
            g_free(s->frame);
            g_free(s->gpu_frame);
            s->frame = s->gpu_frame = NULL;
            s->frame_w = s->frame_h = 0;
            arsenic_blank(s, code == SGI_ARSENIC_MODE_OFF ? "Display off" :
                          code == SGI_ARSENIC_MODE_BAD_SIZE ? "Mode not set" :
                          "Pixel format not modelled");
        }
        s->shown = state;
        return false;
    }
    if ((s->shown & 0xff) != SGI_ARSENIC_MODE_OK || !s->frame ||
        s->frame_w != mode.width || s->frame_h != mode.height) {
        g_free(s->frame);
        g_free(s->gpu_frame);
        s->frame = g_new0(uint32_t, (size_t)mode.width * mode.height);
        s->gpu_frame = NULL;
        s->frame_w = mode.width;
        s->frame_h = mode.height;
        sgi_arsenic_scanout_invalidate(s->sc);
        /* No retrace of its own: the dot clock and the frame period are ours. */
        sgi_scanout_set_mode(&s->scanout, &(SGIScanoutMode) {
            .width = mode.width, .height = mode.height,
        });
    }
    s->shown = state;
    return true;
}

/* The CPU's compose of the plane, and the lines of it that changed. */
static void arsenic_cpu_compose(SGIArsenicState *s)
{
    SGIArsenicRows rows;

    if (s->settle) {
        s->settle(s->settle_opaque);
    }
    if (sgi_arsenic_scanout_compose(s->sc, s->reg, arsenic_read_ram, s,
                                    s->frame, s->frame_w * s->frame_h,
                                    &rows) > 0) {
        sgi_scanout_invalidate(&s->scanout, rows.first,
                               rows.last - rows.first + 1);
    }
}

typedef struct ArsReadback {
    QemuEvent ran;
    bool ok;
} ArsReadback;

/* The glue's thread: the frame is read. */
static void arsenic_readback_done(void *opaque, bool ok)
{
    ArsReadback *r = opaque;

    r->ok = ok;
    qemu_event_set(&r->ran);
}

static void arsenic_gpu_failed(SGIArsenicState *s)
{
    if (!s->gpu_failed) {
        s->gpu_failed = true;
        error_report("sgi-arsenic: the GPU did not compose the plane; "
                     "stopping the machine (restart with x-gpu=off)");
    }
    qemu_system_vmstop_request_prepare();
    qemu_system_vmstop_request(RUN_STATE_INTERNAL_ERROR);
}

/*
 * The plane composed on the GPU and read back, for the console, a screendump
 * and shared-memory viewers. A compose the GPU cannot do stops the machine.
 */
static void arsenic_gpu_compose(SGIArsenicState *s)
{
    uint32_t plane[SGI_ARSENIC_PLANE_WORDS];
    size_t words = (size_t)s->frame_w * s->frame_h;
    ArsReadback r = { };
    bool queued;

    if (!s->gpu_ops) {
        /* The GPU is gone and the machine with it: the picture stands. */
        return;
    }
    if (!s->gpu_frame) {
        s->gpu_frame = g_new0(uint32_t, words);
    }
    queued = sgi_arsenic_plane(s->reg, plane);
    qemu_event_init(&r.ran, false);
    queued = queued && s->gpu_ops->readback(s->gpu_opaque, plane,
                                            s->gpu_frame, words,
                                            arsenic_readback_done, &r);
    if (queued) {
        qemu_event_wait(&r.ran);
    }
    qemu_event_destroy(&r.ran);
    if (!queued || !r.ok) {
        arsenic_gpu_failed(s);
        return;
    }
    for (uint32_t y = 0; y < s->frame_h; y++) {
        uint32_t *row = &s->frame[(size_t)y * s->frame_w];
        const uint32_t *got = &s->gpu_frame[(size_t)y * s->frame_w];

        if (memcmp(row, got, s->frame_w * 4)) {
            memcpy(row, got, s->frame_w * 4);
            sgi_scanout_invalidate(&s->scanout, y, 1);
        }
    }
}

/* Whatever composes the plane for a viewer that needs host memory. */
static void arsenic_compose(SGIArsenicState *s)
{
    if (s->gpu_mode) {
        arsenic_gpu_compose(s);
    } else {
        arsenic_cpu_compose(s);
    }
}

static void arsenic_mode_tick(void *opaque)
{
    arsenic_sync_mode(opaque);
}

static void arsenic_pre_update(void *opaque)
{
    SGIArsenicState *s = opaque;

    qemu_flush_coalesced_mmio_buffer();
    if (arsenic_sync_mode(s)) {
        arsenic_compose(s);
    }
}

static void arsenic_resolve_row(void *opaque, unsigned y, uint32_t *dst)
{
    SGIArsenicState *s = opaque;

    if (s->frame && y < s->frame_h) {
        memcpy(dst, &s->frame[(size_t)y * s->frame_w], s->frame_w * 4);
    } else {
        memset(dst, 0, s->scanout.mode.width * 4);
    }
}

static const SGIHeadOps arsenic_head_ops = {
    .resolve_row = arsenic_resolve_row,
    .pre_update = arsenic_pre_update,
};

/*
 * A viewer that imports GPU images is lent the GPU's compose. Nothing tells
 * the model when the guest stores to the frame buffer, so every sample is a
 * new picture.
 */
static bool arsenic_lend_usable(void *opaque)
{
    SGIArsenicState *s = opaque;

    return s->gpu_ops &&
           (s->shown & 0xff) == SGI_ARSENIC_MODE_OK &&
           s->gpu_ops->usable(s->gpu_opaque);
}

static DShmCompose arsenic_lend_compose(void *opaque, SgiGpuFrame *frame,
                                        void (*done)(void *done_opaque,
                                                     bool ok),
                                        void *done_opaque)
{
    SGIArsenicState *s = opaque;
    uint32_t plane[SGI_ARSENIC_PLANE_WORDS];

    /* No plane is a mode change; a failed compose stops the machine. */
    if (!sgi_arsenic_plane(s->reg, plane)) {
        return DSHM_COMPOSE_RESIZING;
    }
    return s->gpu_ops->compose(s->gpu_opaque, plane, frame, done, done_opaque);
}

static void arsenic_lend_quiesce(void *opaque)
{
    SGIArsenicState *s = opaque;

    if (s->gpu_ops) {
        s->gpu_ops->quiesce(s->gpu_opaque);
    }
}

static void arsenic_lend_pre_sample(void *opaque, bool cpu, bool gpu)
{
    SGIArsenicState *s = opaque;

    qemu_flush_coalesced_mmio_buffer();
    if (!arsenic_sync_mode(s)) {
        return;
    }
    if (cpu) {
        arsenic_compose(s);
    }
    if (gpu) {
        sgi_scanout_invalidate_all(&s->scanout);
    }
}

static const SgiGpuLendBoard arsenic_lend_board = {
    .usable = arsenic_lend_usable,
    .compose = arsenic_lend_compose,
    .quiesce = arsenic_lend_quiesce,
    .pre_sample = arsenic_lend_pre_sample,
};

bool sgi_arsenic_cpu_plane(SGIArsenicState *s, uint32_t *plane,
                           const uint32_t **frame, uint32_t *w, uint32_t *h)
{
    SGIArsenicRows rows;
    void *sc;

    qemu_flush_coalesced_mmio_buffer();
    if (!arsenic_sync_mode(s) || !sgi_arsenic_plane(s->reg, plane)) {
        return false;
    }
    /* A scanout of its own: the display's state is not the reference's. */
    g_free(s->ref_frame);
    s->ref_frame = g_new0(uint32_t, (size_t)s->frame_w * s->frame_h);
    sc = sgi_arsenic_scanout_new();
    s->reference = true;
    sgi_arsenic_scanout_compose(sc, s->reg, arsenic_read_ram, s, s->ref_frame,
                                (size_t)s->frame_w * s->frame_h, &rows);
    s->reference = false;
    sgi_arsenic_scanout_free(sc);
    *frame = s->ref_frame;
    *w = s->frame_w;
    *h = s->frame_h;
    return true;
}

uint64_t sgi_arsenic_cpu_reads(SGIArsenicState *s)
{
    return s->cpu_reads;
}

void sgi_arsenic_set_gpu(SGIArsenicState *s, SgiGpu *gpu,
                         const SGIArsenicGpu *ops, void *opaque)
{
    g_assert(!s->lend);
    s->gpu_ops = ops;
    s->gpu_opaque = opaque;
    s->gpu_mode = true;
    s->lend = sgi_gpu_lend_new(&s->scanout, gpu, "sgi-arsenic",
                               &arsenic_lend_board, s);
}

void sgi_arsenic_set_settle(SGIArsenicState *s, void (*settle)(void *opaque),
                            void *opaque)
{
    s->settle = settle;
    s->settle_opaque = opaque;
}

void sgi_arsenic_clear_gpu(SGIArsenicState *s)
{
    if (!s->lend) {
        return;
    }
    /* The scanout's detach quiesces, and no compose runs after it. */
    sgi_scanout_gpu_detach(&s->scanout);
    sgi_gpu_lend_free(s->lend);
    s->lend = NULL;
    s->gpu_ops = NULL;
    s->gpu_opaque = NULL;
}

static void arsenic_reset_hold(Object *obj, ResetType type)
{
    SGIArsenicState *s = SGI_ARSENIC(obj);

    memset(s->reg, 0, sizeof(s->reg));
    sgi_scanout_cursor_hide(&s->scanout);
    sgi_arsenic_panel_reset(&s->panel, s->panel_id, s->panel_sensor);
    s->reg[A_ARS_VT_INTR01 / 4] = ARS_VT_INTR_PARKED;
    s->reg[A_ARS_VT_INTR23 / 4] = ARS_VT_INTR_PARKED;
    s->retrace = 0;
    s->frozen_line = 0;
    arsenic_retrace_update(s);
    arsenic_frame_restart(s);
    sgi_arsenic_scanout_invalidate(s->sc);
}

static void arsenic_init(Object *obj)
{
    SGIArsenicState *s = SGI_ARSENIC(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->regs_mr, obj, &arsenic_ops, s, "sgi-arsenic",
                          BLOCK_SIZE);
    memory_region_init_io(&s->retrace_mr, obj, &retrace_ops, s,
                          "sgi-arsenic.retrace", 4);
    sysbus_init_mmio(sbd, &s->regs_mr);
    sysbus_init_mmio(sbd, &s->retrace_mr);
    sysbus_init_irq(sbd, &s->irq);
}

static void arsenic_realize(DeviceState *dev, Error **errp)
{
    SGIArsenicState *s = SGI_ARSENIC(dev);

    if (!s->dma_mr) {
        error_setg(errp, "sgi-arsenic: the dma-memory link is not set");
        return;
    }
    if (s->panel_id > 7) {
        error_setg(errp, "sgi-arsenic: x-panel-id is a 3-bit id, 0 to 7");
        return;
    }
    if (s->panel_sensor && s->panel_id != ARS_PANEL_ID_1600SW) {
        error_setg(errp, "sgi-arsenic: x-panel-sensor needs x-panel-id 5, "
                   "the 1600SW");
        return;
    }
    g_assert(sgi_arsenic_panel_size() == sizeof(SGIArsenicPanel));
    address_space_init(&s->dma_as, s->dma_mr, "sgi-arsenic.dma");
    s->sc = sgi_arsenic_scanout_new();
    sgi_scanout_init(&s->scanout, dev, &arsenic_head_ops, s);
    s->frame_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, arsenic_frame_end, s);
    s->mode_timer = timer_new_ms(QEMU_CLOCK_REALTIME, arsenic_mode_tick, s);
}

static void arsenic_unrealize(DeviceState *dev)
{
    SGIArsenicState *s = SGI_ARSENIC(dev);

    timer_free(s->frame_timer);
    timer_free(s->mode_timer);
    sgi_arsenic_clear_gpu(s);
    sgi_scanout_cleanup(&s->scanout);
    sgi_arsenic_scanout_free(s->sc);
    g_free(s->frame);
    g_free(s->gpu_frame);
    g_free(s->ref_frame);
    address_space_destroy(&s->dma_as);
}

static int arsenic_post_load(void *opaque, int version_id)
{
    SGIArsenicState *s = opaque;

    sgi_arsenic_scanout_invalidate(s->sc);
    arsenic_retrace_update(s);
    return 0;
}

static bool arsenic_panel_needed(void *opaque)
{
    SGIArsenicState *s = opaque;

    return s->panel.id != 0;
}

static const VMStateDescription arsenic_panel_vmstate = {
    .name = TYPE_SGI_ARSENIC "/panel",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = arsenic_panel_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(panel.id, SGIArsenicState),
        VMSTATE_UINT32(panel.power, SGIArsenicState),
        VMSTATE_UINT32(panel.scl_low, SGIArsenicState),
        VMSTATE_UINT32(panel.sda_low, SGIArsenicState),
        VMSTATE_UINT32(panel.dev_low, SGIArsenicState),
        VMSTATE_UINT32(panel.phase, SGIArsenicState),
        VMSTATE_UINT32(panel.bits, SGIArsenicState),
        VMSTATE_UINT32(panel.shift, SGIArsenicState),
        VMSTATE_UINT32(panel.read, SGIArsenicState),
        VMSTATE_UINT32(panel.more, SGIArsenicState),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription arsenic_i2cfp_vmstate = {
    .name = TYPE_SGI_ARSENIC "/i2cfp",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = arsenic_panel_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(panel.dev, SGIArsenicState),
        VMSTATE_UINT32(panel.nbytes, SGIArsenicState),
        VMSTATE_UINT32(panel.tx, SGIArsenicState),
        VMSTATE_UINT32(panel.ptr, SGIArsenicState),
        VMSTATE_UINT32(panel.cmd, SGIArsenicState),
        VMSTATE_UINT32_ARRAY(panel.wcr, SGIArsenicState, 2),
        VMSTATE_UINT32_ARRAY(panel.dr, SGIArsenicState, 2),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription arsenic_vmstate = {
    .name = TYPE_SGI_ARSENIC,
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = arsenic_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(reg, SGIArsenicState, BLOCK_SIZE / 4),
        VMSTATE_UINT32(retrace, SGIArsenicState),
        VMSTATE_UINT32(frozen_line, SGIArsenicState),
        VMSTATE_INT64(epoch_ns, SGIArsenicState),
        VMSTATE_TIMER_PTR(frame_timer, SGIArsenicState),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &arsenic_panel_vmstate,
        &arsenic_i2cfp_vmstate,
        NULL
    }
};

static const Property arsenic_properties[] = {
    DEFINE_PROP_LINK("dma-memory", SGIArsenicState, dma_mr,
                     TYPE_MEMORY_REGION, MemoryRegion *),
    /* The flat panel's id, 0 for no panel; 5 is the 1600SW. */
    DEFINE_PROP_UINT8("x-panel-id", SGIArsenicState, panel_id, 0),
    /* A ColorLock colour sensor clipped to the 1600SW (panel id 5). */
    DEFINE_PROP_BOOL("x-panel-sensor", SGIArsenicState, panel_sensor, false),
};

static void arsenic_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "SGI Arsenic display back end";
    device_class_set_props(dc, arsenic_properties);
    dc->realize = arsenic_realize;
    dc->unrealize = arsenic_unrealize;
    dc->vmsd = &arsenic_vmstate;
    rc->phases.hold = arsenic_reset_hold;
}

static const TypeInfo arsenic_type = {
    .name = TYPE_SGI_ARSENIC,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SGIArsenicState),
    .instance_init = arsenic_init,
    .class_init = arsenic_class_init,
};

static void arsenic_register_types(void)
{
    type_register_static(&arsenic_type);
}

type_init(arsenic_register_types)
