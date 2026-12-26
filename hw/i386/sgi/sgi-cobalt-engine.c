/*
 * SPDX-License-Identifier: BSD-3-Clause
 * SGI Cobalt rendering engine: the shell around rust/sgi-cobalt.
 * Rated in docs/system/i386/sgi/rendering-engine.rst.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "qemu/error-report.h"
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "qemu/main-loop.h"
#include "qemu/timer.h"
#include "qemu/units.h"
#include "hw/core/boards.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/resettable.h"
#include "migration/vmstate.h"
#include "hw/pci/msi.h"
#include "system/kvm.h"
#include "system/memory.h"
#include "system/qtest.h"
#include "system/runstate.h"
#include "hw/display/sgi/engine-host.h"
#include "hw/display/sgi-gpu-engine.h"
#include "sgi_cobalt.h"
#include "sgi-arsenic.h"
#include "sgi-cobalt.h"
#include "sgi-cobalt-engine.h"
#include "trace.h"

#define COBALT_QUIESCE_NS (10 * NANOSECONDS_PER_SECOND)
/* The most tiles of the 16 MB window: 4 KB is the smallest tile. */
#define COBALT_POOL_TILES 4096

/* x-gpu: the CPU rasteriser, or the GPU back end. */
enum { COBALT_GPU_OFF, COBALT_GPU_GPU };

static const QEnumLookup cobalt_gpu_lookup = {
    .array = (const char *const[]) { "off", "gpu" },
    .size = 2,
};

/* A CPU window onto the buffer with this descriptor id. */
typedef struct SGICobaltAperture {
    SGICobaltEngineState *owner;
    uint32_t id;
} SGICobaltAperture;

struct SGICobaltEngineState {
    SysBusDevice parent_obj;

    MemoryRegion regs;
    MemoryRegion pool;
    MemoryRegion front;
    MemoryRegion overlay;
    MemoryRegion overlay_back;
    MemoryRegion pool_flush;
    SGICobaltAperture window[SGI_COBALT_ENGINE_WINDOWS];
    MemoryRegion *dma_mr;
    AddressSpace dma_as;
    char *trace_path;
    uint32_t aperture_values;
    /* COBALT_GPU_* */
    int gpu;
    SgiGpu *gpu_dev;
    SgiGpuRelease release;
    /* Arsenic's scan-out, and the lend of the frames this engine composes for it. */
    SGIArsenicState *display;
    SgiGpuEngineLend *lend;
    /* The chip the line goes to, for setting it from the engine's thread. */
    SGICobaltState *cobalt;
    /* x-direct-irq: under KVM, let the engine's thread send the message. */
    bool direct_irq;
    qemu_irq irq;
    /* Pulses on every register write, for the board's task-priority patcher. */
    qemu_irq regs_written;

    IrisEngine *engine;
    SGIEngineHostCtx host;
    QEMUBH *bh;
    /* Runs the pump when a parked engine is due to look at its node again. */
    QEMUTimer *poll_timer;
    VMChangeStateEntry *vm_state;
    bool in_pump;
    bool fault_reported;

    uint32_t engine_version;
    uint32_t saved_len;
    uint8_t *saved_state;

    /* RAM aliases of the pool's tiles, and the doorbell; off with a trace. */
    bool ram_window;
    uint32_t render_threads;
    uint64_t pool_gen;
    uint32_t pool_bytes;
    uint64_t pool_base[COBALT_POOL_TILES];
    /* cobalt_pool_sync's scratch: on the stack it is zero-filled per call. */
    uint64_t pool_scan[COBALT_POOL_TILES];
    MemoryRegion *pool_tile[COBALT_POOL_TILES];
    MemoryRegion *flush_tile[COBALT_POOL_TILES];
    uint64_t trapped;
    uint64_t tile_maps;
    /* Register reads that reached the device: none while the page serves. */
    uint64_t reg_reads;
};

/*
 * Mirror the pool's translation as RAM aliases, so the guest's stores do not
 * trap, in the node view and the flush view. A tile whose entry goes away is
 * disabled and comes back with it.
 */
