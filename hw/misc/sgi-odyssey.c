/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI Odyssey (VPro) graphics board, as an XIO board carrying one crosstalk
 * widget. Crosstalk part 0xc013, manufacturer 0x023.
 *
 * This is the board's shell. The board itself, from its register file and
 * command FIFO through geometry, raster, texture and pixel operations to
 * the scan-out arithmetic, is the shared VPro engine (sgi-odyssey), which
 * iris also uses; its call contract is sgi-engine/include/iris_engine.h.
 * The shell owns what the engine does not:
 *
 * - the XIO attach: the aperture and the two posted command-FIFO pages, and
 *   the crosstalk packets the engine's interrupts become, sent into the
 *   fabric under the big lock;
 * - the 128 MB of board memory, a RAM block lent to the engine so that
 *   QEMU's dirty tracking and migration carry it;
 * - guest RAM for the engine's DMA, through lock-free RAM-only callbacks;
 * - the clock: the machine's virtual clock, handed to the engine's pump,
 *   whose next deadline arms a timer;
 * - the processor interface's credits for counted stores, returned when the
 *   engine takes the store into its queue;
 * - quiescence at VM stop, reset and migration;
 * - the display: the engine's composed frame given to SGIScanout, which owns
 *   the console and display-shm.
 *
 * A device fault, a GPU loss or a panic in the engine stops the machine with
 * an error. With x-gpu the engine draws on a host GPU unit; the shell asks it
 * to read the lent memory back before a migration's RAM pass.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/error-report.h"
#include "qemu/main-loop.h"
#include "block/thread-pool.h"
#include "qemu/units.h"
#include "qemu/module.h"
#include "qemu/cutils.h"
#include "qemu/bswap.h"
#include "hw/core/cpu.h"
#include "hw/core/qdev-properties.h"
#include "hw/display/sgi/engine-host.h"
#include "hw/display/sgi/gpu-lend.h"
#include "hw/display/sgi-gpu-engine.h"
#include "hw/display/sgi/head-work.h"
#include "hw/mips/sgi/pi-gfx.h"
#include "hw/misc/sgi-xio-widget.h"
#include "hw/misc/sgi-odyssey.h"
#include "hw/misc/sgi-vpro-dm5.h"
#include "sgi_odyssey.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "system/address-spaces.h"
#include "system/runstate.h"
#include "system/qtest.h"
#include "trace.h"

#define ODSY_APERTURE 0x410000
#define ODSY_FIFO_PAGE 0x1000
#define ODSY_BACKEND_PORT 0x400000
#define ODSY_COMMAND_STATUS 0x1064
/* How often a picture composed mid-draw is checked for progress. */
#define ODSY_BUSY_POLL_NS (16 * SCALE_MS)
#define ODSY_MEMORY_CONFIG 0x106c
#define ODSY_USER_CMD_FIFO 0x100000
#define ODSY_CMD_FIFO 0x110000
#define ODSY_BOOT_WIDTH 1280
#define ODSY_BOOT_HEIGHT 1024
/*
 * The retrace until the engine reports its mode, the timing it falls back to
 * itself (APPROXIMATION): 1688 by 1066 clocks, 60 Hz.
 */
#define ODSY_FRAME_CLOCKS (1688u * 1066u)
#define ODSY_LINES 1066u
#define ODSY_PIXEL_CLOCK_HZ 107964476u
/* The largest plane the scan-out can show. */
#define ODSY_FRAME_PIXELS (1920 * 1200)
/* An access that sees no event from the engine this long stops the machine. */
#define ODSY_STALL_NS (30 * NANOSECONDS_PER_SECOND)
/* How long a VM stop, reset or save waits for the engine to finish. */
#define ODSY_QUIESCE_NS (10 * NANOSECONDS_PER_SECOND)

/* The virtual clock for event ev's trace, read only while ev is traced. */
#define ODSY_VTIME(ev) (trace_event_get_state_backends(ev) ? \
                        qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) : 0)

static const hwaddr odyssey_fifo_page_base[2] = {
    ODSY_USER_CMD_FIFO, ODSY_CMD_FIFO,
};

static bool odyssey_fifo_port(hwaddr addr)
{
    return addr == ODSY_USER_CMD_FIFO || addr == ODSY_CMD_FIFO;
}

/* The engine has stopped: say why once, and stop the machine. */
static void odyssey_fault(SGIOdysseyState *s, const char *why)
{
    if (s->fault_reported) {
        return;
    }
    s->fault_reported = true;
    error_report("sgi-odyssey: %s; stopping the machine", why);
    qemu_system_vmstop_request_prepare();
    qemu_system_vmstop_request(RUN_STATE_INTERNAL_ERROR);
}

/* @r is the failed call's answer: a refusal carries no fault text. */
static void odyssey_check_fault(SGIOdysseyState *s, int r)
{
    g_autofree char *why = NULL;

    /* The engine keeps its message only until the next call. */
    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        why = g_strdup(iris_engine_fault(s->engine));
    }
    if (why) {
        odyssey_fault(s, why);
    } else if (r == IRIS_ENGINE_FAULT) {
        odyssey_fault(s, "the engine refused an access");
    }
}

/* An interrupt packet into the widget-addressed fabric. */
static void odyssey_send_packet(SGIOdysseyState *s,
                                const IrisEnginePacket *p)
{
    hwaddr where;

    if (p->widget == s->parent_obj.slot) {
        /* The board's own aperture: no guard stops it re-entering. */
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-odyssey: interrupt packet aimed "
                      "at the board's own widget %u dropped\n", p->widget);
        return;
    }
    if (!sgi_xio_compose("sgi-odyssey", p->widget, p->addr, &where)) {
        return;
    }
    /* Retain the packet for host-only qtest inspection. */
    s->test_last_interrupt_addr = where;
    s->test_last_interrupt_value = p->vector |
                                   (p->level ? SGI_XIO_INTERRUPT_SET : 0);
    trace_sgi_odyssey_packet(p->vector, p->level,
                             ODSY_VTIME(TRACE_SGI_ODYSSEY_PACKET));
    sgi_xio_send_interrupt(&s->fabric_as, where, p->vector, p->level);
}

static void odyssey_return_credits(SGIOdysseyState *s, uint32_t n)
{
    if (!n) {
        return;
    }
    if (s->pi) {
        sgi_pi_gfx_return_credits(s->pi, s->parent_obj.slot, n);
    } else {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-odyssey: counted graphics "
                      "store has no processor interface for its return\n");
    }
}

static size_t odyssey_drain_events(SGIOdysseyState *s, IrisEngineEvent *ev,
                                   size_t max)
{
    QEMU_LOCK_GUARD(&s->engine_lock);
    return iris_engine_drain_events(s->engine, ev, max);
}

/* Deliver what the engine queued, in order, under the big lock. */
static void odyssey_drain(SGIOdysseyState *s)
{
    IrisEngineEvent ev[32];
    size_t n;

    while ((n = odyssey_drain_events(s, ev, ARRAY_SIZE(ev)))) {
        for (size_t i = 0; i < n; i++) {
            const IrisEngineEvent *e = &ev[i];

            switch (e->kind) {
            case IRIS_ENGINE_EVENT_INTERRUPT:
                odyssey_send_packet(s, &e->data.packet);
                break;
            case IRIS_ENGINE_EVENT_BUS_FAULT:
                qemu_log_mask(LOG_GUEST_ERROR, "sgi-odyssey: DMA %s at "
                              "0x%" PRIx64 " reached no RAM\n",
                              e->data.bus_fault.write ? "write" : "read",
                              e->data.bus_fault.addr);
                break;
            case IRIS_ENGINE_EVENT_NOTE:
                qemu_log_mask(LOG_UNIMP, "sgi-odyssey: %s\n", e->data.text);
                break;
            case IRIS_ENGINE_EVENT_DEVICE_FAULT:
                odyssey_fault(s, e->data.text);
                break;
            case IRIS_ENGINE_EVENT_GPU_LOST:
                odyssey_fault(s, e->data.text);
                break;
            default:
                break;
            }
        }
    }
}

/* The viewer's pointer follows the glyph's top-left pixel (APPROXIMATION). */
static void odyssey_publish_cursor(SGIOdysseyState *s)
{
    int32_t x, y;
    uint32_t shown;

    int r;

    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        r = sgi_odyssey_cursor(s->engine, &x, &y, &shown);
    }
    if (r != IRIS_ENGINE_OK) {
        return;
    }
    if (shown) {
        sgi_scanout_cursor_report(&s->scanout, x, y);
    } else {
        sgi_scanout_cursor_hide(&s->scanout);
    }
}

static void odyssey_poll_damage(SGIOdysseyState *s);

/*
 * Present a w by h picture on the timing the engine last reported, from the
 * phase it restarted at, else on its default.
 */
static void odyssey_set_mode(SGIOdysseyState *s, uint32_t w, uint32_t h)
{
    SGIScanoutMode mode = {
        .width = w, .height = h,
        .frame_clocks = ODSY_FRAME_CLOCKS, .clock_hz = ODSY_PIXEL_CLOCK_HZ,
        .fields = 1, .lines = ODSY_LINES,
    };

    if (s->head_timed) {
        mode.frame_clocks = s->head_timing.frame_clocks;
        mode.clock_hz = s->head_timing.clock_hz;
        mode.fields = s->head_timing.fields;
        mode.lines = s->head_timing.lines;
    }
    sgi_scanout_set_mode_if_changed(&s->scanout, &mode);
    if (s->head_timed && s->head_epoch >= 0) {
        sgi_scanout_set_epoch(&s->scanout, s->head_epoch);
    }
}

/* A new mode or phase of the engine's is a new scan-out mode. */
static void odyssey_follow_timing(SGIOdysseyState *s)
{
    IrisEngineHeadTiming t;
    int r;

    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        r = iris_engine_head_timing(s->engine, 0, &t);
    }
    if (r != 1) {
        /* No retrace in the engine's mode: back to the default. */
        if (s->head_timed) {
            s->head_timed = false;
            odyssey_set_mode(s, s->frame_width, s->frame_height);
        }
        return;
    }
    if (s->head_timed && t.generation == s->head_generation) {
        return;
    }
    s->head_timing = (SGIVideoTiming) {
        .frame_clocks = t.frame_clocks, .clock_hz = t.clock_hz,
        .fields = t.fields, .lines = t.lines,
    };
    s->head_epoch = t.epoch_ns;
    s->head_generation = t.generation;
    s->head_timed = true;
    odyssey_set_mode(s, s->frame_width, s->frame_height);
}

