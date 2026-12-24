/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI KONA (InfiniteReality) pipe, crosstalk part 0xc102: the XIO shell
 * around the engine in sgi-kona. An engine fault stops the machine.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/error-report.h"
#include "qemu/main-loop.h"
#include "qemu/rcu.h"
#include "qemu/units.h"
#include "qemu/bitmap.h"
#include "qemu/module.h"
#include "hw/core/cpu.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/display/sgi-gpu-engine.h"
#include "hw/display/sgi-gpu-kona.h"
#include "hw/display/sgi/gpu-lend.h"
#include "hw/display/sgi/engine-host.h"
#include "hw/display/sgi/head-guard.h"
#include "hw/mips/sgi/pi-gfx.h"
#include "hw/misc/sgi-xio-widget.h"
#include "hw/misc/sgi-kona.h"
#include "hw/misc/sgi-kona-gvo.h"
#include "hw/misc/sgi-kona-tvo.h"
#include "qemu/aio-wait.h"
#include "block/thread-pool.h"
#include "sgi_kona.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "qapi/qapi-builtin-visit.h"
#include "qapi/visitor.h"
#include "system/block-backend.h"
#include "system/dma.h"
#include "system/qtest.h"
#include "system/runstate.h"
#include "system/system.h"
#include "trace.h"

/* One widget's worth of crosstalk address space; the rest reads unmapped. */
#define KONA_APERTURE (16 * MiB)
#define KONA_BOOT_WIDTH 1280
#define KONA_BOOT_HEIGHT 1024
/* The largest managed area the scan-out can show. */
#define KONA_FRAME_PIXELS (1920 * 1200)
/* The engine's limit on each side of the managed area. */
#define KONA_MAX_MANAGED_SIDE 4096
/* The retrace rate until a format load gives the pipe's own (approximation). */
#define KONA_FIELD_HZ 60
/* Stores the engine runs between looks at the clock, and slices a pump runs. */
#define KONA_RUN_OPS (1 << 14)
#define KONA_PUMP_SLICES 16
/* The flash EEPROM's size, and so its image's. */
#define KONA_FLASH_SIZE 0x80000
/* How long a VM stop, reset or save waits for the engine to finish. */
#define KONA_QUIESCE_NS (10 * NANOSECONDS_PER_SECOND)
/* An access that sees no event from the engine this long stops the machine. */
#define KONA_STALL_NS (30 * NANOSECONDS_PER_SECOND)
/* A waiting access sleeps this long in the engine for its worker. */
#define KONA_HELD_WAIT_NS (100 * SCALE_US)
/* The GVO channel's video output chip id, which names it in a request. */
#define KONA_GVO_VOC_ID 0xc6
/* The GVO's control register, which forms the low bits of its output. */
#define KONA_GVO_CONTROL 0xc006

/* The engine has stopped: say why once, and stop the machine. */
static void kona_fault(SGIKonaState *s, const char *why)
{
    if (s->fault_reported) {
        return;
    }
    s->fault_reported = true;
    error_report("sgi-kona: %s; stopping the machine", why);
    qemu_system_vmstop_request_prepare();
    qemu_system_vmstop_request(RUN_STATE_INTERNAL_ERROR);
}

static void kona_check_fault(SGIKonaState *s)
{
    const char *why = iris_engine_fault(s->engine);

    if (why) {
        kona_fault(s, why);
    }
}

/* An interrupt packet into the widget-addressed fabric. */
static void kona_send_packet(SGIKonaState *s, const IrisEnginePacket *p)
{
    hwaddr where;

    if (!sgi_xio_compose("sgi-kona", p->widget, p->addr, &where)) {
        return;
    }
    /* Retain the packet for host-only qtest inspection. */
    s->test_last_interrupt_addr = where;
    s->test_last_interrupt_value = p->vector |
                                   (p->level ? SGI_XIO_INTERRUPT_SET : 0);
    sgi_xio_send_interrupt(&s->fabric_as, where, p->vector, p->level);
}

/* The number the engine echoes with the credits of node's stores; 0: none. */
/*
 * Credits go to the store's own Hub (software expectation); the routing of
 * held and parked ones is inferred.
 */
static uint32_t kona_source_id(SGIKonaState *s, Object *node)
{
    for (unsigned i = 0; node && i < SGI_KONA_SOURCES; i++) {
        if (s->sources[i] == node) {
            return i + 1;
        }
        if (!s->sources[i]) {
            s->sources[i] = node;
            return i + 1;
        }
    }
    if (node && !s->sources_full_logged) {
        s->sources_full_logged = true;
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-kona: more than %d Hubs send "
                      "stores; the rest's credits go to \"pi\"\n",
                      SGI_KONA_SOURCES);
    }
    return 0;
}

/* The node whose map routes a source's credits: its Hub, else "pi". */
static Object *kona_credit_node(SGIKonaState *s, uint32_t source)
{
    Object *node = source && source <= SGI_KONA_SOURCES ?
                   s->sources[source - 1] : NULL;

    return node ?: s->pi;
}

static void kona_return_credits(SGIKonaState *s, uint32_t source,
                                uint32_t retired)
{
    Object *node = kona_credit_node(s, source);

    if (!retired) {
        return;
    }
    if (!node) {
        if (!s->unlinked_logged) {
            s->unlinked_logged = true;
            qemu_log_mask(LOG_UNIMP, "sgi-kona: no \"pi\" link; graphics"
                          " credits are not returned\n");
        }
        return;
    }
    sgi_pi_gfx_repay_credits(node, s->parent_obj.slot, retired);
}

/* Deliver what the engine queued, in order, under the big lock. */
static void kona_drain(SGIKonaState *s)
{
    IrisEngineEvent ev[32];
    size_t n;

    while ((n = iris_engine_drain_events(s->engine, ev, ARRAY_SIZE(ev)))) {
        for (size_t i = 0; i < n; i++) {
            const IrisEngineEvent *e = &ev[i];

            switch (e->kind) {
            case IRIS_ENGINE_EVENT_INTERRUPT:
                kona_send_packet(s, &e->data.packet);
                break;
            case IRIS_ENGINE_EVENT_CREDITS:
                kona_return_credits(s, e->data.credits.source,
                                    e->data.credits.retired);
                break;
            case IRIS_ENGINE_EVENT_BUS_FAULT:
                qemu_log_mask(LOG_GUEST_ERROR, "sgi-kona: DMA %s at "
                              "0x%" PRIx64 " reached no RAM\n",
                              e->data.bus_fault.write ? "write" : "read",
                              e->data.bus_fault.addr);
                break;
            case IRIS_ENGINE_EVENT_NOTE:
                trace_sgi_kona_note(e->data.text);
                break;
            case IRIS_ENGINE_EVENT_DEVICE_FAULT:
            case IRIS_ENGINE_EVENT_GPU_LOST:
                kona_fault(s, e->data.text);
                break;
            default:
                break;
            }
        }
    }
}

/* Rows of a head's picture changed: tell viewers; its wide frame is stale. */
static void kona_rows_dirty(SGIKonaHead *head, int first, int count)
{
    head->wide_stale = true;
    head->wide_fresh = false;
    /* A compose out misses them, and its resolve clears them: mark again. */
    if (head->compose && count > 0) {
        head->late_first = MIN(head->late_first, (uint32_t)MAX(first, 0));
        head->late_end = MAX(head->late_end, (uint32_t)MAX(first + count, 0));
    }
    sgi_scanout_invalidate(&head->scanout, first, count);
}

/* Every head's picture and head 0's lent frame are stale. */
static void kona_dirty(SGIKonaState *s)
{
    for (unsigned i = 0; i < s->live_heads; i++) {
        kona_rows_dirty(&s->heads[i], 0, s->heads[i].scanout.mode.height);
    }
    s->lend_dirty = true;
}

/* Mark the rows the engine drew or changed since the last look. */
static void kona_poll_damage(SGIKonaState *s)
{
    for (unsigned i = 0; i < s->live_heads; i++) {
        uint32_t first = 0, end = 0;

        if (s->heads[i].frame_width &&
            sgi_kona_take_damage(s->engine, i, &first, &end) ==
            IRIS_ENGINE_OK && end > first) {
            kona_rows_dirty(&s->heads[i], first, end - first);
        }
    }
}

/*
 * A head's scan-out mode: the timing a format load gave its channel, else a
 * 60 Hz field of no known totals.
 */
static SGIScanoutMode kona_mode(SGIKonaHead *head, uint32_t w, uint32_t h)
{
    SGIScanoutMode mode = {
        .width = w, .height = h, .frame_clocks = 1, .clock_hz = KONA_FIELD_HZ,
    };

    if (head->timed) {
        mode.frame_clocks = head->timing.frame_clocks;
        mode.clock_hz = head->timing.clock_hz;
        /* Head 0 retraces once a frame when a field is a whole picture. */
        mode.fields = (head->index == 0 &&
                       head->timing.lines >=
                       (uint64_t)head->timing.fields * h) ?
                      1 : head->timing.fields;
        mode.lines = head->timing.lines;
    }
    return mode;
}

static const SGIHeadOps kona_head_ops;

/* The head for the engine's head i. */
static void kona_head_create(SGIKonaState *s, unsigned i)
{
    SGIKonaHead *head = &s->heads[i];

    head->kona = s;
    head->index = i;
    /* Head 0 shows the boot frame; the rest grow to their window's size. */
    head->frame_cap = i ? 0 : MAX((size_t)KONA_FRAME_PIXELS,
                                  (size_t)s->managed_width * s->managed_height);
    head->frame = g_new0(uint32_t, head->frame_cap);
    sgi_scanout_init_head(&head->scanout, DEVICE(s), i, &kona_head_ops, head);
    /* Only head 0 steers: the XMAP glyph cursor is channel 0's. */
    sgi_scanout_set_steerable(&head->scanout, i == 0);
    head->live = true;
    s->live_heads = i + 1;
}