static void cobalt_pool_sync(SGICobaltEngineState *s)
{
    uint64_t *base = s->pool_scan;
    uint32_t bytes = 0;
    bool open = false;

    if (!s->ram_window || !s->engine ||
        sgi_cobalt_pool_tiles(s->engine, &s->pool_gen, &bytes, base,
                              COBALT_POOL_TILES) != 1) {
        return;
    }
    for (unsigned i = 0; i < COBALT_POOL_TILES; i++) {
        bool want = bytes &&
                    (uint64_t)i * bytes < SGI_COBALT_ENGINE_APERTURE_SIZE &&
                    base[i] &&
                    base[i] + bytes <= SGI_COBALT_ENGINE_APERTURE_BASE(0);
        MemoryRegion *mr = s->pool_tile[i];

        /* pool_base is 0 while a tile is off: a wanted base is never 0. */
        if (!want && (!mr || !s->pool_base[i])) {
            continue;
        }
        if (want && mr && s->pool_base[i] == base[i] &&
            s->pool_bytes == bytes) {
            continue;
        }
        if (!open) {
            memory_region_transaction_begin();
            open = true;
        }
        if (!want) {
            memory_region_set_enabled(mr, false);
            memory_region_set_enabled(s->flush_tile[i], false);
            s->pool_base[i] = 0;
            continue;
        }
        if (!mr) {
            mr = g_new0(MemoryRegion, 1);
            memory_region_init_alias(mr, OBJECT(s),
                                     "sgi-cobalt-engine.pool-ram",
                                     s->dma_mr, base[i], bytes);
            memory_region_add_subregion_overlap(&s->pool,
                                                (hwaddr)i * bytes, mr, 1);
            s->pool_tile[i] = mr;
            mr = g_new0(MemoryRegion, 1);
            memory_region_init_alias(mr, OBJECT(s),
                                     "sgi-cobalt-engine.flush-ram",
                                     s->dma_mr, base[i], bytes);
            memory_region_add_subregion_overlap(&s->pool_flush,
                                                (hwaddr)i * bytes, mr, 1);
            s->flush_tile[i] = mr;
        } else {
            MemoryRegion *tiles[] = { mr, s->flush_tile[i] };

            for (unsigned k = 0; k < ARRAY_SIZE(tiles); k++) {
                memory_region_set_size(tiles[k], bytes);
                memory_region_set_address(tiles[k], (hwaddr)i * bytes);
                memory_region_set_alias_offset(tiles[k], base[i]);
            }
        }
        memory_region_set_enabled(s->pool_tile[i], true);
        memory_region_set_enabled(s->flush_tile[i], true);
        s->pool_base[i] = base[i];
        s->tile_maps++;
    }
    s->pool_bytes = bytes;
    if (open) {
        memory_region_transaction_commit();
    }
}

static void cobalt_set_line(void *opaque, int level)
{
    SGICobaltEngineState *s = opaque;

    qemu_set_irq(s->irq, level);
}

/* In order with the engine thread's own sets: the last set is the last read. */
static void cobalt_update_irq(SGICobaltEngineState *s)
{
    sgi_cobalt_irq_sync(s->engine, cobalt_set_line, s);
}

#ifdef CONFIG_KVM_IS_POSSIBLE
static void cobalt_send_msi(void *opaque, uint64_t addr, uint32_t data)
{
    MSIMessage msg = { .address = addr, .data = data };
    int ret;

    trace_sgi_cobalt_direct_send(addr, data, bql_locked());
    ret = kvm_irqchip_send_msi(kvm_state, msg);
    if (ret < 0) {
        error_report_once("sgi-cobalt-engine: KVM injection failed, "
                          "MSI lost (%s)", strerror(-ret));
    }
}

/* No BQL here, and none may be taken: its holder may be waiting for us. */
static int cobalt_irq_deliver(void *user, int level)
{
    SGIEngineHostCtx *c = user;
    SGICobaltEngineState *s = c->opaque;

    return sgi_cobalt_set_line_direct(s->cobalt, SGI_COBALT_ENGINE_LINE,
                                      level, cobalt_send_msi, NULL);
}
#endif

static void cobalt_stop_machine(void)
{
    qemu_system_vmstop_request_prepare();
    qemu_system_vmstop_request(RUN_STATE_INTERNAL_ERROR);
}

/* A stopped engine reads all ones and holds its line low; the machine stops. */
static void cobalt_check_fault(SGICobaltEngineState *s)
{
    const char *why = iris_engine_fault(s->engine);

    if (!why || s->fault_reported) {
        return;
    }
    s->fault_reported = true;
    error_report("sgi-cobalt-engine: %s; stopping the machine", why);
    cobalt_stop_machine();
}

/* Collect the engine's events and the interrupt level. */
static void cobalt_pump_events(SGICobaltEngineState *s)
{
    IrisEngineEvent ev[8];
    IrisEnginePump pump;
    size_t n;

    if (!s->engine || s->in_pump) {
        return;
    }
    s->in_pump = true;
    iris_engine_advance(s->engine, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                        &pump);
    if (pump.has_deadline) {
        timer_mod(s->poll_timer, pump.next_deadline);
    } else {
        timer_del(s->poll_timer);
    }
    while ((n = iris_engine_drain_events(s->engine, ev, ARRAY_SIZE(ev)))) {
        for (size_t i = 0; i < n; i++) {
            if (ev[i].kind == IRIS_ENGINE_EVENT_DEVICE_FAULT) {
                cobalt_check_fault(s);
            }
        }
    }
    cobalt_update_irq(s);
    s->in_pump = false;
}

static void cobalt_pump(SGICobaltEngineState *s)
{
    cobalt_pump_events(s);
    cobalt_pool_sync(s);
}

/*
 * The processor's bottom half and the poll timer. A look, like a write, may
 * not reach the engine's own window.
 */
static void cobalt_main_pump(void *opaque)
{
    SGICobaltEngineState *s = opaque;
    MemReentrancyGuard *guard = &DEVICE(s)->mem_reentrancy_guard;

    guard->engaged_in_io = true;
    cobalt_pump_events(s);
    guard->engaged_in_io = false;
    cobalt_pool_sync(s);
}

static void cobalt_notify(void *opaque)
{
    SGICobaltEngineState *s = opaque;

    qemu_bh_schedule(s->bh);
}

static uint64_t cobalt_regs_read(void *opaque, hwaddr addr, unsigned size)
{
    SGICobaltEngineState *s = opaque;
    uint64_t val = 0;

    s->reg_reads++;
    if (iris_engine_read(s->engine, addr, 32, &val) != IRIS_ENGINE_OK) {
        cobalt_check_fault(s);
        return UINT32_MAX;
    }
    /* Take the processor's interrupt and timer now. */
    cobalt_pump(s);
    return val;
}