static void odyssey_frame_changed(SGIOdysseyState *s);

/* The lines a compose takes: the runs the engine named, or the whole. */
typedef struct OdysseyDamage {
    uint32_t runs[8][2];
    unsigned n;
    bool all;
    uint32_t width, height;     /* the frame's size when it was taken */
} OdysseyDamage;

/* A CPU frame composed on a pool thread, until its done has run. */
typedef struct OdysseyCompose {
    SGIOdysseyState *s;
    uint32_t *frame;
    size_t cap;
    uint32_t w, h;
    bool busy;                  /* the board was drawing as the job began */
    OdysseyDamage damage;       /* the lines to compose; all if it fell back */
    int r;
    bool finished;              /* a pre_update took the result already */
    QemuEvent ran;
    void (*done)(void *done_opaque);
    void *done_opaque;
} OdysseyCompose;

/* The board wrote its memory: tell QEMU, and note progress for the display. */
static void odyssey_board_wrote(SGIOdysseyState *s, uint64_t offset,
                                uint64_t len)
{
    memory_region_set_dirty(&s->vram, offset, len);
    s->mem_moved = true;
}

/* The engine's dirty runs, reported to QEMU after the device lock drops. */
static void odyssey_sync_dirty(SGIOdysseyState *s)
{
    size_t n;

    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        n = iris_engine_drain_dirty(s->engine, s->runs, s->runs_cap);
    }
    for (size_t i = 0; i < n; i++) {
        s->test_board_writes++;
        odyssey_board_wrote(s, s->runs[i].offset, s->runs[i].len);
    }
}

/*
 * The pump: hand the engine the machine's time, deliver what it produced
 * and arm the timer for its next deadline. Never waits. Dirty blocks of
 * board memory are reported to QEMU only when asked, as that scans the map.
 */
static void odyssey_pump(SGIOdysseyState *s, bool sync_dirty)
{
    IrisEnginePump pump;
    uint64_t gen, gen_now;

    if (!s->engine || s->in_pump) {
        return;
    }
    trace_sgi_odyssey_pump(ODSY_VTIME(TRACE_SGI_ODYSSEY_PUMP));
    s->in_pump = true;
    sgi_head_work_enter_work();
    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        gen = sgi_gpu_vpro_frame_generation(s->engine);
        iris_engine_advance(s->engine, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                            &pump);
        gen_now = sgi_gpu_vpro_frame_generation(s->engine);
    }
    if (gen_now != gen) {
        /* A retrace swap changed the picture with no store to say so. */
        odyssey_frame_changed(s);
    }
    odyssey_poll_damage(s);
    odyssey_drain(s);
    odyssey_follow_timing(s);
    if (sync_dirty) {
        odyssey_sync_dirty(s);
    }
    odyssey_publish_cursor(s);
    if (pump.has_deadline) {
        timer_mod(s->pump_timer, pump.next_deadline);
    } else {
        timer_del(s->pump_timer);
    }
    if (pump.idle.state == IRIS_ENGINE_FAULTED) {
        odyssey_check_fault(s, IRIS_ENGINE_FAULT);
    }
    sgi_head_work_leave();
    s->in_pump = false;
}

static void odyssey_notify(void *opaque)
{
    SGIOdysseyState *s = opaque;

    trace_sgi_odyssey_notify(ODSY_VTIME(TRACE_SGI_ODYSSEY_NOTIFY));
    qatomic_inc(&s->progress);
    qemu_cond_broadcast(&s->wake);
    qemu_bh_schedule(s->bh);
}

static void odyssey_show_size(SGIOdysseyState *s, uint32_t w, uint32_t h,
                              bool whole);

/* The lend reaches the engine too, so its calls take the device lock. */
static bool odyssey_lend_size(SGIOdysseyState *s, uint32_t *w, uint32_t *h)
{
    QEMU_LOCK_GUARD(&s->engine_lock);
    return sgi_gpu_engine_lend_size(s->engine_lend, w, h);
}

static void odyssey_bh(void *opaque)
{
    SGIOdysseyState *s = opaque;
    uint32_t w, h;

    if (s->lend_resize) {
        /* A lent compose found a size the display does not have. */
        s->lend_resize = false;
        if (odyssey_lend_size(s, &w, &h)) {
            s->lend_gen = 0;
            s->lend_dirty = true;
            odyssey_show_size(s, w, h, true);
        }
    }
    odyssey_pump(s, true);
}

static void odyssey_timer(void *opaque)
{
    odyssey_pump(opaque, false);
}

/* One access's wait: when its stall began and the progress it last saw. */
typedef struct OdysseyWait {
    int64_t since;
    unsigned seen;
} OdysseyWait;

/*
 * Wait for the engine, big lock let go, then try the access again. False
 * after ODSY_STALL_NS with no event from the engine: the machine stops.
 */
static bool odyssey_wait(SGIOdysseyState *s, OdysseyWait *w)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_REALTIME);
    unsigned progress = qatomic_read(&s->progress);
    bool idle = false;

    if (!w->since || progress != w->seen) {
        w->since = now;
        w->seen = progress;
    } else if (now - w->since > ODSY_STALL_NS) {
        odyssey_fault(s, "an access waited too long for the engine");
        return false;
    }
    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        idle = sgi_engine_wait_idle(s->engine, 0);
    }
    if (idle) {
        return true;
    }
    qemu_cond_timedwait_bql(&s->wake, 2);
    return !s->fault_reported;
}

/* The virtual time of a traced access, so a replay can reproduce it. */
static uint64_t odyssey_trace_vtime(void)
{
    return ODSY_VTIME(TRACE_SGI_ODYSSEY_MMIO);
}

/* The board changed in a way the engine cannot place: every line is stale. */
static void odyssey_frame_changed(SGIOdysseyState *s)
{
    bool wake = !s->damage_all || (s->lend && !s->lend_dirty);

    s->frame_dirty = true;
    s->lend_dirty = true;
    s->damage_all = true;
    if (wake) {
        sgi_scanout_invalidate_all(&s->scanout);
    }
}

/* Lines first up to end are stale; a full list joins the nearest run. */
static void odyssey_rows_changed(SGIOdysseyState *s, uint32_t first,
                                 uint32_t end)
{
    unsigned at = 0;
    uint32_t best = UINT32_MAX;

    s->frame_dirty = true;
    s->lend_dirty = true;
    sgi_scanout_invalidate(&s->scanout, first, end - first);
    if (s->damage_all) {
        return;
    }
    for (unsigned i = 0; i < s->damage_runs; i++) {
        uint32_t *run = s->damage[i];
        uint32_t gap = first > run[1] ? first - run[1] :
                       run[0] > end ? run[0] - end : 0;

        if (gap < best) {
            best = gap;
            at = i;
        }
    }
    if (s->damage_runs && (!best || s->damage_runs == ARRAY_SIZE(s->damage))) {
        s->damage[at][0] = MIN(s->damage[at][0], first);
        s->damage[at][1] = MAX(s->damage[at][1], end);
        return;
    }
    s->damage[s->damage_runs][0] = first;
    s->damage[s->damage_runs][1] = end;
    s->damage_runs++;
}

/* The CPU frame is as the engine has it: nothing is stale. */
static void odyssey_frame_clean(SGIOdysseyState *s)
{
    s->frame_dirty = false;
    s->damage_all = false;
    s->damage_runs = 0;
}

/*
 * Mark the lines the engine's stores reached. A GPU unit's stores are not
 * seen, so there every change is the whole picture (odyssey_frame_changed).
 */
static void odyssey_poll_damage(SGIOdysseyState *s)
{
    uint32_t runs[2 * ARRAY_SIZE(s->damage)];
    size_t n = 0;
    int r;

    if (!s->engine || s->gpu_enabled) {
        return;
    }
    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        r = sgi_odyssey_take_damage(s->engine, runs, ARRAY_SIZE(s->damage),
                                    &n);
    }
    if (r != IRIS_ENGINE_OK) {
        return;
    }
    for (size_t i = 0; i < n; i++) {
        odyssey_rows_changed(s, runs[2 * i], runs[2 * i + 1]);
    }
}

static int odyssey_try_read(SGIOdysseyState *s, hwaddr addr, unsigned bits,
                            uint64_t *value)
{
    QEMU_LOCK_GUARD(&s->engine_lock);
    return iris_engine_read(s->engine, addr, bits, value);
}

static int odyssey_try_write(SGIOdysseyState *s, hwaddr addr, unsigned size,
                             uint64_t value)
{
    QEMU_LOCK_GUARD(&s->engine_lock);
    return iris_engine_write_at(s->engine,
                                qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), addr,
                                size * 8, value);
}

/*
 * The command status and the level word are the queue's own counters: with
 * no event waiting there is nothing to pump (odyssey.rst, "Shell and engine").
 */
static bool odyssey_poll(SGIOdysseyState *s, hwaddr addr, unsigned size,
                         uint64_t *value)
{
    bool ok = false;
    int r = IRIS_ENGINE_BUSY;

    if (s->engine_inline || size != 4 ||
        (addr != ODSY_COMMAND_STATUS && addr != ODSY_MEMORY_CONFIG)) {
        return false;
    }
    sgi_head_work_enter_work();
    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        if (s->engine && !iris_engine_events_pending(s->engine)) {
            r = iris_engine_read(s->engine, addr, size * 8, value);
            ok = r == IRIS_ENGINE_OK && !iris_engine_events_pending(s->engine);
        }
        if (ok) {
            trace_sgi_odyssey_mmio(qatomic_fetch_inc(&s->trace_sequence), addr,
                                   size, *value, false, odyssey_trace_vtime());
        }
    }
    sgi_head_work_leave();
    if (r == IRIS_ENGINE_FAULT) {
        qatomic_inc(&s->test_refused);
    }
    return ok;
}