static void kona_set_size(SGIKonaHead *head, uint32_t w, uint32_t h)
{
    if (w != head->frame_width || h != head->frame_height) {
        SGIScanoutMode mode = kona_mode(head, w, h);

        head->frame_width = w;
        head->frame_height = h;
        sgi_scanout_set_mode(&head->scanout, &mode);
    }
}

/* A new size, and every line of the head marked for the viewers. */
static void kona_show_size(SGIKonaHead *head, uint32_t w, uint32_t h)
{
    kona_set_size(head, w, h);
    sgi_scanout_invalidate_all(&head->scanout);
}

/* The size of a head with no picture yet, from an engine call with no rows. */
static void kona_head_probe(SGIKonaHead *head)
{
    IrisKonaScan *scan = sgi_kona_scan_begin(head->kona->engine);
    uint32_t w = 0, h = 0;

    if (!scan) {
        return;
    }
    sgi_kona_scan_rows(scan, head->index, 0, 0, NULL, 0, &w, &h);
    sgi_kona_scan_end(scan);
    if (w && h) {
        kona_set_size(head, w, h);
    }
}

/*
 * A head whose channel stopped has nothing to show; the console stays for
 * the channel that may run again.
 */
static void kona_head_blank(SGIKonaHead *head)
{
    SGIScanoutMode none = { 0 };

    if (head->frame_width || head->frame_height || head->timed) {
        head->frame_width = head->frame_height = 0;
        head->timed = false;
        sgi_scanout_set_mode(&head->scanout, &none);
    }
}

/* A new format timing, or none after a reset, is a new scan-out mode. */
static void kona_follow_timing(SGIKonaHead *head)
{
    SGIKonaState *s = head->kona;
    IrisEngineHeadTiming t;
    bool timed = iris_engine_head_timing(s->engine, head->index, &t) == 1;
    SGIScanoutMode mode;

    if (timed && head->timed && t.generation == head->generation) {
        return;
    }
    if (!timed && !head->timed) {
        return;
    }
    head->timed = timed;
    if (timed) {
        head->timing = (SGIVideoTiming) {
            .frame_clocks = t.frame_clocks, .clock_hz = t.clock_hz,
            .fields = t.fields, .lines = t.lines,
        };
        head->generation = t.generation;
    }
    if (head->frame_width && head->frame_height) {
        mode = kona_mode(head, head->frame_width, head->frame_height);
        sgi_scanout_set_mode_if_changed(&head->scanout, &mode);
    }
}

/* The GVO channel's head, or -1: the engine puts the option channel last. */
static int kona_gvo_head(SGIKonaState *s, unsigned heads)
{
    uint32_t x, y, w, h;

    if (!s->gvo || !heads ||
        sgi_kona_channel_window(s->engine, KONA_GVO_VOC_ID, &x, &y, &w, &h) !=
        IRIS_ENGINE_OK) {
        return -1;
    }
    return heads - 1;
}

static void kona_gvo_tap_frame(void *opaque, const SGIScanoutFrame *f)
{
    SGIKonaState *s = opaque;
    SGIKonaHead *head = &s->heads[s->gvo_tap_head];

    if (head->timed) {
        sgi_kona_gvo_frame(s->gvo, f, &head->timing);
    }
}

/* The tap sits on the head the GVO channel runs on, if the board has a sink. */
static void kona_follow_gvo_tap(SGIKonaState *s, unsigned heads)
{
    int want = sgi_kona_gvo_wants_frames(s->gvo) ?
               kona_gvo_head(s, heads) : -1;

    if (want == s->gvo_tap_head) {
        return;
    }
    if (s->gvo_tap_head >= 0) {
        sgi_scanout_tap_remove(&s->heads[s->gvo_tap_head].scanout,
                               &s->gvo_tap);
    }
    s->gvo_tap_head = want;
    if (want >= 0) {
        /* The head's size is the channel's window before its first frame. */
        kona_head_probe(&s->heads[want]);
        sgi_scanout_tap_add(&s->heads[want].scanout, &s->gvo_tap);
    }
}

/* Head 0's guest cursor: the glyph box or DAC image origin less its window. */
static void kona_publish_cursor(SGIKonaState *s)
{
    uint32_t wx = 0, wy = 0, ww, wh, on;
    int32_t x, y;

    if (sgi_kona_cursor(s->engine, &x, &y, &on) != IRIS_ENGINE_OK) {
        return;
    }
    if (!on) {
        sgi_scanout_cursor_hide(&s->heads[0].scanout);
        return;
    }
    sgi_kona_channel_window(s->engine, 0, &wx, &wy, &ww, &wh);
    sgi_scanout_cursor_report(&s->heads[0].scanout, x - wx, y - wy);
}

/*
 * Each head follows its own channel's size and timing; one the engine does
 * not run is blank.
 */
static void kona_follow_heads(SGIKonaState *s)
{
    unsigned n = MIN(iris_engine_heads(s->engine), s->live_heads);

    for (unsigned i = 0; i < s->live_heads; i++) {
        SGIKonaHead *head = &s->heads[i];

        if (i >= n) {
            kona_head_blank(head);
            continue;
        }
        kona_follow_timing(head);
        if (!head->frame_width) {
            kona_head_probe(head);
        }
    }
    if (s->gvo) {
        kona_follow_gvo_tap(s, n);
    }
    kona_publish_cursor(s);
}

static void kona_flash_flush(SGIKonaState *s);

/* Run the queued stores, give the engine the machine's time, deliver its output. */
static void kona_pump(SGIKonaState *s)
{
    IrisEnginePump pump = { 0 };
    bool more = false;
    int64_t t0;

    if (!s->engine || s->in_pump) {
        return;
    }
    s->in_pump = true;
    t0 = get_clock();
    sgi_head_work_enter_work();
    kona_flash_flush(s);
    for (unsigned i = 0; i < KONA_PUMP_SLICES; i++) {
        size_t ran = iris_engine_run(s->engine, KONA_RUN_OPS);

        iris_engine_advance(s->engine, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                            &pump);
        kona_drain(s);
        more = ran == KONA_RUN_OPS;
        if (!more) {
            break;
        }
    }
    if (more) {
        qemu_bh_schedule(s->bh);
    }
    if (pump.idle.state == IRIS_ENGINE_FAULTED) {
        kona_check_fault(s);
    }
    kona_follow_heads(s);
    sgi_head_work_leave();
    s->in_pump = false;
    trace_sgi_kona_pump(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                        get_clock() - t0);
}

/*
 * After an access: what it raised, and the credit it earned, go out now. The
 * worker's own events come with its bottom half.
 */
static void kona_deliver(SGIKonaState *s)
{
    if (s->engine_inline) {
        kona_pump(s);
    } else if (iris_engine_events_pending(s->engine)) {
        kona_drain(s);
    }
}

static void kona_notify(void *opaque)
{
    SGIKonaState *s = opaque;

    qatomic_inc(&s->progress);
    qemu_cond_broadcast(&s->wake);
    qemu_bh_schedule(s->bh);
}

static void kona_bh(void *opaque)
{
    SGIKonaState *s = opaque;
    uint32_t w, h;


    if (s->lend_resize) {
        /* A lent compose found a size the display does not have. */
        s->lend_resize = false;
        if (sgi_gpu_engine_lend_size(s->engine_lend, &w, &h)) {
            s->lend_gen = 0;
            s->lend_dirty = true;
            kona_show_size(&s->heads[0], w, h);
        }
    }
    kona_pump(s);
}

/* A store: the first since a lent compose wakes the lent viewers. */
static void kona_frame_changed(SGIKonaState *s)
{
    if (s->lend && !s->lend_dirty) {
        sgi_scanout_invalidate_all(&s->heads[0].scanout);
    }
    s->lend_dirty = true;
}

/* The virtual time of a traced access, so a replay can reproduce it. */
static uint64_t kona_trace_vtime(void)
{
    return trace_event_get_state_backends(TRACE_SGI_KONA_PIO_WRITE) ?
           qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) : 0;
}

/* One access's wait: when its stall began and the progress it last saw. */
typedef struct KonaWait {
    int64_t since;
    unsigned seen;
} KonaWait;

/*
 * Wait for the engine, the big lock held for 100 us then let go; false after
 * KONA_STALL_NS idle.
 */
static bool kona_wait(SGIKonaState *s, KonaWait *w)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_REALTIME);
    unsigned progress = qatomic_read(&s->progress);

    if (!w->since || progress != w->seen) {
        w->since = now;
        w->seen = progress;
    } else if (now - w->since > KONA_STALL_NS) {
        kona_fault(s, "an access waited too long for the engine");
        return false;
    }
    if (sgi_engine_wait_idle(s->engine,
                             s->engine_inline ? 0 : KONA_HELD_WAIT_NS)) {
        return true;
    }
    if (bql_locked()) {
        qemu_cond_timedwait_bql(&s->wake, 2);
    } else {
        g_usleep(2000);
    }
    return !s->fault_reported;
}

static MemTxResult kona_mmio_read(void *opaque, hwaddr addr, uint64_t *data,
                                  unsigned size, MemTxAttrs attrs)
{
    SGIKonaState *s = opaque;
    uint64_t value = 0;
    uint64_t seq = s->trace_sequence++;
    uint64_t vtime = kona_trace_vtime();
    int cpu = current_cpu ? current_cpu->cpu_index : -1;
    KonaWait waited = { 0 };
    int r;

    sgi_head_work_enter_work();
    /* What the worker raised since the last access goes out first. */
    kona_deliver(s);
    while ((r = iris_engine_read(s->engine, addr, size * 8, &value)) ==
           IRIS_ENGINE_BUSY) {
        if (!kona_wait(s, &waited)) {
            r = IRIS_ENGINE_FAULT;
            break;
        }
    }
    if (r != IRIS_ENGINE_OK) {
        value = 0;
        kona_check_fault(s);
    }
    trace_sgi_kona_pio_read(seq, cpu, addr, value, size, vtime);
    *data = value;
    sgi_head_work_leave();
    return MEMTX_OK;
}