/*
 * The processor takes a write that starts a walk and returns; its notify
 * brings the pump when the walk is done.
 */
static void cobalt_regs_write(void *opaque, hwaddr addr, uint64_t val,
                              unsigned size)
{
    SGICobaltEngineState *s = opaque;

    qemu_irq_pulse(s->regs_written);
    if (iris_engine_write(s->engine, addr, 32, val) != IRIS_ENGINE_OK) {
        cobalt_check_fault(s);
    }
    cobalt_pump(s);
}

static const MemoryRegionOps cobalt_regs_ops = {
    .read = cobalt_regs_read,
    .write = cobalt_regs_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 8 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

/*
 * The pool's bytes are guest RAM the tile table names: serve them with a plain
 * address-space access, not a borrow of the engine's. False sends the access
 * the long way (a trace, an engine that is stopped, a tile the table lacks).
 */
static bool cobalt_pool_access(SGICobaltAperture *w, hwaddr addr,
                               uint8_t *buf, unsigned size, bool write)
{
    SGICobaltEngineState *s = w->owner;

    if (w->id || s->trace_path) {
        return false;
    }
    for (unsigned done = 0; done < size;) {
        uint64_t gpa, run;
        unsigned n;
        MemTxResult r;

        if (sgi_cobalt_pool_locate(s->engine, addr + done, &gpa, &run) !=
            IRIS_ENGINE_OK) {
            return false;
        }
        n = MIN(size - done, run);
        r = write ? address_space_write(&s->dma_as, gpa, MEMTXATTRS_UNSPECIFIED,
                                        buf + done, n)
                  : address_space_read(&s->dma_as, gpa, MEMTXATTRS_UNSPECIFIED,
                                       buf + done, n);
        if (r != MEMTX_OK) {
            return false;
        }
        done += n;
    }
    return true;
}

/* The buffer with the window's descriptor id, as the CPU sees it. */
static uint64_t cobalt_window_read(void *opaque, hwaddr addr, unsigned size)
{
    SGICobaltAperture *w = opaque;
    uint8_t buf[8] = {};

    if (!cobalt_pool_access(w, addr, buf, size, false)) {
        sgi_cobalt_aperture(w->owner->engine, w->id, addr, buf, size, 0);
    }
    return ldn_le_p(buf, size);
}

static void cobalt_window_write(void *opaque, hwaddr addr, uint64_t val,
                                unsigned size)
{
    SGICobaltAperture *w = opaque;
    uint8_t buf[8];

    stn_le_p(buf, size, val);
    if (!cobalt_pool_access(w, addr, buf, size, true)) {
        sgi_cobalt_aperture(w->owner->engine, w->id, addr, buf, size, 1);
    }
}

static const MemoryRegionOps cobalt_window_ops = {
    .read = cobalt_window_read,
    .write = cobalt_window_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

/*
 * A 4-byte link store with the owner bit set is the doorbell: it reaches the
 * pool, then wakes an engine that waits at that node.
 */
static void cobalt_flush_write(void *opaque, hwaddr addr, uint64_t val,
                               unsigned size)
{
    SGICobaltAperture *w = opaque;
    SGICobaltEngineState *s = w->owner;

    cobalt_window_write(opaque, addr, val, size);
    if (s->ram_window && size == 4 && (val & 1)) {
        bool woke = sgi_cobalt_doorbell(s->engine, addr) == IRIS_ENGINE_OK;

        trace_sgi_cobalt_doorbell(addr, val, woke);
        s->trapped++;
        if (woke) {
            cobalt_pump(s);
        }
    }
}

static const MemoryRegionOps cobalt_flush_ops = {
    .read = cobalt_window_read,
    .write = cobalt_flush_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

static void cobalt_window_init(SGICobaltEngineState *s, MemoryRegion *mr,
                               unsigned slot, uint32_t id, const char *name,
                               const MemoryRegionOps *ops)
{
    Object *obj = OBJECT(s);

    s->window[slot] = (SGICobaltAperture) { .owner = s, .id = id };
    memory_region_init_io(mr, obj, ops, &s->window[slot], name,
                          SGI_COBALT_ENGINE_APERTURE_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), mr);
}

/* For the qtest: the GPU back end's counters, and the adapter it draws on. */
static char *cobalt_get_gpu_stats(Object *obj, Error **errp)
{
    SGICobaltEngineState *s = SGI_COBALT_ENGINE(obj);
    IrisCobaltGpuStats st;
    uint64_t composed = 0;

    if (!s->engine || sgi_cobalt_gpu_stats(s->engine, &st) != IRIS_ENGINE_OK) {
        return g_strdup("");
    }
    sgi_cobalt_gpu_composed(s->engine, &composed);
    return g_strdup_printf("recorded=%" PRIu64 " cpu=%" PRIu64
                           " batches=%" PRIu64 " loaded=%" PRIu64
                           " reused=%" PRIu64 " written-back=%" PRIu64
                           " composed=%" PRIu64 " cpu-scanout-reads=%" PRIu64,
                           st.recorded, st.cpu, st.batches, st.loaded,
                           st.reused, st.written_back, composed,
                           s->display ? sgi_arsenic_cpu_reads(s->display) :
                                        0);
}

/* Where the GPU back end's time went; see sgi_cobalt_gpu_phases. */
static char *cobalt_get_gpu_phases(Object *obj, Error **errp)
{
    SGICobaltEngineState *s = SGI_COBALT_ENGINE(obj);
    uint64_t p[20] = {};

    if (!s->engine || sgi_cobalt_gpu_phases(s->engine, p) != IRIS_ENGINE_OK) {
        return g_strdup("");
    }
    return g_strdup_printf("render_ns=%" PRIu64 " record_ns=%" PRIu64
                           " flush_ns=%" PRIu64 " read_ns=%" PRIu64
                           " hash_ns=%" PRIu64 " upload_ns=%" PRIu64
                           " submit_ns=%" PRIu64 " fence_ns=%" PRIu64
                           " readback_ns=%" PRIu64 " diff_ns=%" PRIu64
                           " write_ns=%" PRIu64 " bytes_up=%" PRIu64
                           " bytes_down=%" PRIu64 " pages=%" PRIu64
                           " close_hazard=%" PRIu64 " close_buffers=%" PRIu64
                           " close_full=%" PRIu64 " close_engine=%" PRIu64
                           " close_settle=%" PRIu64 " close_table=%" PRIu64,
                           p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7],
                           p[8], p[9], p[10], p[11], p[12], p[13], p[14],
                           p[15], p[16], p[17], p[18], p[19]);
}

/* Test-only counters: the draw times, the waits and the aperture accesses. */
static char *cobalt_get_prof_stats(Object *obj, Error **errp)
{
    uint64_t v[512];
    size_t n = sgi_cobalt_prof_stats(v, ARRAY_SIZE(v));
    GString *out = g_string_new("");

    for (size_t i = 0; i < n && i < ARRAY_SIZE(v); i++) {
        g_string_append_printf(out, "%s%s=%" PRIu64, i ? " " : "",
                               sgi_cobalt_prof_name(i), v[i]);
    }
    return g_string_free(out, false);
}

/*
 * Test-only: wait for the command processor to finish what is queued, then
 * pump, since a register read never waits for it.
 */
static char *cobalt_get_settle(Object *obj, Error **errp)
{
    SGICobaltEngineState *s = SGI_COBALT_ENGINE(obj);
    IrisEngineIdle idle = {};
    int i = 0;

    do {
        iris_engine_wait_idle(s->engine, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                              NANOSECONDS_PER_SECOND, &idle);
    } while (++i < 600 && idle.state != IRIS_ENGINE_IDLE &&
             idle.state != IRIS_ENGINE_FAULTED);
    cobalt_pump(s);
    return g_strdup(idle.state == IRIS_ENGINE_IDLE ? "idle" :
                    idle.state == IRIS_ENGINE_FAULTED ? "faulted" : "busy");
}

/* Test-only counters: the processor's, trapped accesses and tile maps. */
static char *cobalt_get_window_stats(Object *obj, Error **errp)
{
    SGICobaltEngineState *s = SGI_COBALT_ENGINE(obj);
    MemoryRegion *mrs[] = { &s->regs, &s->pool, &s->front, &s->overlay,
                            &s->overlay_back, &s->pool_flush };
    uint64_t q[4] = {};
    unsigned coalesced = 0;

    sgi_cobalt_fifo_stats(s->engine, q);
    for (unsigned i = 0; i < ARRAY_SIZE(mrs); i++) {
        coalesced += !QTAILQ_EMPTY(&mrs[i]->coalesced) ||
                     mrs[i]->flush_coalesced_mmio;
    }
    return g_strdup_printf("bells=%" PRIu64 " taken=%" PRIu64
                           " full-waits=%" PRIu64 " parks=%" PRIu64
                           " trapped=%" PRIu64 " tile-maps=%" PRIu64
                           " reg-reads=%" PRIu64 " coalesced=%u",
                           q[0], q[1], q[2], q[3], s->trapped, s->tile_maps,
                           s->reg_reads, coalesced);
}

static DShmCompose cobalt_display_compose(void *opaque, const uint32_t *plane,
                                          SgiGpuFrame *frame,
                                          void (*done)(void *done_opaque,
                                                       bool ok),
                                          void *done_opaque);

typedef struct CobaltCheck {
    int finished;
} CobaltCheck;

static void cobalt_check_done(void *opaque, bool ok)
{
    qatomic_set(&((CobaltCheck *)opaque)->finished, ok ? 1 : -1);
}

/*
 * For the qtest: Arsenic's plane composed on the GPU into a frame that is not
 * lent, and how many of its words differ from the CPU's frame of the same
 * plane (a reference, not counted); "none" where the GPU does not compose it.
 */
static char *cobalt_get_display_check(Object *obj, Error **errp)
{
    SGICobaltEngineState *s = SGI_COBALT_ENGINE(obj);
    uint32_t plane[SGI_ARSENIC_PLANE_WORDS];
    const uint32_t *cpu;
    CobaltCheck check = { };
    SgiGpuFrame *frame;
    uint32_t w, h;
    unsigned differ = 0;
    int64_t end;

    if (!s->display || !s->lend ||
        !sgi_arsenic_cpu_plane(s->display, plane, &cpu, &w, &h)) {
        return g_strdup("none");
    }
    frame = sgi_gpu_frame_new(s->gpu_dev, w, h);
    if (!frame) {
        return g_strdup("none");
    }
    if (cobalt_display_compose(s, plane, frame, cobalt_check_done, &check) !=
        DSHM_COMPOSE_QUEUED) {
        sgi_gpu_frame_free(frame);
        return g_strdup("none");
    }
    end = g_get_monotonic_time() + 20 * G_USEC_PER_SEC;
    while (!qatomic_read(&check.finished) && g_get_monotonic_time() < end) {
        g_usleep(1000);
    }
    if (qatomic_read(&check.finished) == 1) {
        g_autofree uint32_t *got = g_new(uint32_t, (size_t)w * h);

        if (sgi_gpu_frame_read(frame, got, w)) {
            for (size_t i = 0; i < (size_t)w * h; i++) {
                differ += (got[i] & 0xffffff) != cpu[i];
            }
        } else {
            differ = UINT_MAX;
        }
    } else {
        differ = UINT_MAX;
    }
    sgi_gpu_frame_free(frame);
    return g_strdup_printf("%ux%u differ=%u", w, h, differ);
}

static char *cobalt_get_gpu_adapter(Object *obj, Error **errp)
{
    SGICobaltEngineState *s = SGI_COBALT_ENGINE(obj);
    const char *name = s->gpu_dev && s->engine ?
                       sgi_gpu_adapter_name(s->gpu_dev) : NULL;

    return g_strdup(name ? name : "");
}

/* For the qtest: see sgi_cobalt_test_gpu_fault. */
static void cobalt_set_gpu_fault(Object *obj, Visitor *v, const char *name,
                                 void *opaque, Error **errp)
{
    SGICobaltEngineState *s = SGI_COBALT_ENGINE(obj);
    uint32_t kind;

    if (!visit_type_uint32(v, name, &kind, errp)) {
        return;
    }
    if (!s->engine || sgi_cobalt_test_gpu_fault(s->engine, kind) !=
                      IRIS_ENGINE_OK) {
        error_setg(errp, "x-test-gpu-fault takes 1 to 4 with x-gpu=gpu");
    }
}

static void cobalt_instance_init(Object *obj)
{
    SGICobaltEngineState *s = SGI_COBALT_ENGINE(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    /*
     * Reads come from a page of RAM the engine keeps current, so they cost no
     * exit; writes trap. The page is rebuilt from the engine, not migrated.
     */
    memory_region_init_rom_device(&s->regs, obj, &cobalt_regs_ops, s,
                                  "sgi-cobalt-engine",
                                  SGI_COBALT_ENGINE_WINDOW_SIZE, &error_abort);
    vmstate_unregister_ram(&s->regs, DEVICE(obj));
    sysbus_init_mmio(sbd, &s->regs);
    cobalt_window_init(s, &s->pool, 0, 0,
                       "sgi-cobalt-engine.pool", &cobalt_window_ops);
    /* A pool store only writes guest RAM: no map change, no CPU state. */
    memory_region_enable_posted_writes(&s->pool);
    cobalt_window_init(s, &s->front, 1, 2,
                       "sgi-cobalt-engine.front", &cobalt_window_ops);
    cobalt_window_init(s, &s->overlay, 2, 5,
                       "sgi-cobalt-engine.overlay", &cobalt_window_ops);
    cobalt_window_init(s, &s->overlay_back, 3, 6,
                       "sgi-cobalt-engine.overlay-back", &cobalt_window_ops);
    cobalt_window_init(s, &s->pool_flush, 4, 0,
                       "sgi-cobalt-engine.pool-flush", &cobalt_flush_ops);
    sysbus_init_irq(sbd, &s->irq);
    qdev_init_gpio_out_named(DEVICE(obj), &s->regs_written, "regs-written", 1);
    object_property_add_str(obj, "x-gpu-stats", cobalt_get_gpu_stats, NULL);
    object_property_add_str(obj, "x-gpu-phases", cobalt_get_gpu_phases, NULL);
    object_property_add_str(obj, "x-ram-window-stats", cobalt_get_window_stats,
                            NULL);
    object_property_add_str(obj, "x-prof-stats", cobalt_get_prof_stats, NULL);
    object_property_add_str(obj, "x-settle", cobalt_get_settle, NULL);
    object_property_add_str(obj, "x-gpu-adapter", cobalt_get_gpu_adapter,
                            NULL);
    object_property_add_str(obj, "x-gpu-display-check",
                            cobalt_get_display_check, NULL);
    if (qtest_driver()) {
        object_property_add(obj, "x-test-gpu-fault", "uint32", NULL, NULL,
                            cobalt_set_gpu_fault, NULL, NULL);
    }
}

static void cobalt_vm_state(void *opaque, bool running, RunState state)
{
    SGICobaltEngineState *s = opaque;
    Error *err = NULL;

    if (!s->engine) {
        return;
    }
    if (running) {
        iris_engine_resume(s->engine);
        /* A fault while paused or kept by a reset found no machine to stop. */
        if (s->gpu == COBALT_GPU_GPU && iris_engine_fault(s->engine)) {
            if (s->fault_reported) {
                cobalt_stop_machine();
            } else {
                cobalt_check_fault(s);
            }
        }
    } else {
        /* No compose is queued behind a stopped machine, or a saved one. */
        if (s->lend) {
            sgi_gpu_engine_lend_quiesce(s->lend);
        }
        if (!sgi_engine_quiesce(s->engine, COBALT_QUIESCE_NS, &err)) {
            /* A fault was reported when it happened. */
            if (s->fault_reported) {
                error_free(err);
            } else {
                error_report_err(err);
            }
        }
    }
    cobalt_pump(s);
}

/*
 * Arsenic's plane composed by the engine on the GPU, into the frame a viewer
 * imports: the engine takes the plane, then draws it into the frame.
 */
static bool cobalt_display_usable(void *opaque)
{
    SGICobaltEngineState *s = opaque;

    return s->engine && s->lend;
}

static DShmCompose cobalt_display_compose(void *opaque, const uint32_t *plane,
                                          SgiGpuFrame *frame,
                                          void (*done)(void *done_opaque,
                                                       bool ok),
                                          void *done_opaque)
{
    SGICobaltEngineState *s = opaque;
    uint64_t generation;

    if (!s->engine || !s->lend) {
        /* Nothing schedules a resize for a missing engine, so say it failed. */
        warn_report_once("sgi-cobalt-engine: no engine to compose into");
        return DSHM_COMPOSE_FAILED;
    }
    if (sgi_cobalt_set_plane(s->engine, plane, SGI_ARSENIC_PLANE_WORDS) !=
        IRIS_ENGINE_OK) {
        return DSHM_COMPOSE_FAILED;
    }
    return sgi_gpu_engine_lend_compose(s->lend, frame, &generation, done,
                                       done_opaque);
}

static bool cobalt_display_readback(void *opaque, const uint32_t *plane,
                                    uint32_t *out, size_t cap,
                                    void (*done)(void *done_opaque, bool ok),
                                    void *done_opaque)
{
    SGICobaltEngineState *s = opaque;
    uint32_t w, h;

    return s->engine && s->lend &&
           sgi_cobalt_set_plane(s->engine, plane, SGI_ARSENIC_PLANE_WORDS) ==
               IRIS_ENGINE_OK &&
           sgi_gpu_engine_lend_readback(s->lend, out, cap, &w, &h, done,
                                        done_opaque);
}

static void cobalt_display_quiesce(void *opaque)
{
    SGICobaltEngineState *s = opaque;

    if (s->lend) {
        sgi_gpu_engine_lend_quiesce(s->lend);
    }
}

/* The CPU's compose reads guest RAM: queued pixels land first. */
static void cobalt_display_settle(void *opaque)
{
    SGICobaltEngineState *s = opaque;

    if (s->engine) {
        sgi_cobalt_settle_stale(s->engine);
    }
}

static const SGIArsenicGpu cobalt_display_ops = {
    .usable = cobalt_display_usable,
    .compose = cobalt_display_compose,
    .readback = cobalt_display_readback,
    .quiesce = cobalt_display_quiesce,
};

/* Before the GPU closes, and from unrealize: free the engine holding it. */
static void cobalt_gpu_release(void *opaque)
{
    SGICobaltEngineState *s = opaque;

    if (s->lend) {
        /* No compose runs once Arsenic lets go, and none finds the engine. */
        sgi_arsenic_clear_gpu(s->display);
        sgi_gpu_engine_lend_detach(s->lend);
        sgi_gpu_engine_lend_free(s->lend);
        s->lend = NULL;
    }
    if (s->engine) {
        if (s->gpu_dev) {
            sgi_gpu_unwatch_engine(s->gpu_dev, s->engine);
        }
        iris_engine_free(s->engine);
        s->engine = NULL;
        /* A missing engine reads all ones, as a stopped one does. */
        memset(memory_region_get_ram_ptr(&s->regs), 0xff,
               SGI_COBALT_ENGINE_WINDOW_SIZE);
    }
    if (s->bh) {
        qemu_bh_cancel(s->bh);
    }
}

static void cobalt_unrealize(DeviceState *dev);

static void cobalt_realize(DeviceState *dev, Error **errp)
{
    SGICobaltEngineState *s = SGI_COBALT_ENGINE(dev);
    IrisCobaltConfig cfg;
    IrisEngineHost host;

    if (!s->dma_mr) {
        error_setg(errp, "sgi-cobalt-engine: the dma-memory link is not set");
        return;
    }
    s->ram_window = !s->trace_path;
    if (s->render_threads > IRIS_COBALT_MAX_RENDER_THREADS) {
        error_setg(errp, "sgi-cobalt-engine: x-render-threads is at most %d",
                   IRIS_COBALT_MAX_RENDER_THREADS);
        return;
    }
    if (s->gpu == COBALT_GPU_GPU) {
        if (sgi_gpu_disabled_by_env()) {
            error_setg(errp,
                       "x-gpu=gpu: SGI_GPU=off disables the GPU back end");
            return;
        }
        /* The process-wide device; no adapter opening is an error below. */
        s->gpu_dev = sgi_gpu_open();
        if (!s->gpu_dev) {
            error_setg(errp, "x-gpu=gpu: the GPU back end is disabled "
                       "(SGI_GPU=off)");
            return;
        }
    }
    address_space_init(&s->dma_as, s->dma_mr, "sgi-cobalt-engine.dma");
    sgi_engine_log_init();

    cfg = (IrisCobaltConfig) {
        .common = {
            .abi_version = IRIS_ENGINE_ABI_VERSION,
            .struct_size = sizeof(cfg),
            .mode = 1,
            /* x-gpu=gpu uses the shared device, which picks its adapter. */
            .gpu = IRIS_ENGINE_GPU_NONE,
        },
        .trace_path = s->trace_path,
        .aperture_values = s->aperture_values,
        .ram_map = sgi_engine_host_ram_map,
        .ram_dirty = sgi_engine_host_ram_dirty,
        .ram_unmap = sgi_engine_host_ram_unmap,
        .thread_enter = sgi_engine_host_thread_enter,
        .thread_leave = sgi_engine_host_thread_leave,
        .render_threads = s->render_threads,
        /* x-gpu=gpu completes markers on submission and writes back lazily. */
        .lazy_writeback = s->gpu == COBALT_GPU_GPU,
    };
#ifdef CONFIG_KVM_IS_POSSIBLE
    if (kvm_enabled() && kvm_irqchip_in_kernel() && s->cobalt &&
        s->direct_irq) {
        cfg.irq_deliver = cobalt_irq_deliver;
    }
#endif
    /* The threads have no BQL, so their DMA is the RAM-only path. */
    s->host = (SGIEngineHostCtx) {
        .as = &s->dma_as,
        .notify = cobalt_notify,
        .opaque = s,
    };
    sgi_engine_host_init(&host, &s->host);
    /* Unguarded: the pump engages the guard itself. */
    s->bh = qemu_bh_new(cobalt_main_pump, s);
    s->poll_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, cobalt_main_pump, s);
    if (s->gpu == COBALT_GPU_GPU) {
        s->engine = sgi_gpu_cobalt_engine_new(&cfg, &host, s->gpu_dev);
    } else {
        s->engine = sgi_cobalt_new(&cfg, &host);
    }
    if (!s->engine) {
        timer_free(s->poll_timer);
        s->poll_timer = NULL;
        qemu_bh_delete(s->bh);
        s->bh = NULL;
        address_space_destroy(&s->dma_as);
        sgi_gpu_realize_error(s->gpu_dev, "sgi-cobalt-engine", errp);
        return;
    }
    s->engine_version = iris_engine_state_version(s->engine);
    /* No page, no exit saving: reads then go through cobalt_regs_read. */
    if (sgi_cobalt_page(s->engine, memory_region_get_ram_ptr(&s->regs),
                        s->ram_window) != IRIS_ENGINE_OK) {
        memory_region_rom_device_set_romd(&s->regs, false);
    }
    s->vm_state = qemu_add_vm_change_state_handler(cobalt_vm_state, s);
    if (s->gpu_dev) {
        sgi_gpu_add_release(&s->release, cobalt_gpu_release, s);
        if (s->display) {
            s->lend = sgi_gpu_cobalt_lend_new(s->engine, s->gpu_dev);
            if (!s->lend) {
                /* No CPU compose stands in for the GPU's. */
                cobalt_unrealize(dev);
                error_setg(errp, "x-gpu=gpu: the display's GPU compose could "
                           "not be set up (see the message above)");
                return;
            }
            sgi_arsenic_set_gpu(s->display, s->gpu_dev, &cobalt_display_ops,
                                s);
        }
    } else if (s->display) {
        sgi_arsenic_set_settle(s->display, cobalt_display_settle, s);
    }
}

static void cobalt_unrealize(DeviceState *dev)
{
    SGICobaltEngineState *s = SGI_COBALT_ENGINE(dev);

    qemu_del_vm_change_state_handler(s->vm_state);
    if (s->display && !s->gpu_dev) {
        sgi_arsenic_set_settle(s->display, NULL, NULL);
    }
    if (s->gpu_dev) {
        sgi_gpu_remove_release(&s->release);
    }
    cobalt_gpu_release(s);
    for (unsigned i = 0; i < COBALT_POOL_TILES; i++) {
        if (s->pool_tile[i]) {
            memory_region_del_subregion(&s->pool, s->pool_tile[i]);
            object_unparent(OBJECT(s->pool_tile[i]));
            g_free(s->pool_tile[i]);
            s->pool_tile[i] = NULL;
            memory_region_del_subregion(&s->pool_flush, s->flush_tile[i]);
            object_unparent(OBJECT(s->flush_tile[i]));
            g_free(s->flush_tile[i]);
            s->flush_tile[i] = NULL;
        }
    }
    timer_free(s->poll_timer);
    qemu_bh_delete(s->bh);
    address_space_destroy(&s->dma_as);
    g_free(s->saved_state);
}

static void cobalt_reset_hold(Object *obj, ResetType type)
{
    SGICobaltEngineState *s = SGI_COBALT_ENGINE(obj);
    Error *err = NULL;

    if (!s->engine) {
        return;
    }
    if (!sgi_engine_quiesce(s->engine, COBALT_QUIESCE_NS, &err)) {
        error_report_err(err);
    }
    /* A pump the processor asked for before the reset reads stale state. */
    qemu_bh_cancel(s->bh);
    iris_engine_reset(s->engine);
    iris_engine_resume(s->engine);
    s->fault_reported = false;
    cobalt_pump(s);
}

static int cobalt_pre_save(void *opaque)
{
    SGICobaltEngineState *s = opaque;
    g_autoptr(GByteArray) blob = g_byte_array_new();
    Error *err = NULL;

    if (!s->engine) {
        error_report("sgi-cobalt-engine: the engine failed, so there is "
                     "no state to save");
        return -EINVAL;
    }
    if (!sgi_engine_quiesce(s->engine, COBALT_QUIESCE_NS, &err) ||
        !sgi_engine_save(s->engine, blob, &err)) {
        error_report_err(err);
        return -EINVAL;
    }
    s->saved_len = blob->len;
    s->saved_state = g_byte_array_free(g_steal_pointer(&blob), false);
    return 0;
}

static void cobalt_post_save(void *opaque)
{
    SGICobaltEngineState *s = opaque;

    g_free(s->saved_state);
    s->saved_state = NULL;
    s->saved_len = 0;
}

static int cobalt_post_load(void *opaque, int version_id)
{
    SGICobaltEngineState *s = opaque;
    Error *err = NULL;
    int ret = 0;

    if (!s->engine) {
        error_report("sgi-cobalt-engine: no engine to load the state into");
        ret = -EINVAL;
    } else if (s->engine_version != iris_engine_state_version(s->engine)) {
        error_report("sgi-cobalt-engine: the stream's engine state is "
                     "version %u, this build's is %u", s->engine_version,
                     iris_engine_state_version(s->engine));
        ret = -EINVAL;
    } else if (!sgi_engine_quiesce(s->engine, COBALT_QUIESCE_NS, &err) ||
               !sgi_engine_load(s->engine, s->saved_state, s->saved_len,
                                &err)) {
        error_report_err(err);
        iris_engine_reset(s->engine);
        ret = -EINVAL;
    }
    g_free(s->saved_state);
    s->saved_state = NULL;
    s->saved_len = 0;
    cobalt_pump(s);
    return ret;
}

static const VMStateDescription vmstate_cobalt_engine = {
    .name = TYPE_SGI_COBALT_ENGINE,
    .version_id = 1,
    .minimum_version_id = 1,
    .pre_save = cobalt_pre_save,
    .post_save = cobalt_post_save,
    .post_load = cobalt_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(engine_version, SGICobaltEngineState),
        VMSTATE_UINT32(saved_len, SGICobaltEngineState),
        VMSTATE_VBUFFER_ALLOC_UINT32(saved_state, SGICobaltEngineState, 0,
                                     NULL, saved_len),
        VMSTATE_END_OF_LIST()
    },
};

