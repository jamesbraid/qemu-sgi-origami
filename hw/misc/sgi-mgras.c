/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI IMPACT (MGRAS) graphics board, as an XIO board carrying one crosstalk
 * widget (part 0xc003, manufacturer 0x2aa). The board behind its host
 * interface, its display control bus and the composed picture are the
 * shared MGRAS engine (sgi-mgras, call contract in
 * sgi-engine/include/iris_engine.h); this shell is the HQ4 front, the
 * option window of a video board, guest RAM for DMA, and migration.
 */
#include "qemu/osdep.h"
#include "qemu/cutils.h"
#include "qemu/log.h"
#include "qemu/lockable.h"
#include "qemu/error-report.h"
#include "qemu/main-loop.h"
#include "qemu/timer.h"
#include "qemu/aio-wait.h"
#include "block/thread-pool.h"
#include "hw/core/qdev-properties.h"
#include "hw/display/sgi-gpu-engine.h"
#include "hw/display/sgi/engine-host.h"
#include "hw/display/sgi/gpu-lend.h"
#include "hw/display/sgi/head-guard.h"
#include "hw/display/sgi/pixel-dma.h"
#include "hw/misc/sgi-board-record.h"
#include "hw/misc/sgi-mgras.h"
#include "hw/misc/sgi-onewire-slot.h"
#include "hw/mips/sgi/pi-gfx.h"
#include "hw/mips/sgi/sgi-synthetic-serial.h"
#include "hw/misc/sgi-xio-link.h"
#include "hw/misc/sgi-xio-widget.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "system/address-spaces.h"
#include "system/qtest.h"
#include "system/runstate.h"
#include "ui/console.h"
#include "sgi_mgras.h"
#include "trace.h"

/* Interrupt sources in the pending word (0x011020). */
#define MGRAS_PENDING_RETRACE 0x00000001
#define MGRAS_PENDING_ERROR 0x00000002
#define MGRAS_PENDING_LOWATER 0x00000004
#define MGRAS_PENDING_SWAP 0x00000400
#define MGRAS_PENDING_DMA 0x00010000
#define MGRAS_PENDING_FLAGS 0x00080000
#define MGRAS_PENDING_CONTEXT 0x10000000
#define MGRAS_HQ_ENABLE_LOWATER 0x10
/* What the general interrupt carries. */
#define MGRAS_PENDING_GENERAL \
    (MGRAS_PENDING_FLAGS | MGRAS_PENDING_CONTEXT | MGRAS_PENDING_SWAP | \
     MGRAS_PENDING_DMA)

/* The HQ vector destination uses bits 27:24 for the target widget. */
#define MGRAS_HQ_VECTOR_WIDGET_SHIFT 24
#define MGRAS_HQ_VECTOR_WIDGET_BITS 4
/* Byte offsets within the stored HQ vector word. */
#define MGRAS_HQ_VECTOR_LOWATER_SHIFT 0
#define MGRAS_HQ_VECTOR_GENERAL_SHIFT 8
#define MGRAS_HQ_VECTOR_RETRACE_SHIFT 16

/* VC3 control register 0x1e: bit 0 retrace interrupt, bit 2 display. */
#define MGRAS_VC3_CONTROL_VINTR 0x1
#define MGRAS_VC3_CONTROL_DISPLAY 0x4
/* Stock 1280x1024 60 Hz timing: 1065 lines of 840 VC3 clocks, 53.625 MHz. */
#define MGRAS_DEFAULT_FRAME_CLOCKS 894600
#define MGRAS_DEFAULT_VC3_CLOCK_HZ 53625000
#define MGRAS_DEFAULT_LINES 1065
/* An access that waits this long on an idle-less engine stops the machine. */
#define MGRAS_STALL_NS (30 * NANOSECONDS_PER_SECOND)

/* HQ4 register offsets. */
#define MGRAS_CONTEXT_WORD 0x011000
#define MGRAS_PENDING 0x011020
#define MGRAS_ACK 0x011028
#define MGRAS_ENABLE_SET 0x011040
#define MGRAS_ENABLE_CLEAR 0x011048
#define MGRAS_HQ_ENABLE 0x011050
#define MGRAS_HQ_ENABLE_CLEAR 0x011058
#define MGRAS_VECTOR_DEST_UPPER 0x011060
#define MGRAS_VECTOR_DEST_LOWER 0x011068
#define MGRAS_VECTORS 0x011070
#define MGRAS_NIC 0x011098
#define MGRAS_NIC_LEVEL (1u << 0)
#define MGRAS_NIC_DONE (1u << 1)
#define MGRAS_NIC_SAMPLE_SHIFT 2
#define MGRAS_NIC_PULSE_SHIFT 10
#define MGRAS_NIC_WRITABLE 0x000ffffcu
#define MGRAS_STATUS 0x020000
#define MGRAS_FIFOSTATUS 0x020008
#define MGRAS_FLAGS_SET 0x020010
#define MGRAS_FLAGS_CLEAR 0x020018
#define MGRAS_RETRACE_ACK 0x020028
#define MGRAS_GIOSTATUS 0x020100
#define MGRAS_DMABUSY 0x020200
/* HQ4 video DMA control; the engine keeps its busy bit in the status. */
#define MGRAS_VIDEO_DMA 0x081010
#define MGRAS_FIFO 0x020400
#define MGRAS_GE_READBACK_HI 0x028000
#define MGRAS_GE_READBACK_LO 0x028004
#define MGRAS_RASTER 0x02c000
#define MGRAS_RASTER_END 0x030000
#define MGRAS_RDRAM_DATA 0x02c574
#define MGRAS_RE_STATUS 0x02c578
/* Raster register 0x112, bits 1:0, selects the RE direct reads reach. */
#define MGRAS_RSS_RE_SELECT 0x112
#define MGRAS_UCODE 0x050000
#define MGRAS_UCODE_END 0x055000
#define MGRAS_GE_DATA_B 0x058040
#define MGRAS_GE_CTRL_B 0x058044
#define MGRAS_GE_DATA_A 0x058048
#define MGRAS_GE_CTRL_A 0x05804c
#define MGRAS_GE_READ_1 0x05822c
#define MGRAS_GE_READ_2 0x058230
#define MGRAS_DCB 0x070000
#define MGRAS_CMAP1_REVISION 0x071708
#define MGRAS_DCB_END 0x078000
#define MGRAS_COMMAND 0x120400
#define MGRAS_MAPPING 0x130400
#define MGRAS_SELECT 0x130500

/* The engine's own offsets (the HQ3 host window). */
#define HQ3_SET_FLAGS 0x70008
#define HQ3_CLEAR_FLAGS 0x7000c
#define HQ3_GE_READBACK_HI 0x70010
#define HQ3_GE_READBACK_LO 0x70014
#define HQ3_CFIFO 0x70080
#define HQ3_CFIFO_PRIVILEGED 0x50080
#define HQ3_CONTEXT_SWITCH 0x50050
#define HQ3_INTERRUPT_ENABLE_SET 0x50018
#define HQ3_CFIFO_HIGH_MARK 0x50020
#define HQ3_CFIFO_LOW_MARK 0x50024
#define HQ3_FLAG_CP0 (1u << 10)
#define HQ3_FLAG_DMA_DONE (1u << 16)
/* Flag bits the engine uses for its own bookkeeping, shown as written. */
#define HQ3_FLAGS_INTERNAL ((1u << 6) | HQ3_FLAG_CP0 | (1u << 19))

/* The kernel's only context-switch selection value, and the image size. */
#define MGRAS_SELECT_ENTRY 0x4fc
#define MGRAS_CONTEXT_WORDS 63
/* GE11 program download: a control value with LOAD (less bit 0) starts one. */
#define MGRAS_GE_LOAD 0x200000
#define MGRAS_GE_REWIND 0x80000000u
/* How long a VM stop, reset or save waits for the engine to finish. */
#define MGRAS_QUIESCE_NS (10 * NANOSECONDS_PER_SECOND)

/*
 * The eight XIO IMPACT variants:
 *
 * - SI+T and ESI+T come from owner gfxinfo captures of real boards. Their
 *   revisions are established; 0x072488 bit 7, which IRIX never reads, is
 *   approximated as 0, and so is the whole 0x072408 byte beyond "path 0
 *   holds TRAM, path 1 does not" (0x0c).
 * - SI and ESI are inferred from those two boards with the TRAM taken
 *   away: nobody has captured gfxinfo from a textureless board. 0x072408
 *   is approximated as 0x0f, both TRAM paths absent.
 * - MXI and EMXI come from gfxinfo output owners posted to Usenet. Four
 *   MXI posts from 1997 to 1999, one with hinv's "Graphics board: MXI",
 *   print product ID 3, MGRAS revision 1 and the SI+T's ASIC revisions;
 *   a two-GE GE12 board with 4 TRAMs, which IRIX names EMXI, prints
 *   product ID 3, MGRAS revision 4, PP1 rev H and CMAP rev F.
 * - ESSI comes from an owner's 2003 gfxinfo post: product ID 3, MGRAS
 *   revision 4, GE12 rev A, PP1 rev H and CMAP rev F, as the EMXI's.
 * - SSI has no capture. Its counts and name are established by the OCTANE
 *   Technical Report and IRIX's own decode; product ID 2 (over the 3 every
 *   captured two-GE board prints), the MGRAS revision and every ASIC
 *   revision are approximated with SI's values.
 *
 * The engine models three boards (mgras_engine_board()): Solid IMPACT for
 * SI and ESI, High IMPACT, one raster engine with texture, for the "-t"
 * boards, and Maximum IMPACT, two raster engines with texture, for SSI, MXI
 * and their E-series. SSI and ESSI run on the Maximum engine, which has
 * texture the board does not report: an approximation, as the engine does
 * not tell the GE12 boards apart (their PP1 revision is passed in).
 *
 * Only 0x071308 is left out of the table: its bits 7:4 are the attached
 * monitor's ID, not the board's. Every board shows 1280x1024 until the guest
 * programs the VC3 tables, which set the size.
 *
 * The board record names the board the way published Octane and Origin
 * inventories do: GM10 (SI, part 030-0938, seen on an SI+T), GM20 (SSI and
 * MXI, 030-0957), MOT10 (ESI, 030-1241) and MOT20 (ESSI and EMXI,
 * 030-1240). Each revision letter is one a capture shows. The stock IP30
 * PROM takes the E-series mark from this name ("Name:MOT"), not from the GE
 * revision IRIX reads.
 */
static const SGIMgrasBoard mgras_boards[] = {
    {
        .name = "si",
        .width = 1280, .height = 1024,
        .ge_count = 1, .re_count = 1, .tram_count = 0,
        .version1 = 0x45, .version0 = 0x0f,
        .hq_revision = 2, .ge_revision = 2, .re4_revision = 2,
        .pp1_revision = 0, .cmap_revision = 3,
        .ra_revision = 0, .video_option = false,
        .record_name = "GM10", .record_part = "030-0938-003",
        .record_revision = "U",
    }, {
        .name = "si-t",
        .width = 1280, .height = 1024,
        .ge_count = 1, .re_count = 1, .tram_count = 4,
        .version1 = 0x45, .version0 = 0x0c,
        .hq_revision = 2, .ge_revision = 2, .re4_revision = 2,
        .pp1_revision = 0, .cmap_revision = 3,
        .ra_revision = 0, .video_option = false,
        .record_name = "GM10", .record_part = "030-0938-003",
        .record_revision = "U",
    }, {
        .name = "ssi",
        .width = 1280, .height = 1024,
        .ge_count = 2, .re_count = 2, .tram_count = 0,
        .version1 = 0x46, .version0 = 0x0f,
        .hq_revision = 2, .ge_revision = 2, .re4_revision = 2,
        .pp1_revision = 0, .cmap_revision = 3,
        .ra_revision = 0, .video_option = false,
        .record_name = "GM20", .record_part = "030-0957-003",
        .record_revision = "N",
    }, {
        .name = "mxi",
        .width = 1280, .height = 1024,
        .ge_count = 2, .re_count = 2, .tram_count = 4,
        .version1 = 0x66, .version0 = 0x00,
        .hq_revision = 2, .ge_revision = 2, .re4_revision = 2,
        .pp1_revision = 0, .cmap_revision = 3,
        .ra_revision = 0, .video_option = false,
        .record_name = "GM20", .record_part = "030-0957-003",
        .record_revision = "N",
    }, {
        /* Approximated beyond identity: drawn as the first-generation board. */
        .name = "esi",
        .width = 1280, .height = 1024,
        .ge_count = 1, .re_count = 1, .tram_count = 0,
        .version1 = 0x51, .version0 = 0x0f,
        .hq_revision = 2, .ge_revision = 3, .re4_revision = 2,
        .pp1_revision = 4, .cmap_revision = 3,
        .ra_revision = 0, .video_option = false,
        .record_name = "MOT10", .record_part = "030-1241-002",
        .record_revision = "J",
    }, {
        .name = "esi-t",
        .width = 1280, .height = 1024,
        .ge_count = 1, .re_count = 1, .tram_count = 4,
        .version1 = 0x51, .version0 = 0x0c,
        .hq_revision = 2, .ge_revision = 3, .re4_revision = 2,
        .pp1_revision = 4, .cmap_revision = 3,
        .ra_revision = 0, .video_option = false,
        .record_name = "MOT10", .record_part = "030-1241-002",
        .record_revision = "J",
    }, {
        .name = "essi",
        .width = 1280, .height = 1024,
        .ge_count = 2, .re_count = 2, .tram_count = 0,
        .version1 = 0x72, .version0 = 0x0f,
        .hq_revision = 2, .ge_revision = 3, .re4_revision = 2,
        .pp1_revision = 7, .cmap_revision = 4,
        .ra_revision = 0, .video_option = false,
        .record_name = "MOT20", .record_part = "030-1240-003",
        .record_revision = "G",
    }, {
        .name = "emxi",
        .width = 1280, .height = 1024,
        .ge_count = 2, .re_count = 2, .tram_count = 4,
        .version1 = 0x72, .version0 = 0x00,
        .hq_revision = 2, .ge_revision = 3, .re4_revision = 2,
        .pp1_revision = 7, .cmap_revision = 4,
        .ra_revision = 0, .video_option = false,
        .record_name = "MOT20", .record_part = "030-1240-003",
        .record_revision = "G",
    },
};

static const SGIMgrasBoard *mgras_find_board(const char *name)
{
    for (size_t i = 0; i < ARRAY_SIZE(mgras_boards); i++) {
        if (g_str_equal(mgras_boards[i].name, name)) {
            return &mgras_boards[i];
        }
    }
    return NULL;
}

bool sgi_mgras_board_known(const char *name)
{
    return mgras_find_board(name) != NULL;
}

bool sgi_mgras_attach_option_window(SGIMgrasState *s,
                                    const SGIMgrasOptionWindowOps *ops,
                                    void *opaque)
{
    if (s->option_window_ops) {
        return false;
    }
    s->option_window_ops = ops;
    s->option_window_opaque = opaque;
    return true;
}

void sgi_mgras_detach_option_window(SGIMgrasState *s, void *opaque)
{
    if (s->option_window_opaque == opaque) {
        s->option_window_ops = NULL;
        s->option_window_opaque = NULL;
    }
}

SGIScanout *sgi_mgras_scanout(SGIMgrasState *s)
{
    return s->scanout.con ? &s->scanout : NULL;
}

/* The engine's board kind: 0 Solid IMPACT, 1 High, 2 Maximum. */
static uint32_t mgras_engine_board(const SGIMgrasBoard *b)
{
    if (b->re_count == 2) {
        return 2;
    }
    return b->tram_count ? 1 : 0;
}