static MemTxResult odyssey_mmio_read(void *opaque, hwaddr addr,
                                     uint64_t *data, unsigned size,
                                     MemTxAttrs attrs)
{
    SGIOdysseyState *s = opaque;
    uint64_t value = 0;
    uint64_t seq, vtime;
    OdysseyWait waited = { 0 };
    int r;

    if (!bql_locked() && odyssey_poll(s, addr, size, &value)) {
        qatomic_set(&s->test_fast_polls,
                    qatomic_read(&s->test_fast_polls) + 1);
        *data = value;
        return MEMTX_OK;
    }
    /* The regions arrive without it. */
    BQL_LOCK_GUARD();
    sgi_head_work_enter_work();
    /* A status read sees finished work and the retrace that is due. */
    odyssey_pump(s, false);
    while ((r = odyssey_try_read(s, addr, size * 8, &value)) ==
           IRIS_ENGINE_BUSY) {
        if (!odyssey_wait(s, &waited)) {
            r = IRIS_ENGINE_FAULT;
            break;
        }
    }
    if (r != IRIS_ENGINE_OK) {
        value = 0;
        odyssey_check_fault(s, r);
    }
    /* Numbered and timed when the answer is known, so a trace is in order. */
    seq = qatomic_fetch_inc(&s->trace_sequence);
    vtime = odyssey_trace_vtime();
    trace_sgi_odyssey_mmio(seq, addr, size, value, false, vtime);
    *data = value;
    sgi_head_work_leave();
    return MEMTX_OK;
}

/*
 * A command word that only joins the queue takes no big lock (odyssey.rst,
 * "Command path"). The picture is marked from a bottom half instead.
 */
static bool odyssey_store_fast(SGIOdysseyState *s, hwaddr addr, uint64_t value,
                               unsigned size)
{
    int r = IRIS_ENGINE_BUSY;

    sgi_head_work_enter_work();
    /*
     * In the lock: the trace follows the engine's order, and unrealize
     * clears the engine here before it deletes the bottom half.
     */
    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        if (s->engine) {
            r = iris_engine_try_store(s->engine, addr, size * 8, value);
        }
        if (r == IRIS_ENGINE_OK) {
            trace_sgi_odyssey_mmio(qatomic_fetch_inc(&s->trace_sequence), addr,
                                   size, value, true, odyssey_trace_vtime());
            if (!qatomic_read(&s->change_pending)) {
                qatomic_set(&s->change_pending, true);
                qemu_bh_schedule(s->change_bh);
            }
        }
    }
    sgi_head_work_leave();
    if (r == IRIS_ENGINE_FAULT) {
        qatomic_inc(&s->test_refused);
    }
    if (r != IRIS_ENGINE_OK) {
        return false;
    }
    qatomic_set(&s->test_fast_stores, qatomic_read(&s->test_fast_stores) + 1);
    return true;
}

static void odyssey_change_bh(void *opaque)
{
    SGIOdysseyState *s = opaque;

    if (qatomic_xchg(&s->change_pending, false)) {
        if (s->gpu_enabled) {
            odyssey_frame_changed(s);
        } else {
            odyssey_poll_damage(s);
        }
    }
}

static MemTxResult odyssey_mmio_write(void *opaque, hwaddr addr,
                                      uint64_t value, unsigned size,
                                      MemTxAttrs attrs)
{
    SGIOdysseyState *s = opaque;
    bool counted = sgi_pi_gfx_take_mark() ||
                   (s->test_counted_stores && !current_cpu);
    bool fifo = odyssey_fifo_port(addr);
    OdysseyWait waited = { 0 };
    int r;

    if (fifo && !counted && !s->engine_inline && !bql_locked() &&
        odyssey_store_fast(s, addr, value, size)) {
        return MEMTX_OK;
    }
    BQL_LOCK_GUARD();
    if (fifo) {
        s->test_slow_stores++;
    }
    sgi_head_work_enter_work();
    trace_sgi_odyssey_mmio(qatomic_fetch_inc(&s->trace_sequence), addr, size,
                           value, true, odyssey_trace_vtime());
    /* A command word's drawing is reported by rows (odyssey_poll_damage). */
    if (!fifo || s->gpu_enabled) {
        odyssey_frame_changed(s);
    }
    for (;;) {
        r = odyssey_try_write(s, addr, size, value);
        if (r != IRIS_ENGINE_BUSY) {
            break;
        }
        if (!odyssey_wait(s, &waited)) {
            r = IRIS_ENGINE_FAULT;
            break;
        }
    }
    if (r == IRIS_ENGINE_FAULT) {
        qatomic_inc(&s->test_refused);
    }
    if (r != IRIS_ENGINE_OK) {
        odyssey_check_fault(s, r);
    }
    /* The board credits a word as its FIFO takes it, not as it runs. */
    if (counted && r == IRIS_ENGINE_OK) {
        odyssey_return_credits(s, 1);
    }
    if (addr == ODSY_BACKEND_PORT) {
        odyssey_publish_cursor(s);
    }
    /* Inline, the store ran in the call: what it raised goes out now. */
    if (s->engine_inline) {
        odyssey_pump(s, false);
    }
    sgi_head_work_leave();
    return MEMTX_OK;
}

static const MemoryRegionOps odyssey_ops = {
    .read_with_attrs = odyssey_mmio_read,
    .write_with_attrs = odyssey_mmio_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 },
    /* Keep 64-bit register and FIFO words whole instead of splitting them. */
    .impl = { .min_access_size = 1, .max_access_size = 8 },
};

/*
 * The two command-FIFO pages, as their own regions over the aperture so
 * their stores can be posted (memory_region_enable_posted_writes()): a FIFO
 * word never changes the memory map or the storing processor's state, and
 * what it raises reaches the processor as an interrupt.
 */
static MemTxResult odyssey_fifo_page_read(void *opaque, hwaddr addr,
                                          uint64_t *data, unsigned size,
                                          MemTxAttrs attrs)
{
    MemoryRegion *mr = opaque;
    SGIOdysseyState *s = SGI_ODYSSEY(mr->owner);

    return odyssey_mmio_read(s, odyssey_fifo_page_base[mr - s->fifo_page] +
                             addr, data, size, attrs);
}

static MemTxResult odyssey_fifo_page_write(void *opaque, hwaddr addr,
                                           uint64_t value, unsigned size,
                                           MemTxAttrs attrs)
{
    MemoryRegion *mr = opaque;
    SGIOdysseyState *s = SGI_ODYSSEY(mr->owner);

    return odyssey_mmio_write(s, odyssey_fifo_page_base[mr - s->fifo_page] +
                              addr, value, size, attrs);
}

static const MemoryRegionOps odyssey_fifo_page_ops = {
    .read_with_attrs = odyssey_fifo_page_read,
    .write_with_attrs = odyssey_fifo_page_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 },
    .impl = { .min_access_size = 1, .max_access_size = 8 },
};

/* Whether the engine still has work, so the next frame shows more of it. */
static bool odyssey_busy(SGIOdysseyState *s)
{
    IrisEngineIdle idle;

    QEMU_LOCK_GUARD(&s->engine_lock);
    iris_engine_wait_idle(s->engine, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), 0,
                          &idle);
    return idle.state != IRIS_ENGINE_IDLE;
}

/* Show a frame of this size: all lines are stale unless only rows composed. */
static void odyssey_show_size(SGIOdysseyState *s, uint32_t w, uint32_t h,
                              bool whole)
{
    bool resized = w != s->frame_width || h != s->frame_height;

    if (resized) {
        s->frame_width = w;
        s->frame_height = h;
        odyssey_set_mode(s, w, h);
    }
    if (resized || whole || s->damage_all || s->gpu_enabled) {
        sgi_scanout_invalidate_all(&s->scanout);
    }
}

/* What is stale now, as a compose takes it; the frame is clean after. */
static OdysseyDamage odyssey_take_damage(SGIOdysseyState *s)
{
    OdysseyDamage d = {
        .n = s->damage_runs, .width = s->frame_width,
        .height = s->frame_height,
    };

    QEMU_BUILD_BUG_ON(sizeof(d.runs) != sizeof(s->damage));
    d.all = s->damage_all || s->gpu_enabled || !d.n;
    memcpy(d.runs, s->damage, sizeof(d.runs));
    odyssey_frame_clean(s);
    return d;
}

/* The runs d names, or the whole frame; through the composer if any. */
static int odyssey_compose_runs(SGIOdysseyState *s, uint32_t *frame,
                                size_t cap, uint32_t *w, uint32_t *h,
                                OdysseyDamage *d)
{
    int r = IRIS_ENGINE_OK;

    /* Inside any lock the compose takes, so one under it shows in qtests. */
    if (s->test_compose_delay_ms) {
        g_usleep(s->test_compose_delay_ms * 1000);
    }
    if (!s->engine || qatomic_xchg(&s->test_compose_fault, 0)) {
        return IRIS_ENGINE_FAULT;
    }
    for (unsigned i = 0; !d->all && i < d->n; i++) {
        uint32_t first = d->runs[i][0], end = d->runs[i][1];

        r = s->composer ?
            sgi_odyssey_composer_scanout_rows(s->composer, first, end, frame,
                                              cap, w, h) :
            sgi_odyssey_scanout_rows(s->engine, first, end, frame, cap, w, h);
        if (r != IRIS_ENGINE_OK) {
            return r;
        }
        d->all = *w != d->width || *h != d->height;
    }
    if (d->all) {
        r = s->composer ?
            sgi_odyssey_composer_scanout(s->composer, frame, cap, w, h) :
            sgi_odyssey_scanout(s->engine, frame, cap, w, h);
    }
    return r;
}

/*
 * The frame into frame, on any thread: d's lines, or all of it when they
 * cannot be placed (d->all says so).
 */
static int odyssey_scanout(SGIOdysseyState *s, uint32_t *frame, size_t cap,
                           uint32_t *w, uint32_t *h, bool *busy,
                           OdysseyDamage *d)
{
    int r = IRIS_ENGINE_OK;

    IrisEngineIdle idle;

    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        if (!s->engine) {
            return IRIS_ENGINE_FAULT;
        }
        /* Busy as it begins: a draw ending during it still gets a last one. */
        iris_engine_wait_idle(s->engine,
                              qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), 0, &idle);
        *busy = idle.state != IRIS_ENGINE_IDLE;
    }
    /* Without a composer the compose holds the device lock. */
    if (!s->composer) {
        qemu_mutex_lock(&s->engine_lock);
    }
    r = odyssey_compose_runs(s, frame, cap, w, h, d);
    if (!s->composer) {
        qemu_mutex_unlock(&s->engine_lock);
    }
    return r;
}

/* Would a compose show something new: a store, or drawing since the last? */
static bool odyssey_stale(SGIOdysseyState *s)
{
    if (s->frame_dirty) {
        return true;
    }
    if (!s->engine || !s->composed_busy) {
        return false;
    }
    odyssey_sync_dirty(s);
    return s->mem_moved || !odyssey_busy(s);
}