/* The engine names the widget its DMA goes to whenever it changes. */
static void kona_dma_widget(void *user, uint32_t widget)
{
    SGIKonaState *s = user;

    qatomic_set(&s->dma_widget, widget);
}

static MemTxResult kona_mmio_write(void *opaque, hwaddr addr, uint64_t value,
                                   unsigned size, MemTxAttrs attrs)
{
    SGIKonaState *s = opaque;
    /* A qtest access is no processor's, and never charged a credit. */
    bool counted = current_cpu ? sgi_pi_gfx_store_counted() :
                   s->test_counted_stores;
    Object *node = sgi_pi_gfx_store_source() ?: s->pi;
    uint32_t source = current_cpu ? kona_source_id(s, node) : 0;
    Object *owner = kona_credit_node(s, source);
    KonaWait waited = { 0 };
    int r;

    sgi_head_work_enter_work();
    trace_sgi_kona_pio_write(s->trace_sequence++,
                             current_cpu ? current_cpu->cpu_index : -1, addr,
                             value, size, kona_trace_vtime());
    kona_frame_changed(s);
    s->stored = true;
    /* Owed from the Hub's charge, so a map rewrite can settle it. */
    if (counted && owner) {
        sgi_pi_gfx_owe_credits(owner, s->parent_obj.slot, 1);
    }
    for (;;) {
        /*
         * Sticky, so set on each try. An uncharged store still names its
         * Hub, which the credits held for earlier stores go back to.
         */
        iris_engine_set_source(s->engine, source, counted);
        r = iris_engine_write(s->engine, addr, size * 8, value);
        if (r != IRIS_ENGINE_BUSY) {
            break;
        }
        if (!kona_wait(s, &waited)) {
            r = IRIS_ENGINE_FAULT;
            break;
        }
    }
    if (r != IRIS_ENGINE_OK) {
        kona_check_fault(s);
    }
    /* What the store raised, and the credit it earned, go out now. */
    kona_deliver(s);
    sgi_head_work_leave();
    return MEMTX_OK;
}

static const MemoryRegionOps kona_ops = {
    .read_with_attrs = kona_mmio_read,
    .write_with_attrs = kona_mmio_write,
    .endianness = DEVICE_BIG_ENDIAN,
    /* A doubleword store reaches the engine whole, to tell data from pairs. */
    .valid = { .min_access_size = 4, .max_access_size = 8 },
    .impl = { .min_access_size = 4, .max_access_size = 8 },
};

/* The engine's DMA: a host physical address, through the fabric to the Hub. */
static int kona_bus_access(SGIKonaState *s, uint64_t addr, uint8_t *buf,
                           size_t len, bool write)
{
    hwaddr where;
    MemTxResult r;

    if (!sgi_xio_compose("sgi-kona", qatomic_read(&s->dma_widget), addr,
                         &where)) {
        return 1;
    }
    r = write ? dma_memory_write(&s->fabric_as, where, buf, len,
                                 MEMTXATTRS_UNSPECIFIED) :
                dma_memory_read(&s->fabric_as, where, buf, len,
                                MEMTXATTRS_UNSPECIFIED);
    trace_sgi_kona_dma(addr, len, write, r);
    return r != MEMTX_OK;
}

static int kona_bus_read(void *opaque, uint64_t addr, uint8_t *buf,
                         size_t len)
{
    return kona_bus_access(opaque, addr, buf, len, false);
}

static int kona_bus_write(void *opaque, uint64_t addr, const uint8_t *buf,
                          size_t len)
{
    return kona_bus_access(opaque, addr, (uint8_t *)buf, len, true);
}

/* The worker's DMA: the bus path's widget, then the RAM-only callbacks. */
static int kona_ram_read(void *user, uint64_t addr, uint8_t *buf, size_t len,
                         uint32_t swap)
{
    SGIEngineHostCtx *c = user;
    SGIKonaState *s = c->opaque;
    hwaddr where;
    int r;

    if (!sgi_xio_compose("sgi-kona", qatomic_read(&s->dma_widget), addr,
                         &where)) {
        return 1;
    }
    r = s->host_ram_read(c, where, buf, len, swap);
    trace_sgi_kona_dma(addr, len, false, r);
    if (r) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-kona: DMA read at 0x%" PRIx64
                      " reached no RAM\n", addr);
    }
    return r;
}

static int kona_ram_write(void *user, uint64_t addr, const uint8_t *buf,
                          size_t len, uint32_t swap)
{
    SGIEngineHostCtx *c = user;
    SGIKonaState *s = c->opaque;
    hwaddr where;
    int r;

    if (!sgi_xio_compose("sgi-kona", qatomic_read(&s->dma_widget), addr,
                         &where)) {
        return 1;
    }
    r = s->host_ram_write(c, where, buf, len, swap);
    trace_sgi_kona_dma(addr, len, true, r);
    if (r) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-kona: DMA write at 0x%" PRIx64
                      " reached no RAM\n", addr);
    }
    return r;
}

/*
 * The retrace: a frame boundary for the engine's swaps and video interrupt.
 * Head 0's is the pipe's (the lowest running channel's); the others only show.
 */
static void kona_retrace(void *opaque)
{
    SGIKonaHead *head = opaque;
    SGIKonaState *s = head->kona;

    if (!s->engine) {
        return;
    }
    trace_sgi_kona_retrace(head->index, head->scanout.frames,
                           qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) -
                           sgi_scanout_retrace_time(&head->scanout,
                                                    head->scanout.frames));
    if (head->index == 0) {
        int64_t t0 = get_clock();

        iris_engine_frame(s->engine, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
        trace_sgi_kona_frame(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                             get_clock() - t0);
        /* A swap the guest stored since the last retrace shows at this one. */
        s->lend_dirty |= s->stored;
        s->stored = false;
        kona_poll_damage(s);
        /* A lent frame still to compose is shown at this retrace. */
        if (s->lend && s->lend_dirty) {
            sgi_scanout_invalidate_all(&head->scanout);
        }
    }
    kona_pump(s);
}

/* Whether the engine still has work, so the next frame shows more of it. */
static bool kona_busy(SGIKonaState *s)
{
    IrisEngineIdle idle;

    iris_engine_wait_idle(s->engine, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), 0,
                          &idle);
    return idle.state != IRIS_ENGINE_IDLE;
}

/* x-test-compose-delay-ms, after a read, so a test can draw behind it. */
static void kona_test_delay(SGIKonaState *s)
{
    if (s->test_compose_delay_ms) {
        g_usleep(s->test_compose_delay_ms * 1000);
    }
}

/* The compose itself, on any thread: rows of the head's picture into frame. */
static int kona_scan_rows(SGIKonaHead *head, IrisKonaScan *scan,
                          uint32_t first, uint32_t end, uint32_t *frame,
                          size_t cap, uint32_t *w, uint32_t *h)
{
    int64_t t0 = get_clock();
    int r;

    r = sgi_kona_scan_rows(scan, head->index, first, end, frame, cap, w, h);
    qatomic_inc(&head->kona->test_compose_reads);
    kona_test_delay(head->kona);
    trace_sgi_kona_compose(head->index, "rows", first, end,
                           qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                           get_clock() - t0);
    return r;
}

/* Rows of the head's picture into its frame, the big lock let go meanwhile. */
static int kona_scan(SGIKonaHead *head, IrisKonaScan *scan, uint32_t first,
                     uint32_t end, uint32_t *w, uint32_t *h)
{
    bool locked = bql_locked();
    int r;

    if (locked) {
        bql_unlock();
    }
    r = kona_scan_rows(head, scan, first, end, head->frame, head->frame_cap,
                       w, h);
    if (locked) {
        bql_lock();
    }
    head->kona->test_composed_rows += end - first;
    return r;
}

/*
 * The marked rows' span and a scan source, or NULL: nothing to compose. With
 * wide, the GVO tap's 10-bit frame counts as something when it is stale.
 */
static IrisKonaScan *kona_compose_begin(SGIKonaHead *head, bool *wide,
                                        unsigned long *first,
                                        unsigned long *end)
{
    SGIKonaState *s = head->kona;
    unsigned long lines = head->scanout.mode.height;
    IrisKonaScan *scan;

    if (!s->engine) {
        return NULL;
    }
    kona_poll_damage(s);
    *wide = *wide && s->gvo_tap_head == (int)head->index && head->wide_stale;
    *first = head->scanout.dirty ? find_first_bit(head->scanout.dirty, lines)
                                 : lines;
    if (*first >= lines && !*wide) {
        return NULL;
    }
    *end = *first < lines ? find_last_bit(head->scanout.dirty, lines) + 1
                          : *first;
    scan = sgi_kona_scan_begin(s->engine);
    if (!scan) {
        kona_check_fault(s);
    }
    return scan;
}

/* After the rows: another size composes the whole picture, then it shows. */
static void kona_compose_end(SGIKonaHead *head, IrisKonaScan *scan, int r,
                             uint32_t w, uint32_t h, bool rows)
{
    SGIKonaState *s = head->kona;

    if (w && h && (r == IRIS_ENGINE_ERROR || w != head->frame_width ||
                   h != head->frame_height)) {
        /* Another size: the whole picture, in a buffer that holds it. */
        if ((uint64_t)w * h > head->frame_cap) {
            g_free(head->frame);
            head->frame_cap = (size_t)w * h;
            head->frame = g_new0(uint32_t, head->frame_cap);
        }
        r = kona_scan(head, scan, 0, h, &w, &h);
        rows = true;
    }
    sgi_kona_scan_end(scan);
    if (r != IRIS_ENGINE_OK || !w || !h || !head->frame_width || !rows) {
        /* No picture, or a processor blanked the head meanwhile. */
        return;
    }
    /* A processor may have changed the size meanwhile. */
    kona_set_size(head, w, h);
    s->cpu_frames++;
    trace_sgi_kona_scanout("cpu", head->frame_width, head->frame_height);
}