/* The engine has stopped: say why once, and stop the machine. */
static void mgras_fault(SGIMgrasState *s, const char *why)
{
    if (s->fault_reported) {
        return;
    }
    s->fault_reported = true;
    error_report("sgi-mgras: %s; stopping the machine", why);
    qemu_system_vmstop_request_prepare();
    qemu_system_vmstop_request(RUN_STATE_INTERNAL_ERROR);
}

/* @r is the failed call's answer: a refusal carries no fault text. */
static void mgras_check_fault(SGIMgrasState *s, int r)
{
    g_autofree char *why = NULL;

    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        why = g_strdup(iris_engine_fault(s->engine));
    }
    if (why) {
        mgras_fault(s, why);
    } else if (r == IRIS_ENGINE_FAULT) {
        mgras_fault(s, "the engine refused an access");
    }
}

/* ---- Interrupts: HQ sources to crosstalk packets ---- */

static void mgras_send_packet(SGIMgrasState *s, hwaddr where, uint8_t vector,
                              bool set)
{
    /* Retain the packet for host-only qtest inspection. */
    s->test_last_interrupt_addr = where;
    s->test_last_interrupt_value = vector | (set ? SGI_XIO_INTERRUPT_SET : 0);
    sgi_xio_send_interrupt(&s->fabric_as, where, vector, set);
}

/*
 * Widget errors use the generic destination pair and its embedded vector.
 */
static void mgras_deliver_widget_error(SGIMgrasState *s, bool set)
{
    SGIXioIntDest dest = sgi_xio_int_dest(s->int_dest_upper,
                                          s->int_dest_lower);
    hwaddr where;

    if (!s->int_dest_upper && !s->int_dest_lower) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-mgras: widget-error interrupt %s "
                      "with no destination programmed; no packet sent\n",
                      set ? "raised" : "lowered");
        return;
    }
    if (!sgi_xio_compose("sgi-mgras", dest.widget, dest.address, &where)) {
        return;
    }
    mgras_send_packet(s, where, dest.vector, set);
}

/* HQ roles share one destination and select separate stored vectors. */
static void mgras_deliver_hq_role(SGIMgrasState *s, bool set, uint8_t vector,
                                  const char *role)
{
    unsigned int widget = (s->hq_vector_dest_upper >>
                           MGRAS_HQ_VECTOR_WIDGET_SHIFT) &
                          ((1u << MGRAS_HQ_VECTOR_WIDGET_BITS) - 1);
    uint64_t addr = ((uint64_t)(s->hq_vector_dest_upper & 0xffff) << 32) |
                    s->hq_vector_dest_lower;
    hwaddr where;

    if (!s->hq_vector_dest_upper && !s->hq_vector_dest_lower) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-mgras: %s interrupt %s with no "
                      "HQ vector destination programmed; no packet sent\n",
                      role, set ? "raised" : "lowered");
        return;
    }
    if (!sgi_xio_compose("sgi-mgras", widget, addr, &where)) {
        return;
    }
    mgras_send_packet(s, where, vector, set);
}

static void mgras_update_irq(SGIMgrasState *s)
{
    bool lowater = !!(s->pending & MGRAS_PENDING_LOWATER);
    bool general = !!(s->pending & s->irq_mask & MGRAS_PENDING_GENERAL);
    bool error = !!(s->pending & s->irq_mask & MGRAS_PENDING_ERROR);
    uint8_t lowater_vector = s->hq_vectors >> MGRAS_HQ_VECTOR_LOWATER_SHIFT;
    uint8_t general_vector = s->hq_vectors >> MGRAS_HQ_VECTOR_GENERAL_SHIFT;

    /* One packet for each modelled transition. */
    if (lowater != s->lowater_asserted) {
        s->lowater_asserted = lowater;
        mgras_deliver_hq_role(s, lowater, lowater_vector, "low-water");
    }
    if (general != s->general_asserted) {
        s->general_asserted = general;
        mgras_deliver_hq_role(s, general, general_vector, "general");
    }
    if (error != s->error_asserted) {
        s->error_asserted = error;
        mgras_deliver_widget_error(s, error);
    }
}

/* The fast store path reads this, never ready or protocol. */
static void mgras_sync_cfifo(SGIMgrasState *s)
{
    qatomic_set(&s->cfifo_open, s->ready && s->protocol != 1);
}

static void mgras_error(SGIMgrasState *s, hwaddr addr, unsigned size,
                        const char *why)
{
    s->error = 1;
    s->error_addr = addr;
    s->error_width = size;
    s->protocol = 0xff;
    mgras_sync_cfifo(s);
    s->pending |= MGRAS_PENDING_ERROR;
    mgras_update_irq(s);
    qemu_log_mask(LOG_GUEST_ERROR, "sgi-mgras: %s at 0x%" HWADDR_PRIx
                  " width %u\n", why, addr, size);
}

/* ---- The engine: its events, and calls that may have to wait ---- */

static void mgras_damage(SGIMgrasState *s, const IrisEngineDamage *d);
static void mgras_frame_dirty(SGIMgrasState *s);

static size_t mgras_drain_events(SGIMgrasState *s, IrisEngineEvent *ev,
                                 size_t cap)
{
    QEMU_LOCK_GUARD(&s->engine_lock);
    return iris_engine_drain_events(s->engine, ev, cap);
}

static uint64_t mgras_irq_levels(SGIMgrasState *s)
{
    QEMU_LOCK_GUARD(&s->engine_lock);
    return iris_engine_irq_levels(s->engine);
}

/* The flag word, a front register the engine never refuses. */
static uint64_t mgras_hq_flags(SGIMgrasState *s)
{
    uint64_t v = 0;

    QEMU_LOCK_GUARD(&s->engine_lock);
    iris_engine_read(s->engine, HQ3_SET_FLAGS, 32, &v);
    return v;
}

/* The fence's flag also latches source 16, which the kernel sleeps on. */
static void mgras_latch_dma_done(SGIMgrasState *s)
{
    bool done = mgras_hq_flags(s) & HQ3_FLAG_DMA_DONE;

    if (done && !s->dma_done) {
        s->pending |= MGRAS_PENDING_DMA;
        mgras_update_irq(s);
    }
    s->dma_done = done;
}

/* The counters so far, for a frame's share of them: one line a swap. */
static void mgras_trace_swap_frame(SGIMgrasState *s)
{
    trace_sgi_mgras_swap_frame(qatomic_read(&s->test_fast_polls),
                               qatomic_read(&s->test_fast_stores),
                               s->test_slow_stores,
                               qatomic_read(&s->test_fast_plain),
                               s->test_slow_accesses, s->test_bh_runs,
                               qatomic_read(&s->test_refused),
                               s->test_composed_rows, s->retraces,
                               sgi_head_busy_ns());
}

/* Deliver what the engine queued, in order, under the big lock. */
static void mgras_drain(SGIMgrasState *s)
{
    IrisEngineEvent ev[32];
    uint64_t dropped;
    size_t n;

    while ((n = mgras_drain_events(s, ev, ARRAY_SIZE(ev)))) {
        for (size_t i = 0; i < n; i++) {
            const IrisEngineEvent *e = &ev[i];

            switch (e->kind) {
            case IRIS_ENGINE_EVENT_IRQ:
                /*
                 * The general line: a swap reached the HQ, latched until
                 * acked.
                 */
                if (mgras_irq_levels(s) & 1) {
                    s->pending |= MGRAS_PENDING_SWAP;
                    mgras_update_irq(s);
                }
                mgras_latch_dma_done(s);
                break;
            case IRIS_ENGINE_EVENT_SWAP:
                s->swaps_seen++;
                trace_sgi_mgras_swap(e->data.swap.time_ns, s->retraces,
                                     get_clock());
                if (trace_event_get_state_backends(
                        TRACE_SGI_MGRAS_SWAP_FRAME)) {
                    mgras_trace_swap_frame(s);
                }
                break;
            case IRIS_ENGINE_EVENT_DAMAGE:
                mgras_damage(s, &e->data.damage);
                break;
            case IRIS_ENGINE_EVENT_BUS_FAULT:
                qemu_log_mask(LOG_GUEST_ERROR, "sgi-mgras: DMA %s at "
                              "0x%" PRIx64 " reached no RAM\n",
                              e->data.bus_fault.write ? "write" : "read",
                              e->data.bus_fault.addr);
                break;
            case IRIS_ENGINE_EVENT_NOTE:
                qemu_log_mask(LOG_UNIMP, "sgi-mgras: %s\n", e->data.text);
                break;
            case IRIS_ENGINE_EVENT_DEVICE_FAULT:
            case IRIS_ENGINE_EVENT_GPU_LOST:
                mgras_fault(s, e->data.text);
                break;
            default:
                break;
            }
        }
    }
    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        dropped = iris_engine_swaps_dropped(s->engine);
    }
    if (dropped != s->swaps_dropped_seen) {
        s->swaps_dropped_seen = dropped;
        trace_sgi_mgras_swaps_dropped(dropped);
    }
}

/* Give the scan-out a frame, keeping the phase if the rate is the same. */
static void mgras_apply_timing(SGIMgrasState *s, uint64_t clocks, uint32_t hz,
                               uint32_t lines)
{
    if ((unsigned __int128)clocks * s->timing_hz !=
        (unsigned __int128)s->timing_clocks * hz) {
        SGIScanoutMode mode = s->scanout.mode;

        mode.frame_clocks = clocks;
        mode.clock_hz = hz;
        mode.fields = 1;
        mode.lines = lines;
        sgi_scanout_set_mode(&s->scanout, &mode);
    } else {
        /* A new table of the same length is no new phase. */
        sgi_scanout_set_lines(&s->scanout, lines);
    }
    s->timing_clocks = clocks;
    s->timing_hz = hz;
}

/* The frame the engine derived from the VC3's tables and the DAC, if any. */
static bool mgras_engine_timing(SGIMgrasState *s, uint64_t *clocks,
                                uint32_t *hz, uint32_t *lines)
{
    IrisEngineHeadTiming t;
    int r;

    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        r = iris_engine_head_timing(s->engine, 0, &t);
    }
    if (r != 1) {
        *clocks = MGRAS_DEFAULT_FRAME_CLOCKS;
        *hz = MGRAS_DEFAULT_VC3_CLOCK_HZ;
        *lines = MGRAS_DEFAULT_LINES;
        return false;
    }
    *clocks = t.frame_clocks;
    *hz = t.clock_hz;
    *lines = t.lines;
    return true;
}

/* Follow the engine when its frame changes; none means the stock one. */
static void mgras_sync_timing(SGIMgrasState *s)
{
    uint64_t clocks;
    uint32_t hz, lines;
    bool have = mgras_engine_timing(s, &clocks, &hz, &lines);

    if (have == s->engine_timing_valid && lines == s->engine_timing_lines &&
        (unsigned __int128)clocks * s->engine_timing_hz ==
        (unsigned __int128)s->engine_timing_clocks * hz) {
        return;
    }
    s->engine_timing_valid = have;
    s->engine_timing_clocks = clocks;
    s->engine_timing_hz = hz;
    s->engine_timing_lines = lines;
    mgras_apply_timing(s, clocks, hz, lines);
}

/* Hand the engine the machine's time and deliver what it produced. */
static void mgras_pump(SGIMgrasState *s)
{
    IrisEnginePump pump;
    int advanced;

    if (!s->engine || s->in_pump) {
        return;
    }
    s->in_pump = true;
    /* Inline work that DMAs at these registers is refused, not left to wait. */
    sgi_head_work_enter_work();
    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        if (s->engine_inline) {
            iris_engine_run(s->engine, SIZE_MAX);
        }
        advanced = iris_engine_advance(s->engine,
                                       qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                                       &pump);
    }
    sgi_head_work_leave();
    if (advanced != IRIS_ENGINE_OK) {
        qatomic_inc(&s->test_refused);
    }
    mgras_drain(s);
    mgras_sync_timing(s);
    if (pump.idle.state == IRIS_ENGINE_FAULTED) {
        mgras_check_fault(s, IRIS_ENGINE_FAULT);
    }
    s->in_pump = false;
}

/* A run of guest bytes the engine read, for a trace. */
static void mgras_dma_read(void *opaque, uint64_t addr, const uint8_t *buf,
                           size_t len)
{
    SGIMgrasState *s = opaque;

    if (!trace_event_get_state_backends(TRACE_SGI_MGRAS_DMA_CHUNK)) {
        return;
    }
    /* The engine reads on its own time: tag with the latest access. */
    for (size_t at = 0; at < len; at += SGI_DMA_CHUNK_MAX) {
        size_t n = MIN(len - at, SGI_DMA_CHUNK_MAX);
        g_autofree char *hex = g_malloc(n * 2 + 1);

        qemu_hexdump_to_buffer(hex, n * 2 + 1, buf + at, n);
        trace_sgi_mgras_dma_chunk(qatomic_read(&s->trace_sequence) - 1,
                                  addr + at, n, hex);
    }
}

/*
 * DMA addresses carry the table's XIO widget in bits 51:48 (0: bare). Inline
 * the engine calls the bus, through the fabric; threaded, the RAM-only path.
 */
#define MGRAS_DMA_WIDGET(addr) (((addr) >> SGI_XIO_PACKET_ADDRESS_BITS) & 0xf)

static int mgras_bus_access(void *opaque, uint64_t addr, uint8_t *buf,
                            size_t len, bool write)
{
    SGIMgrasState *s = opaque;
    AddressSpace *as = MGRAS_DMA_WIDGET(addr) ? &s->fabric_as :
                                                 &address_space_memory;
    MemTxResult r = write ?
        dma_memory_write(as, addr, buf, len, MEMTXATTRS_UNSPECIFIED) :
        dma_memory_read(as, addr, buf, len, MEMTXATTRS_UNSPECIFIED);

    if (r == MEMTX_OK && !write) {
        mgras_dma_read(s, addr, buf, len);
    }
    return r != MEMTX_OK;
}

static int mgras_dma_bus_read(void *opaque, uint64_t addr, uint8_t *buf,
                              size_t len)
{
    return mgras_bus_access(opaque, addr, buf, len, false);
}

static int mgras_dma_bus_write(void *opaque, uint64_t addr, const uint8_t *buf,
                               size_t len)
{
    return mgras_bus_access(opaque, addr, (uint8_t *)buf, len, true);
}

static int mgras_ram_read(void *user, uint64_t addr, uint8_t *buf, size_t len,
                          uint32_t swap)
{
    SGIEngineHostCtx *c = user;
    SGIMgrasState *s = c->opaque;

    return s->host_ram_read(MGRAS_DMA_WIDGET(addr) ? s->host_fabric : c,
                            addr, buf, len, swap);
}

static int mgras_ram_write(void *user, uint64_t addr, const uint8_t *buf,
                           size_t len, uint32_t swap)
{
    SGIEngineHostCtx *c = user;
    SGIMgrasState *s = c->opaque;

    return s->host_ram_write(MGRAS_DMA_WIDGET(addr) ? s->host_fabric : c,
                             addr, buf, len, swap);
}

static void mgras_notify(void *opaque)
{
    SGIMgrasState *s = opaque;

    qatomic_inc(&s->progress);
    qemu_cond_broadcast(&s->wake);
    qemu_bh_schedule(s->bh);
}

static void mgras_lend_resize(SGIMgrasState *s);

static void mgras_bh(void *opaque)
{
    SGIMgrasState *s = opaque;

    s->test_bh_runs++;
    if (s->test_hold_bh) {
        return;
    }
    if (s->lend_resize) {
        /* A lent compose found a size the display does not have. */
        s->lend_resize = false;
        mgras_lend_resize(s);
    }
    if (s->redo) {
        s->redo = false;
        mgras_frame_dirty(s);
    }
    mgras_pump(s);
}

/* One access's wait: when its stall began and the progress it last saw. */
typedef struct MgrasWait {
    int64_t since;
    unsigned seen;
} MgrasWait;

