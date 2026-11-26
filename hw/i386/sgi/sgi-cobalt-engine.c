/*
 * SPDX-License-Identifier: BSD-3-Clause
 * SGI Cobalt rendering engine: the shell around rust/sgi-cobalt.
 * Rated in docs/system/i386/sgi/rendering-engine.rst.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "qemu/main-loop.h"
#include "qemu/timer.h"
#include "qemu/units.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/resettable.h"
#include "migration/vmstate.h"
#include "system/memory.h"
#include "system/runstate.h"
#include "hw/display/sgi/engine-host.h"
#include "sgi_cobalt.h"
#include "sgi-cobalt-engine.h"

#define COBALT_QUIESCE_NS (10 * NANOSECONDS_PER_SECOND)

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
    /* The engine runs on a thread of its own, and reaches RAM without the BQL. */
    bool gpu;
    qemu_irq irq;

    IrisEngine *engine;
    SGIEngineHostCtx host;
    SGIEngineCpuLog *cpu_log;
    QEMUBH *bh;
    /* Runs the pump when a parked engine is due to look at its node again. */
    QEMUTimer *poll_timer;
    VMChangeStateEntry *vm_state;
    bool in_pump;
    bool fault_reported;

    uint32_t engine_version;
    uint32_t saved_len;
    uint8_t *saved_state;
};

static void cobalt_update_irq(SGICobaltEngineState *s)
{
    qemu_set_irq(s->irq, iris_engine_irq_levels(s->engine) & 1);
}

/* A stopped engine reads all ones and holds its line low; the VM runs on. */
static void cobalt_check_fault(SGICobaltEngineState *s)
{
    const char *why = iris_engine_fault(s->engine);

    if (why && !s->fault_reported) {
        s->fault_reported = true;
        error_report("sgi-cobalt-engine: %s; the engine is stopped", why);
    }
}

/* Collect the engine's events and the interrupt level. */
static void cobalt_pump(SGICobaltEngineState *s)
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

static void cobalt_bh(void *opaque)
{
    cobalt_pump(opaque);
}

/* Like a register write, a timed look may not reach the engine's own window. */
static void cobalt_poll_timer(void *opaque)
{
    SGICobaltEngineState *s = opaque;
    MemReentrancyGuard *guard = &DEVICE(s)->mem_reentrancy_guard;
    bool was_engaged = guard->engaged_in_io;

    guard->engaged_in_io = true;
    cobalt_pump(s);
    guard->engaged_in_io = was_engaged;
}

static void cobalt_notify(void *opaque)
{
    SGICobaltEngineState *s = opaque;

    qemu_bh_schedule(s->bh);
}

/* The engine's DMA reaches whatever the dma-memory link does, MMIO included. */
static int cobalt_bus_read(void *opaque, uint64_t addr, uint8_t *buf,
                           size_t len)
{
    SGICobaltEngineState *s = opaque;

    return address_space_read(&s->dma_as, addr, MEMTXATTRS_UNSPECIFIED, buf,
                              len) != MEMTX_OK;
}

static int cobalt_bus_write(void *opaque, uint64_t addr, const uint8_t *buf,
                            size_t len)
{
    SGICobaltEngineState *s = opaque;

    return address_space_write(&s->dma_as, addr, MEMTXATTRS_UNSPECIFIED, buf,
                               len) != MEMTX_OK;
}

static uint64_t cobalt_regs_read(void *opaque, hwaddr addr, unsigned size)
{
    SGICobaltEngineState *s = opaque;
    uint64_t val = 0;

    if (iris_engine_read(s->engine, addr, 32, &val) != IRIS_ENGINE_OK) {
        cobalt_check_fault(s);
        return UINT32_MAX;
    }
    if (s->gpu) {
        /* The read waited for the thread: take its interrupt and timer now. */
        cobalt_pump(s);
    }
    return val;
}

/*
 * Inline, a write's work is done, and its interrupt raised, before it
 * returns; the pump then arms the poll timer if the write left the engine
 * parked. With x-gpu the engine takes a write that starts a walk and returns;
 * the engine's notify brings the pump when the walk is done.
 */