/* A frame read back on the glue's thread, until its done has run. */
typedef struct OdysseyReadback {
    SGIOdysseyState *s;
    uint32_t w, h;
    bool ok;
    bool finished;              /* an update took the result already */
    QemuEvent ran;
    void (*done)(void *done_opaque);
    void *done_opaque;
} OdysseyReadback;

/* The frame is in s->frame: show it as odyssey_pre_update does. */
static void odyssey_readback_finish(OdysseyReadback *r)
{
    SGIOdysseyState *s = r->s;

    r->finished = true;
    sgi_head_work_enter_work();
    if (r->ok && r->w && r->h) {
        s->cpu_frames++;
        s->wide_stale = true;
        trace_sgi_odyssey_scanout("cpu", r->w, r->h);
        odyssey_show_size(s, r->w, r->h, true);
        if (runstate_is_running() && odyssey_busy(s)) {
            qatomic_set(&s->change_pending, true);
            qemu_bh_schedule(s->change_bh);
        }
    }
    sgi_head_work_leave();
}

/* An update that needs the frame waits for the read in flight. */
static void odyssey_readback_wait(SGIOdysseyState *s)
{
    OdysseyReadback *r = s->readback;

    if (r && !r->finished) {
        qemu_event_wait(&r->ran);
        odyssey_readback_finish(r);
    }
}

static void odyssey_readback_bh(void *opaque)
{
    OdysseyReadback *r = opaque;

    if (!r->finished) {
        odyssey_readback_finish(r);
    }
    r->s->readback = NULL;
    r->done(r->done_opaque);
    /* A store meanwhile marked the picture; the resolve cleared the mark. */
    if (r->s->frame_dirty) {
        sgi_scanout_invalidate_all(&r->s->scanout);
    }
    qemu_event_destroy(&r->ran);
    g_free(r);
}

/* The glue's thread: the frame is read; the main loop takes it. */
static void odyssey_readback_done(void *opaque, bool ok)
{
    OdysseyReadback *r = opaque;

    r->ok = ok;
    qemu_event_set(&r->ran);
    aio_bh_schedule_oneshot(qemu_get_aio_context(), odyssey_readback_bh, r);
}

static bool odyssey_readback_queue(SGIOdysseyState *s, OdysseyReadback *r)
{
    QEMU_LOCK_GUARD(&s->engine_lock);
    return sgi_gpu_engine_lend_readback(s->engine_lend, s->frame, s->frame_cap,
                                        &r->w, &r->h, odyssey_readback_done, r);
}

/* x-gpu: read the CPU frame back on the glue's thread; no lock is held. */
static bool odyssey_readback_begin(SGIOdysseyState *s, void (*done)(void *),
                                   void *done_opaque)
{
    OdysseyReadback *r;
    bool queued;

    if (!s->frame_dirty || !s->engine || !s->engine_lend || s->readback) {
        return false;
    }
    sgi_head_work_enter_work();
    r = g_new0(OdysseyReadback, 1);
    *r = (OdysseyReadback) { .s = s, .done = done, .done_opaque = done_opaque };
    qemu_event_init(&r->ran, false);
    queued = odyssey_readback_queue(s, r);
    if (!queued && (uint64_t)r->w * r->h > s->frame_cap) {
        g_free(s->frame);
        s->frame_cap = (size_t)r->w * r->h;
        s->frame = g_new0(uint32_t, s->frame_cap);
        queued = odyssey_readback_queue(s, r);
    }
    if (queued) {
        /* A store from here on marks the picture again. */
        odyssey_frame_clean(s);
        s->readback = r;
    } else {
        qemu_event_destroy(&r->ran);
        g_free(r);
    }
    sgi_head_work_leave();
    return queued;
}

/* A frame is composed: note what the board was doing, and watch it if busy. */
static void odyssey_compose_end(SGIOdysseyState *s, int r, uint32_t w,
                                uint32_t h, bool busy, bool whole)
{
    s->composed_busy = false;
    if (r == IRIS_ENGINE_FAULT) {
        odyssey_check_fault(s, r);
    }
    if (r == IRIS_ENGINE_OK && w && h) {
        s->cpu_frames++;
        s->wide_stale = true;
        trace_sgi_odyssey_scanout("cpu", w, h);
        odyssey_show_size(s, w, h, whole);
        /* Not stopped: no retrace, so a mark would be sampled at once. */
        s->composed_busy = runstate_is_running() &&
                           (busy || odyssey_busy(s));
    }
    if (s->composed_busy) {
        timer_mod(s->busy_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                                 ODSY_BUSY_POLL_NS);
    } else {
        timer_del(s->busy_timer);
    }
}

/* Mark the picture once the board it was composed from moves on. */
static void odyssey_busy_timer(void *opaque)
{
    SGIOdysseyState *s = opaque;

    s->test_busy_polls++;
    /* The compose in flight ends by arming this timer again if need be. */
    if (!s->composed_busy || s->compose) {
        return;
    }
    if (odyssey_stale(s)) {
        odyssey_frame_changed(s);
        return;
    }
    timer_mod(s->busy_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                             ODSY_BUSY_POLL_NS);
}


/* A frame too small for the picture: grow it and compose again. */
static int odyssey_compose_grow(SGIOdysseyState *s, int r, uint32_t *w,
                                uint32_t *h, bool *busy, OdysseyDamage *d)
{
    if (r == IRIS_ENGINE_ERROR && *w && *h &&
        (uint64_t)*w * *h > s->frame_cap) {
        g_free(s->frame);
        s->frame_cap = (size_t)*w * *h;
        s->frame = g_new0(uint32_t, s->frame_cap);
        d->all = true;
        r = odyssey_scanout(s, s->frame, s->frame_cap, w, h, busy, d);
    }
    return r;
}

static void odyssey_compose_finish(SGIOdysseyState *s, OdysseyCompose *c)
{
    c->finished = true;
    c->r = odyssey_compose_grow(s, c->r, &c->w, &c->h, &c->busy, &c->damage);
    odyssey_compose_end(s, c->r, c->w, c->h, c->busy, c->damage.all);
}

/* An update or a stop that needs the frame takes the compose first. */
static void odyssey_compose_wait(SGIOdysseyState *s)
{
    OdysseyCompose *c = s->compose;

    if (c && !c->finished) {
        qemu_event_wait(&c->ran);
        odyssey_compose_finish(s, c);
    }
}

typedef struct OdysseyTestMark {
    SGIOdysseyState *s;
    QemuEvent applied;
} OdysseyTestMark;

static void odyssey_test_mark_bh(void *opaque)
{
    OdysseyTestMark *mark = opaque;

    odyssey_frame_changed(mark->s);
    qemu_event_set(&mark->applied);
}

static int odyssey_compose_job(void *opaque)
{
    OdysseyCompose *c = opaque;
    SGIOdysseyState *s = c->s;

    trace_sgi_odyssey_compose(true, ODSY_VTIME(TRACE_SGI_ODYSSEY_COMPOSE));
    c->r = odyssey_scanout(s, c->frame, c->cap, &c->w, &c->h, &c->busy,
                           &c->damage);
    trace_sgi_odyssey_compose(false, ODSY_VTIME(TRACE_SGI_ODYSSEY_COMPOSE));
    if (qatomic_xchg(&s->test_mark_in_compose, 0)) {
        OdysseyTestMark mark = { .s = s };

        /* A store, applied on the main loop while the compose is out. */
        qemu_event_init(&mark.applied, false);
        aio_bh_schedule_oneshot(qemu_get_aio_context(), odyssey_test_mark_bh,
                                &mark);
        qemu_event_wait(&mark.applied);
        qemu_event_destroy(&mark.applied);
    }
    qemu_event_set(&c->ran);
    return 0;
}

static void odyssey_compose_done(void *opaque, int ret)
{
    OdysseyCompose *c = opaque;
    SGIOdysseyState *s = c->s;

    if (!c->finished) {
        odyssey_compose_finish(s, c);
    }
    s->compose = NULL;
    c->done(c->done_opaque);
    /* A store meanwhile marked the picture; the resolve cleared the mark. */
    if (s->frame_dirty) {
        sgi_scanout_invalidate_all(&s->scanout);
    }
    qemu_event_destroy(&c->ran);
    g_free(c);
}

/* The CPU frame on a pool thread: neither the big lock nor the loop waits. */
static bool odyssey_compose_begin(SGIOdysseyState *s, void (*done)(void *),
                                  void *done_opaque)
{
    OdysseyCompose *c;

    if (!s->engine || s->compose || s->readback) {
        return false;
    }
    /* Stores since the last pump belong in this frame. */
    odyssey_poll_damage(s);
    if (!odyssey_stale(s)) {
        return false;
    }
    c = g_new0(OdysseyCompose, 1);
    *c = (OdysseyCompose) {
        .s = s, .frame = s->frame, .cap = s->frame_cap,
        .done = done, .done_opaque = done_opaque,
    };
    qemu_event_init(&c->ran, false);
    /* A store from here on marks the picture again. */
    c->damage = odyssey_take_damage(s);
    odyssey_sync_dirty(s);
    s->mem_moved = false;
    s->compose = c;
    thread_pool_submit_aio(odyssey_compose_job, c, odyssey_compose_done, c);
    return true;
}

/* pre_update off the main loop: composed here, or read back from the GPU. */
static bool odyssey_pre_update_async(void *opaque, void (*done)(void *),
                                     void *done_opaque)
{
    SGIOdysseyState *s = opaque;

    if (s->gpu_enabled) {
        return odyssey_readback_begin(s, done, done_opaque);
    }
    return odyssey_compose_begin(s, done, done_opaque);
}

/* The CPU frame, composed after a store and while a drawing board moves. */
static void odyssey_pre_update(void *opaque)
{
    SGIOdysseyState *s = opaque;
    uint32_t w = 0, h = 0;
    OdysseyDamage damage;
    bool busy;
    int r;

    odyssey_readback_wait(s);
    odyssey_compose_wait(s);
    /* Stores since the last pump belong in this frame. */
    odyssey_poll_damage(s);
    if (!s->engine || !odyssey_stale(s)) {
        return;
    }
    sgi_head_work_enter_work();
    damage = odyssey_take_damage(s);
    odyssey_sync_dirty(s);
    s->mem_moved = false;
    r = odyssey_scanout(s, s->frame, s->frame_cap, &w, &h, &busy, &damage);
    r = odyssey_compose_grow(s, r, &w, &h, &busy, &damage);
    odyssey_compose_end(s, r, w, h, busy, damage.all);
    sgi_head_work_leave();
}