/* Wait for the engine, big lock let go; false after MGRAS_STALL_NS idle. */
static bool mgras_wait(SGIMgrasState *s, MgrasWait *w)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_REALTIME);
    unsigned progress = qatomic_read(&s->progress);
    bool idle = false;

    if (!w->since || progress != w->seen) {
        w->since = now;
        w->seen = progress;
    } else if (now - w->since > MGRAS_STALL_NS) {
        mgras_fault(s, "an access waited too long for the engine");
        return false;
    }
    /* A look, not a wait: the engine's notify wakes the wait below. */
    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        idle = sgi_engine_wait_idle(s->engine, 0);
    }
    if (idle) {
        return true;
    }
    if (bql_locked()) {
        qemu_cond_timedwait_bql(&s->wake, 2);
    } else {
        g_usleep(2000);
    }
    return !s->fault_reported;
}

static int mgras_try_write(SGIMgrasState *s, uint32_t off, unsigned bits,
                           uint64_t val)
{
    QEMU_LOCK_GUARD(&s->engine_lock);
    return iris_engine_write(s->engine, off, bits, val);
}

static int mgras_try_read(SGIMgrasState *s, uint32_t off, unsigned bits,
                          uint64_t *v)
{
    QEMU_LOCK_GUARD(&s->engine_lock);
    return iris_engine_read(s->engine, off, bits, v);
}

static void mgras_engine_write(SGIMgrasState *s, uint32_t off, unsigned bits,
                               uint64_t val)
{
    MgrasWait waited = { 0 };
    int r;

    while ((r = mgras_try_write(s, off, bits, val)) ==
           IRIS_ENGINE_BUSY) {
        if (!mgras_wait(s, &waited)) {
            r = IRIS_ENGINE_FAULT;
            break;
        }
    }
    if (r != IRIS_ENGINE_OK) {
        mgras_check_fault(s, r);
    }
}

static uint64_t mgras_engine_read(SGIMgrasState *s, uint32_t off,
                                  unsigned bits)
{
    MgrasWait waited = { 0 };
    uint64_t v = 0;
    int r;

    while ((r = mgras_try_read(s, off, bits, &v)) ==
           IRIS_ENGINE_BUSY) {
        if (!mgras_wait(s, &waited)) {
            r = IRIS_ENGINE_FAULT;
            break;
        }
    }
    if (r != IRIS_ENGINE_OK) {
        mgras_check_fault(s, r);
        return 0;
    }
    return v;
}

/* ---- The picture ---- */

/* Rows changed; a compose in progress may miss them (see mgras_pre_update). */
static void mgras_rows_dirty(SGIMgrasState *s, int first, int count)
{
    if (qatomic_read(&s->composing)) {
        qatomic_set(&s->recompose, true);
    }
    sgi_scanout_invalidate(&s->scanout, first, count);
}

static void mgras_frame_dirty(SGIMgrasState *s)
{
    mgras_rows_dirty(s, 0, s->scanout.mode.height);
}

/* The store the engine names for damage it cannot place (DAMAGE_ANY). */
#define MGRAS_DAMAGE_ANY UINT64_MAX

/* The engine drew, or the display bus changed the picture. */
static void mgras_damage(SGIMgrasState *s, const IrisEngineDamage *d)
{
    int first, last;

    /* Its box can join rows counted from the bottom with rows from the top. */
    if (d->store == MGRAS_DAMAGE_ANY) {
        mgras_frame_dirty(s);
        return;
    }
    if (d->store == IRIS_MGRAS_DAMAGE_DISPLAY) {
        first = MAX(d->y0, 0);
        last = MIN(d->y1, s->height - 1);
    } else {
        /* A draw's rows count up from the screen's bottom row. */
        first = MAX(s->height - 1 - d->y1, 0);
        last = MIN(s->height - 1 - d->y0, s->height - 1);
    }
    if (last >= first) {
        mgras_rows_dirty(s, first, last - first + 1);
    }
}

/* The compose itself, on any thread: rows of the picture into frame. */
static int mgras_scan_rows(SGIMgrasState *s, IrisMgrasScan *scan,
                           uint32_t first, uint32_t end, uint32_t *frame,
                           size_t cap, uint32_t *w, uint32_t *h)
{
    if (s->test_mark_in_compose) {
        /* What a processor's access that marks rows does meanwhile. */
        s->test_mark_in_compose = false;
        mgras_frame_dirty(s);
    }
    if (s->test_compose_delay_ms) {
        g_usleep(s->test_compose_delay_ms * 1000);
    }
    return sgi_mgras_scan_rows(scan, first, end, frame, cap, w, h);
}

/* Rows of the engine's picture into s->frame, the big lock let go meanwhile. */
static int mgras_scan(SGIMgrasState *s, IrisMgrasScan *scan, uint32_t first,
                      uint32_t end, uint32_t *w, uint32_t *h)
{
    uint32_t *frame = s->frame;
    size_t cap = s->frame_cap;
    bool locked = bql_locked();
    int r;

    qatomic_set(&s->composing, true);
    if (locked) {
        bql_unlock();
    }
    r = mgras_scan_rows(s, scan, first, end, frame, cap, w, h);
    if (locked) {
        bql_lock();
    }
    s->test_composed_rows += end - first;
    return r;
}

/* A compose handed to a pool thread, until its done() has run. */
typedef struct MgrasCompose {
    SGIMgrasState *s;
    IrisMgrasScan *scan;
    uint32_t first, end, w, h;
    uint32_t *frame;
    size_t cap;
    int r;
    bool finished;              /* a pre_update took the result already */
    QemuEvent ran;
    void (*done)(void *opaque);
    void *done_opaque;
} MgrasCompose;

/* The marked rows' span and a scan source, or NULL: nothing to compose. */
static IrisMgrasScan *mgras_compose_begin(SGIMgrasState *s,
                                          unsigned long *first,
                                          unsigned long *end)
{
    IrisMgrasScan *scan;

    if (!s->engine || !s->scanout.dirty) {
        return NULL;
    }
    mgras_drain(s);
    *first = find_first_bit(s->scanout.dirty, s->scanout.mode.height);
    if (*first >= s->scanout.mode.height) {
        return NULL;
    }
    *end = find_last_bit(s->scanout.dirty, s->scanout.mode.height) + 1;
    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        scan = sgi_mgras_scan_begin(s->engine);
    }
    return scan;
}

/* A frame buffer that holds w by h. */
static void mgras_frame_fit(SGIMgrasState *s, uint32_t w, uint32_t h)
{
    if ((uint64_t)w * h > s->frame_cap) {
        g_free(s->frame);
        s->frame_cap = (size_t)w * h;
        s->frame = g_new0(uint32_t, s->frame_cap);
    }
}

/* The picture is w by h: the scan-out's mode, and every row to compose. */
static void mgras_set_size(SGIMgrasState *s, uint32_t w, uint32_t h)
{
    SGIScanoutMode mode;

    if (w != s->width || h != s->height) {
        mode = s->scanout.mode;
        s->width = mode.width = w;
        s->height = mode.height = h;
        sgi_scanout_set_mode(&s->scanout, &mode);
        sgi_scanout_invalidate_all(&s->scanout);
    }
}

/* After the rows: a size change, the marks made meanwhile, the new mode. */
static void mgras_compose_end(SGIMgrasState *s, IrisMgrasScan *scan, int r,
                              uint32_t w, uint32_t h)
{
    if (!s->gpu_enabled && w && h && (w != s->width || h != s->height)) {
        /* Another size: the whole picture, in a buffer that holds it. */
        mgras_frame_fit(s, w, h);
        r = mgras_scan(s, scan, 0, h, &w, &h);
    }
    sgi_mgras_scan_end(scan);
    qatomic_set(&s->composing, false);
    if (qatomic_xchg(&s->recompose, false)) {
        /* A mark came in meanwhile, and the update will clear the rows. */
        s->redo = true;
        qemu_bh_schedule(s->bh);
    }
    if (r != IRIS_ENGINE_OK || !w || !h) {
        return;
    }
    /* A processor may have changed the timing meanwhile. */
    mgras_set_size(s, w, h);
}

static void mgras_compose_finish(SGIMgrasState *s, MgrasCompose *c)
{
    c->finished = true;
    s->test_composed_rows += c->end - c->first;
    if (s->gpu_enabled && c->r == IRIS_ENGINE_OK) {
        s->cpu_frames++;
    }
    mgras_compose_end(s, c->scan, c->r, c->w, c->h);
}

/* An update that composes takes the one on a pool thread first. */
static void mgras_compose_wait(SGIMgrasState *s)
{
    MgrasCompose *c = s->compose;

    if (c && !c->finished) {
        qemu_event_wait(&c->ran);
        mgras_compose_finish(s, c);
    }
}

/* The CPU picture of an engine with a GPU unit: the whole frame, read back. */
static void mgras_pre_update_gpu(SGIMgrasState *s)
{
    uint32_t w = 0, h = 0;
    int r;

    if (!s->engine || !s->scanout.dirty) {
        return;
    }
    mgras_drain(s);
    if (find_first_bit(s->scanout.dirty, s->scanout.mode.height) >=
        s->scanout.mode.height) {
        return;
    }
    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        r = iris_engine_scanout(s->engine, 0, s->frame, s->frame_cap, &w, &h);
        if (r == IRIS_ENGINE_ERROR && w && h) {
            mgras_frame_fit(s, w, h);
            r = iris_engine_scanout(s->engine, 0, s->frame, s->frame_cap, &w,
                                    &h);
        }
    }
    if (r == IRIS_ENGINE_FAULT) {
        mgras_check_fault(s, r);
    }
    if (r != IRIS_ENGINE_OK || !w || !h) {
        return;
    }
    s->cpu_frames++;
    mgras_set_size(s, w, h);
}

/* Compose the rows marked since the last update; the scan-out resolves them. */
static void mgras_pre_update(void *opaque)
{
    SGIMgrasState *s = opaque;
    unsigned long first, end;
    IrisMgrasScan *scan;
    uint32_t w = 0, h = 0;
    int r;

    mgras_compose_wait(s);
    if (s->gpu_enabled) {
        mgras_pre_update_gpu(s);
        return;
    }
    scan = mgras_compose_begin(s, &first, &end);
    if (!scan) {
        return;
    }
    r = mgras_scan(s, scan, first, end, &w, &h);
    mgras_compose_end(s, scan, r, w, h);
}

static int mgras_compose_job(void *opaque)
{
    MgrasCompose *c = opaque;

    c->r = mgras_scan_rows(c->s, c->scan, c->first, c->end, c->frame, c->cap,
                           &c->w, &c->h);
    qemu_event_set(&c->ran);
    return 0;
}

static void mgras_compose_done(void *opaque, int ret)
{
    MgrasCompose *c = opaque;
    SGIMgrasState *s = c->s;
    bool waited = c->finished;

    if (!waited) {
        mgras_compose_finish(s, c);
    }
    s->compose = NULL;
    if (s->lend_resize) {
        qemu_bh_schedule(s->bh);
    }
    if (waited) {
        if (s->test_mark_after_wait) {
            /* What a processor's access does after the waiter's update. */
            s->test_mark_after_wait = false;
            mgras_rows_dirty(s, 10, 10);
        }
        /* Rows marked since the waiter composed were not: do it now. */
        mgras_pre_update(s);
    }
    c->done(c->done_opaque);
    qemu_event_destroy(&c->ran);
    g_free(c);
}

static void mgras_readback_bh(void *opaque)
{
    mgras_compose_done(opaque, 0);
}

/* The glue's thread: the frame is read; the main loop takes it. */
static void mgras_readback_done(void *opaque, bool ok)
{
    MgrasCompose *c = opaque;

    c->r = ok ? IRIS_ENGINE_OK : IRIS_ENGINE_ERROR;
    qemu_event_set(&c->ran);
    aio_bh_schedule_oneshot(qemu_get_aio_context(), mgras_readback_bh, c);
}

static bool mgras_readback_queue(SGIMgrasState *s, MgrasCompose *c)
{
    QEMU_LOCK_GUARD(&s->engine_lock);
    c->frame = s->frame;
    c->cap = s->frame_cap;
    return sgi_gpu_engine_lend_readback(s->engine_lend, c->frame, c->cap,
                                        &c->w, &c->h, mgras_readback_done, c);
}

/* x-gpu: read the picture back on the glue's thread, no lock held meanwhile. */
static bool mgras_readback_begin(SGIMgrasState *s, void (*done)(void *),
                                 void *done_opaque)
{
    MgrasCompose *c;
    bool queued;

    if (!s->engine || !s->engine_lend || !s->scanout.dirty) {
        return false;
    }
    mgras_drain(s);
    if (find_first_bit(s->scanout.dirty, s->scanout.mode.height) >=
        s->scanout.mode.height) {
        return false;
    }
    c = g_new0(MgrasCompose, 1);
    c->s = s;
    c->done = done;
    c->done_opaque = done_opaque;
    qemu_event_init(&c->ran, false);
    qatomic_set(&s->composing, true);
    s->compose = c;
    queued = mgras_readback_queue(s, c);
    if (!queued && (uint64_t)c->w * c->h > s->frame_cap) {
        mgras_frame_fit(s, c->w, c->h);
        queued = mgras_readback_queue(s, c);
    }
    if (!queued) {
        qatomic_set(&s->composing, false);
        s->compose = NULL;
        qemu_event_destroy(&c->ran);
        g_free(c);
    }
    return queued;
}

/* pre_update on a pool thread, so the compose does not hold the timers. */
static bool mgras_pre_update_async(void *opaque, void (*done)(void *),
                                   void *done_opaque)
{
    SGIMgrasState *s = opaque;
    unsigned long first, end;
    MgrasCompose *c;
    IrisMgrasScan *scan;

    if (s->compose) {
        return false;
    }
    if (s->gpu_enabled) {
        return mgras_readback_begin(s, done, done_opaque);
    }
    scan = mgras_compose_begin(s, &first, &end);
    if (!scan) {
        return false;
    }
    c = g_new0(MgrasCompose, 1);
    *c = (MgrasCompose) {
        .s = s, .scan = scan, .first = first, .end = end,
        .frame = s->frame, .cap = s->frame_cap,
        .done = done, .done_opaque = done_opaque,
    };
    qemu_event_init(&c->ran, false);
    qatomic_set(&s->composing, true);
    s->compose = c;
    thread_pool_submit_aio(mgras_compose_job, c, mgras_compose_done, c);
    return true;
}

static void mgras_resolve_row(void *opaque, unsigned y, uint32_t *dst)
{
    SGIMgrasState *s = opaque;

    if (y < (unsigned)s->height) {
        memcpy(dst, &s->frame[(size_t)y * s->width],
               s->width * sizeof(uint32_t));
    } else {
        memset(dst, 0, s->width * sizeof(uint32_t));
    }
}

/* ---- The lent frame ---- */

/* The lend reaches the engine too, so its calls take the device lock. */
static bool mgras_lend_size(SGIMgrasState *s, uint32_t *w, uint32_t *h)
{
    QEMU_LOCK_GUARD(&s->engine_lock);
    return sgi_gpu_engine_lend_size(s->engine_lend, w, h);
}

static void mgras_lend_resize(SGIMgrasState *s)
{
    uint32_t w, h;

    /* The worker is writing the frame: mgras_compose_done() comes back. */
    if (s->compose) {
        s->lend_resize = true;
        return;
    }
    if (mgras_lend_size(s, &w, &h)) {
        mgras_frame_fit(s, w, h);
        mgras_set_size(s, w, h);
    }
}

/* Before a GPU sample: make the CPU frame if cpu; size the lent one if gpu. */
static void mgras_pre_sample(void *opaque, bool cpu, bool gpu)
{
    SGIMgrasState *s = opaque;

    if (cpu) {
        mgras_pre_update(s);
    }
    /* Lent images are made at the engine's size, given without composing. */
    if (gpu && s->engine) {
        mgras_lend_resize(s);
    }
}