static void cobalt_regs_write(void *opaque, hwaddr addr, uint64_t val,
                              unsigned size)
{
    SGICobaltEngineState *s = opaque;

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

/* The buffer with the window's descriptor id, as the CPU sees it. */
static uint64_t cobalt_window_read(void *opaque, hwaddr addr, unsigned size)
{
    SGICobaltAperture *w = opaque;
    uint8_t buf[8] = {};

    sgi_cobalt_aperture(w->owner->engine, w->id, addr, buf, size, 0);
    return ldn_le_p(buf, size);
}

static void cobalt_window_write(void *opaque, hwaddr addr, uint64_t val,
                                unsigned size)
{
    SGICobaltAperture *w = opaque;
    uint8_t buf[8];

    stn_le_p(buf, size, val);
    sgi_cobalt_aperture(w->owner->engine, w->id, addr, buf, size, 1);
}

static const MemoryRegionOps cobalt_window_ops = {
    .read = cobalt_window_read,
    .write = cobalt_window_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

static void cobalt_window_init(SGICobaltEngineState *s, MemoryRegion *mr,
                               unsigned slot, uint32_t id, const char *name)
{
    Object *obj = OBJECT(s);

    s->window[slot] = (SGICobaltAperture) { .owner = s, .id = id };
    memory_region_init_io(mr, obj, &cobalt_window_ops, &s->window[slot], name,
                          SGI_COBALT_ENGINE_APERTURE_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), mr);
}

/* For the qtest: what the engine's next look at the CPU store log reports. */
static char *cobalt_get_cpu_wrote(Object *obj, Error **errp)
{
    SGICobaltEngineState *s = SGI_COBALT_ENGINE(obj);
    GString *out = g_string_new("");
    IrisEngineRun runs[32];
    size_t n;

    if (s->cpu_log) {
        sgi_engine_cpu_log_collect(s->cpu_log);
    }
    do {
        n = s->cpu_log ? sgi_engine_cpu_log_take(s->cpu_log, runs,
                                                 ARRAY_SIZE(runs)) : 0;
        for (size_t i = 0; i < n; i++) {
            g_string_append_printf(out, "%s0x%" PRIx64 "+0x%" PRIx64,
                                   out->len ? "," : "", runs[i].offset,
                                   runs[i].len);
        }
    } while (n == ARRAY_SIZE(runs));
    return g_string_free(out, false);
}

static void cobalt_instance_init(Object *obj)
{
    SGICobaltEngineState *s = SGI_COBALT_ENGINE(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->regs, obj, &cobalt_regs_ops, s,
                          "sgi-cobalt-engine", SGI_COBALT_ENGINE_WINDOW_SIZE);
    sysbus_init_mmio(sbd, &s->regs);
    cobalt_window_init(s, &s->pool, 0, 0, "sgi-cobalt-engine.pool");
    cobalt_window_init(s, &s->front, 1, 2, "sgi-cobalt-engine.front");
    cobalt_window_init(s, &s->overlay, 2, 5, "sgi-cobalt-engine.overlay");
    cobalt_window_init(s, &s->overlay_back, 3, 6,
                       "sgi-cobalt-engine.overlay-back");
    cobalt_window_init(s, &s->pool_flush, 4, 0,
                       "sgi-cobalt-engine.pool-flush");
    sysbus_init_irq(sbd, &s->irq);
    object_property_add_str(obj, "x-cpu-wrote", cobalt_get_cpu_wrote, NULL);
}

static void cobalt_vm_state(void *opaque, bool running, RunState state)
{
    SGICobaltEngineState *s = opaque;
    Error *err = NULL;

    if (running) {
        iris_engine_resume(s->engine);
    } else if (!sgi_engine_quiesce(s->engine, COBALT_QUIESCE_NS, &err)) {
        error_report_err(err);
    }
    cobalt_pump(s);
}

static void cobalt_realize(DeviceState *dev, Error **errp)
{
    SGICobaltEngineState *s = SGI_COBALT_ENGINE(dev);
    IrisCobaltConfig cfg;
    IrisEngineHost host;

    if (!s->dma_mr) {
        error_setg(errp, "sgi-cobalt-engine: the dma-memory link is not set");
        return;
    }
    address_space_init(&s->dma_as, s->dma_mr, "sgi-cobalt-engine.dma");
    if (s->gpu) {
        s->cpu_log = sgi_engine_cpu_log_new(&s->dma_as, errp);
        if (!s->cpu_log) {
            address_space_destroy(&s->dma_as);
            return;
        }
    }
    sgi_engine_log_init();

    cfg = (IrisCobaltConfig) {
        .common = {
            .abi_version = IRIS_ENGINE_ABI_VERSION,
            .struct_size = sizeof(cfg),
            .mode = s->gpu ? 1 : 0,
            .gpu = IRIS_ENGINE_GPU_NONE,
        },
        .trace_path = s->trace_path,
        .aperture_values = s->aperture_values,
        .ram_map = sgi_engine_host_ram_map,
        .ram_dirty = sgi_engine_host_ram_dirty,
        .ram_unmap = sgi_engine_host_ram_unmap,
        .thread_enter = sgi_engine_host_thread_enter,
        .thread_leave = sgi_engine_host_thread_leave,
        .cpu_wrote = s->gpu ? sgi_engine_host_cpu_wrote : NULL,
        .cpu_sync = s->gpu ? sgi_engine_host_cpu_sync : NULL,
    };
    /* The thread has no BQL, so its DMA is the RAM-only path. */
    s->host = (SGIEngineHostCtx) {
        .as = &s->dma_as,
        .notify = cobalt_notify,
        .bus_read = s->gpu ? NULL : cobalt_bus_read,
        .bus_write = s->gpu ? NULL : cobalt_bus_write,
        .cpu_log = s->cpu_log,
        .opaque = s,
    };
    sgi_engine_host_init(&host, &s->host);
    s->bh = qemu_bh_new_guarded(cobalt_bh, s, &dev->mem_reentrancy_guard);
    s->poll_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, cobalt_poll_timer, s);
    s->engine = sgi_cobalt_new(&cfg, &host);
    if (!s->engine) {
        timer_free(s->poll_timer);
        s->poll_timer = NULL;
        qemu_bh_delete(s->bh);
        s->bh = NULL;
        sgi_engine_cpu_log_free(s->cpu_log);
        s->cpu_log = NULL;
        address_space_destroy(&s->dma_as);
        error_setg(errp, "sgi-cobalt-engine: the engine could not be built "
                   "(see the message above)");
        return;
    }
    s->engine_version = iris_engine_state_version(s->engine);
    s->vm_state = qemu_add_vm_change_state_handler(cobalt_vm_state, s);
}