/* A head's compose on a pool thread, until its done has run. */
typedef struct KonaCompose {
    SGIKonaHead *head;
    IrisKonaScan *scan;
    uint32_t first, end, w, h;
    uint32_t *frame;
    size_t cap;
    int r;
    bool wide;                  /* the GVO tap's 10-bit frame too */
    uint32_t control;           /* the GVO's control register for it */
    uint32_t *wide_frame;
    size_t wide_cap;
    uint32_t ww, wh;
    int wr;
    bool claimed;               /* a thread has taken the compose to run */
    bool finished;              /* a pre_update took the result already */
    QemuEvent ran;
    void (*done)(void *opaque);
    void *done_opaque;
} KonaCompose;

static void kona_compose_finish(KonaCompose *c)
{
    SGIKonaHead *head = c->head;

    c->finished = true;
    head->kona->test_composed_rows += c->end - c->first;
    kona_compose_end(head, c->scan, c->r, c->w, c->h, c->end > c->first);
    if (!c->wide) {
        return;
    }
    if (c->wr == IRIS_ENGINE_OK && c->ww == head->frame_width &&
        c->wh == head->frame_height) {
        head->wide_fresh = true;
        head->kona->wide_frames++;
    } else {
        head->wide_stale = true;
    }
}

/* The compose, on whichever thread claims it first. */
static void kona_compose_run(KonaCompose *c)
{
    if (qatomic_xchg(&c->claimed, true)) {
        return;
    }
    c->r = kona_scan_rows(c->head, c->scan, c->first, c->end, c->frame, c->cap,
                          &c->w, &c->h);
    if (c->wide) {
        int64_t t0 = get_clock();

        c->wr = sgi_kona_scan_wide(c->scan, c->head->index, c->control,
                                   c->wide_frame, c->wide_cap, &c->ww, &c->wh);
        kona_test_delay(c->head->kona);
        trace_sgi_kona_compose(c->head->index, "wide", 0, c->wh,
                               qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                               get_clock() - t0);
    }
    qemu_event_set(&c->ran);
}

static int kona_compose_job(void *opaque)
{
    kona_compose_run(opaque);
    return 0;
}

/*
 * An update that composes here takes the one on a pool thread first, and
 * runs it itself if no pool thread has started it (one may need the loop).
 */
static bool kona_compose_wait(SGIKonaHead *head)
{
    KonaCompose *c = head->compose;

    if (c && !c->finished) {
        bool locked = bql_locked();

        if (locked) {
            bql_unlock();
        }
        kona_compose_run(c);
        if (locked) {
            bql_lock();
        }
        qemu_event_wait(&c->ran);
        kona_compose_finish(c);
    }
    return c;
}

static void kona_compose_done(void *opaque, int ret)
{
    KonaCompose *c = opaque;
    SGIKonaHead *head = c->head;
    uint32_t first, end;

    if (!c->finished) {
        kona_compose_finish(c);
    }
    head->compose = NULL;
    /* Taken first: done() may start the next compose, which resets them. */
    first = head->late_first;
    end = head->late_end;
    c->done(c->done_opaque);
    if (end > first) {
        kona_rows_dirty(head, first, end - first);
    }
    qemu_event_destroy(&c->ran);
    g_free(c);
}

/* pre_update on a pool thread, so no timer waits for the compose. */
static bool kona_pre_update_async(void *opaque, void (*done)(void *),
                                  void *done_opaque)
{
    SGIKonaHead *head = opaque;
    SGIKonaState *s = head->kona;
    unsigned long first, end;
    IrisKonaScan *scan;
    KonaCompose *c;
    bool wide = head->scanout.tap_due;
    uint32_t control = 0;

    if (head->compose) {
        return false;
    }
    scan = kona_compose_begin(head, &wide, &first, &end);
    if (!scan) {
        return false;
    }
    if (wide) {
        if (head->wide_cap < head->frame_cap) {
            g_free(head->wide_frame);
            head->wide_cap = head->frame_cap;
            head->wide_frame = g_new0(uint32_t, head->wide_cap);
        }
        sgi_kona_gvo_bus_read(s->gvo, KONA_GVO_CONTROL, &control);
        head->wide_stale = false;
    }
    c = g_new0(KonaCompose, 1);
    *c = (KonaCompose) {
        .head = head, .scan = scan, .first = first, .end = end,
        .frame = head->frame, .cap = head->frame_cap,
        .wide = wide, .control = control,
        .wide_frame = head->wide_frame, .wide_cap = head->wide_cap,
        .done = done, .done_opaque = done_opaque,
    };
    qemu_event_init(&c->ran, false);
    head->late_first = UINT32_MAX;
    head->late_end = 0;
    head->compose = c;
    thread_pool_submit_aio(kona_compose_job, c, kona_compose_done, c);
    return true;
}

/* Compose the rows marked since the last update; the scan-out resolves them. */
static void kona_pre_update(void *opaque)
{
    SGIKonaHead *head = opaque;
    unsigned long first, end;
    IrisKonaScan *scan;
    uint32_t w = 0, h = 0;
    bool wide = false, waited;
    int r;

    waited = kona_compose_wait(head);
    scan = kona_compose_begin(head, &wide, &first, &end);
    if (!scan) {
        return;
    }
    if (waited) {
        /* Its rows stay marked until the resolve: compose only later marks. */
        first = MAX(first, head->late_first);
        end = MIN(end, head->late_end);
        head->late_first = UINT32_MAX;
        head->late_end = 0;
        if (first >= end) {
            sgi_kona_scan_end(scan);
            return;
        }
    }
    r = kona_scan(head, scan, first, end, &w, &h);
    kona_compose_end(head, scan, r, w, h, true);
}

/* Before a GPU sample of head 0: make the CPU frame if cpu; mark the lent one if gpu. */
static void kona_pre_sample(void *opaque, bool cpu, bool gpu)
{
    SGIKonaState *s = opaque;
    SGIKonaHead *head = &s->heads[0];
    uint32_t w, h;

    if (cpu || s->lend_verify) {
        kona_pre_update(head);
    }
    if (!(gpu || s->lend_verify)) {
        /* No lent viewer: don't re-mark each retrace; a joiner recomposes. */
        s->lend_dirty = false;
        s->lend_gen = 0;
        return;
    }
    if (!s->lend_dirty || !s->engine) {
        return;
    }
    /* Lent images are made at the engine's size, given without composing. */
    if (sgi_gpu_engine_lend_size(s->engine_lend, &w, &h) &&
        (w != head->frame_width || h != head->frame_height)) {
        s->lend_gen = 0;
        kona_show_size(head, w, h);
    }
    /* No store since the last compose and no work left: it stands. */
    if (sgi_gpu_engine_lend_generation(s->engine_lend) == s->lend_gen &&
        !s->lend_busy) {
        s->lend_dirty = false;
        return;
    }
    sgi_scanout_invalidate_all(&head->scanout);
}

static bool kona_lend_usable(void *opaque)
{
    SGIKonaState *s = opaque;

    return s->engine && sgi_gpu_ready(s->gpu) && !sgi_gpu_lost(s->gpu);
}

static DShmCompose kona_lend_compose(void *opaque, SgiGpuFrame *frame,
                                     void (*done)(void *done_opaque, bool ok),
                                     void *done_opaque)
{
    SGIKonaState *s = opaque;
    DShmCompose r;
    uint32_t w, h;

    trace_sgi_kona_scanout("lend", s->heads[0].frame_width,
                           s->heads[0].frame_height);
    r = sgi_gpu_engine_lend_compose(s->engine_lend, frame, &s->lend_gen, done,
                                    done_opaque);
    if (r != DSHM_COMPOSE_QUEUED) {
        if (r == DSHM_COMPOSE_RESIZING &&
            sgi_gpu_engine_lend_size(s->engine_lend, &w, &h) &&
            (w != s->heads[0].frame_width || h != s->heads[0].frame_height)) {
            s->lend_resize = true;
            qemu_bh_schedule(s->bh);
        }
        return r;
    }
    s->lend_busy = kona_busy(s);
    s->lend_dirty = s->lend_busy;
    return r;
}

static void kona_lend_quiesce(void *opaque)
{
    SGIKonaState *s = opaque;

    sgi_gpu_engine_lend_quiesce(s->engine_lend);
}

static const SgiGpuLendBoard kona_lend_board = {
    .usable = kona_lend_usable,
    .compose = kona_lend_compose,
    .quiesce = kona_lend_quiesce,
    .pre_sample = kona_pre_sample,
};

static void kona_resolve_row(void *opaque, unsigned y, uint32_t *dst)
{
    SGIKonaHead *head = opaque;

    if (y < head->frame_height &&
        (size_t)(y + 1) * head->frame_width <= head->frame_cap) {
        memcpy(dst, &head->frame[(size_t)y * head->frame_width],
               head->frame_width * sizeof(uint32_t));
    } else {
        memset(dst, 0, head->frame_width * sizeof(uint32_t));
    }
}

/*
 * Display line y at 10 bits. The engine composes the whole frame, so line 0
 * (which a wide pass resolves first) takes it.
 */