static bool mgras_lend_usable(void *opaque)
{
    SGIMgrasState *s = opaque;

    return s->engine && sgi_gpu_ready(s->gpu) && !sgi_gpu_lost(s->gpu);
}

static DShmCompose mgras_lend_compose(void *opaque, SgiGpuFrame *frame,
                                      void (*done)(void *done_opaque, bool ok),
                                      void *done_opaque)
{
    SGIMgrasState *s = opaque;
    uint64_t generation;
    uint32_t w, h;
    DShmCompose r;

    /* The batches the board has submitted, none of its queue waited for. */
    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        r = sgi_gpu_engine_lend_compose(s->engine_lend, frame, &generation,
                                        done, done_opaque);
    }
    if (r == DSHM_COMPOSE_RESIZING && mgras_lend_size(s, &w, &h) &&
        (w != s->width || h != s->height)) {
        s->lend_resize = true;
        qemu_bh_schedule(s->bh);
    }
    return r;
}

static void mgras_lend_quiesce(void *opaque)
{
    SGIMgrasState *s = opaque;

    sgi_gpu_engine_lend_quiesce(s->engine_lend);
}

static const SgiGpuLendBoard mgras_lend_board = {
    .usable = mgras_lend_usable,
    .compose = mgras_lend_compose,
    .quiesce = mgras_lend_quiesce,
    .pre_sample = mgras_pre_sample,
};

/* ---- Retrace ---- */

/*
 * The kernel's retrace handler acknowledges nothing on the board, and the
 * 0x011040 enable word it programs leaves bit 0 clear, so a retrace is a
 * message sent at every retrace while VC3 enables it, not a level held
 * until an acknowledge. Retrace period and phase are approximate.
 */
static void mgras_retrace(void *opaque)
{
    SGIMgrasState *s = opaque;
    uint32_t vc3;
    int32_t cx, cy;
    bool shown;

    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        vc3 = sgi_mgras_vc3_control(s->engine);
        /* The two coordinates are separate writes: report once a retrace. */
        shown = sgi_mgras_cursor_position(s->engine, &cx, &cy) == 1;
    }
    if (shown) {
        sgi_scanout_cursor_report(&s->scanout, cx, cy);
    } else {
        sgi_scanout_cursor_hide(&s->scanout);
    }

    if (vc3 & MGRAS_VC3_CONTROL_DISPLAY) {
        bool vintr = vc3 & MGRAS_VC3_CONTROL_VINTR;
        bool dest = s->hq_vector_dest_upper || s->hq_vector_dest_lower;

        s->retraces++;
        s->pending |= MGRAS_PENDING_RETRACE;
        if (vintr && dest) {
            mgras_deliver_hq_role(s, true, s->hq_vectors >>
                                  MGRAS_HQ_VECTOR_RETRACE_SHIFT, "retrace");
        } else if (vintr && !s->retrace_no_dest_logged) {
            /* Once per reset: a retrace comes about 60 times a second. */
            s->retrace_no_dest_logged = true;
            qemu_log_mask(LOG_GUEST_ERROR, "sgi-mgras: retrace interrupt "
                          "enabled with no HQ vector destination programmed; "
                          "no packets sent\n");
        }
    }
}

static const SGIHeadOps mgras_scanout_ops = {
    .resolve_row = mgras_resolve_row,
    .pre_update = mgras_pre_update,
    .pre_update_async = mgras_pre_update_async,
    .retrace = mgras_retrace,
};

/*
 * The stream carries the retrace phase as the timer's expiry: restart the
 * epoch one period before it.
 */
static void mgras_retrace_rephase(SGIMgrasState *s, int64_t next)
{
    SGIScanout *so = &s->scanout;
    int64_t period;

    period = sgi_scanout_retrace_time(so, 1) - so->epoch;
    if (period < 0) {
        timer_del(so->retrace_timer);
        return;
    }
    if (next < 0) {
        next = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + period;
    }
    so->frames = 0;
    so->epoch = next - period;
    timer_mod(so->retrace_timer, next);
}

/* ---- The front's registers ---- */

/* Registers that only hold what is written, by slot in plain[], or -1. */
static int mgras_plain_slot(hwaddr off)
{
    switch (off) {
    case 0x011008:
        return 0;
    case 0x011030:
        return 1;
    case 0x011038:
        return 2;
    case 0x011088:
        return 3;
    case 0x040068:
        return 4;
    case 0x040070:
        return 5;
    case 0x040078:
        return 6;
    case 0x040088:
        return 7;
    case 0x040918:
        return 8;
    case 0x040920:
        return 9;
    case 0x040928:
        return 10;
    case 0x060008:
        return 11;
    /* The second-level clear port reads back what was written. */
    case MGRAS_HQ_ENABLE_CLEAR:
        return 89;
    }
    if (!(off & 3)) {
        if (off >= 0x040000 && off <= 0x040030) {
            return 12 + (off - 0x040000) / 4;
        }
        if (off >= 0x061000 && off <= 0x0610fc) {
            return 25 + (off - 0x061000) / 4;
        }
    }
    return -1;
}

/*
 * One MicroLAN bit slot on the board's serial-number chip. The stock IP30
 * PROM and IDE write the low-drive time in bits 19:10 and the sample
 * offset in bits 9:2, wait for bit 1 and take the wire level from bit 0.
 * The slot completes inside the write: real timing is unknown.
 */
static void mgras_nic_slot(SGIMgrasState *s, uint32_t value)
{
    uint32_t pulse = (value >> MGRAS_NIC_PULSE_SHIFT) & 0x3ff;
    uint32_t sample = (value >> MGRAS_NIC_SAMPLE_SHIFT) & 0xff;
    bool level = sgi_onewire_slot(s->nic_bus, pulse, sample);

    s->nic_control = (value & MGRAS_NIC_WRITABLE) | MGRAS_NIC_DONE |
                     (level ? MGRAS_NIC_LEVEL : 0);
}

/* A control value starts or ends a GE11 program download, or rewinds it. */
static void mgras_ge_control_write(SGIMgrasState *s, unsigned int slot,
                                   uint32_t value)
{
    s->ge_active_slot = slot;
    if ((value & ~1u) == MGRAS_GE_LOAD) {
        s->ge_write_ptr[slot] = 0;
        s->ge_read_ptr[slot] = 0;
        s->ge_read_odd[slot] = value & 1;
        s->ge_load_mode[slot] = true;
    } else {
        if (value & MGRAS_GE_REWIND) {
            s->ge_read_ptr[slot] = 0;
        }
        s->ge_load_mode[slot] = false;
    }
}

static void mgras_ge_data_write(SGIMgrasState *s, unsigned int slot,
                                uint32_t value)
{
    uint32_t ptr = s->ge_write_ptr[slot];

    if (!s->ge_load_mode[slot]) {
        return;
    }
    if (ptr >= SGI_MGRAS_GE_WORDS) {
        qemu_log_mask(LOG_UNIMP, "sgi-mgras: GE program download past the "
                      "end of its slot\n");
        return;
    }
    s->ge[slot][ptr] = value;
    s->ge_write_ptr[slot] = ptr + 1;
    s->ge_words[slot] = MAX(s->ge_words[slot], ptr + 1);
}

/* GE readback: word 2p - odd of the active slot, then p moves on. */
static uint32_t mgras_ge_read(SGIMgrasState *s, bool second)
{
    unsigned slot = s->ge_active_slot;
    int64_t idx = 2 * (int64_t)s->ge_read_ptr[slot] - s->ge_read_odd[slot] +
                  second;

    if (!second) {
        s->ge_read_ptr[slot]++;
    }
    return idx >= 0 && idx < s->ge_words[slot] ? s->ge[slot][idx] : 0;
}

/*
 * The DMA-mapping port shares the command FIFO's framing, which the engine
 * takes.
 */
static void mgras_mapping_write(SGIMgrasState *s, unsigned bits, uint64_t val)
{
    mgras_engine_write(s, HQ3_CFIFO_PRIVILEGED, bits, val);
    s->mapping = val;
}

static void mgras_complete_context(SGIMgrasState *s)
{
    s->ready = true;
    s->protocol = 3;
    mgras_sync_cfifo(s);
    s->pending |= MGRAS_PENDING_CONTEXT;
    mgras_update_irq(s);
}

/*
 * A whole packet: a header with one payload word (byte count 4, no inline
 * block) and that word.
 */
static bool mgras_whole_packet(uint64_t word)
{
    uint32_t header = word >> 32;

    return !(header & 0x80000000) && (header & 0xff) == 4;
}

/*
 * The main command port: a context switch's 63 image words, then commands.
 * Before a selection only a whole packet is one (the IP30 PROM's console).
 */
static void mgras_command_write(SGIMgrasState *s, unsigned bits,
                                uint64_t val)
{
    if (s->ready && s->protocol != 1) {
        mgras_engine_write(s, HQ3_CFIFO, bits, val);
    } else if (bits == 32 && s->entry_selected && s->protocol == 1) {
        if (!s->first_ack) {
            mgras_error(s, MGRAS_COMMAND, 4,
                        "context write before first acknowledgement");
            return;
        }
        mgras_engine_write(s, HQ3_CFIFO, 32, val);
        /* The switch completes with the 63rd word: no closing word follows. */
        if (++s->context_words == MGRAS_CONTEXT_WORDS) {
            mgras_complete_context(s);
        }
    } else if (bits == 64 && !s->entry_selected) {
        if (mgras_whole_packet(val)) {
            mgras_engine_write(s, HQ3_CFIFO, 64, val);
        }
    } else if (bits == 32) {
        mgras_error(s, MGRAS_COMMAND, 4, "context write in invalid state");
    } else {
        mgras_error(s, MGRAS_COMMAND, bits / 8, "unsupported context width");
    }
}

static void mgras_select_write(SGIMgrasState *s, unsigned bits, uint64_t val)
{
    if (bits != 32 || val != MGRAS_SELECT_ENTRY || !s->context_word_written) {
        mgras_error(s, MGRAS_SELECT, bits / 8, "invalid HQ entry");
        return;
    }
    /* Close the port first: a store after the switch is a context word. */
    qatomic_set(&s->cfifo_open, false);
    mgras_engine_write(s, HQ3_CONTEXT_SWITCH, 32, 0);
    s->entry = val;
    s->entry_selected = true;
    s->protocol = 1;
    mgras_sync_cfifo(s);
    s->first_ack = s->second_ack = false;
    s->context_words = 0;
    s->pending |= MGRAS_PENDING_FLAGS;
    mgras_update_irq(s);
}

/* The display bus slot 11, which the kernel probes for an I2C device. */
#define MGRAS_DCB_I2C 0x072c00

/* The option window: the engine offers a slot it has no device for. */
static hwaddr mgras_bus_addr(uint32_t dev, uint32_t crs, uint32_t width)
{
    return MGRAS_DCB + dev * 0x400 + crs * 0x80 + ((width & 3) << 3);
}

static int mgras_bus_read(void *user, uint32_t dev, uint32_t crs,
                          uint32_t width, uint32_t *data)
{
    SGIMgrasState *s = user;
    hwaddr addr = mgras_bus_addr(dev, crs, width);

    if (width != 1 || !sgi_mgras_option_window_claims(addr)) {
        return 0;
    }
    if (s->option_window_ops) {
        *data = s->option_window_ops->read(s->option_window_opaque, addr);
        return 1;
    }
    if (addr == SGI_MGRAS_OPTION_ID) {
        *data = 0xff;
        return 1;
    }
    return 0;
}

static int mgras_bus_write(void *user, uint32_t dev, uint32_t crs,
                           uint32_t width, uint32_t data)
{
    SGIMgrasState *s = user;
    hwaddr addr = mgras_bus_addr(dev, crs, width);

    if (width != 1 || !s->option_window_ops ||
        !sgi_mgras_option_window_claims(addr)) {
        return 0;
    }
    s->option_window_ops->write(s->option_window_opaque, addr, data);
    return 1;
}

/* x-test-option-window: a board that keeps one byte a slot, for the qtests. */
#define MGRAS_OPTION_BLOCK_A 0x072808

static unsigned mgras_test_option_slot(hwaddr addr)
{
    return (addr >> 10) & 0xf;
}

static uint8_t mgras_test_option_read(void *opaque, hwaddr addr)
{
    SGIMgrasState *s = opaque;

    return s->test_option[mgras_test_option_slot(addr)];
}

static void mgras_test_option_write(void *opaque, hwaddr addr, uint8_t value)
{
    SGIMgrasState *s = opaque;

    s->test_option[mgras_test_option_slot(addr)] = value;
}

#define MGRAS_OPTION_BLOCK_B 0x073808

/* Frames of option block B's variants: every format, a clip, a decimation. */
static const struct {
    SGIOverlayFormat format;
    uint32_t width, height, stride, depth;
    SGIOverlayScale scale;
    uint32_t left, right, top, bottom;
    int32_t src_x, src_y;
    uint32_t num, den;
} mgras_test_video[] = {
    { SGI_OVERLAY_B8G8R8, 40, 6, 123, 0, SGI_OVERLAY_CROP,
      3, 59, 2, 9, -4, 1, 2, 1 },
    { SGI_OVERLAY_CBYCRY8, 40, 6, 83, 0, SGI_OVERLAY_NEAREST,
      10, 90, 4, 14, 0, 0, 1, 1 },
    { SGI_OVERLAY_YUV422P, 40, 6, 82, 8, SGI_OVERLAY_NEAREST,
      20, 30, 6, 16, 0, 0, 1, 1 },
    { SGI_OVERLAY_YUV422P, 728, 2, 1460, 10, SGI_OVERLAY_NEAREST,
      0, 364, 20, 40, 0, 0, 1, 1 },
    { SGI_OVERLAY_X8R8G8B8, 16, 4, 70, 0, SGI_OVERLAY_CROP,
      100, 140, 60, 70, 0, 0, 1, 1 },
};
#define MGRAS_TEST_VIDEOS ARRAY_SIZE(mgras_test_video)

/* Y, Cb and Cr (or the packed pixels) of one test frame, filled once. */
static uint8_t mgras_test_planes[MGRAS_TEST_VIDEOS][3][4096];

static void mgras_test_video_fill(void)
{
    static bool filled;
    uint32_t seed = 12345;

    if (filled) {
        return;
    }
    filled = true;
    for (unsigned i = 0; i < MGRAS_TEST_VIDEOS; i++) {
        for (unsigned p = 0; p < 3; p++) {
            for (unsigned b = 0; b < 4096; b++) {
                seed = seed * 1664525 + 1013904223;
                mgras_test_planes[i][p][b] = seed >> 24;
            }
            /* Planar samples are 16-bit words of 8 or 10 significant bits. */
            if (mgras_test_video[i].format == SGI_OVERLAY_YUV422P) {
                for (unsigned b = 1; b < 4096; b += 2) {
                    mgras_test_planes[i][p][b] &=
                        mgras_test_video[i].depth == 8 ? 0 : 3;
                }
            }
        }
    }
}

static void mgras_test_video_window(SGIOverlayWindow *win, unsigned i)
{
    *win = (SGIOverlayWindow) {
        .enable = true,
        .left = mgras_test_video[i].left, .right = mgras_test_video[i].right,
        .top = mgras_test_video[i].top, .bottom = mgras_test_video[i].bottom,
        .scale = mgras_test_video[i].scale,
        .src_x = mgras_test_video[i].src_x, .src_y = mgras_test_video[i].src_y,
        .scale_num = mgras_test_video[i].num,
        .scale_den = mgras_test_video[i].den,
        .frame = {
            .format = mgras_test_video[i].format,
            .width = mgras_test_video[i].width,
            .height = mgras_test_video[i].height,
            .stride = mgras_test_video[i].stride,
            .depth = mgras_test_video[i].depth,
            .data = mgras_test_planes[i][0],
            .cb = mgras_test_planes[i][1], .cr = mgras_test_planes[i][2],
            .generation = 1,
        },
    };
}