/* Before a GPU sample: make the CPU frame if cpu; mark the lent one if gpu. */
static void odyssey_pre_sample(void *opaque, bool cpu, bool gpu)
{
    SGIOdysseyState *s = opaque;
    uint32_t w, h;
    uint64_t generation;
    bool sized;

    if (cpu || s->lend_verify) {
        odyssey_pre_update(s);
    }
    if (!(gpu || s->lend_verify) || !s->lend_dirty || !s->engine) {
        return;
    }
    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        sized = sgi_gpu_engine_lend_size(s->engine_lend, &w, &h);
        generation = sgi_gpu_engine_lend_generation(s->engine_lend);
    }
    /* Lent images are made at the engine's size, given without composing. */
    if (sized && !s->readback &&
        (w != s->frame_width || h != s->frame_height)) {
        s->lend_gen = 0;
        odyssey_show_size(s, w, h, true);
    }
    /* No store or swap since the last compose and no work left: it stands. */
    if (generation == s->lend_gen && !s->lend_busy) {
        s->lend_dirty = false;
        return;
    }
    sgi_scanout_invalidate_all(&s->scanout);
}

static bool odyssey_lend_usable(void *opaque)
{
    SGIOdysseyState *s = opaque;

    return s->engine && sgi_gpu_ready(s->gpu) && !sgi_gpu_lost(s->gpu);
}

static DShmCompose odyssey_lend_compose(void *opaque, SgiGpuFrame *frame,
                                        void (*done)(void *done_opaque,
                                                     bool ok),
                                        void *done_opaque)
{
    SGIOdysseyState *s = opaque;
    uint32_t w, h;
    DShmCompose r;

    sgi_head_work_enter_work();
    trace_sgi_odyssey_scanout("lend", s->frame_width, s->frame_height);
    /*
     * Shows what the board has submitted, waiting for none of its queue; the
     * engine moves the generation when the board goes idle.
     */
    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        r = sgi_gpu_engine_lend_compose(s->engine_lend, frame, &s->lend_gen,
                                        done, done_opaque);
    }
    if (r != DSHM_COMPOSE_QUEUED) {
        if (r == DSHM_COMPOSE_RESIZING && odyssey_lend_size(s, &w, &h) &&
            (w != s->frame_width || h != s->frame_height)) {
            s->lend_resize = true;
            qemu_bh_schedule(s->bh);
        }
        sgi_head_work_leave();
        return r;
    }
    s->lend_busy = odyssey_busy(s);
    /* Current as composed; a later change marks it (odyssey_frame_changed). */
    s->lend_dirty = false;
    sgi_head_work_leave();
    return r;
}

static void odyssey_lend_quiesce(void *opaque)
{
    SGIOdysseyState *s = opaque;

    sgi_gpu_engine_lend_quiesce(s->engine_lend);
}

static const SgiGpuLendBoard odyssey_lend_board = {
    .usable = odyssey_lend_usable,
    .compose = odyssey_lend_compose,
    .quiesce = odyssey_lend_quiesce,
    .pre_sample = odyssey_pre_sample,
};

static void odyssey_resolve_row(void *opaque, unsigned y, uint32_t *dst)
{
    SGIOdysseyState *s = opaque;

    if (y < s->frame_height) {
        memcpy(dst, &s->frame[(size_t)y * s->frame_width],
               s->frame_width * sizeof(uint32_t));
    } else {
        memset(dst, 0, s->frame_width * sizeof(uint32_t));
    }
}

static void odyssey_publish(void *opaque, const SGICompletion *c)
{
    /* The engine completes its own work; the shared scan-out only swaps. */
}

/*
 * Display line y at 10 bits. The engine composes the whole frame, so line 0
 * (which a wide pass resolves first) takes it.
 */
static void odyssey_resolve_row10(void *opaque, unsigned y, uint32_t *dst)
{
    SGIOdysseyState *s = opaque;
    uint32_t w = 0, h = 0;

    /* Only a frame that changed since the last one is composed again. */
    if (y == 0 && s->engine && (s->wide_stale || !s->wide_frame)) {
        if (s->wide_cap < s->frame_cap) {
            g_free(s->wide_frame);
            s->wide_cap = s->frame_cap;
            s->wide_frame = g_new0(uint32_t, s->wide_cap);
        }
        WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
            iris_engine_scanout10(s->engine, 0, s->wide_frame, s->frame_cap,
                                  &w, &h);
        }
        s->wide_stale = false;
        s->wide_frames++;
    }
    if (y < s->frame_height && s->wide_frame) {
        memcpy(dst, &s->wide_frame[(size_t)y * s->frame_width],
               s->frame_width * sizeof(uint32_t));
    } else {
        memset(dst, 0, s->frame_width * sizeof(uint32_t));
    }
}

static const SGIHeadOps odyssey_head_ops = {
    .publish = odyssey_publish,
    .pre_update = odyssey_pre_update,
    .pre_update_async = odyssey_pre_update_async,
    .async_console = true,
    .resolve_row = odyssey_resolve_row,
    .resolve_row10 = odyssey_resolve_row10,
};

/* A run of guest bytes the engine read, for a trace. */
static void odyssey_dma_read(void *opaque, uint64_t addr, const uint8_t *buf,
                             size_t len)
{
    SGIOdysseyState *s = opaque;

    if (!trace_event_get_state_backends(TRACE_SGI_ODYSSEY_DMA_CHUNK)) {
        return;
    }
    /* The engine reads on its own time: tag with the latest access. */
    for (size_t at = 0; at < len; at += SGI_DMA_CHUNK_MAX) {
        size_t n = MIN(len - at, SGI_DMA_CHUNK_MAX);
        g_autofree char *hex = g_malloc(n * 2 + 1);

        qemu_hexdump_to_buffer(hex, n * 2 + 1, buf + at, n);
        trace_sgi_odyssey_dma_chunk(qatomic_read(&s->trace_sequence) - 1,
                                    addr + at, n, hex);
    }
}

/* Blocks the GPU drew are not in the lent RAM until read back and reported. */
static bool odyssey_read_back(SGIOdysseyState *s)
{
    Error *err = NULL;
    g_autofree char *why = NULL;
    bool quiet;

    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        quiet = sgi_engine_quiesce(s->engine, ODSY_QUIESCE_NS, &err);
        if (quiet && s->gpu_enabled &&
            iris_engine_observe_all(s->engine) != IRIS_ENGINE_OK) {
            why = g_strdup(iris_engine_last_error(s->engine) ?:
                           "the GPU's drawing could not be read back");
        }
    }
    if (!quiet) {
        odyssey_fault(s, error_get_pretty(err));
        error_free(err);
        return false;
    }
    if (why) {
        odyssey_fault(s, why);
        return false;
    }
    return true;
}

static void odyssey_resume(SGIOdysseyState *s)
{
    QEMU_LOCK_GUARD(&s->engine_lock);
    iris_engine_resume(s->engine);
}

static void odyssey_vm_state(void *opaque, bool running, RunState state)
{
    SGIOdysseyState *s = opaque;

    if (running) {
        /* A fault while stopped had nothing to stop: stop again on resume. */
        if (s->fault_reported) {
            qemu_system_vmstop_request_prepare();
            qemu_system_vmstop_request(RUN_STATE_INTERNAL_ERROR);
        }
        odyssey_resume(s);
        odyssey_pump(s, false);
        /* A compose while stopped left no mark (pre_update): mark once now. */
        odyssey_frame_changed(s);
        return;
    }
    /* A stopped machine has no compose running. */
    odyssey_compose_wait(s);
    /* A worker still drawing would write after migration's last RAM pass. */
    odyssey_read_back(s);
    odyssey_pump(s, true);
}

/* A stopped machine sees no VM stop: read back before RAM is scanned. */
static int odyssey_migration_notify(NotifierWithReturn *n, MigrationEvent *e,
                                    Error **errp)
{
    SGIOdysseyState *s = container_of(n, SGIOdysseyState, migration);

    if (e->type == MIG_EVENT_SETUP && !runstate_is_running()) {
        odyssey_compose_wait(s);
        odyssey_read_back(s);
        odyssey_pump(s, true);
        odyssey_resume(s);
    }
    return 0;
}

static bool odyssey_configure(SGIOdysseyState *s, IrisVproConfig *cfg)
{
    *cfg = (IrisVproConfig) {
        .common = {
            .abi_version = IRIS_ENGINE_ABI_VERSION,
            .struct_size = sizeof(IrisVproConfig),
            .mode = s->engine_inline ? 0 : 1,
            /* x-gpu uses the shared device, which picks its adapter. */
            .gpu = IRIS_ENGINE_GPU_NONE,
        },
        .product = s->product,
        .nic_record = s->nic_record,
        .nic_serial = s->nic_serial,
        .widget = s->parent_obj.slot,
        .revision = s->revision,
        .memory_size = s->memory_size,
        .memory_banks = s->memory_banks,
        .cas_latency = s->cas_latency,
        .backend_version = s->backend_version,
    };
    return true;
}

static bool odyssey_build_widget(SGIXioBoardState *board, Error **errp)
{
    SGIOdysseyState *s = SGI_ODYSSEY(board);

    board->cpu_face = &s->regs;
    board->packet_face = &s->regs;
    board->link_reset = qdev_get_gpio_in_named(DEVICE(s), "link-reset", 0);
    return true;
}