static void kona_resolve_row10(void *opaque, unsigned y, uint32_t *dst)
{
    SGIKonaHead *head = opaque;
    SGIKonaState *s = head->kona;
    uint32_t w = 0, h = 0;

    /* Only a frame that changed since the last one is composed again. */
    if (y == 0 && s->engine && !head->wide_fresh &&
        (head->wide_stale || !head->wide_frame)) {
        int64_t t0 = get_clock();

        if (head->wide_cap < head->frame_cap) {
            g_free(head->wide_frame);
            head->wide_cap = head->frame_cap;
            head->wide_frame = g_new0(uint32_t, head->wide_cap);
        }
        iris_engine_scanout10(s->engine, head->index, head->wide_frame,
                              head->frame_cap, &w, &h);
        kona_test_delay(s);
        head->wide_stale = false;
        s->wide_frames++;
        trace_sgi_kona_compose(head->index, "wide", 0, h,
                               qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                               get_clock() - t0);
    }
    if (y == 0) {
        head->wide_fresh = false;
    }
    if (y < head->frame_height && head->wide_frame) {
        memcpy(dst, &head->wide_frame[(size_t)y * head->frame_width],
               head->frame_width * sizeof(uint32_t));
    } else {
        memset(dst, 0, head->frame_width * sizeof(uint32_t));
    }
}

static void kona_publish(void *opaque, const SGICompletion *c)
{
    /* The engine completes its own work; the scan-out only times retraces. */
}

static const SGIHeadOps kona_head_ops = {
    .publish = kona_publish,
    .pre_update = kona_pre_update,
    .pre_update_async = kona_pre_update_async,
    .async_console = true,
    .async_tap = true,
    .resolve_row = kona_resolve_row,
    .resolve_row10 = kona_resolve_row10,
    .retrace = kona_retrace,
};

static void kona_vm_state(void *opaque, bool running, RunState state)
{
    SGIKonaState *s = opaque;
    Error *err = NULL;

    if (running) {
        /* A fault while stopped had nothing to stop: stop again on resume. */
        if (s->fault_reported) {
            qemu_system_vmstop_request_prepare();
            qemu_system_vmstop_request(RUN_STATE_INTERNAL_ERROR);
        }
        iris_engine_resume(s->engine);
        kona_pump(s);
        return;
    }
    /* A worker still drawing would write after migration's RAM pass. */
    if (!sgi_engine_quiesce(s->engine, KONA_QUIESCE_NS, &err)) {
        warn_report_err(err);
    }
    kona_pump(s);
}

/* The geometry boards' one-wire part numbers, which a catalogue record names a board by. */
static const struct {
    const char *part;
    const char *geometry;
} kona_geometry_parts[] = {
    { "030-1129-002", "ge14-4" },
    { "030-1051-002", "ge14-2" },
    { "030-1398-001", "ge16-4" },
};

/* The flash image the engine starts from, and where it writes what the pipe programs. */
static bool kona_flash_load(SGIKonaState *s, Error **errp)
{
    int64_t length;

    if (!s->flash_blk) {
        return true;
    }
    length = blk_getlength(s->flash_blk);
    if (length < 0) {
        error_setg_errno(errp, -length, "sgi-kona: cannot read the size of "
                         "the flash image");
        return false;
    }
    if (length != KONA_FLASH_SIZE) {
        error_setg(errp, "sgi-kona: the flash image is %" PRId64 " bytes, "
                   "not the required %u", length, KONA_FLASH_SIZE);
        return false;
    }
    if (blk_set_perm(s->flash_blk, BLK_PERM_CONSISTENT_READ | BLK_PERM_WRITE,
                     BLK_PERM_ALL, errp) < 0) {
        return false;
    }
    s->flash = g_malloc(KONA_FLASH_SIZE);
    if (blk_pread(s->flash_blk, 0, KONA_FLASH_SIZE, s->flash, 0) < 0) {
        error_setg(errp, "sgi-kona: cannot read the flash image");
        return false;
    }
    return true;
}

/* A failed write is the host's: reported once, the image falls behind. */
static void kona_flash_put(SGIKonaState *s, uint32_t offset,
                           const uint8_t *data, size_t len)
{
    if (!s->flash_blk || offset >= KONA_FLASH_SIZE) {
        return;
    }
    len = MIN(len, KONA_FLASH_SIZE - offset);
    if (blk_pwrite(s->flash_blk, offset, len, data, 0) < 0 &&
        !s->flash_sync_failed) {
        s->flash_sync_failed = true;
        error_report("sgi-kona: write to the flash image failed; later "
                     "writes may be lost from the image too");
    }
}

/* The worker may not take the big lock the block layer needs: it queues. */
static void kona_flash_write(void *user, uint32_t offset, const uint8_t *data,
                             size_t len)
{
    SGIKonaState *s = user;
    KonaFlashWrite *w;

    if (s->engine_inline) {
        kona_flash_put(s, offset, data, len);
        return;
    }
    w = g_malloc(sizeof(*w) + len);
    w->offset = offset;
    w->len = len;
    memcpy(w->data, data, len);
    WITH_QEMU_LOCK_GUARD(&s->flash_lock) {
        QSIMPLEQ_INSERT_TAIL(&s->flash_queue, w, next);
    }
    qemu_bh_schedule(s->bh);
}

/*
 * The ranges the worker queued go to the drive, in order, with the big lock.
 * Unrealize frees the engine first, so none arrive after this.
 */
static void kona_flash_flush(SGIKonaState *s)
{
    KonaFlashWrite *w;

    for (;;) {
        WITH_QEMU_LOCK_GUARD(&s->flash_lock) {
            w = QSIMPLEQ_FIRST(&s->flash_queue);
            if (w) {
                QSIMPLEQ_REMOVE_HEAD(&s->flash_queue, next);
            }
        }
        if (!w) {
            return;
        }
        kona_flash_put(s, w->offset, w->data, w->len);
        g_free(w);
    }
}

/*
 * A head for each channel the display generator has, and one more for the
 * GVO board's, which the engine counts once the firmware has probed it.
 */
static unsigned kona_head_count(SGIKonaState *s)
{
    return MIN(sgi_kona_display_channels(s->engine) + (s->gvo ? 1 : 0),
               SGI_KONA_HEADS);
}

/* The sink is looked up once, when every -device exists. */
static void kona_machine_ready(Notifier *n, void *data)
{
    SGIKonaState *s = container_of(n, SGIKonaState, ready);

    s->ready_armed = false;
    sgi_kona_gvo_resolve_sink(s->gvo);
}

/* The DG5-2's GVO option board is a device of the pipe, made with it. */
static bool kona_option_new(SGIKonaState *s, Error **errp)
{
    DeviceState *gvo;

    s->gvo_tap_head = -1;
    s->gvo_tap = (SGIScanoutTap) {
        .frame = kona_gvo_tap_frame, .opaque = s, .wide = true,
    };
    if (!g_strcmp0(s->display, "dg5-2-tvo")) {
        DeviceState *tvo = qdev_new(TYPE_SGI_KONA_TVO);

        object_property_add_child(OBJECT(s), "tvo", OBJECT(tvo));
        if (!qdev_realize_and_unref(tvo, NULL, errp)) {
            return false;
        }
        s->tvo = SGI_KONA_TVO(tvo);
        return true;
    }
    if (g_strcmp0(s->display, "dg5-2-gvo")) {
        return true;
    }
    gvo = qdev_new(TYPE_SGI_KONA_GVO);
    object_property_add_child(OBJECT(s), "gvo", OBJECT(gvo));
    qdev_prop_set_string(gvo, "out-sink", s->video_sink ?: "");
    if (!qdev_realize_and_unref(gvo, NULL, errp)) {
        return false;
    }
    s->gvo = SGI_KONA_GVO(gvo);
    if (phase_check(PHASE_MACHINE_READY)) {
        sgi_kona_gvo_resolve_sink(s->gvo);
    } else {
        s->ready.notify = kona_machine_ready;
        qemu_add_machine_init_done_notifier(&s->ready);
        s->ready_armed = true;
    }
    return true;
}

/* The engine builds the pipe from the product and what the machine names. */
static const char **kona_configure(SGIKonaState *s, IrisKonaConfig *cfg)
{
    const char *geometry = s->geometry;
    const char *product = s->product;
    const char **parts = NULL;
    unsigned num = 0;

    for (strList *l = s->other_identity_parts; l; l = l->next) {
        num++;
    }
    if (num) {
        parts = g_new(const char *, num);
        num = 0;
        for (strList *l = s->other_identity_parts; l; l = l->next) {
            parts[num++] = l->value;
        }
    }
    /* A board-part the catalogue's record names stands for its geometry board. */
    for (unsigned i = 0; !geometry && s->board_part &&
         i < ARRAY_SIZE(kona_geometry_parts); i++) {
        if (!strcmp(s->board_part, kona_geometry_parts[i].part)) {
            geometry = kona_geometry_parts[i].geometry;
        }
    }
    /* No product: the one whose geometry board this is, ir2 by default. */
    if (!product) {
        product = geometry && !strcmp(geometry, "ge16-4") ? "ir2e" : "ir2";
    }
    *cfg = (IrisKonaConfig) {
        .common = {
            .abi_version = IRIS_ENGINE_ABI_VERSION,
            .struct_size = sizeof(IrisKonaConfig),
            .mode = s->engine_inline ? 0 : 1,
        },
        .product = product,
        .rm_count = s->rm_count ?: 1,
        .managed_width = s->managed_width,
        .managed_height = s->managed_height,
        .identity_index = s->identity_index,
        .host_widget = s->fabric_hub_widget,
        .widget = s->parent_obj.slot,
        .probe = s->probe_value,
        .pool_threads = s->pool_threads,
        .pool_tile = s->pool_tile,
        .geometry = geometry,
        .rm_type = s->rm_type,
        .display = s->display,
        .pixel_depth = s->pixel_depth,
        .texture_mb = s->texture_mb,
        .channels = s->channels,
        .ktown2 = s->ktown2,
        .parts = parts,
        .num_parts = num,
        .shared_identity = s->shared_identity_index == 0xff ? 0 :
                           s->shared_identity_index + 1u,
        .geometry_serial = s->geometry_serial,
        .user = s,
        .flash_image = s->flash,
        .flash_len = s->flash ? KONA_FLASH_SIZE : 0,
        .flash_write = kona_flash_write,
        .dma_widget = kona_dma_widget,
        /* Bit 0: the shell has the option board's device. */
        .flags = (s->gvo || s->tvo) ? 1 : 0,
    };
    return parts;
}