/*
 * A nonzero: a 2x2 0x112233 window at 0, 0; with B at v, test frame v - 1
 * (1 to 5) or the first three together (6).
 */
static void mgras_test_overlay_get(void *opaque, SGIOverlayWindow *win)
{
    static const uint32_t px[4] = { 0x112233, 0x112233, 0x112233, 0x112233 };
    SGIMgrasState *s = opaque;
    unsigned variant = s->test_option[
        mgras_test_option_slot(MGRAS_OPTION_BLOCK_B)];
    bool on = s->test_option[mgras_test_option_slot(MGRAS_OPTION_BLOCK_A)];

    if (variant && on) {
        mgras_test_video_fill();
        if (variant > MGRAS_TEST_VIDEOS) {
            for (unsigned i = 0; i < SGI_OVERLAY_WINDOWS; i++) {
                mgras_test_video_window(&win[i], i);
            }
        } else {
            mgras_test_video_window(&win[0], variant - 1);
        }
        return;
    }
    win[0] = (SGIOverlayWindow) {
        .enable = on,
        .right = 2, .bottom = 2,
        .frame = { .format = SGI_OVERLAY_X8R8G8B8, .width = 2, .height = 2,
                   .stride = 8, .data = px },
    };
}

static const SGIMgrasOptionWindowOps mgras_test_option_ops = {
    .read = mgras_test_option_read,
    .write = mgras_test_option_write,
};

static uint32_t mgras_selected_re(SGIMgrasState *s)
{
    return mgras_engine_read(s, 0x7c000 + (MGRAS_RSS_RE_SELECT << 2), 32) & 3;
}

static uint64_t mgras_engine_flags(SGIMgrasState *s)
{
    uint64_t v = mgras_engine_read(s, HQ3_SET_FLAGS, 32);

    return (v & ~(uint64_t)HQ3_FLAGS_INTERNAL) |
           (qatomic_read(&s->flag_shadow) & HQ3_FLAGS_INTERNAL);
}

/* The engine's offset for an access the front passes on, or -1. */
static int64_t mgras_forward(hwaddr addr)
{
    switch (addr) {
    case MGRAS_STATUS:
        return 0x70000;
    case MGRAS_GIOSTATUS:
        return 0x70100;
    case MGRAS_DMABUSY:
        return 0x70104;
    case MGRAS_FIFO:
        return HQ3_CFIFO;
    case MGRAS_VIDEO_DMA:
        return 0x81010;
    case MGRAS_GE_READBACK_HI:
        return HQ3_GE_READBACK_HI;
    case MGRAS_GE_READBACK_LO:
        return HQ3_GE_READBACK_LO;
    }
    /* The display control bus is the engine's, at HQ3 0x60000. */
    if (addr >= MGRAS_DCB && addr < MGRAS_DCB_END) {
        return 0x60000 + (addr - MGRAS_DCB);
    }
    if (addr >= MGRAS_RASTER && addr < MGRAS_RASTER_END) {
        return 0x7c000 + (addr - MGRAS_RASTER);
    }
    if (addr >= MGRAS_UCODE && addr < MGRAS_UCODE_END) {
        return 0x40000 + (addr - MGRAS_UCODE);
    }
    return -1;
}

/*
 * The access widths IRIX uses, from the captures the board was modelled on.
 * Any other width is an error the widget reports, as a bus error is: why,
 * or NULL if the access is one the board takes.
 */
static const char *mgras_bad_width(hwaddr addr, unsigned size, bool write)
{
    static const hwaddr byte_read[] = {
        0x073c08, 0x071208, 0x071c88, 0x071308, 0x073c88, 0x071708,
        0x072488, 0x071910, 0x071988,
    };
    static const hwaddr byte_write[] = {
        0x073c08, 0x073c88, 0x072008, 0x071c88, 0x071811, 0x071910,
        0x071988, 0x071c08, 0x071d08, 0x070d88,
    };
    static const hwaddr half_read[] = { 0x0720b0, 0x072190, 0x071810 };
    static const hwaddr half_write[] = { 0x070c30, 0x072190, 0x071810,
                                         0x071890 };
    const hwaddr *list = size == 1 ? (write ? byte_write : byte_read) :
                                     (write ? half_write : half_read);
    size_t n = size == 1 ? (write ? ARRAY_SIZE(byte_write) :
                            ARRAY_SIZE(byte_read)) :
                           (write ? ARRAY_SIZE(half_write) :
                            ARRAY_SIZE(half_read));

    if (size != 1 && size != 2 && size != 4 && size != 8) {
        return write ? "unsupported or unaligned write" :
                       "unsupported read width";
    }
    /* Bytes to the option window and the I2C slot go to the display bus. */
    if (size == 1 && (sgi_mgras_option_window_claims(addr) ||
                      (addr >= MGRAS_DCB_I2C &&
                       addr < MGRAS_DCB_I2C + SGI_MGRAS_OPTION_BLOCK_SIZE))) {
        return NULL;
    }
    if (write && (addr & (size - 1))) {
        return "unsupported or unaligned write";
    }
    if ((addr == 0x071c88 && size != 1) || (addr == 0x071e00 && size != 4) ||
        (addr == 0x071d80 && size != 4) || (addr == 0x070c30 && size != 2) ||
        (addr == 0x070d18 && size != 4)) {
        return write ? "unsupported register write width" :
                       "unsupported register read width";
    }
    if (size == 1 || size == 2) {
        for (size_t i = 0; i < n; i++) {
            if (list[i] == addr) {
                return NULL;
            }
        }
        return size == 1 ? (write ? "unsupported byte write" :
                            "unsupported byte read") :
                           (write ? "unsupported halfword write" :
                            "unsupported halfword read");
    }
    return NULL;
}

/* The identity words; their inputs are fixed once the board is realized. */
static uint64_t mgras_id_word(SGIMgrasState *s, hwaddr addr, unsigned size)
{
    uint32_t v;

    if (addr == 0x000004) {
        return (s->revision << 28) | (s->part << 12) |
               (s->manufacturer << 1) | 1;
    }
    v = (uint32_t)(s->board->hq_revision & 0xf) << 28 |
        (s->part & 0xffff) << 12 | (s->manufacturer & 0x7ff) << 1 | 1;
    return size == 8 ? (uint64_t)v << 32 : v;
}

static uint64_t mgras_read(SGIMgrasState *s, hwaddr addr, unsigned size)
{
    unsigned bits = size * 8;
    int64_t fwd;
    int slot;

    switch (addr) {
    /* The reserved halves of the 64-bit widget register slots. */
    case 0x000020:
    case 0x008000:
    case MGRAS_RETRACE_ACK:
    case 0x020038:
    case 0x020044:
    case MGRAS_FIFOSTATUS:
        return 0;
    /*
     * A 32-bit load here returns a widget identification word. The IRIX
     * kernel takes the HQ revision from bits 31:28; the stock IP30 IDE's
     * board probe accepts the board only when bits 27:12 are the part and
     * bits 11:1 the manufacturer. A 64-bit read keeps the low word at zero.
     */
    case 0x000000:
    case 0x000004:
        return mgras_id_word(s, addr, size);
    case 0x000024:
        return s->control;
    case 0x000030:
    case 0x000034:
        return s->int_dest_upper;
    case 0x000038:
    case 0x00003c:
        return s->int_dest_lower;
    case MGRAS_CONTEXT_WORD:
        return s->context_word;
    case MGRAS_PENDING:
        return s->pending | s->status_extra;
    case MGRAS_ENABLE_SET:
        return s->irq_mask;
    case MGRAS_HQ_ENABLE:
        return s->hq_enable;
    case MGRAS_VECTOR_DEST_UPPER:
        return s->hq_vector_dest_upper;
    case MGRAS_VECTOR_DEST_LOWER:
        return s->hq_vector_dest_lower;
    case MGRAS_VECTORS:
        return s->hq_vectors;
    /* Without a fitted record the wire reads low and every slot is done. */
    case MGRAS_NIC:
        return s->board_record ? s->nic_control : MGRAS_NIC_DONE;
    case MGRAS_FLAGS_SET:
    case MGRAS_FLAGS_CLEAR:
        return mgras_engine_flags(s);
    case MGRAS_GE_READ_1:
    case MGRAS_GE_READ_2:
        return mgras_ge_read(s, addr == MGRAS_GE_READ_2);
    /*
     * Bits 7:4 RE4 revision, 3:2 the selected RE, 1:0 RE count less one; the
     * rest is approximated.
     */
    case MGRAS_RE_STATUS:
        return 0x100 | (s->board->re4_revision & 0xf) << 4 |
               (mgras_selected_re(s) & 3) << 2 | (s->board->re_count - 1);
    /*
     * The RDRAM data port answers one fixed word for each RE the board has
     * (accepted by the kernel's per-RE setup).
     */
    case MGRAS_RDRAM_DATA:
        return mgras_selected_re(s) < s->board->re_count ? 0x8 : 0;
    /* No kernel routine reads this; the value is an approximation. */
    case MGRAS_COMMAND:
        return s->ready ? 0xf400 : 0;
    case MGRAS_MAPPING:
        return bits == 64 ? s->mapping : (uint32_t)s->mapping;
    case MGRAS_SELECT:
        return s->entry;
    }
    fwd = mgras_forward(addr);
    if (fwd >= 0) {
        return mgras_engine_read(s, fwd, bits);
    }
    slot = mgras_plain_slot(addr);
    if (slot >= 0) {
        return qatomic_read(&s->plain[slot]);
    }
    mgras_error(s, addr, size, "unsupported read");
    return 0;
}

static void mgras_write(SGIMgrasState *s, hwaddr addr, uint64_t value,
                        unsigned size)
{
    unsigned bits = size * 8;
    uint32_t v = value;
    int64_t fwd;
    int slot;

    /* The front's own registers are 32-bit: other widths are ignored. */
    if (bits != 32 && addr != MGRAS_COMMAND && addr != MGRAS_MAPPING &&
        addr != MGRAS_SELECT && mgras_forward(addr) < 0 &&
        addr != MGRAS_GE_CTRL_A && addr != MGRAS_GE_CTRL_B &&
        addr != MGRAS_GE_DATA_A && addr != MGRAS_GE_DATA_B &&
        addr != MGRAS_RE_STATUS) {
        qemu_log_mask(LOG_UNIMP, "sgi-mgras: %u-bit write to 0x%06"
                      HWADDR_PRIx "; ignored\n", bits, addr);
        return;
    }
    switch (addr) {
    case 0x000000:
    case 0x000020:
    case 0x000004:
        return;
    case 0x000024:
        s->control = v;
        return;
    case 0x000030:
    case 0x000034:
        s->int_dest_upper = v;
        return;
    case 0x000038:
    case 0x00003c:
        s->int_dest_lower = v;
        return;
    case MGRAS_CONTEXT_WORD:
        s->context_word = v;
        s->context_word_written = true;
        return;
    case MGRAS_PENDING:
        s->status_extra = v;
        return;
    case MGRAS_ACK:
        s->pending &= ~v;
        if (v & MGRAS_PENDING_FLAGS) {
            s->first_ack = true;
        }
        if (v & MGRAS_PENDING_CONTEXT) {
            s->second_ack = true;
        }
        /* The swap the engine reported is served. */
        if (v & MGRAS_PENDING_SWAP) {
            mgras_engine_write(s, HQ3_CLEAR_FLAGS, 32, HQ3_FLAG_CP0);
        }
        mgras_update_irq(s);
        return;
    /* A set port and a clear port for one enable word, inferred from use. */
    case MGRAS_ENABLE_SET:
        s->irq_mask |= v;
        mgras_update_irq(s);
        return;
    case MGRAS_ENABLE_CLEAR:
        s->irq_mask &= ~v;
        s->error = 0;
        s->pending &= ~MGRAS_PENDING_ERROR;
        mgras_update_irq(s);
        return;
    /*
     * Approximation: the empty FIFO is always below any mark, so low-water
     * rises with its enable; 0x011058 (inferred) clears source and enable.
     */
    case MGRAS_HQ_ENABLE:
        if ((v & ~s->hq_enable) & MGRAS_HQ_ENABLE_LOWATER) {
            s->pending |= MGRAS_PENDING_LOWATER;
        }
        s->hq_enable = v;
        mgras_update_irq(s);
        return;
    case MGRAS_HQ_ENABLE_CLEAR:
        s->plain[mgras_plain_slot(addr)] = v;
        if ((v & s->hq_enable) & MGRAS_HQ_ENABLE_LOWATER) {
            s->pending &= ~MGRAS_PENDING_LOWATER;
        }
        s->hq_enable &= ~v;
        mgras_update_irq(s);
        return;
    case MGRAS_VECTOR_DEST_UPPER:
        s->hq_vector_dest_upper = v;
        return;
    case MGRAS_VECTOR_DEST_LOWER:
        s->hq_vector_dest_lower = v;
        return;
    case MGRAS_VECTORS:
        s->hq_vectors = v;
        return;
    case MGRAS_NIC:
        if (s->board_record) {
            mgras_nic_slot(s, v);
        }
        return;
    case MGRAS_RETRACE_ACK:
        return;
    /* A write to the status register is accepted and ignored. */
    case MGRAS_STATUS:
        return;
    case MGRAS_FLAGS_SET:
    case MGRAS_FLAGS_CLEAR:
        mgras_engine_write(s, addr == MGRAS_FLAGS_SET ? HQ3_SET_FLAGS :
                           HQ3_CLEAR_FLAGS, 32, v & ~HQ3_FLAGS_INTERNAL);
        if (addr == MGRAS_FLAGS_SET) {
            qatomic_or(&s->flag_shadow, v & HQ3_FLAGS_INTERNAL);
        } else {
            qatomic_and(&s->flag_shadow, ~(v & HQ3_FLAGS_INTERNAL));
            /* A cleared fence flag drops the last transfer's source too. */
            if (v & HQ3_FLAG_DMA_DONE) {
                s->dma_done = false;
                s->pending &= ~MGRAS_PENDING_DMA;
                mgras_update_irq(s);
            }
        }
        return;
    case MGRAS_RE_STATUS:
        mgras_engine_write(s, 0x7c000 + (MGRAS_RE_STATUS - MGRAS_RASTER), 32,
                           v);
        return;
    case MGRAS_COMMAND:
        mgras_command_write(s, bits, value);
        return;
    case MGRAS_MAPPING:
        mgras_mapping_write(s, bits, value);
        return;
    case MGRAS_SELECT:
        mgras_select_write(s, bits, value);
        return;
    case MGRAS_GE_CTRL_A:
    case MGRAS_GE_CTRL_B:
        mgras_ge_control_write(s, addr == MGRAS_GE_CTRL_B, v);
        return;
    case MGRAS_GE_DATA_A:
    case MGRAS_GE_DATA_B:
        mgras_ge_data_write(s, addr == MGRAS_GE_DATA_B, v);
        return;
    }
    fwd = mgras_forward(addr);
    if (fwd >= 0) {
        mgras_engine_write(s, fwd, bits, value);
        return;
    }
    slot = mgras_plain_slot(addr);
    if (slot >= 0) {
        qatomic_set(&s->plain[slot], v);
        if (addr == 0x040000) {
            mgras_engine_write(s, HQ3_CFIFO_HIGH_MARK, 32, v);
        } else if (addr == 0x040008) {
            mgras_engine_write(s, HQ3_CFIFO_LOW_MARK, 32, v);
        }
        return;
    }
    mgras_error(s, addr, size, "unsupported write");
}

/*
 * The processor interface counts stores into the command-port page; the
 * shell takes each before returning, so the credit goes back at once.
 */
