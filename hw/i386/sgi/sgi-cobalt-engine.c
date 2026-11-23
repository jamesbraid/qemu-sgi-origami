/*
 * SPDX-License-Identifier: BSD-3-Clause
 * SGI Cobalt rendering engine, the Visual Workstation's 2D and 3D engine.
 *
 * A shell round the Rust engine in rust/hw/i386/sgi: it decodes the window,
 * lends the engine guest memory and carries the interrupt line. Rated in
 * docs/system/i386/sgi/rendering-engine.rst.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/resettable.h"
#include "migration/vmstate.h"
#include "system/memory.h"
#include "sgi-cobalt-engine.h"

#define REGS_SIZE 0x19000
#define CPU_WINDOW_SIZE (16 * MiB)

struct SGICobaltEngineState {
    SysBusDevice parent_obj;

    MemoryRegion regs_mr;
    MemoryRegion cpu_window_mr;
    MemoryRegion *dma_mr;
    AddressSpace dma_as;
    qemu_irq irq;
    void *engine;
    SGICobaltEngineMemory memory;
    char *trace_path;
    FILE *trace_fp;
    uint32_t state[SGI_COBALT_ENGINE_STATE_WORDS];
};

static bool engine_mem_read(void *opaque, uint64_t addr, uint8_t *buf,
                            size_t len)
{
    SGICobaltEngineState *s = opaque;

    return address_space_read(&s->dma_as, addr, MEMTXATTRS_UNSPECIFIED, buf,
                              len) == MEMTX_OK;
}

static bool engine_mem_write(void *opaque, uint64_t addr, const uint8_t *buf,
                             size_t len)
{
    SGICobaltEngineState *s = opaque;

    return address_space_write(&s->dma_as, addr, MEMTXATTRS_UNSPECIFIED, buf,
                               len) == MEMTX_OK;
}

static void engine_mem_log(void *opaque, int kind, const char *msg)
{
    qemu_log_mask(kind ? LOG_GUEST_ERROR : LOG_UNIMP, "%s\n", msg);
}

static void engine_mem_trace(void *opaque, const char *line)
{
    SGICobaltEngineState *s = opaque;

    fprintf(s->trace_fp, "%s\n", line);
    fflush(s->trace_fp);
}

static void engine_update_irq(SGICobaltEngineState *s)
{
    qemu_set_irq(s->irq, sgi_cobalt_engine_irq(s->engine));
}

static uint64_t engine_read(void *opaque, hwaddr addr, unsigned size)
{
    SGICobaltEngineState *s = opaque;

    return sgi_cobalt_engine_read(s->engine, addr);
}

/* Any work the write starts is done, and its interrupt raised, before it
 * returns. */
static void engine_write(void *opaque, hwaddr addr, uint64_t val,
                         unsigned size)
{
    SGICobaltEngineState *s = opaque;

    sgi_cobalt_engine_write(s->engine, &s->memory, addr, val);
    engine_update_irq(s);
}

static const MemoryRegionOps engine_ops = {
    .read = engine_read,
    .write = engine_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 8 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static uint64_t cpu_window_read(void *opaque, hwaddr addr, unsigned size)
{
    SGICobaltEngineState *s = opaque;
    uint8_t buf[8] = {};

    if (!sgi_cobalt_engine_cpu_window(s->engine, &s->memory, addr, buf, size,
                                      false)) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-cobalt-engine: read of the CPU window at 0x%"
                      HWADDR_PRIx " is not backed by a buffer\n", addr);
        return 0;
    }
    return ldq_le_p(buf);
}

static void cpu_window_write(void *opaque, hwaddr addr, uint64_t val,
                             unsigned size)
{
    SGICobaltEngineState *s = opaque;
    uint8_t buf[8];

    stq_le_p(buf, val);
    if (!sgi_cobalt_engine_cpu_window(s->engine, &s->memory, addr, buf, size,
                                      true)) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-cobalt-engine: write of the CPU window at 0x%"
                      HWADDR_PRIx " is not backed by a buffer\n", addr);
    }
}