static void cobalt_unrealize(DeviceState *dev)
{
    SGICobaltEngineState *s = SGI_COBALT_ENGINE(dev);

    qemu_del_vm_change_state_handler(s->vm_state);
    iris_engine_free(s->engine);
    s->engine = NULL;
    timer_free(s->poll_timer);
    qemu_bh_delete(s->bh);
    sgi_engine_cpu_log_free(s->cpu_log);
    s->cpu_log = NULL;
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
    if (s->cpu_log) {
        sgi_engine_cpu_log_reset(s->cpu_log);
    }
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

static const Property cobalt_properties[] = {
    DEFINE_PROP_LINK("dma-memory", SGICobaltEngineState, dma_mr,
                     TYPE_MEMORY_REGION, MemoryRegion *),
    /* How many writes of each CPU window run the trace shows the value of. */
    DEFINE_PROP_UINT32("trace-aperture-values", SGICobaltEngineState,
                       aperture_values, 0),
    /* A file of every guest write, node and stop, for the replay tool. */
    DEFINE_PROP_STRING("trace", SGICobaltEngineState, trace_path),
    /*
     * Run the engine on a thread of its own. The GPU back end builds on this,
     * and a node or buffer in MMIO or unmapped space is then a guest error.
     */
    DEFINE_PROP_BOOL("x-gpu", SGICobaltEngineState, gpu, false),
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