static void mgras_return_credit(SGIMgrasState *s)
{
    Object *node = sgi_pi_gfx_store_source() ?: s->pi;

    if (!node) {
        if (!s->pi_unlinked_logged) {
            s->pi_unlinked_logged = true;
            qemu_log_mask(LOG_UNIMP, "sgi-mgras: no pi link; graphics "
                          "credits are not returned\n");
        }
        return;
    }
    if (node == s->pi && s->pi_return_credits) {
        s->pi_return_credits(node, s->pi_widget, 1);
        return;
    }
    sgi_pi_gfx_return_credits(node, SGI_XIO_BOARD(s)->slot, 1);
}

static void mgras_trace_read(uint64_t sequence, hwaddr addr, uint64_t value,
                             unsigned size)
{
    trace_sgi_mgras_mmio(sequence, addr, value, size, false);
    if (addr != MGRAS_COMMAND && addr != MGRAS_MAPPING) {
        trace_sgi_mgras_control_mmio(sequence, addr, value, size, false);
    }
}

/*
 * Status and flag reads act at once (manual page), so they need no pump.
 * An inline engine runs its work in the call and needs the BQL.
 */
static bool mgras_read_is_lockless(SGIMgrasState *s, hwaddr addr,
                                   unsigned size)
{
    switch (addr) {
    case MGRAS_STATUS:
    case MGRAS_FIFOSTATUS:
    case MGRAS_FLAGS_SET:
    case MGRAS_FLAGS_CLEAR:
    case MGRAS_GIOSTATUS:
    case MGRAS_DMABUSY:
        return !s->engine_inline && !mgras_bad_width(addr, size, false);
    }
    return false;
}

/*
 * Answer such a read with no BQL, pump or clock read, else false. Events
 * waiting before or after the read, or a refusal, send it to the BQL.
 */
static bool mgras_poll(SGIMgrasState *s, hwaddr addr, unsigned size,
                       uint64_t *value)
{
    bool flags = addr == MGRAS_FLAGS_SET || addr == MGRAS_FLAGS_CLEAR;
    int64_t off = flags ? HQ3_SET_FLAGS : mgras_forward(addr);
    unsigned bits = flags ? 32 : size * 8;
    uint64_t v = 0;
    bool ok = false;
    int r = IRIS_ENGINE_OK;

    /* The handle is only touched in the lock: unrealize clears it there. */
    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        if (s->engine && !iris_engine_events_pending(s->engine)) {
            if (off >= 0) {
                r = iris_engine_read(s->engine, off, bits, &v);
            }
            ok = r == IRIS_ENGINE_OK && !iris_engine_events_pending(s->engine);
        }
    }
    if (r != IRIS_ENGINE_OK) {
        qatomic_inc(&s->test_refused);
    }
    if (!ok) {
        return false;
    }
    if (flags) {
        v = (v & ~(uint64_t)HQ3_FLAGS_INTERNAL) |
            (qatomic_read(&s->flag_shadow) & HQ3_FLAGS_INTERNAL);
    }
    *value = v;
    return true;
}

/*
 * A slot whose store only sets plain[]. 0x040000 and 0x040008 also move the
 * engine's FIFO marks and 0x011058 clears enable bits, so they keep the BQL.
 */
static int mgras_fast_slot(hwaddr addr)
{
    if (addr == 0x040000 || addr == 0x040008 ||
        addr == MGRAS_HQ_ENABLE_CLEAR) {
        return -1;
    }
    return mgras_plain_slot(addr);
}

/* The shell's own words: plain slots and the identity, false if not one. */
static bool mgras_read_own(SGIMgrasState *s, hwaddr addr, unsigned size,
                           uint64_t *value)
{
    int slot;

    if (addr == 0x000000 || addr == 0x000004) {
        if (mgras_bad_width(addr, size, false)) {
            return false;
        }
        *value = mgras_id_word(s, addr, size);
        return true;
    }
    slot = size == 4 ? mgras_fast_slot(addr) : -1;
    if (slot < 0) {
        return false;
    }
    *value = qatomic_read(&s->plain[slot]);
    return true;
}

/* The sequence number is a shared atomic: take one only if a trace reads it. */
static bool mgras_mmio_trace_on(void)
{
    return trace_event_get_state_backends(TRACE_SGI_MGRAS_MMIO) ||
           trace_event_get_state_backends(TRACE_SGI_MGRAS_CONTROL_MMIO);
}

static MemTxResult mgras_mmio_read_locked(void *opaque, hwaddr addr,
                                          uint64_t *data, unsigned size)
{
    SGIMgrasState *s = opaque;
    uint64_t value;
    uint64_t sequence = qatomic_fetch_inc(&s->trace_sequence);
    const char *why;

    if (!sgi_head_work_enter()) {
        *data = 0;
        return MEMTX_ACCESS_ERROR;
    }
    why = mgras_bad_width(addr, size, false);
    if (addr == MGRAS_CMAP1_REVISION && size == 1 && s->option_window_ops) {
        /* A video board on the option window clears bit 7: option fitted. */
        value = mgras_read(s, addr, size) & ~0x80ull;
    } else if (why) {
        mgras_error(s, addr, size, why);
        value = 0;
    } else {
        /* A status read sees finished work and the interrupts it raised. */
        mgras_pump(s);
        value = mgras_read(s, addr, size);
    }
    sgi_head_work_leave();
    mgras_trace_read(sequence, addr, value, size);
    *data = value;
    return MEMTX_OK;
}

static MemTxResult mgras_mmio_read(void *opaque, hwaddr addr, uint64_t *data,
                                   unsigned size, MemTxAttrs attrs)
{
    SGIMgrasState *s = opaque;
    bool done;

    if (s->lockless_plain && !bql_locked() &&
        mgras_read_own(s, addr, size, data)) {
        if (!sgi_head_work_enter()) {
            *data = 0;
            return MEMTX_ACCESS_ERROR;
        }
        sgi_head_work_leave();
        qatomic_set(&s->test_fast_plain,
                    qatomic_read(&s->test_fast_plain) + 1);
        if (mgras_mmio_trace_on()) {
            mgras_trace_read(qatomic_fetch_inc(&s->trace_sequence), addr,
                             *data, size);
        }
        return MEMTX_OK;
    }
    if (!bql_locked() && mgras_read_is_lockless(s, addr, size)) {
        if (!sgi_head_work_enter()) {
            *data = 0;
            return MEMTX_ACCESS_ERROR;
        }
        done = mgras_poll(s, addr, size, data);
        sgi_head_work_leave();
        if (done) {
            /* Only a test reads it, and a lost count under two vCPUs is fine. */
            qatomic_set(&s->test_fast_polls,
                        qatomic_read(&s->test_fast_polls) + 1);
            mgras_trace_read(qatomic_fetch_inc(&s->trace_sequence), addr,
                             *data, size);
            return MEMTX_OK;
        }
    }
    BQL_LOCK_GUARD();
    s->test_slow_accesses++;
    return mgras_mmio_read_locked(opaque, addr, data, size);
}

static void mgras_trace_write(uint64_t sequence, hwaddr addr, uint64_t value,
                              unsigned size)
{
    trace_sgi_mgras_mmio(sequence, addr, value, size, true);
    if (addr != MGRAS_COMMAND && addr != MGRAS_MAPPING) {
        trace_sgi_mgras_control_mmio(sequence, addr, value, size, true);
    }
}

/*
 * Only a command word with room stages (mgras.rst, "Display lists"); every
 * other store keeps the BQL. A counted store arrives through the Hub with it.
 */
static bool mgras_store_is_lockless(SGIMgrasState *s, hwaddr addr,
                                    unsigned size)
{
    return (addr == MGRAS_FIFO || addr == MGRAS_COMMAND) &&
           !s->engine_inline && !mgras_bad_width(addr, size, true);
}

/* False on a full queue or any error: the BQL path repeats the store. */
static bool mgras_store(SGIMgrasState *s, hwaddr addr, uint64_t value,
                        unsigned size)
{
    bool tried = false;
    int r = IRIS_ENGINE_FAULT;

    /* The handle is only touched in the lock: unrealize clears it there. */
    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        if (s->engine && (addr == MGRAS_FIFO || qatomic_read(&s->cfifo_open))) {
            tried = true;
            r = iris_engine_write(s->engine, HQ3_CFIFO, size * 8, value);
            if (r == IRIS_ENGINE_OK) {
                /* Numbered in the engine's order. */
                mgras_trace_write(qatomic_fetch_inc(&s->trace_sequence), addr,
                                  value, size);
            }
        }
    }
    if (tried && r != IRIS_ENGINE_OK && r != IRIS_ENGINE_BUSY) {
        qatomic_inc(&s->test_refused);
    }
    return r == IRIS_ENGINE_OK;
}

static MemTxResult mgras_mmio_write(void *opaque, hwaddr addr,
                                    uint64_t value, unsigned size,
                                    MemTxAttrs attrs)
{
    SGIMgrasState *s = opaque;
    bool counted = sgi_pi_gfx_store_counted();
    bool done;
    uint64_t sequence;
    const char *why;
    int slot;

    if (!counted && !bql_locked() && mgras_store_is_lockless(s, addr, size)) {
        if (!sgi_head_work_enter()) {
            return MEMTX_ACCESS_ERROR;
        }
        done = mgras_store(s, addr, value, size);
        sgi_head_work_leave();
        if (done) {
            qatomic_set(&s->test_fast_stores,
                        qatomic_read(&s->test_fast_stores) + 1);
            return MEMTX_OK;
        }
    }
    slot = counted || !s->lockless_plain || size != 4 ? -1 :
           mgras_fast_slot(addr);
    if (slot >= 0 && !bql_locked() && !mgras_bad_width(addr, size, true)) {
        if (!sgi_head_work_enter()) {
            return MEMTX_ACCESS_ERROR;
        }
        qatomic_set(&s->plain[slot], value);
        sgi_head_work_leave();
        qatomic_set(&s->test_fast_plain,
                    qatomic_read(&s->test_fast_plain) + 1);
        if (mgras_mmio_trace_on()) {
            mgras_trace_write(qatomic_fetch_inc(&s->trace_sequence), addr,
                              value, size);
        }
        return MEMTX_OK;
    }
    BQL_LOCK_GUARD();
    s->test_slow_accesses++;
    if (addr == MGRAS_FIFO || addr == MGRAS_COMMAND) {
        s->test_slow_stores++;
    }
    sequence = qatomic_fetch_inc(&s->trace_sequence);
    mgras_trace_write(sequence, addr, value, size);
    if (!sgi_head_work_enter()) {
        return MEMTX_ACCESS_ERROR;
    }
    why = mgras_bad_width(addr, size, true);
    if (why) {
        mgras_error(s, addr, size, why);
    } else {
        mgras_write(s, addr, value, size);
    }
    if (counted) {
        mgras_return_credit(s);
    }
    /* Inline, the store ran in the call: what it raised goes out now. */
    if (s->engine_inline) {
        mgras_pump(s);
    }
    sgi_head_work_leave();
    return MEMTX_OK;
}

static const MemoryRegionOps mgras_ops = {
    .read_with_attrs = mgras_mmio_read,
    .write_with_attrs = mgras_mmio_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 },
    /* Preserve 64-bit FIFO words instead of splitting them into callbacks. */
    .impl = { .min_access_size = 1, .max_access_size = 8 },
};

/*
 * The command-port page, its own region so its stores can be posted; the
 * handlers are the aperture's at the page offset.
 */
#define MGRAS_COMMAND_PAGE (MGRAS_COMMAND & ~0xfffu)
#define MGRAS_COMMAND_PAGE_SIZE 0x1000

static MemTxResult mgras_command_page_read(void *opaque, hwaddr addr,
                                           uint64_t *data, unsigned size,
                                           MemTxAttrs attrs)
{
    return mgras_mmio_read(opaque, MGRAS_COMMAND_PAGE + addr, data, size,
                           attrs);
}

static MemTxResult mgras_command_page_write(void *opaque, hwaddr addr,
                                            uint64_t value, unsigned size,
                                            MemTxAttrs attrs)
{
    return mgras_mmio_write(opaque, MGRAS_COMMAND_PAGE + addr, value, size,
                            attrs);
}

static const MemoryRegionOps mgras_command_page_ops = {
    .read_with_attrs = mgras_command_page_read,
    .write_with_attrs = mgras_command_page_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 },
    .impl = { .min_access_size = 1, .max_access_size = 8 },
};

/* ---- Reset, realize and migration ---- */

/*
 * A link reset from the Crossbow port; the IRIX graphics driver sends one at
 * start-up (inferred from the shipped kernels). Taken as a full reset, an
 * approximation.
 */
static void mgras_link_reset(void *opaque, int line, int level)
{
    SGIMgrasState *s = opaque;

    if (level) {
        device_cold_reset(DEVICE(s));
    }
}

static void mgras_reset_enter(Object *obj, ResetType type)
{
    SGIMgrasClass *mc = SGI_MGRAS_GET_CLASS(obj);
    SGIMgrasState *s = SGI_MGRAS(obj);

    if (mc->parent_phases.enter) {
        mc->parent_phases.enter(obj, type);
    }
    s->control = s->int_dest_upper = s->int_dest_lower = 0;
    s->context_word = s->entry = s->pending = s->status_extra = 0;
    s->irq_mask = s->hq_enable = 0;
    s->dma_done = false;
    s->context_word_written = false;
    s->hq_vector_dest_upper = s->hq_vector_dest_lower = s->hq_vectors = 0;
    memset(s->plain, 0, sizeof(s->plain));
    s->mapping = 0;
    qatomic_set(&s->flag_shadow, 0);
    /* An idle master reads done; its reset value is unmeasured. */
    s->nic_control = MGRAS_NIC_DONE;
    s->error = s->error_addr = s->error_width = 0;
    s->entry_selected = s->first_ack = s->second_ack = s->ready = false;
    s->protocol = s->context_words = 0;
    mgras_sync_cfifo(s);
    s->lowater_asserted = s->general_asserted = s->error_asserted = false;
    s->retrace_no_dest_logged = false;
    for (int slot = 0; slot < 2; slot++) {
        memset(s->ge[slot], 0, sizeof(uint32_t) * SGI_MGRAS_GE_WORDS);
        s->ge_write_ptr[slot] = s->ge_read_ptr[slot] = s->ge_words[slot] = 0;
        s->ge_read_odd[slot] = s->ge_load_mode[slot] = false;
    }
    s->ge_active_slot = 0;
    s->retraces = 0;
    s->irq_level = false;
}

static void mgras_reset_hold(Object *obj, ResetType type)
{
    SGIMgrasClass *mc = SGI_MGRAS_GET_CLASS(obj);
    SGIMgrasState *s = SGI_MGRAS(obj);
    g_autofree char *why = NULL;
    Error *err = NULL;
    bool ok;

    if (mc->parent_phases.hold) {
        mc->parent_phases.hold(obj, type);
    }
    if (!s->engine) {
        return;
    }
    sgi_head_work_enter_work();
    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        ok = sgi_engine_quiesce(s->engine, MGRAS_QUIESCE_NS, &err) &&
             iris_engine_reset(s->engine) == IRIS_ENGINE_OK;
        if (!ok) {
            why = g_strdup(iris_engine_last_error(s->engine));
        } else if (runstate_is_running()) {
            iris_engine_resume(s->engine);
        }
    }
    sgi_head_work_leave();
    if (!ok) {
        /* A faulted engine is cleared by its reset; anything else is a bug. */
        if (err) {
            error_report_err(err);
        }
        mgras_fault(s, why ?: "reset failed");
        return;
    }
    s->fault_reported = false;
    /* The swap reaching the HQ is the one HQ3 flag the general line carries. */
    mgras_engine_write(s, HQ3_INTERRUPT_ENABLE_SET, 32, HQ3_FLAG_CP0);
    mgras_pump(s);
    mgras_update_irq(s);
}