static const MemoryRegionOps cpu_window_ops = {
    .read = cpu_window_read,
    .write = cpu_window_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

static void engine_reset_hold(Object *obj, ResetType type)
{
    SGICobaltEngineState *s = SGI_COBALT_ENGINE(obj);

    sgi_cobalt_engine_reset(s->engine);
    engine_update_irq(s);
}

static void engine_init(Object *obj)
{
    SGICobaltEngineState *s = SGI_COBALT_ENGINE(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->regs_mr, obj, &engine_ops, s,
                          "sgi-cobalt-engine", REGS_SIZE);
    memory_region_init_io(&s->cpu_window_mr, obj, &cpu_window_ops, s,
                          "sgi-cobalt-engine.cpu-window", CPU_WINDOW_SIZE);
    sysbus_init_mmio(sbd, &s->regs_mr);
    sysbus_init_mmio(sbd, &s->cpu_window_mr);
    sysbus_init_irq(sbd, &s->irq);
}

static void engine_realize(DeviceState *dev, Error **errp)
{
    SGICobaltEngineState *s = SGI_COBALT_ENGINE(dev);

    if (!s->dma_mr) {
        error_setg(errp, "sgi-cobalt-engine: the dma-memory link is not set");
        return;
    }
    g_assert(sgi_cobalt_engine_state_words() == SGI_COBALT_ENGINE_STATE_WORDS);
    address_space_init(&s->dma_as, s->dma_mr, "sgi-cobalt-engine.dma");
    s->memory = (SGICobaltEngineMemory) {
        .opaque = s,
        .read = engine_mem_read,
        .write = engine_mem_write,
        .log = engine_mem_log,
    };
    if (s->trace_path) {
        s->trace_fp = fopen(s->trace_path, "w");
        if (!s->trace_fp) {
            error_setg_errno(errp, errno, "sgi-cobalt-engine: cannot open %s",
                             s->trace_path);
            address_space_destroy(&s->dma_as);
            return;
        }
        fprintf(s->trace_fp, "# sgi-cobalt-engine trace 1\n");
        s->memory.trace = engine_mem_trace;
    }
    s->engine = sgi_cobalt_engine_new();
}

static void engine_unrealize(DeviceState *dev)
{
    SGICobaltEngineState *s = SGI_COBALT_ENGINE(dev);

    sgi_cobalt_engine_free(s->engine);
    s->engine = NULL;
    if (s->trace_fp) {
        fclose(s->trace_fp);
        s->trace_fp = NULL;
    }
    address_space_destroy(&s->dma_as);
}

static int engine_pre_save(void *opaque)
{
    SGICobaltEngineState *s = opaque;

    sgi_cobalt_engine_export(s->engine, s->state);
    return 0;
}

static int engine_post_load(void *opaque, int version_id)
{
    SGICobaltEngineState *s = opaque;

    sgi_cobalt_engine_import(s->engine, s->state);
    engine_update_irq(s);
    return 0;
}

static const VMStateDescription engine_vmstate = {
    .name = TYPE_SGI_COBALT_ENGINE,
    .version_id = 1,
    .minimum_version_id = 1,
    .pre_save = engine_pre_save,
    .post_load = engine_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(state, SGICobaltEngineState,
                             SGI_COBALT_ENGINE_STATE_WORDS),
        VMSTATE_END_OF_LIST()
    }
};

static const Property engine_properties[] = {
    /* A file that gets every guest write, node and stop, for the replay tool. */
    DEFINE_PROP_STRING("trace", SGICobaltEngineState, trace_path),
    DEFINE_PROP_LINK("dma-memory", SGICobaltEngineState, dma_mr,
                     TYPE_MEMORY_REGION, MemoryRegion *),
};

static void engine_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "SGI Cobalt rendering engine";
    dc->realize = engine_realize;
    dc->unrealize = engine_unrealize;
    dc->vmsd = &engine_vmstate;
    device_class_set_props(dc, engine_properties);
    rc->phases.hold = engine_reset_hold;
}

static const TypeInfo engine_type = {
    .name = TYPE_SGI_COBALT_ENGINE,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SGICobaltEngineState),
    .instance_init = engine_init,
    .class_init = engine_class_init,
};

static void engine_register_types(void)
{
    type_register_static(&engine_type);
}

type_init(engine_register_types)