/* What the engine does not model is refused, not ignored. */
static bool kona_check_settings(SGIKonaState *s, Error **errp)
{
    if (!s->managed_width != !s->managed_height) {
        error_setg(errp, "managed-width and managed-height are set together");
        return false;
    }
    if (s->managed_width > KONA_MAX_MANAGED_SIDE) {
        error_setg(errp, "managed-width %u: each side is at most %u",
                   s->managed_width, KONA_MAX_MANAGED_SIDE);
        return false;
    }
    if (s->managed_height > KONA_MAX_MANAGED_SIDE) {
        error_setg(errp, "managed-height %u: each side is at most %u",
                   s->managed_height, KONA_MAX_MANAGED_SIDE);
        return false;
    }
    if (s->gpu_enabled && sgi_gpu_disabled_by_env()) {
        error_setg(errp, "x-gpu: SGI_GPU=off disables the GPU back end");
        return false;
    }
    if (s->video_sink && *s->video_sink && g_strcmp0(s->display, "dg5-2-gvo")) {
        error_setg(errp, "video-sink: only display=dg5-2-gvo has a video out");
        return false;
    }
    if (s->record) {
        error_setg(errp, "record: the stream recorder went with the old "
                   "device; the engine's replay tool takes its place");
        return false;
    }
    if (s->board_part) {
        const char *bad = sgi_bridge_board_part_error(s->board_part);

        if (bad) {
            error_setg(errp, "%s %s", object_get_typename(OBJECT(s)), bad);
            return false;
        }
    }
    return kona_flash_load(s, errp);
}

static bool kona_build_widget(SGIXioBoardState *board, Error **errp)
{
    SGIKonaState *s = SGI_KONA(board);

    if (!s->fabric) {
        error_setg(errp, "sgi-kona requires the fabric its packets travel");
        return false;
    }
    board->cpu_face = &s->regs;
    board->packet_face = &s->regs;
    board->link_reset = qdev_get_gpio_in_named(DEVICE(s), "link-reset", 0);
    return true;
}

/* Before the GPU closes, and from unrealize: nothing may touch it after. */
static void kona_gpu_release(void *opaque)
{
    SGIKonaState *s = opaque;

    /* No compose runs or calls done from here on. */
    sgi_scanout_gpu_detach(&s->heads[0].scanout);
    sgi_gpu_engine_lend_detach(s->engine_lend);
    if (s->gpu && s->engine) {
        sgi_gpu_unwatch_engine(s->gpu, s->engine);
    }
    /* Stops the engine's threads: its notify hook is not called after. */
    if (s->engine) {
        iris_engine_free(s->engine);
        s->engine = NULL;
    }
    if (s->bh) {
        qemu_bh_cancel(s->bh);
    }
    sgi_gpu_lend_free(s->lend);
    s->lend = NULL;
    sgi_gpu_engine_lend_free(s->engine_lend);
    s->engine_lend = NULL;
}

/*
 * The worker's DMA reaches RAM only. A host whose memory the fabric reaches
 * through callbacks, the Bedrock's inbound window, needs the stream inline.
 */
static bool kona_host_memory_direct(SGIKonaState *s)
{
    hwaddr where, xlat, len = 1;
    MemoryRegion *mr;

    if (!sgi_xio_compose("sgi-kona", s->fabric_hub_widget, 0, &where)) {
        return false;
    }
    RCU_READ_LOCK_GUARD();
    mr = address_space_translate(&s->fabric_as, where, &xlat, &len, true,
                                 MEMTXATTRS_UNSPECIFIED);
    return memory_region_is_ram(mr);
}

static void kona_realize(DeviceState *dev, Error **errp)
{
    SGIKonaClass *kc = SGI_KONA_GET_CLASS(dev);
    SGIKonaState *s = SGI_KONA(dev);
    IrisKonaConfig cfg;
    IrisEngineHost host;
    const char **parts;
    Error *local_err = NULL;

    if (!kona_check_settings(s, errp)) {
        return;
    }
    /* The parent places the board in its slot, which names its widget. */
    kc->parent_realize(dev, &local_err);
    if (local_err) {
        g_free(s->flash);
        s->flash = NULL;
        error_propagate(errp, local_err);
        return;
    }
    sgi_engine_log_init();
    if (!kona_option_new(s, errp)) {
        g_free(s->flash);
        s->flash = NULL;
        kc->parent_unrealize(dev);
        return;
    }
    address_space_init(&s->fabric_as, s->fabric, "sgi-kona.fabric");
    if (!kona_host_memory_direct(s)) {
        trace_sgi_kona_inline_host_memory(s->fabric_hub_widget);
        s->engine_inline = true;
    }
    parts = kona_configure(s, &cfg);

    s->dma_widget = s->fabric_hub_widget;
    s->host = g_new0(SGIEngineHostCtx, 1);
    *s->host = (SGIEngineHostCtx) {
        .as = &s->fabric_as,
        .notify = kona_notify,
        .bus_read = kona_bus_read,
        .bus_write = kona_bus_write,
        .opaque = s,
    };
    sgi_engine_host_init(&host, s->host);
    s->host_ram_read = host.ram_read;
    s->host_ram_write = host.ram_write;
    host.ram_read = kona_ram_read;
    host.ram_write = kona_ram_write;
    s->bh = qemu_bh_new_guarded(kona_bh, s, &dev->mem_reentrancy_guard);
    if (s->gpu_enabled) {
        /* On the process-wide device, so the frame can be lent from it. */
        s->gpu = sgi_gpu_open();
        s->engine = s->gpu ? sgi_gpu_kona_engine_new(&cfg, &host, s->gpu) :
                    NULL;
    } else {
        s->engine = sgi_kona_new(&cfg, &host);
    }
    g_free(parts);
    g_free(s->flash);
    s->flash = NULL;
    if (!s->engine) {
        sgi_gpu_realize_error(s->gpu, "sgi-kona", errp);
        qemu_bh_delete(s->bh);
        s->bh = NULL;
        g_free(s->host);
        s->host = NULL;
        address_space_destroy(&s->fabric_as);
        if (s->ready_armed) {
            notifier_remove(&s->ready);
            s->ready_armed = false;
        }
        if (s->gvo) {
            object_unparent(OBJECT(s->gvo));
            s->gvo = NULL;
        }
        if (s->tvo) {
            object_unparent(OBJECT(s->tvo));
            s->tvo = NULL;
        }
        kc->parent_unrealize(dev);
        return;
    }
    s->engine_version = iris_engine_state_version(s->engine);
    if (s->gvo) {
        sgi_kona_set_display_bus(s->engine, s->gvo, sgi_kona_gvo_bus_read,
                                 sgi_kona_gvo_bus_write);
    }
    if (s->tvo) {
        sgi_kona_set_display_bus(s->engine, s->tvo, sgi_kona_tvo_bus_read,
                                 sgi_kona_tvo_bus_write);
    }

    for (unsigned i = 0; i < kona_head_count(s); i++) {
        kona_head_create(s, i);
    }
    {
        SGIKonaHead *head = &s->heads[0];
        SGIScanoutMode mode = kona_mode(head, KONA_BOOT_WIDTH,
                                        KONA_BOOT_HEIGHT);

        sgi_scanout_set_mode(&head->scanout, &mode);
        head->frame_width = KONA_BOOT_WIDTH;
        head->frame_height = KONA_BOOT_HEIGHT;
    }
    s->lend_dirty = true;
    if (s->gpu_enabled) {
        s->lend_verify = getenv("SGI_GPU_SCANOUT_VERIFY");
        s->engine_lend = sgi_gpu_kona_lend_new(s->engine, s->gpu);
        if (s->engine_lend) {
            s->lend = sgi_gpu_lend_new(&s->heads[0].scanout, s->gpu,
                                       "sgi-kona", &kona_lend_board, s);
        }
    }
    s->vm_state = qemu_add_vm_change_state_handler(kona_vm_state, s);
    if (s->gpu_enabled) {
        sgi_gpu_add_release(&s->release, kona_gpu_release, s);
    }
    kona_pump(s);
}

static bool kona_composing(SGIKonaState *s)
{
    for (unsigned i = 0; i < s->live_heads; i++) {
        if (s->heads[i].compose) {
            return true;
        }
    }
    return false;
}

static void kona_unrealize(DeviceState *dev)
{
    SGIKonaClass *kc = SGI_KONA_GET_CLASS(dev);
    SGIKonaState *s = SGI_KONA(dev);

    /* A compose on a pool thread still holds a frame and calls back. */
    AIO_WAIT_WHILE_UNLOCKED(NULL, kona_composing(s));
    if (s->vm_state) {
        qemu_del_vm_change_state_handler(s->vm_state);
        s->vm_state = NULL;
    }
    sgi_gpu_remove_release(&s->release);
    /* Nothing may reach the engine or its host state from here on. */
    if (s->ready_armed) {
        notifier_remove(&s->ready);
        s->ready_armed = false;
    }
    /* A tap must not outlive its head. */
    if (s->gvo_tap_head >= 0) {
        sgi_scanout_tap_remove(&s->heads[s->gvo_tap_head].scanout,
                               &s->gvo_tap);
        s->gvo_tap_head = -1;
    }
    kona_gpu_release(s);
    kona_flash_flush(s);
    if (s->bh) {
        qemu_bh_delete(s->bh);
        s->bh = NULL;
    }
    kc->parent_unrealize(dev);
    if (s->fabric) {
        address_space_destroy(&s->fabric_as);
    }
    for (unsigned i = 0; i < s->live_heads; i++) {
        SGIKonaHead *head = &s->heads[i];

        /* The scanout's cleanup waits for any compose still running. */
        sgi_scanout_cleanup(&head->scanout);
        g_free(head->frame);
        g_free(head->wide_frame);
        head->frame = head->wide_frame = NULL;
        head->live = false;
    }
    s->live_heads = 0;
    if (s->gvo) {
        object_unparent(OBJECT(s->gvo));
        s->gvo = NULL;
    }
    if (s->tvo) {
        object_unparent(OBJECT(s->tvo));
        s->tvo = NULL;
    }
    g_free(s->host);
    s->host = NULL;
    g_free(s->flash);
    s->flash = NULL;
}