static void mgras_reset_exit(Object *obj, ResetType type)
{
    SGIMgrasClass *mc = SGI_MGRAS_GET_CLASS(obj);
    SGIMgrasState *s = SGI_MGRAS(obj);

    if (mc->parent_phases.exit) {
        mc->parent_phases.exit(obj, type);
    }
    /* The VC3 tables are gone: a viewer joining now sees the stock size. */
    if (!s->compose) {
        mgras_set_size(s, s->board->width, s->board->height);
    }
    mgras_frame_dirty(s);
    /* The first retrace falls one period after reset. */
    sgi_scanout_reset(&s->scanout);
}

static void mgras_vm_state(void *opaque, bool running, RunState state)
{
    SGIMgrasState *s = opaque;
    Error *err = NULL;
    bool ok;

    if (running) {
        /* A fault while stopped had nothing to stop: stop again on resume. */
        if (s->fault_reported) {
            qemu_system_vmstop_request_prepare();
            qemu_system_vmstop_request(RUN_STATE_INTERNAL_ERROR);
        }
        WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
            iris_engine_resume(s->engine);
        }
        mgras_pump(s);
        return;
    }
    /* A worker still drawing would write after migration's last RAM pass. */
    sgi_head_work_enter_work();
    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        ok = sgi_engine_quiesce(s->engine, MGRAS_QUIESCE_NS, &err);
    }
    sgi_head_work_leave();
    if (!ok) {
        mgras_fault(s, error_get_pretty(err));
        error_free(err);
    }
    mgras_pump(s);
}

/* One MMIO region answers both a processor's access and a routed packet. */
static bool mgras_build_widget(SGIXioBoardState *board, Error **errp)
{
    SGIMgrasState *s = SGI_MGRAS(board);
    const char *name = s->product ? s->product : "si";
    const SGIMgrasBoard *b = mgras_find_board(name);

    if (!s->fabric) {
        error_setg(errp, "sgi-mgras needs the fabric its interrupt packets "
                  "travel");
        return false;
    }
    if (s->page_list_entry_bytes != 4 && s->page_list_entry_bytes != 8) {
        error_setg(errp, "sgi-mgras page-list-entry-bytes must be 4 or 8, "
                   "not %u", s->page_list_entry_bytes);
        return false;
    }
    if (!b) {
        g_autoptr(GString) names = g_string_new(NULL);

        for (size_t i = 0; i < ARRAY_SIZE(mgras_boards); i++) {
            g_string_append_printf(names, "%s%s", i ? ", " : "",
                                   mgras_boards[i].name);
        }
        error_setg(errp, "sgi-mgras: unknown product '%s'", name);
        error_append_hint(errp, "Valid products: %s\n", names->str);
        return false;
    }
    if (s->gpu_enabled && sgi_gpu_disabled_by_env()) {
        error_setg(errp, "x-gpu: SGI_GPU=off disables the GPU back end");
        return false;
    }
    s->board = b;
    s->width = b->width;
    s->height = b->height;
    s->frame_cap = (size_t)b->width * b->height;
    s->frame = g_new0(uint32_t, s->frame_cap);
    s->ge[0] = g_new0(uint32_t, SGI_MGRAS_GE_WORDS);
    s->ge[1] = g_new0(uint32_t, SGI_MGRAS_GE_WORDS);
    memory_region_init_io(&s->regs, OBJECT(s), &mgras_ops, s,
                           "sgi-mgras.regs", SGI_MGRAS_MMIO_SIZE);
    /* Polls skip the BQL; this also drops the guard, as a wait needs. */
    memory_region_enable_lockless_io(&s->regs);
    memory_region_init_io(&s->command_page, OBJECT(s),
                          &mgras_command_page_ops, s,
                          "sgi-mgras.command-page", MGRAS_COMMAND_PAGE_SIZE);
    memory_region_enable_lockless_io(&s->command_page);
    if (s->posted_command) {
        memory_region_enable_posted_writes(&s->command_page);
        memory_region_add_subregion(&s->regs, MGRAS_COMMAND_PAGE,
                                    &s->command_page);
    }
    sysbus_init_mmio(SYS_BUS_DEVICE(s), &s->regs);
    address_space_init(&s->fabric_as, s->fabric, "sgi-mgras.fabric");
    board->cpu_face = &s->regs;
    board->packet_face = &s->regs;
    board->link_reset = qdev_get_gpio_in_named(DEVICE(s), "link-reset", 0);
    return true;
}

/* Before the GPU closes, and from unrealize: nothing may touch it after. */
static void mgras_gpu_release(void *opaque)
{
    SGIMgrasState *s = opaque;

    /* No compose runs or calls done from here on. */
    sgi_scanout_gpu_detach(&s->scanout);
    sgi_gpu_engine_lend_detach(s->engine_lend);
    if (s->gpu && s->engine) {
        sgi_gpu_unwatch_engine(s->gpu, s->engine);
    }
    /* Stops the engine's threads: its notify hook is not called after. */
    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        if (s->engine) {
            iris_engine_free(s->engine);
            s->engine = NULL;
        }
    }
    if (s->bh) {
        qemu_bh_cancel(s->bh);
    }
    sgi_gpu_lend_free(s->lend);
    s->lend = NULL;
    sgi_gpu_engine_lend_free(s->engine_lend);
    s->engine_lend = NULL;
}

/* Runs once the board sits at its final QOM path, which its console names. */
static bool mgras_finish_realize(SGIXioBoardState *board, Error **errp)
{
    SGIMgrasState *s = SGI_MGRAS(board);
    DeviceState *dev = DEVICE(board);
    IrisMgrasConfig cfg = {
        .common = {
            .abi_version = IRIS_ENGINE_ABI_VERSION,
            .struct_size = sizeof(IrisMgrasConfig),
            .mode = s->engine_inline ? 0 : 1,
            .queue_ops = s->test_queue_ops,
        },
        .board = mgras_engine_board(s->board),
        /* HQ4 front, 8-byte page entries, identity bytes, PP1 revision. */
        .flags = 1 | (s->page_list_entry_bytes == 8 ? 2 : 0) | 4 | 8,
        .jit = -1,
        .bdvers = { s->board->version0, s->board->version1 },
        /* CMAP 0 carries the monitor ID, CMAP 1 the RA revision and option. */
        .cmap_rev = {
            0xf0 | (s->board->cmap_revision & 7),
            (s->board->video_option ? 0 : 0x80) |
            (s->board->ra_revision & 7) << 4 | (s->board->cmap_revision & 7),
        },
        .ge_revision = s->board->ge_revision,
        .pp1_revision = s->board->pp1_revision,
    };
    IrisEngineHost host;

    /*
     * Built here: moving the board under its module unparents an earlier bus.
     */
    s->nic_bus = onewire_create_bus(dev, "nic");
    /*
     * Cache the node's class hook: a class cast per store cost more than the
     * credit.
     */
    if (s->pi) {
        s->pi_return_credits = SGI_PI_GFX_GET_CLASS(s->pi)->return_credits;
        s->pi_widget = board->slot;
    }
    if (s->board_record) {
        char barcode[SGI_SYNTHETIC_BARCODE_SIZE];
        SGIBoardRecord record = {
            .barcode = s->board_record_barcode,
            .part = s->board->record_part,
            .revision = s->board->record_revision,
            .name = s->board->record_name,
        };

        /* Unless one is given, the marked barcode for the part's serial. */
        if (!record.barcode) {
            sgi_synthetic_barcode(barcode, 'G', s->board_record_serial);
            record.barcode = barcode;
        }
        if (!sgi_board_record_attach(OBJECT(s), "nic-chip", s->nic_bus,
                                     &record, s->board_record_serial,
                                     "MGRAS", errp)) {
            return false;
        }
    }
    sgi_engine_log_init();
    s->host = g_new0(SGIEngineHostCtx, 1);
    *s->host = (SGIEngineHostCtx) {
        .as = &address_space_memory,
        .notify = mgras_notify,
        .bus_read = mgras_dma_bus_read,
        .bus_write = mgras_dma_bus_write,
        .dma_read = mgras_dma_read,
        .opaque = s,
    };
    s->host_fabric = g_memdup2(s->host, sizeof(*s->host));
    s->host_fabric->as = &s->fabric_as;
    sgi_engine_host_init(&host, s->host);
    s->host_ram_read = host.ram_read;
    s->host_ram_write = host.ram_write;
    host.ram_read = mgras_ram_read;
    host.ram_write = mgras_ram_write;
    qemu_cond_init(&s->wake);
    s->bh = qemu_bh_new_guarded(mgras_bh, s, &dev->mem_reentrancy_guard);
    if (s->gpu_enabled) {
        /* On the process-wide device, so the frame can be lent from it. */
        s->gpu = sgi_gpu_open();
        s->engine = s->gpu ? sgi_gpu_mgras_engine_new(&cfg, &host, s->gpu) :
                    NULL;
    } else {
        s->engine = sgi_mgras_new(&cfg, &host);
    }
    if (!s->engine) {
        sgi_gpu_realize_error(s->gpu, "sgi-mgras", errp);
        return false;
    }
    s->engine_version = iris_engine_state_version(s->engine);
    sgi_mgras_set_display_bus(s->engine, s, mgras_bus_read, mgras_bus_write);
    if (s->test_option_window) {
        sgi_mgras_attach_option_window(s, &mgras_test_option_ops, s);
    }
    sgi_scanout_init(&s->scanout, dev, &mgras_scanout_ops, s);
    if (s->test_option_window) {
        s->test_overlay = (SGIOverlayProvider) {
            .get_windows = mgras_test_overlay_get, .opaque = s,
        };
        sgi_scanout_overlay_register(sgi_mgras_scanout(s), &s->test_overlay);
    }
    s->timing_clocks = s->engine_timing_clocks = MGRAS_DEFAULT_FRAME_CLOCKS;
    s->timing_hz = s->engine_timing_hz = MGRAS_DEFAULT_VC3_CLOCK_HZ;
    s->engine_timing_lines = MGRAS_DEFAULT_LINES;
    sgi_scanout_set_mode(&s->scanout, &(SGIScanoutMode) {
        .width = s->width, .height = s->height,
        .frame_clocks = s->timing_clocks, .clock_hz = s->timing_hz,
        .fields = 1, .lines = MGRAS_DEFAULT_LINES,
    });
    if (s->gpu_enabled) {
        s->engine_lend = sgi_gpu_mgras_lend_new(s->engine, s->gpu);
        if (s->engine_lend) {
            s->lend = sgi_gpu_lend_new(&s->scanout, s->gpu, "sgi-mgras",
                                       &mgras_lend_board, s);
        }
        sgi_gpu_add_release(&s->release, mgras_gpu_release, s);
    }
    s->vm_state = qemu_add_vm_change_state_handler(mgras_vm_state, s);
    device_cold_reset(dev);
    return true;
}

static void mgras_unrealize(DeviceState *dev)
{
    SGIMgrasState *s = SGI_MGRAS(dev);
    SGIMgrasClass *mc = SGI_MGRAS_GET_CLASS(dev);

    /* A compose on a pool thread still holds the frame and calls back. */
    AIO_WAIT_WHILE_UNLOCKED(NULL, s->compose != NULL);
    if (s->vm_state) {
        qemu_del_vm_change_state_handler(s->vm_state);
        s->vm_state = NULL;
    }
    if (s->gpu_enabled) {
        sgi_gpu_remove_release(&s->release);
        mgras_gpu_release(s);
    }
    /* Stops the engine's threads: its notify hook is not called after. */
    if (s->engine) {
        WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
            iris_engine_free(s->engine);
            s->engine = NULL;
        }
    }
    if (s->bh) {
        qemu_bh_delete(s->bh);
        s->bh = NULL;
        qemu_cond_destroy(&s->wake);
    }
    mc->parent_unrealize(dev);
    if (s->test_option_window) {
        sgi_scanout_overlay_unregister(&s->scanout, &s->test_overlay);
    }
    if (s->option_window_ops && s->option_window_ops->head_gone) {
        s->option_window_ops->head_gone(s->option_window_opaque);
    }
    sgi_scanout_cleanup(&s->scanout);
    address_space_destroy(&s->fabric_as);
    g_free(s->host);
    s->host = NULL;
    g_free(s->host_fabric);
    s->host_fabric = NULL;
    g_free(s->frame);
    g_free(s->ge[0]);
    g_free(s->ge[1]);
    s->frame = NULL;
    s->ge[0] = s->ge[1] = NULL;
}

/*
 * The engine's state is quiesced and streamed to a blob when the machine
 * saves.
 */
static int mgras_pre_save(void *opaque)
{
    SGIMgrasState *s = opaque;
    g_autoptr(GByteArray) blob = g_byte_array_new();
    Error *err = NULL;
    bool ok;

    sgi_head_work_enter_work();
    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        ok = sgi_engine_quiesce(s->engine, MGRAS_QUIESCE_NS, &err) &&
             sgi_engine_save(s->engine, blob, &err);
    }
    sgi_head_work_leave();
    if (!ok) {
        error_report_err(err);
        return -EINVAL;
    }
    s->saved_len = blob->len;
    s->saved_state = g_byte_array_free(g_steal_pointer(&blob), false);
    return 0;
}

static void mgras_post_save(void *opaque)
{
    SGIMgrasState *s = opaque;

    g_free(s->saved_state);
    s->saved_state = NULL;
    s->saved_len = 0;
}

static int mgras_post_load(void *opaque, int version_id)
{
    SGIMgrasState *s = opaque;
    Error *err = NULL;
    int64_t next;
    uint64_t clocks;
    uint32_t hz;
    int ret = 0;

    sgi_head_work_enter_work();
    qemu_mutex_lock(&s->engine_lock);
    if (s->ge_active_slot >= 2 || s->ge_write_ptr[0] > s->ge_words[0] ||
        s->ge_write_ptr[1] > s->ge_words[1] ||
        s->context_words > MGRAS_CONTEXT_WORDS ||
        (s->protocol != 0 && s->protocol != 1 && s->protocol != 3 &&
         s->protocol != 0xff)) {
        ret = -EINVAL;
    } else if (s->engine_version != iris_engine_state_version(s->engine)) {
        error_report("sgi-mgras: the stream's engine state is version %u, "
                     "this build's is %u", s->engine_version,
                     iris_engine_state_version(s->engine));
        ret = -EINVAL;
    } else if (!sgi_engine_quiesce(s->engine, MGRAS_QUIESCE_NS, &err) ||
               !sgi_engine_load(s->engine, s->saved_state, s->saved_len,
                                &err)) {
        error_report_err(err);
        iris_engine_reset(s->engine);
        ret = -EINVAL;
    }
    qemu_mutex_unlock(&s->engine_lock);
    sgi_head_work_leave();
    mgras_sync_cfifo(s);
    g_free(s->saved_state);
    s->saved_state = NULL;
    s->saved_len = 0;
    if (ret) {
        return ret;
    }
    /* The stream's frame stands; the engine's own is the baseline to follow. */
    next = timer_expire_time_ns(s->scanout.retrace_timer);
    clocks = s->timing_clocks;
    hz = s->timing_hz;
    s->timing_clocks = s->scanout.mode.frame_clocks;
    s->timing_hz = s->scanout.mode.clock_hz;
    if (hz) {
        mgras_apply_timing(s, clocks, hz, s->scanout.mode.lines);
    }
    s->engine_timing_valid = mgras_engine_timing(s, &s->engine_timing_clocks,
                                                 &s->engine_timing_hz,
                                                 &s->engine_timing_lines);
    mgras_retrace_rephase(s, next);
    mgras_frame_dirty(s);
    /* The stream's pending word already has any latch for this flag. */
    s->dma_done = mgras_hq_flags(s) & HQ3_FLAG_DMA_DONE;
    mgras_pump(s);
    return 0;
}