/* Before the GPU closes, and from unrealize: nothing may touch it after. */
static void odyssey_gpu_release(void *opaque)
{
    SGIOdysseyState *s = opaque;

    /* No compose runs or calls done from here on. */
    sgi_scanout_gpu_detach(&s->scanout);
    sgi_gpu_engine_lend_detach(s->engine_lend);
    if (s->gpu && s->engine) {
        sgi_gpu_unwatch_engine(s->gpu, s->engine);
    }
    sgi_odyssey_composer_free(s->composer);
    s->composer = NULL;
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

static void odyssey_realize(DeviceState *dev, Error **errp)
{
    SGIOdysseyClass *oc = SGI_ODYSSEY_GET_CLASS(dev);
    SGIOdysseyState *s = SGI_ODYSSEY(dev);
    IrisVproConfig cfg;
    IrisEngineHost host;
    IrisEngine *engine;
    uint64_t bytes;
    Error *local_err = NULL;

    /*
     * The parent places the board in its slot, which names the widget the
     * engine answers as, and resolves the fabric.
     */
    oc->parent_realize(dev, &local_err);
    if (local_err) {
        error_propagate(errp, local_err);
        return;
    }
    if (!s->fabric) {
        error_setg(errp, "sgi-odyssey needs the fabric its interrupt "
                  "packets travel");
        return;
    }
    if (s->gpu_enabled && sgi_gpu_disabled_by_env()) {
        error_setg(errp, "x-gpu: SGI_GPU=off disables the GPU back end");
        return;
    }
    if (s->dm5 && s->product && strcmp(s->product, "v12")) {
        error_setg(errp, "dm5 needs a V12 board, not product=%s", s->product);
        return;
    }
    sgi_engine_log_init();
    odyssey_configure(s, &cfg);
    bytes = sgi_odyssey_memory_bytes(&cfg);
    if (!bytes) {
        error_setg(errp, "sgi-odyssey: the board configuration is not one "
                   "the engine can build (see the message above)");
        return;
    }
    memory_region_init_ram(&s->vram, OBJECT(s), "sgi-odyssey.vram", bytes,
                           &local_err);
    if (local_err) {
        error_propagate(errp, local_err);
        return;
    }
    cfg.common.lent_ptr = memory_region_get_ram_ptr(&s->vram);
    cfg.common.lent_len = bytes;
    s->runs_cap = bytes / (16 * KiB) + 1;
    s->runs = g_new(IrisEngineRun, s->runs_cap);
    address_space_init(&s->fabric_as, s->fabric, "sgi-odyssey.fabric");

    s->host = g_new0(SGIEngineHostCtx, 1);
    *s->host = (SGIEngineHostCtx) {
        .as = &address_space_memory,
        .notify = odyssey_notify,
        .dma_read = odyssey_dma_read,
        .opaque = s,
    };
    sgi_engine_host_init(&host, s->host);
    s->bh = qemu_bh_new_guarded(odyssey_bh, s,
                                &dev->mem_reentrancy_guard);
    s->change_bh = qemu_bh_new_guarded(odyssey_change_bh, s,
                                       &dev->mem_reentrancy_guard);
    if (s->gpu_enabled) {
        /* On the process-wide device, so the frame can be lent from it. */
        s->gpu = sgi_gpu_open();
        engine = s->gpu ? sgi_gpu_vpro_engine_new(&cfg, &host, s->gpu) : NULL;
    } else {
        engine = sgi_odyssey_new(&cfg, &host);
    }
    /* A processor may reach the FIFO pages once the parent has mapped them. */
    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        s->engine = engine;
    }
    if (!s->engine) {
        sgi_gpu_realize_error(s->gpu, "sgi-odyssey", errp);
        return;
    }
    s->engine_version = iris_engine_state_version(s->engine);
    if (s->dm5) {
        s->dm5_dev = SGI_VPRO_DM5(qdev_new(TYPE_SGI_VPRO_DM5));
        object_property_add_child(OBJECT(s), "dm5-box", OBJECT(s->dm5_dev));
        if (!qdev_realize_and_unref(DEVICE(s->dm5_dev), NULL, errp)) {
            s->dm5_dev = NULL;
            return;
        }
        sgi_odyssey_set_option_port(s->engine, s->dm5_dev,
                                    sgi_vpro_dm5_start, sgi_vpro_dm5_send,
                                    sgi_vpro_dm5_receive, sgi_vpro_dm5_stop);
    }
    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        s->composer = s->gpu_enabled ? NULL :
                      sgi_odyssey_composer_new(s->engine);
    }
    s->pump_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, odyssey_timer, s);
    s->busy_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, odyssey_busy_timer, s);
    /* Also drops the guard: an access that waits lets the big lock go. */
    memory_region_enable_lockless_io(&s->regs);
    for (unsigned i = 0; s->posted_fifo && i < ARRAY_SIZE(s->fifo_page); i++) {
        memory_region_enable_posted_writes(&s->fifo_page[i]);
        memory_region_enable_lockless_io(&s->fifo_page[i]);
    }

    s->frame_cap = ODSY_FRAME_PIXELS;
    s->frame = g_new0(uint32_t, s->frame_cap);
    sgi_scanout_init(&s->scanout, dev, &odyssey_head_ops, s);
    s->frame_width = ODSY_BOOT_WIDTH;
    s->frame_height = ODSY_BOOT_HEIGHT;
    odyssey_set_mode(s, ODSY_BOOT_WIDTH, ODSY_BOOT_HEIGHT);
    s->frame_dirty = s->lend_dirty = s->damage_all = true;
    if (s->gpu_enabled) {
        s->lend_verify = getenv("SGI_GPU_SCANOUT_VERIFY");
        s->engine_lend = sgi_gpu_vpro_lend_new(s->engine, s->gpu);
        if (s->engine_lend) {
            s->lend = sgi_gpu_lend_new(&s->scanout, s->gpu, "sgi-odyssey",
                                       &odyssey_lend_board, s);
        }
    }
    s->vm_state = qemu_add_vm_change_state_handler(odyssey_vm_state, s);
    if (s->gpu_enabled) {
        migration_add_notifier(&s->migration, odyssey_migration_notify);
        sgi_gpu_add_release(&s->release, odyssey_gpu_release, s);
    }
    odyssey_pump(s, false);
}

static void odyssey_unrealize(DeviceState *dev)
{
    SGIOdysseyClass *oc = SGI_ODYSSEY_GET_CLASS(dev);
    SGIOdysseyState *s = SGI_ODYSSEY(dev);

    /* A read back or compose on another thread still holds the frame. */
    AIO_WAIT_WHILE_UNLOCKED(NULL, s->readback != NULL || s->compose != NULL);
    if (s->vm_state) {
        qemu_del_vm_change_state_handler(s->vm_state);
        s->vm_state = NULL;
    }
    if (s->gpu_enabled) {
        migration_remove_notifier(&s->migration);
    }
    if (s->pump_timer) {
        timer_free(s->pump_timer);
        s->pump_timer = NULL;
    }
    if (s->busy_timer) {
        timer_free(s->busy_timer);
        s->busy_timer = NULL;
    }
    sgi_gpu_remove_release(&s->release);
    /* Nothing may reach the engine or its host state from here on. */
    odyssey_gpu_release(s);
    if (s->dm5_dev) {
        object_unparent(OBJECT(s->dm5_dev));
        s->dm5_dev = NULL;
    }
    if (s->bh) {
        qemu_bh_delete(s->bh);
        s->bh = NULL;
    }
    if (s->change_bh) {
        qemu_bh_delete(s->change_bh);
        s->change_bh = NULL;
    }
    oc->parent_unrealize(dev);
    address_space_destroy(&s->fabric_as);
    /* The scanout's cleanup waits for any compose still running. */
    sgi_scanout_cleanup(&s->scanout);
    g_free(s->frame);
    g_free(s->wide_frame);
    s->wide_frame = NULL;
    s->frame = NULL;
    g_free(s->runs);
    s->runs = NULL;
    g_free(s->host);
    s->host = NULL;
}

/*
 * A link reset from the Crossbow port the board sits on. The IP30 driver
 * sends one only on a Crossbow of revision code 4 or less, after its own
 * 0x16d pulse of ODSY_RESET_CONTROL, and no other software is known to
 * (inferred from analysis of the shipped kernels and PROMs). Taken as a full
 * board reset, an approximation: what a real board keeps through a link
 * reset is unknown.
 */
static void odyssey_link_reset(void *opaque, int line, int level)
{
    SGIOdysseyState *s = opaque;

    if (level) {
        trace_sgi_odyssey_board_reset("link", 0);
        device_cold_reset(DEVICE(s));
    }
}

static void odyssey_reset_hold(Object *obj, ResetType type)
{
    SGIOdysseyState *s = SGI_ODYSSEY(obj);
    Error *err = NULL;
    g_autofree char *why = NULL;
    bool ok;

    if (!s->engine) {
        return;
    }
    if (s->dm5_dev) {
        device_cold_reset(DEVICE(s->dm5_dev));
    }
    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        ok = sgi_engine_quiesce(s->engine, ODSY_QUIESCE_NS, &err) &&
             iris_engine_reset(s->engine) == IRIS_ENGINE_OK;
        if (!ok) {
            why = g_strdup(iris_engine_last_error(s->engine));
        } else if (runstate_is_running()) {
            iris_engine_resume(s->engine);
        }
    }
    if (!ok) {
        /* A faulted engine is cleared by its reset; anything else is a bug. */
        if (err) {
            error_report_err(err);
        }
        odyssey_fault(s, why ?: "reset failed");
        return;
    }
    s->fault_reported = false;
    odyssey_pump(s, true);
    s->frame_dirty = s->lend_dirty = s->damage_all = true;
    sgi_scanout_reset(&s->scanout);
}

/* Host-only qtest: the composed display pixel at x-test-pixel-x/y. */
static void odyssey_test_get_display_pixel(Object *obj, Visitor *v,
                                           const char *name, void *opaque,
                                           Error **errp)
{
    SGIOdysseyState *s = SGI_ODYSSEY(obj);
    uint32_t value = 0;

    if (DEVICE(obj)->realized) {
        s->frame_dirty = s->damage_all = true;
        qemu_console_hw_update(s->scanout.con);
        /* The update returns before a compose on another thread has landed. */
        AIO_WAIT_WHILE_UNLOCKED(NULL, s->readback != NULL ||
                                      s->compose != NULL);
        if (s->scanout.frame && s->test_pixel_x < s->scanout.mode.width &&
            s->test_pixel_y < s->scanout.mode.height) {
            value = s->scanout.frame[s->test_pixel_y * s->scanout.mode.width +
                                     s->test_pixel_x];
        }
    }
    visit_type_uint32(v, name, &value, errp);
}

/* Host-only qtest: a stale picture with no mark and no compose coming. */
static bool odyssey_test_get_lost_wake(Object *obj, Error **errp)
{
    SGIOdysseyState *s = SGI_ODYSSEY(obj);

    return s->frame_dirty && !s->compose && !s->readback &&
           s->scanout.dirty &&
           bitmap_empty(s->scanout.dirty, s->scanout.mode.height);
}

/* Host-only qtest: frames lent to GPU viewers. */
static void odyssey_test_get_lent(Object *obj, Visitor *v, const char *name,
                                  void *opaque, Error **errp)
{
    uint64_t value = sgi_gpu_engine_lend_frames(SGI_ODYSSEY(obj)->engine_lend);

    visit_type_uint64(v, name, &value, errp);
}