static void cobalt_gpu_property(Object *obj, Visitor *v, const char *name,
                                void *opaque, Error **errp)
{
    SGICobaltEngineState *s = SGI_COBALT_ENGINE(obj);

    visit_type_enum(v, name, &s->gpu, &cobalt_gpu_lookup, errp);
}

static const QAPITypeInfo cobalt_gpu_type_info = {
    .name = "SGICobaltGPU",
    .masked_name = "str",
    .lookup = &cobalt_gpu_lookup,
};

static const PropertyInfo prop_cobalt_gpu = {
    .type = "SGICobaltGPU",
    .description = "off (CPU rasteriser) or gpu (GPU back end)",
    .qapi_type = &cobalt_gpu_type_info,
    .get = cobalt_gpu_property,
    .set = cobalt_gpu_property,
};

static const Property cobalt_properties[] = {
    DEFINE_PROP_LINK("dma-memory", SGICobaltEngineState, dma_mr,
                     TYPE_MEMORY_REGION, MemoryRegion *),
    /* The display back end whose plane x-gpu=gpu composes on the GPU. */
    DEFINE_PROP_LINK("display", SGICobaltEngineState, display,
                     TYPE_SGI_ARSENIC, SGIArsenicState *),
    /* Threads that draw 3D triangles tile by tile; 0 draws on one thread. */
    /* The Cobalt chip, which lets the engine's thread send its interrupt. */
    DEFINE_PROP_LINK("cobalt", SGICobaltEngineState, cobalt,
                     TYPE_SGI_COBALT, SGICobaltState *),
    /* Under KVM with an in-kernel irqchip: off keeps the bottom half. */
    DEFINE_PROP_BOOL("x-direct-irq", SGICobaltEngineState, direct_irq, true),
    DEFINE_PROP_UINT32("x-render-threads", SGICobaltEngineState,
                       render_threads, 4),
    /* How many writes of each CPU window run the trace shows the value of. */
    DEFINE_PROP_UINT32("trace-aperture-values", SGICobaltEngineState,
                       aperture_values, 0),
    /* A file of every guest write, node and stop, for the replay tool. */
    DEFINE_PROP_STRING("trace", SGICobaltEngineState, trace_path),
    /* off: the CPU rasteriser. gpu: the GPU back end, or refuses to start. */
    DEFINE_PROP("x-gpu", SGICobaltEngineState, gpu, prop_cobalt_gpu, int),
};

static void cobalt_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "SGI Cobalt rendering engine";
    device_class_set_props(dc, cobalt_properties);
    dc->realize = cobalt_realize;
    dc->unrealize = cobalt_unrealize;
    dc->vmsd = &vmstate_cobalt_engine;
    rc->phases.hold = cobalt_reset_hold;
}

static const TypeInfo cobalt_engine_type = {
    .name = TYPE_SGI_COBALT_ENGINE,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SGICobaltEngineState),
    .instance_init = cobalt_instance_init,
    .class_init = cobalt_class_init,
};

static void cobalt_register_types(void)
{
    type_register_static(&cobalt_engine_type);
}

type_init(cobalt_register_types)