static const VMStateDescription vmstate_sgi_mgras = {
    .name = TYPE_SGI_MGRAS,
    /* Refuse the old model's streams before saved_len sizes anything. */
    .version_id = 38,
    .minimum_version_id = 38,
    .pre_save = mgras_pre_save,
    .post_save = mgras_post_save,
    .post_load = mgras_post_load,
    .fields = (const VMStateField[]) {
        /* The slot, which the destination board's must match. */
        VMSTATE_STRUCT(parent_obj, SGIMgrasState, 0,
                       vmstate_sgi_xio_board_slot, SGIXioBoardState),
        VMSTATE_UINT32(engine_version, SGIMgrasState),
        VMSTATE_UINT32(saved_len, SGIMgrasState),
        VMSTATE_VBUFFER_ALLOC_UINT32(saved_state, SGIMgrasState, 0, NULL,
                                     saved_len),
        VMSTATE_UINT32(revision, SGIMgrasState),
        VMSTATE_UINT32(part, SGIMgrasState),
        VMSTATE_UINT32(manufacturer, SGIMgrasState),
        VMSTATE_UINT32(control, SGIMgrasState),
        VMSTATE_UINT32(int_dest_upper, SGIMgrasState),
        VMSTATE_UINT32(int_dest_lower, SGIMgrasState),
        VMSTATE_UINT32(context_word, SGIMgrasState),
        VMSTATE_BOOL(context_word_written, SGIMgrasState),
        VMSTATE_UINT32(entry, SGIMgrasState),
        VMSTATE_UINT32(pending, SGIMgrasState),
        VMSTATE_UINT32(status_extra, SGIMgrasState),
        VMSTATE_UINT32(irq_mask, SGIMgrasState),
        VMSTATE_UINT32(hq_enable, SGIMgrasState),
        VMSTATE_UINT32(hq_vector_dest_upper, SGIMgrasState),
        VMSTATE_UINT32(hq_vector_dest_lower, SGIMgrasState),
        VMSTATE_UINT32(hq_vectors, SGIMgrasState),
        VMSTATE_UINT32_ARRAY(plain, SGIMgrasState, SGI_MGRAS_PLAIN_WORDS),
        VMSTATE_UINT64(mapping, SGIMgrasState),
        VMSTATE_UINT32(flag_shadow, SGIMgrasState),
        VMSTATE_UINT32(nic_control, SGIMgrasState),
        VMSTATE_UINT32(error, SGIMgrasState),
        VMSTATE_UINT32(error_addr, SGIMgrasState),
        VMSTATE_UINT32(error_width, SGIMgrasState),
        VMSTATE_BOOL(entry_selected, SGIMgrasState),
        VMSTATE_UINT32(protocol, SGIMgrasState),
        VMSTATE_BOOL(first_ack, SGIMgrasState),
        VMSTATE_BOOL(second_ack, SGIMgrasState),
        VMSTATE_UINT32(context_words, SGIMgrasState),
        VMSTATE_BOOL(ready, SGIMgrasState),
        VMSTATE_BOOL(lowater_asserted, SGIMgrasState),
        VMSTATE_BOOL(general_asserted, SGIMgrasState),
        VMSTATE_BOOL(error_asserted, SGIMgrasState),
        VMSTATE_UINT32_ARRAY(ge_words, SGIMgrasState, 2),
        VMSTATE_VARRAY_UINT32(ge[0], SGIMgrasState, ge_words[0], 0,
                              vmstate_info_uint32, uint32_t),
        VMSTATE_VARRAY_UINT32(ge[1], SGIMgrasState, ge_words[1], 0,
                              vmstate_info_uint32, uint32_t),
        VMSTATE_UINT32_ARRAY(ge_write_ptr, SGIMgrasState, 2),
        VMSTATE_UINT32_ARRAY(ge_read_ptr, SGIMgrasState, 2),
        VMSTATE_UINT32(ge_active_slot, SGIMgrasState),
        VMSTATE_BOOL_ARRAY(ge_read_odd, SGIMgrasState, 2),
        VMSTATE_BOOL_ARRAY(ge_load_mode, SGIMgrasState, 2),
        VMSTATE_UINT64(retraces, SGIMgrasState),
        VMSTATE_UINT64(timing_clocks, SGIMgrasState),
        VMSTATE_UINT32(timing_hz, SGIMgrasState),
        VMSTATE_TIMER_PTR(scanout.retrace_timer, SGIMgrasState),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        NULL
    }
};

static void mgras_test_get_display_pixel(Object *obj, Visitor *v,
                                         const char *name, void *opaque,
                                         Error **errp)
{
    SGIMgrasState *s = SGI_MGRAS(obj);
    uint32_t value = 0;

    if (DEVICE(obj)->realized) {
        mgras_frame_dirty(s);
        qemu_console_hw_update(s->scanout.con);
        if (s->scanout.frame && s->test_pixel_x < s->scanout.mode.width &&
            s->test_pixel_y < s->scanout.mode.height) {
            value = s->scanout.frame[s->test_pixel_y * s->scanout.mode.width +
                                     s->test_pixel_x];
        }
    }
    visit_type_uint32(v, name, &value, errp);
}

/* Host-only qtest: settle the worker so a read sees what the stores drew. */
static void mgras_test_set_fence(Object *obj, Visitor *v, const char *name,
                                 void *opaque, Error **errp)
{
    SGIMgrasState *s = SGI_MGRAS(obj);
    Error *err = NULL;
    bool on, ok = true;

    if (!visit_type_bool(v, name, &on, errp)) {
        return;
    }
    sgi_head_work_enter_work();
    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        if (on) {
            ok = sgi_engine_quiesce(s->engine, MGRAS_QUIESCE_NS, &err);
        }
        iris_engine_resume(s->engine);
    }
    sgi_head_work_leave();
    if (!ok) {
        error_propagate_prepend(errp, err, "x-test-device-fence: ");
        return;
    }
    /* What the settled stores earned goes out now. */
    mgras_pump(s);
}

/* Host-only: a replay reads the time spent inside the head's accesses. */
static bool mgras_test_get_busy_timing(Object *obj, Error **errp)
{
    return sgi_head_busy_enabled();
}

static void mgras_test_set_busy_timing(Object *obj, bool value, Error **errp)
{
    sgi_head_busy_enable(value);
}

static void mgras_test_get_busy_ns(Object *obj, Visitor *v, const char *name,
                                   void *opaque, Error **errp)
{
    uint64_t ns = sgi_head_busy_ns();

    visit_type_uint64(v, name, &ns, errp);
}

static void mgras_test_get_route(Object *obj, Visitor *v, const char *name,
                                 void *opaque, Error **errp)
{
    size_t n = sgi_mgras_route_counts(NULL, NULL, 0);
    g_autofree const char **names = g_new(const char *, n);
    g_autofree uint64_t *counts = g_new(uint64_t, n);
    uint64_t count;

    sgi_mgras_route_counts(names, counts, n);
    count = counts[GPOINTER_TO_SIZE(opaque)];
    visit_type_uint64(v, name, &count, errp);
}

/* Host-only qtest: frames lent to GPU viewers. */
static void mgras_test_get_lent(Object *obj, Visitor *v, const char *name,
                                void *opaque, Error **errp)
{
    uint64_t value = sgi_gpu_engine_lend_frames(SGI_MGRAS(obj)->engine_lend);

    visit_type_uint64(v, name, &value, errp);
}

static bool mgras_test_get_first_ack(Object *obj, Error **errp)
{
    return SGI_MGRAS(obj)->first_ack;
}

static bool mgras_test_get_second_ack(Object *obj, Error **errp)
{
    return SGI_MGRAS(obj)->second_ack;
}

static bool mgras_test_get_mark_in_compose(Object *obj, Error **errp)
{
    return SGI_MGRAS(obj)->test_mark_in_compose;
}

static void mgras_test_set_mark_in_compose(Object *obj, bool value,
                                           Error **errp)
{
    SGI_MGRAS(obj)->test_mark_in_compose = value;
}

static bool mgras_test_get_mark_after_wait(Object *obj, Error **errp)
{
    return SGI_MGRAS(obj)->test_mark_after_wait;
}

static void mgras_test_set_mark_after_wait(Object *obj, bool value,
                                           Error **errp)
{
    SGI_MGRAS(obj)->test_mark_after_wait = value;
}

/*
 * One counter per glDrawPixels route, named as the engine does, with dashes.
 * The counts are process-wide: every MGRAS device here reports the same.
 */
static void mgras_test_add_routes(Object *obj)
{
    size_t n = sgi_mgras_route_counts(NULL, NULL, 0);
    g_autofree const char **names = g_new(const char *, n);
    g_autofree uint64_t *counts = g_new(uint64_t, n);

    sgi_mgras_route_counts(names, counts, n);
    for (size_t i = 0; i < n; i++) {
        g_autofree char *prop = g_strdelimit(
            g_strdup_printf("x-test-route-%s", names[i]), " ", '-');

        object_property_add(obj, prop, "uint64", NULL, mgras_test_get_route,
                            NULL, NULL, GSIZE_TO_POINTER(i));
    }
}

static void mgras_instance_init(Object *obj)
{
    SGIMgrasState *s = SGI_MGRAS(obj);

    /* Kept to finalize: a poll in flight may still take it after unrealize. */
    qemu_mutex_init(&s->engine_lock);
    qdev_init_gpio_in_named(DEVICE(obj), mgras_link_reset, "link-reset", 1);
    object_property_add_uint32_ptr(obj, "x-test-pixel-x", &s->test_pixel_x,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "x-test-pixel-y", &s->test_pixel_y,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add(obj, "x-test-display-pixel", "uint32", NULL,
                        mgras_test_get_display_pixel, NULL, NULL, NULL);
    /* Host-only qtest introspection of the sticky error and the handshake. */
    object_property_add_uint32_ptr(obj, "x-test-error", &s->error,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "x-test-error-addr", &s->error_addr,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_bool(obj, "x-test-busy-timing",
                             mgras_test_get_busy_timing,
                             mgras_test_set_busy_timing);
    object_property_add(obj, "x-test-busy-ns", "uint64", NULL,
                        mgras_test_get_busy_ns, NULL, NULL, NULL);
    if (qtest_driver()) {
        object_property_add(obj, "x-test-device-fence", "bool", NULL, NULL,
                            mgras_test_set_fence, NULL, NULL);
    }
    object_property_add_bool(obj, "x-test-first-ack", mgras_test_get_first_ack,
                             NULL);
    object_property_add_bool(obj, "x-test-second-ack",
                             mgras_test_get_second_ack, NULL);
    object_property_add_bool(obj, "x-test-mark-in-compose",
                             mgras_test_get_mark_in_compose,
                             mgras_test_set_mark_in_compose);
    object_property_add_bool(obj, "x-test-mark-after-wait",
                             mgras_test_get_mark_after_wait,
                             mgras_test_set_mark_after_wait);
    object_property_add_uint32_ptr(obj, "x-test-compose-delay-ms",
                                   &s->test_compose_delay_ms,
                                   OBJ_PROP_FLAG_READWRITE);
    mgras_test_add_routes(obj);
    object_property_add_uint64_ptr(obj, "x-test-cpu-frames", &s->cpu_frames,
                                   OBJ_PROP_FLAG_READ);
    object_property_add(obj, "x-test-lent-frames", "uint64", NULL,
                        mgras_test_get_lent, NULL, NULL, NULL);
    object_property_add_uint64_ptr(obj, "x-test-refused",
                                   &s->test_refused, OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-fast-stores",
                                   &s->test_fast_stores, OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-slow-stores",
                                   &s->test_slow_stores, OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-slow-accesses",
                                   &s->test_slow_accesses, OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-bh-runs", &s->test_bh_runs,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-fast-polls",
                                   &s->test_fast_polls, OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-fast-plain",
                                   &s->test_fast_plain, OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-retraces", &s->retraces,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-swaps", &s->swaps_seen,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-swaps-dropped",
                                   &s->swaps_dropped_seen, OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-composed-rows",
                                   &s->test_composed_rows, OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-last-interrupt-addr",
                                   &s->test_last_interrupt_addr,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-last-interrupt-value",
                                   &s->test_last_interrupt_value,
                                   OBJ_PROP_FLAG_READ);
}

static const Property mgras_properties[] = {
    DEFINE_PROP_UINT32("revision", SGIMgrasState, revision, 0),
    DEFINE_PROP_UINT32("part", SGIMgrasState, part, 0xc003),
    DEFINE_PROP_UINT32("manufacturer", SGIMgrasState, manufacturer, 0x02aa),
    DEFINE_PROP_STRING("product", SGIMgrasState, product),
    /* The engine draws on a host GPU and lends its frame to viewers. */
    DEFINE_PROP_BOOL("x-gpu", SGIMgrasState, gpu_enabled, false),
    /* The engine runs each store in the call, for tests that need no waits. */
    DEFINE_PROP_BOOL("x-engine-inline", SGIMgrasState, engine_inline, false),
    /* Off only to compare: the shell's plain registers then take the BQL. */
    DEFINE_PROP_BOOL("x-lockless-plain", SGIMgrasState, lockless_plain, true),
    /* Off only to compare: command-port stores then end a translation block. */
    DEFINE_PROP_BOOL("x-posted-command", SGIMgrasState, posted_command, true),
    DEFINE_PROP_BOOL("x-test-option-window", SGIMgrasState,
                     test_option_window, false),
    DEFINE_PROP_BOOL("x-test-hold-bh", SGIMgrasState, test_hold_bh, false),
    DEFINE_PROP_UINT32("x-test-queue-ops", SGIMgrasState, test_queue_ops, 0),
    DEFINE_PROP_LINK("fabric", SGIMgrasState, fabric, TYPE_MEMORY_REGION,
                     MemoryRegion *),
    /*
     * IP27 writes 64-bit page-list entries, IP30 32-bit ones: the machine
     * states its host's.
     */
    DEFINE_PROP_UINT8("page-list-entry-bytes", SGIMgrasState,
                      page_list_entry_bytes, 8),
    DEFINE_PROP_LINK("pi", SGIMgrasState, pi, TYPE_SGI_PI_GFX, Object *),
    /*
     * Fit the serial-number record; off keeps the always-done answer at
     * 0x011098.
     */
    DEFINE_PROP_BOOL("board-record", SGIMgrasState, board_record, false),
    DEFINE_PROP_STRING("board-record-barcode", SGIMgrasState,
                       board_record_barcode),
    DEFINE_PROP_UINT64("board-record-serial", SGIMgrasState,
                       board_record_serial,
                       SGI_SYNTHETIC_ONEWIRE_SERIAL('G', 0)),
};

static void mgras_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);
    SGIMgrasClass *mc = SGI_MGRAS_CLASS(oc);
    SGIXioBoardClass *bc = SGI_XIO_BOARD_CLASS(oc);

    bc->build_widget = mgras_build_widget;
    bc->finish_realize = mgras_finish_realize;
    device_class_set_parent_unrealize(dc, mgras_unrealize,
                                      &mc->parent_unrealize);
    resettable_class_set_parent_phases(rc, mgras_reset_enter, mgras_reset_hold,
                                       mgras_reset_exit, &mc->parent_phases);
    dc->vmsd = &vmstate_sgi_mgras;
    dc->desc = "SGI MGRAS (SI/MXI) graphics XIO board";
    /*
     * Fitted by the catalogue, or -device at an empty XIO slot it names
     * (slot=io3).
     */
    dc->user_creatable = true;
    device_class_set_props(dc, mgras_properties);
}

static void mgras_instance_finalize(Object *obj)
{
    qemu_mutex_destroy(&SGI_MGRAS(obj)->engine_lock);
}

static const TypeInfo mgras_types[] = {
    {
        .name = TYPE_SGI_MGRAS,
        .parent = TYPE_SGI_XIO_BOARD,
        .instance_size = sizeof(SGIMgrasState),
        .class_size = sizeof(SGIMgrasClass),
        .instance_init = mgras_instance_init,
        .instance_finalize = mgras_instance_finalize,
        .class_init = mgras_class_init,
    },
};
DEFINE_TYPES(mgras_types)