/* One GPU-unit counter by field, so no name picks another's value. */
typedef struct OdysseyGpuCounter {
    const char *name;
    size_t offset;
} OdysseyGpuCounter;

#define GPU_COUNTER(n, f) { "x-test-gpu-" n, offsetof(IrisVproGpuCounters, f) }
static const OdysseyGpuCounter odyssey_gpu_counters[] = {
    GPU_COUNTER("records", records),
    GPU_COUNTER("batches", batches),
    GPU_COUNTER("copies", copies),
    GPU_COUNTER("readbacks", readbacks),
    GPU_COUNTER("rejections", rejections),
    GPU_COUNTER("faults", faults),
};

/* Host-only qtest: the GPU unit's counters; 0 with no unit or when faulted. */
static void odyssey_test_get_gpu_counter(Object *obj, Visitor *v,
                                         const char *name, void *opaque,
                                         Error **errp)
{
    const OdysseyGpuCounter *counter = opaque;
    SGIOdysseyState *s = SGI_ODYSSEY(obj);
    IrisVproGpuCounters c = { };
    uint64_t value = 0;

    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        if (s->engine &&
            sgi_odyssey_gpu_counters(s->engine, &c) == IRIS_ENGINE_OK) {
            value = *(uint64_t *)((char *)&c + counter->offset);
        }
    }
    visit_type_uint64(v, name, &value, errp);
}

/*
 * x-dma-stats: JSON of the guest's DMA descriptors by destination and pixel
 * size, and why screen ones missed the row-store path.
 */
static char *odyssey_get_dma_stats(Object *obj, Error **errp)
{
    static const char *const kinds[] = {
        "screen", "memory", "sentinel", "to-host",
    };
    static const char *const slows[] = {
        "gpu", "size", "scale", "code", "rows",
    };
    SGIOdysseyState *s = SGI_ODYSSEY(obj);
    IrisVproDmaStats st;
    GString *out;
    bool ok = false;

    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        ok = s->engine &&
             sgi_odyssey_dma_stats(s->engine, &st) == IRIS_ENGINE_OK;
    }
    if (!ok) {
        error_setg(errp, "x-dma-stats: the engine is not running");
        return NULL;
    }
    out = g_string_new(NULL);
    g_string_append_printf(out, "{\"seen\":%" PRIu64 ",\"declined\":%" PRIu64
                           ",\"slow\":{", st.seen, st.declined);
    for (size_t i = 0; i < ARRAY_SIZE(slows); i++) {
        g_string_append_printf(out, "%s\"%s\":%" PRIu64, i ? "," : "",
                               slows[i], st.slow[i]);
    }
    g_string_append(out, "},\"cells\":[");
    for (size_t k = 0; k < ARRAY_SIZE(kinds); k++) {
        for (size_t b = 0; b < ARRAY_SIZE(st.cells[k]); b++) {
            const IrisVproDmaCell *c = &st.cells[k][b];

            if (!c->descriptors) {
                continue;
            }
            g_string_append_printf(out,
                "%s{\"kind\":\"%s\",\"bytes\":%zu,\"descriptors\":%" PRIu64
                ",\"pixels\":%" PRIu64 ",\"fast_descriptors\":%" PRIu64
                ",\"fast_pixels\":%" PRIu64 "}",
                out->str[out->len - 1] == '[' ? "" : ",", kinds[k], b,
                c->descriptors, c->pixels, c->fast_descriptors,
                c->fast_pixels);
        }
    }
    g_string_append(out, "]}");
    return g_string_free(out, false);
}

/*
 * Host-only qtest: store a 0xRRGGBBAA word at x-test-pixel-x/y of the colour
 * field a 1280 by 1024 screen of 16-byte pixels has at base 0x2000, 80 tiles
 * a row and the colour at byte 12 (the layout the X server programs), and
 * tell the engine the processor wrote it. For tests of the display path.
 */
static void odyssey_test_set_pixel(Object *obj, Visitor *v, const char *name,
                                   void *opaque, Error **errp)
{
    SGIOdysseyState *s = SGI_ODYSSEY(obj);
    uint32_t value;
    uint64_t tile, off;

    if (!visit_type_uint32(v, name, &value, errp)) {
        return;
    }
    if (!DEVICE(obj)->realized || s->test_pixel_x >= ODSY_BOOT_WIDTH ||
        s->test_pixel_y >= ODSY_BOOT_HEIGHT) {
        error_setg(errp, "x-test-pixel: no such pixel");
        return;
    }
    tile = (s->test_pixel_y >> 4) * 80 + (s->test_pixel_x >> 4);
    off = ((uint64_t)0x2000 << 4) +
          (((tile << 8) | ((s->test_pixel_y & 15) << 4) |
            (s->test_pixel_x & 15)) << 4) + 12;
    if (off + 4 > memory_region_size(&s->vram)) {
        error_setg(errp, "x-test-pixel: outside board memory");
        return;
    }
    /* Board memory is host-order words that hold their bytes big-endian. */
    {
        uint8_t *word = memory_region_get_ram_ptr(&s->vram) + (off & ~7ULL);
        unsigned shift = 64 - 8 * ((off & 7) + 4);
        uint64_t mask = (uint64_t)0xffffffff << shift;
        uint64_t old = ldq_he_p(word);

        stq_he_p(word, (old & ~mask) | (((uint64_t)value << shift) & mask));
    }
    if (opaque) {
        /* The board's own write: reported, with no store to mark it. */
        odyssey_board_wrote(s, off, 4);
        return;
    }
    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        iris_engine_cpu_wrote(s->engine, off, 4);
    }
    memory_region_set_dirty(&s->vram, off, 4);
    odyssey_frame_changed(s);
}

/* Host-only qtest: hold the engine's next slice open for ms; 0 lets it go. */
/*
 * Host time spent in the device while timing is on: the shell's own (shared
 * with the other heads) and what the engine's threads ran, from the engine's
 * counter, which never stops, so it is taken from the moment timing went on.
 */
static uint64_t odyssey_engine_now_ns(SGIOdysseyState *s)
{
    QEMU_LOCK_GUARD(&s->engine_lock);
    return s->engine ? iris_engine_busy_ns(s->engine) : 0;
}

static bool odyssey_test_get_busy_timing(Object *obj, Error **errp)
{
    return SGI_ODYSSEY(obj)->busy_on;
}

static void odyssey_test_set_busy_timing(Object *obj, bool value, Error **errp)
{
    SGIOdysseyState *s = SGI_ODYSSEY(obj);
    uint64_t now = odyssey_engine_now_ns(s);

    if (value && !s->busy_on) {
        s->busy_base = now;
    } else if (!value && s->busy_on) {
        s->busy_acc += now - s->busy_base;
    }
    s->busy_on = value;
    sgi_head_busy_enable(value);
}

static uint64_t odyssey_engine_busy_ns(SGIOdysseyState *s)
{
    uint64_t ns = s->busy_acc;

    if (s->busy_on) {
        ns += odyssey_engine_now_ns(s) - s->busy_base;
    }
    return ns;
}

static void odyssey_test_get_busy_ns(Object *obj, Visitor *v, const char *name,
                                     void *opaque, Error **errp)
{
    SGIOdysseyState *s = SGI_ODYSSEY(obj);
    uint64_t ns = sgi_head_busy_ns() + odyssey_engine_busy_ns(s);

    visit_type_uint64(v, name, &ns, errp);
}

static void odyssey_test_get_engine_busy_ns(Object *obj, Visitor *v,
                                            const char *name, void *opaque,
                                            Error **errp)
{
    uint64_t ns = odyssey_engine_busy_ns(SGI_ODYSSEY(obj));

    visit_type_uint64(v, name, &ns, errp);
}

/* Host-only qtest: settle the engine and read its GPU drawing back. */
static void odyssey_test_set_fence(Object *obj, Visitor *v, const char *name,
                                   void *opaque, Error **errp)
{
    SGIOdysseyState *s = SGI_ODYSSEY(obj);
    bool on;

    if (!visit_type_bool(v, name, &on, errp)) {
        return;
    }
    sgi_head_work_enter_work();
    if (on && !odyssey_read_back(s)) {
        error_setg(errp, "x-test-device-fence: the engine did not settle");
    }
    odyssey_resume(s);
    sgi_head_work_leave();
}

/* Host-only qtest: hold the engine's next slice open for ms; 0 lets it go. */
static void odyssey_test_set_hold(Object *obj, Visitor *v, const char *name,
                                  void *opaque, Error **errp)
{
    SGIOdysseyState *s = SGI_ODYSSEY(obj);
    uint32_t ms;
    int r = IRIS_ENGINE_ERROR;

    if (!visit_type_uint32(v, name, &ms, errp)) {
        return;
    }
    if (DEVICE(obj)->realized) {
        QEMU_LOCK_GUARD(&s->engine_lock);
        r = ms ? sgi_odyssey_hold_next_slice(s->engine, ms) :
                 sgi_odyssey_release_hold(s->engine);
    }
    if (!DEVICE(obj)->realized || r != IRIS_ENGINE_OK) {
        error_setg(errp, "x-test-hold-slice-ms: the engine cannot hold a slice "
                   "(inline, or not realized)");
    }
}