/*
 * A link reset from the Crossbow port (inferred from the shipped kernels),
 * taken as a full board reset: an approximation, as what survives is unknown.
 */
static void kona_link_reset(void *opaque, int line, int level)
{
    SGIKonaState *s = opaque;

    if (level) {
        trace_sgi_kona_link_reset();
        device_cold_reset(DEVICE(s));
    }
}

static void kona_reset_hold(Object *obj, ResetType type)
{
    SGIKonaState *s = SGI_KONA(obj);
    Error *err = NULL;

    if (!s->engine) {
        return;
    }
    if (!sgi_engine_quiesce(s->engine, KONA_QUIESCE_NS, &err) ||
        iris_engine_reset(s->engine) != IRIS_ENGINE_OK) {
        /* A faulted engine is cleared by its reset; anything else is a bug. */
        if (err) {
            error_report_err(err);
        }
        kona_fault(s, iris_engine_last_error(s->engine) ?: "reset failed");
        return;
    }
    s->fault_reported = false;
    /* The engine dropped the credits it owed, and the sources with them. */
    for (unsigned i = 0; i < SGI_KONA_SOURCES && s->sources[i]; i++) {
        sgi_pi_gfx_owe_credits(s->sources[i], s->parent_obj.slot, INT32_MIN);
    }
    if (s->pi) {
        sgi_pi_gfx_owe_credits(s->pi, s->parent_obj.slot, INT32_MIN);
    }
    memset(s->sources, 0, sizeof(s->sources));
    if (s->tvo) {
        device_cold_reset(DEVICE(s->tvo));
    }
    if (runstate_is_running()) {
        iris_engine_resume(s->engine);
    }
    if (s->gvo) {
        device_cold_reset(DEVICE(s->gvo));
    }
    kona_pump(s);
    kona_dirty(s);
    for (unsigned i = 0; i < s->live_heads; i++) {
        sgi_scanout_reset(&s->heads[i].scanout);
    }
}

/* Host-only qtest: the time spent inside accesses and the pump, in ns. */
static bool kona_test_get_busy_timing(Object *obj, Error **errp)
{
    return sgi_head_busy_enabled();
}

static void kona_test_set_busy_timing(Object *obj, bool value, Error **errp)
{
    sgi_head_busy_enable(value);
}

static void kona_test_get_busy_ns(Object *obj, Visitor *v, const char *name,
                                  void *opaque, Error **errp)
{
    uint64_t ns = sgi_head_busy_ns();

    visit_type_uint64(v, name, &ns, errp);
}

/*
 * Host-only qtest: settle the engine's CPU workers. KONA's observe_all drains
 * its tile workers only; it does not yet wait for the GPU's last batch.
 */
static void kona_test_set_fence(Object *obj, Visitor *v, const char *name,
                                void *opaque, Error **errp)
{
    SGIKonaState *s = SGI_KONA(obj);
    Error *err = NULL;
    bool on;

    if (!visit_type_bool(v, name, &on, errp)) {
        return;
    }
    sgi_head_work_enter_work();
    if (on && !sgi_engine_quiesce(s->engine, KONA_QUIESCE_NS, &err)) {
        error_propagate_prepend(errp, err, "x-test-device-fence: ");
    } else if (on && s->gpu_enabled &&
               iris_engine_observe_all(s->engine) != IRIS_ENGINE_OK) {
        error_setg(errp, "x-test-device-fence: the GPU's drawing could not "
                   "be read back");
    }
    iris_engine_resume(s->engine);
    /* What the settled stores earned goes out now. */
    kona_pump(s);
    sgi_head_work_leave();
}

/* Host-only qtest: frames lent to GPU viewers. */
static void kona_test_get_lent(Object *obj, Visitor *v, const char *name,
                               void *opaque, Error **errp)
{
    SGIKonaState *s = SGI_KONA(obj);
    uint64_t value = sgi_gpu_engine_lend_frames(s->engine_lend);

    visit_type_uint64(v, name, &value, errp);
}

/* Host-only qtest: the composed display pixel at x-test-pixel-x/y. */
static void kona_test_get_display_pixel(Object *obj, Visitor *v,
                                        const char *name, void *opaque,
                                        Error **errp)
{
    SGIKonaState *s = SGI_KONA(obj);
    uint32_t value = 0;

    if (DEVICE(obj)->realized) {
        SGIScanout *scanout = &s->heads[0].scanout;

        /* The drawing the tile workers have queued is part of the pixel. */
        if (sgi_kona_observe(s->engine, &(IrisKonaRegion){ 0 }) !=
            IRIS_ENGINE_OK) {
            error_setg(errp, "x-test-display-pixel: the engine could not "
                       "settle its drawing");
            return;
        }
        kona_rows_dirty(&s->heads[0], 0, scanout->mode.height);
        qemu_console_hw_update(scanout->con);
        /* The update returns before a compose on a pool thread has landed. */
        AIO_WAIT_WHILE_UNLOCKED(NULL, s->heads[0].compose != NULL);
        if (scanout->frame && s->test_pixel_x < scanout->mode.width &&
            s->test_pixel_y < scanout->mode.height) {
            value = scanout->frame[s->test_pixel_y * scanout->mode.width +
                                   s->test_pixel_x];
        }
    }
    visit_type_uint32(v, name, &value, errp);
}

static void kona_get_other_parts(Object *obj, Visitor *v, const char *name,
                                 void *opaque, Error **errp)
{
    SGIKonaState *s = SGI_KONA(obj);

    visit_type_strList(v, name, &s->other_identity_parts, errp);
}

static void kona_set_other_parts(Object *obj, Visitor *v, const char *name,
                                 void *opaque, Error **errp)
{
    SGIKonaState *s = SGI_KONA(obj);
    strList *parts = NULL;

    if (DEVICE(obj)->realized) {
        error_setg(errp, "other-identity-parts is fixed once realized");
        return;
    }
    if (visit_type_strList(v, name, &parts, errp)) {
        qapi_free_strList(s->other_identity_parts);
        s->other_identity_parts = parts;
    }
}

/* Host-only qtest: 1 panics the engine, 2 reports its GPU lost. */
static void kona_test_set_fault(Object *obj, Visitor *v, const char *name,
                                void *opaque, Error **errp)
{
    SGIKonaState *s = SGI_KONA(obj);
    uint32_t kind;

    if (!visit_type_uint32(v, name, &kind, errp)) {
        return;
    }
    if (!DEVICE(obj)->realized || kind < 1 || kind > 2) {
        error_setg(errp, "x-test-engine-fault takes 1 or 2 on a realized pipe");
        return;
    }
    sgi_kona_test_fault(s->engine, kind - 1);
    kona_check_fault(s);
    kona_pump(s);
}

/* Host-only qtest: the Hubs behind the credit sources, in number order. */
static char *kona_test_get_sources(Object *obj, Error **errp)
{
    SGIKonaState *s = SGI_KONA(obj);
    g_autoptr(GString) out = g_string_new(NULL);

    for (unsigned i = 0; i < SGI_KONA_SOURCES && s->sources[i]; i++) {
        g_autofree char *path = object_get_canonical_path(s->sources[i]);

        g_string_append_printf(out, "%s%s", i ? "," : "", path);
    }
    return g_string_free(g_steal_pointer(&out), false);
}