static void odyssey_instance_init(Object *obj)
{
    SGIOdysseyState *s = SGI_ODYSSEY(obj);

    qemu_cond_init(&s->wake);
    qemu_mutex_init(&s->engine_lock);
    qdev_init_gpio_in_named(DEVICE(obj), odyssey_link_reset, "link-reset", 1);
    memory_region_init_io(&s->regs, obj, &odyssey_ops, s, "sgi-odyssey.regs",
                          ODSY_APERTURE);
    /* An access that waits for the engine lets go of the big lock. */
    s->regs.disable_reentrancy_guard = true;
    for (unsigned i = 0; i < ARRAY_SIZE(s->fifo_page); i++) {
        memory_region_init_io(&s->fifo_page[i], obj, &odyssey_fifo_page_ops,
                              &s->fifo_page[i], "sgi-odyssey.fifo-page",
                              ODSY_FIFO_PAGE);
        s->fifo_page[i].disable_reentrancy_guard = true;
        memory_region_add_subregion(&s->regs, odyssey_fifo_page_base[i],
                                    &s->fifo_page[i]);
    }
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->regs);

    object_property_add_uint64_ptr(obj, "x-test-fast-stores",
                                   &s->test_fast_stores, OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-fast-polls",
                                   &s->test_fast_polls, OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-slow-stores",
                                   &s->test_slow_stores, OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-refused",
                                   &s->test_refused, OBJ_PROP_FLAG_READ);
    /*
     * Treat every store from outside a processor as one the processor
     * interface counted, so a qtest can watch its credit come back.
     */
    object_property_add_uint8_ptr(obj, "x-test-counted-stores",
                                  &s->test_counted_stores,
                                  OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "x-test-pixel-x", &s->test_pixel_x,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "x-test-pixel-y", &s->test_pixel_y,
                                   OBJ_PROP_FLAG_READWRITE);
    if (qtest_driver()) {
        object_property_add(obj, "x-test-pixel", "uint32", NULL, NULL,
                            odyssey_test_set_pixel, NULL, NULL);
        object_property_add(obj, "x-test-board-pixel", "uint32", NULL, NULL,
                            odyssey_test_set_pixel, NULL, obj);
        object_property_add_uint64_ptr(obj, "x-test-busy-polls",
                                       &s->test_busy_polls, OBJ_PROP_FLAG_READ);
        object_property_add_uint32_ptr(obj, "x-test-compose-delay-ms",
                                       &s->test_compose_delay_ms,
                                       OBJ_PROP_FLAG_READWRITE);
        object_property_add_uint8_ptr(obj, "x-test-mark-in-compose",
                                      &s->test_mark_in_compose,
                                      OBJ_PROP_FLAG_READWRITE);
        object_property_add_uint8_ptr(obj, "x-test-compose-fault",
                                      &s->test_compose_fault,
                                      OBJ_PROP_FLAG_READWRITE);
        object_property_add_bool(obj, "x-test-lost-wake",
                                 odyssey_test_get_lost_wake, NULL);
        object_property_add_uint64_ptr(obj, "x-test-board-writes",
                                       &s->test_board_writes,
                                       OBJ_PROP_FLAG_READ);
        object_property_add(obj, "x-test-hold-slice-ms", "uint32", NULL, NULL,
                            odyssey_test_set_hold, NULL, NULL);
        object_property_add(obj, "x-test-device-fence", "bool", NULL, NULL,
                            odyssey_test_set_fence, NULL, NULL);
        object_property_add_bool(obj, "x-test-busy-timing",
                                 odyssey_test_get_busy_timing,
                                 odyssey_test_set_busy_timing);
        object_property_add(obj, "x-test-busy-ns", "uint64", NULL,
                            odyssey_test_get_busy_ns, NULL, NULL, NULL);
        object_property_add(obj, "x-test-engine-busy-ns", "uint64", NULL,
                            odyssey_test_get_engine_busy_ns, NULL, NULL, NULL);
    }
    object_property_add(obj, "x-test-display-pixel", "uint32", NULL,
                        odyssey_test_get_display_pixel, NULL, NULL, NULL);
    object_property_add_uint64_ptr(obj, "x-test-wide-frames", &s->wide_frames,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-cpu-frames", &s->cpu_frames,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-resolved-lines",
                                   &s->scanout.lines_resolved,
                                   OBJ_PROP_FLAG_READ);
    object_property_add(obj, "x-test-lent-frames", "uint64", NULL,
                        odyssey_test_get_lent, NULL, NULL, NULL);
    for (size_t i = 0; i < ARRAY_SIZE(odyssey_gpu_counters); i++) {
        object_property_add(obj, odyssey_gpu_counters[i].name, "uint64", NULL,
                            odyssey_test_get_gpu_counter, NULL, NULL,
                            (void *)&odyssey_gpu_counters[i]);
    }
    object_property_add_str(obj, "x-dma-stats", odyssey_get_dma_stats, NULL);
    object_property_set_description(obj, "x-dma-stats",
        "DMA descriptors by destination, pixel size and path, as JSON");
    object_property_add_uint64_ptr(obj, "x-test-last-interrupt-addr",
                                   &s->test_last_interrupt_addr,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-last-interrupt-value",
                                   &s->test_last_interrupt_value,
                                   OBJ_PROP_FLAG_READ);
}

/*
 * "product" selects one marketed board, v12 (the measured board), v10, v8 or
 * v6. Selecting one overrides "revision", "memory-size", "memory-banks" and
 * "backend-version"; left unset, each keeps its own default or override. The
 * table is the engine's.
 */
static const Property odyssey_properties[] = {
    DEFINE_PROP_LINK("pi", SGIOdysseyState, pi, TYPE_SGI_PI_GFX, Object *),
    DEFINE_PROP_UINT32("revision", SGIOdysseyState, revision, 0xa),
    DEFINE_PROP_UINT32("memory-size", SGIOdysseyState, memory_size, 128),
    DEFINE_PROP_UINT32("memory-banks", SGIOdysseyState, memory_banks, 4),
    DEFINE_PROP_UINT32("cas-latency", SGIOdysseyState, cas_latency, 3),
    DEFINE_PROP_UINT32("backend-version", SGIOdysseyState, backend_version, 1),
    DEFINE_PROP_STRING("product", SGIOdysseyState, product),
    DEFINE_PROP_UINT64("nic-serial", SGIOdysseyState, nic_serial,
                       0x51454d55ULL << 16 | 'G' << 8),
    DEFINE_PROP_STRING("nic-record", SGIOdysseyState, nic_record),
    /* The engine draws on a host GPU; a software one needs SGI_GPU=software. */
    DEFINE_PROP_BOOL("x-gpu", SGIOdysseyState, gpu_enabled, false),
    /* Off only to compare against the unposted path in a test. */
    DEFINE_PROP_BOOL("x-posted-fifo", SGIOdysseyState, posted_fifo, true),
    /* The engine runs each store in the call, for tests that need no waits. */
    DEFINE_PROP_BOOL("x-engine-inline", SGIOdysseyState, engine_inline, false),
    /* The DM5 option on a V12: its video breakout box on the option port. */
    DEFINE_PROP_BOOL("dm5", SGIOdysseyState, dm5, false),
    DEFINE_PROP_LINK("fabric", SGIOdysseyState, fabric, TYPE_MEMORY_REGION,
                     MemoryRegion *),
};

/*
 * The engine's state, which excludes the board memory (a RAM block of its
 * own), is quiesced and streamed to a blob when the machine saves.
 */
static int odyssey_pre_save(void *opaque)
{
    SGIOdysseyState *s = opaque;
    g_autoptr(GByteArray) blob = g_byte_array_new();
    Error *err = NULL;
    bool ok;

    WITH_QEMU_LOCK_GUARD(&s->engine_lock) {
        ok = sgi_engine_quiesce(s->engine, ODSY_QUIESCE_NS, &err) &&
             sgi_engine_save(s->engine, blob, &err);
    }
    if (!ok) {
        error_report_err(err);
        return -EINVAL;
    }
    s->saved_len = blob->len;
    s->saved_state = g_byte_array_free(g_steal_pointer(&blob), false);
    return 0;
}

static void odyssey_post_save(void *opaque)
{
    SGIOdysseyState *s = opaque;

    g_free(s->saved_state);
    s->saved_state = NULL;
    s->saved_len = 0;
}

static int odyssey_post_load(void *opaque, int version_id)
{
    SGIOdysseyState *s = opaque;
    Error *err = NULL;
    int ret = 0;

    qemu_mutex_lock(&s->engine_lock);
    if (s->engine_version != iris_engine_state_version(s->engine)) {
        error_report("sgi-odyssey: the stream's engine state is version %u, "
                     "this build's is %u", s->engine_version,
                     iris_engine_state_version(s->engine));
        ret = -EINVAL;
    } else if (!sgi_engine_quiesce(s->engine, ODSY_QUIESCE_NS, &err) ||
               !sgi_engine_load(s->engine, s->saved_state, s->saved_len,
                                &err)) {
        error_report_err(err);
        iris_engine_reset(s->engine);
        ret = -EINVAL;
    }
    qemu_mutex_unlock(&s->engine_lock);
    g_free(s->saved_state);
    s->saved_state = NULL;
    s->saved_len = 0;
    s->frame_dirty = s->lend_dirty = s->damage_all = true;
    odyssey_pump(s, false);
    return ret;
}

/*
 * Version 53 is the first stream of the engine-backed board. The earlier
 * ones carried the model's own registers, planes and object pool, which the
 * engine does not have, so they are refused.
 */
static const VMStateDescription vmstate_sgi_odyssey = {
    .name = TYPE_SGI_ODYSSEY,
    .version_id = 53,
    .minimum_version_id = 53,
    .pre_save = odyssey_pre_save,
    .post_save = odyssey_post_save,
    .post_load = odyssey_post_load,
    .fields = (const VMStateField[]) {
        /* The slot, which the destination board's must match. */
        VMSTATE_STRUCT(parent_obj, SGIOdysseyState, 0,
                       vmstate_sgi_xio_board_slot, SGIXioBoardState),
        VMSTATE_UINT32(engine_version, SGIOdysseyState),
        VMSTATE_UINT32(saved_len, SGIOdysseyState),
        VMSTATE_VBUFFER_ALLOC_UINT32(saved_state, SGIOdysseyState, 0, NULL,
                                     saved_len),
        VMSTATE_END_OF_LIST()
    },
};

static void odyssey_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);
    SGIXioBoardClass *bc = SGI_XIO_BOARD_CLASS(oc);
    SGIOdysseyClass *odc = SGI_ODYSSEY_CLASS(oc);

    dc->desc = "SGI Odyssey (VPro) graphics board";
    dc->vmsd = &vmstate_sgi_odyssey;
    dc->user_creatable = true;
    device_class_set_props(dc, odyssey_properties);
    device_class_set_parent_realize(dc, odyssey_realize, &odc->parent_realize);
    device_class_set_parent_unrealize(dc, odyssey_unrealize,
                                      &odc->parent_unrealize);
    rc->phases.hold = odyssey_reset_hold;
    bc->build_widget = odyssey_build_widget;
}

static void odyssey_instance_finalize(Object *obj)
{
    qemu_mutex_destroy(&SGI_ODYSSEY(obj)->engine_lock);
}

static const TypeInfo odyssey_types[] = {
    {
        .name = TYPE_SGI_ODYSSEY,
        .parent = TYPE_SGI_XIO_BOARD,
        .instance_size = sizeof(SGIOdysseyState),
        .class_size = sizeof(SGIOdysseyClass),
        .instance_init = odyssey_instance_init,
        .instance_finalize = odyssey_instance_finalize,
        .class_init = odyssey_class_init,
    },
};

DEFINE_TYPES(odyssey_types)