static void kona_instance_init(Object *obj)
{
    SGIKonaState *s = SGI_KONA(obj);

    qdev_init_gpio_in_named(DEVICE(obj), kona_link_reset, "link-reset", 1);
    qemu_cond_init(&s->wake);
    qemu_mutex_init(&s->flash_lock);
    QSIMPLEQ_INIT(&s->flash_queue);
    memory_region_init_io(&s->regs, obj, &kona_ops, s, "sgi-kona.regs",
                          KONA_APERTURE);
    /* An access that waits for the engine lets go of the big lock. */
    s->regs.disable_reentrancy_guard = true;
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->regs);

    /* A store from outside a processor counts as credited, for qtests. */
    object_property_add_uint8_ptr(obj, "x-test-counted-stores",
                                  &s->test_counted_stores,
                                  OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint64_ptr(obj, "x-test-wide-frames", &s->wide_frames,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "x-test-pixel-x", &s->test_pixel_x,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "x-test-pixel-y", &s->test_pixel_y,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint64_ptr(obj, "x-test-cpu-frames", &s->cpu_frames,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-composed-rows",
                                   &s->test_composed_rows, OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "x-test-compose-delay-ms",
                                   &s->test_compose_delay_ms,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "x-test-compose-reads",
                                   &s->test_compose_reads,
                                   OBJ_PROP_FLAG_READ);
    object_property_add(obj, "x-test-lent-frames", "uint64", NULL,
                        kona_test_get_lent, NULL, NULL, NULL);
    object_property_add(obj, "x-test-display-pixel", "uint32", NULL,
                        kona_test_get_display_pixel, NULL, NULL, NULL);
    if (qtest_driver()) {
        object_property_add_bool(obj, "x-test-busy-timing",
                                 kona_test_get_busy_timing,
                                 kona_test_set_busy_timing);
        object_property_add(obj, "x-test-busy-ns", "uint64", NULL,
                            kona_test_get_busy_ns, NULL, NULL, NULL);
        object_property_add(obj, "x-test-device-fence", "bool", NULL, NULL,
                            kona_test_set_fence, NULL, NULL);
        object_property_add(obj, "x-test-engine-fault", "uint32", NULL, NULL,
                            kona_test_set_fault, NULL, NULL);
        object_property_add_str(obj, "x-test-sources",
                                kona_test_get_sources, NULL);
    }
    object_property_add_uint64_ptr(obj, "x-test-last-interrupt-addr",
                                   &s->test_last_interrupt_addr,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-last-interrupt-value",
                                   &s->test_last_interrupt_value,
                                   OBJ_PROP_FLAG_READ);
}

static void kona_instance_finalize(Object *obj)
{
    SGIKonaState *s = SGI_KONA(obj);

    qapi_free_strList(s->other_identity_parts);
    qemu_cond_destroy(&s->wake);
    qemu_mutex_destroy(&s->flash_lock);
}

/* "product" selects the engine's board set; the other settings refine it. */
static const Property kona_properties[] = {
    DEFINE_PROP_LINK("fabric", SGIKonaState, fabric, TYPE_MEMORY_REGION,
                     MemoryRegion *),
    /* The node whose processor interfaces count the board's credits. */
    DEFINE_PROP_LINK("pi", SGIKonaState, pi, TYPE_SGI_PI_GFX, Object *),
    /* The Hub the pipe's DMA goes to out of reset. */
    DEFINE_PROP_UINT32("fabric-hub-widget", SGIKonaState, fabric_hub_widget,
                       0),
    DEFINE_PROP_UINT32("probe-value", SGIKonaState, probe_value, 0),
    DEFINE_PROP_UINT8("identity-index", SGIKonaState, identity_index, 0),
    DEFINE_PROP_UINT8("shared-identity-index", SGIKonaState,
                      shared_identity_index, 0xff),
    DEFINE_PROP_UINT64("geometry-serial", SGIKonaState, geometry_serial, 0),
    DEFINE_PROP_BOOL("ktown2", SGIKonaState, ktown2, false),
    DEFINE_PROP_STRING("product", SGIKonaState, product),
    DEFINE_PROP_STRING("geometry", SGIKonaState, geometry),
    DEFINE_PROP_STRING("rm-type", SGIKonaState, rm_type),
    DEFINE_PROP_UINT32("rm-count", SGIKonaState, rm_count, 0),
    /* The store's managed area; both 0 is the engine's 1280 by 1024. */
    DEFINE_PROP_UINT32("managed-width", SGIKonaState, managed_width, 0),
    DEFINE_PROP_UINT32("managed-height", SGIKonaState, managed_height, 0),
    DEFINE_PROP_UINT32("texture-mb", SGIKonaState, texture_mb, 0),
    DEFINE_PROP_UINT32("channels", SGIKonaState, channels, 0),
    DEFINE_PROP_STRING("display", SGIKonaState, display),
    DEFINE_PROP_STRING("pixel-depth", SGIKonaState, pixel_depth),
    DEFINE_PROP_STRING("board-part", SGIKonaState, board_part),
    DEFINE_PROP_DRIVE("drive", SGIKonaState, flash_blk),
    DEFINE_PROP_STRING("record", SGIKonaState, record),
    /* The id of a sink device for the GVO's video out. */
    DEFINE_PROP_STRING("video-sink", SGIKonaState, video_sink),
    /* Refused for now: the GPU path comes to the engine in a later change. */
    DEFINE_PROP_BOOL("x-gpu", SGIKonaState, gpu_enabled, false),
    /* Run the command stream on the caller's thread, for tests that need it. */
    DEFINE_PROP_BOOL("x-engine-inline", SGIKonaState, engine_inline, false),
    /* The tile workers the pipe draws on; 0 draws on the caller's thread. */
    DEFINE_PROP_UINT32("x-pool-threads", SGIKonaState, pool_threads, 2),
    DEFINE_PROP_UINT32("x-pool-tile", SGIKonaState, pool_tile, 32),
};

/* The saved credits name nodes by source number: save the paths in order. */
static void kona_save_sources(SGIKonaState *s)
{
    g_autoptr(GString) paths = g_string_new(NULL);

    for (unsigned i = 0; i < SGI_KONA_SOURCES && s->sources[i]; i++) {
        g_autofree char *path = object_get_canonical_path(s->sources[i]);

        g_string_append_printf(paths, "%s\n", path);
    }
    s->saved_sources_len = paths->len;
    s->saved_sources = (uint8_t *)g_string_free(g_steal_pointer(&paths),
                                                false);
}

static bool kona_load_sources(SGIKonaState *s)
{
    g_autofree char *text = s->saved_sources_len ?
        g_strndup((const char *)s->saved_sources, s->saved_sources_len) :
        g_strdup("");
    g_auto(GStrv) lines = g_strsplit(text, "\n", -1);

    memset(s->sources, 0, sizeof(s->sources));
    for (unsigned i = 0; lines[i] && *lines[i]; i++) {
        if (i == SGI_KONA_SOURCES ||
            !(s->sources[i] = object_resolve_path(lines[i], NULL))) {
            return false;
        }
    }
    return true;
}

/* The engine's state is quiesced and streamed to a blob at save. */
static int kona_pre_save(void *opaque)
{
    SGIKonaState *s = opaque;
    g_autoptr(GByteArray) blob = g_byte_array_new();
    Error *err = NULL;

    if (!sgi_engine_quiesce(s->engine, KONA_QUIESCE_NS, &err) ||
        !sgi_engine_save(s->engine, blob, &err)) {
        error_report_err(err);
        return -EINVAL;
    }
    kona_flash_flush(s);
    s->saved_len = blob->len;
    s->saved_state = g_byte_array_free(g_steal_pointer(&blob), false);
    kona_save_sources(s);
    return 0;
}

static void kona_post_save(void *opaque)
{
    SGIKonaState *s = opaque;

    g_free(s->saved_state);
    s->saved_state = NULL;
    s->saved_len = 0;
    g_free(s->saved_sources);
    s->saved_sources = NULL;
    s->saved_sources_len = 0;
}

static int kona_post_load(void *opaque, int version_id)
{
    SGIKonaState *s = opaque;
    Error *err = NULL;
    int ret = 0;

    if (s->engine_version != iris_engine_state_version(s->engine)) {
        error_report("sgi-kona: the stream's engine state is version %u, "
                     "this build's is %u", s->engine_version,
                     iris_engine_state_version(s->engine));
        ret = -EINVAL;
    } else if (!sgi_engine_quiesce(s->engine, KONA_QUIESCE_NS, &err) ||
               !sgi_engine_load(s->engine, s->saved_state, s->saved_len,
                                &err)) {
        error_report_err(err);
        iris_engine_reset(s->engine);
        ret = -EINVAL;
    }
    g_free(s->saved_state);
    s->saved_state = NULL;
    s->saved_len = 0;
    if (!ret && !kona_load_sources(s)) {
        error_report("sgi-kona: the stream names a node this machine "
                     "does not have");
        ret = -EINVAL;
    }
    g_free(s->saved_sources);
    s->saved_sources = NULL;
    s->saved_sources_len = 0;
    kona_dirty(s);
    kona_pump(s);
    return ret;
}

/* The stream is the engine-backed board's; identical builds only. */
static const VMStateDescription vmstate_sgi_kona = {
    .name = TYPE_SGI_KONA,
    .version_id = 6,
    .minimum_version_id = 6,
    .pre_save = kona_pre_save,
    .post_save = kona_post_save,
    .post_load = kona_post_load,
    .fields = (const VMStateField[]) {
        /* The slot, which the destination board's must match. */
        VMSTATE_STRUCT(parent_obj, SGIKonaState, 0,
                       vmstate_sgi_xio_board_slot, SGIXioBoardState),
        VMSTATE_UINT32(engine_version, SGIKonaState),
        VMSTATE_UINT32(saved_len, SGIKonaState),
        VMSTATE_VBUFFER_ALLOC_UINT32(saved_state, SGIKonaState, 0, NULL,
                                     saved_len),
        VMSTATE_UINT32(saved_sources_len, SGIKonaState),
        VMSTATE_VBUFFER_ALLOC_UINT32(saved_sources, SGIKonaState, 0, NULL,
                                     saved_sources_len),
        VMSTATE_END_OF_LIST()
    },
};

static void kona_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);
    SGIXioBoardClass *bc = SGI_XIO_BOARD_CLASS(oc);
    SGIKonaClass *kc = SGI_KONA_CLASS(oc);

    dc->desc = "SGI KONA: InfiniteReality graphics pipe";
    dc->vmsd = &vmstate_sgi_kona;
    /* Fitted by the machine, or created with -device on a spare fabric. */
    dc->user_creatable = true;
    device_class_set_props(dc, kona_properties);
    object_class_property_add(oc, "other-identity-parts", "strList", NULL,
                              kona_get_other_parts, kona_set_other_parts,
                              NULL, NULL);
    device_class_set_parent_realize(dc, kona_realize, &kc->parent_realize);
    device_class_set_parent_unrealize(dc, kona_unrealize,
                                      &kc->parent_unrealize);
    rc->phases.hold = kona_reset_hold;
    bc->build_widget = kona_build_widget;
}

static const TypeInfo kona_types[] = {
    {
        .name = TYPE_SGI_KONA,
        .parent = TYPE_SGI_XIO_BOARD,
        .instance_size = sizeof(SGIKonaState),
        .class_size = sizeof(SGIKonaClass),
        .instance_init = kona_instance_init,
        .instance_finalize = kona_instance_finalize,
        .class_init = kona_class_init,
    },
};

DEFINE_TYPES(kona_types)
