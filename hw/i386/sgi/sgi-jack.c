/*
 * SPDX-License-Identifier: BSD-3-Clause
 * SGI Visual Workstation analog video chips: the I2C master and the three
 * chips behind it. Rated in docs/system/i386/sgi/analog-video.rst; the state
 * is in rust/hw/i386/sgi-visws-io.
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "hw/core/resettable.h"
#include "migration/vmstate.h"
#include "system/memory.h"
#include "sgi-jack.h"

struct SGIJackState {
    SysBusDevice parent_obj;

    MemoryRegion regs_mr;
    SGIJackCore core;
    bool sd1100;
};

static uint64_t jack_read(void *opaque, hwaddr addr, unsigned size)
{
    SGIJackState *s = opaque;

    return extract32(sgi_jack_read(&s->core, addr & ~3), (addr & 3) * 8,
                     size * 8);
}

static void jack_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    SGIJackState *s = opaque;

    sgi_jack_write(&s->core, addr & ~3, (uint32_t)val << ((addr & 3) * 8),
                   ((1u << size) - 1) << (addr & 3));
}

static const MemoryRegionOps jack_ops = {
    .read = jack_read,
    .write = jack_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static void jack_reset_hold(Object *obj, ResetType type)
{
    SGIJackState *s = SGI_JACK(obj);

    sgi_jack_reset(&s->core);
    if (s->sd1100) {
        sgi_jack_fit_sd1100(&s->core);
    }
}

void sgi_jack_set_sd1100(SGIJackState *s, bool fitted)
{
    s->sd1100 = fitted;
}

static void jack_init(Object *obj)
{
    SGIJackState *s = SGI_JACK(obj);

    memory_region_init_io(&s->regs_mr, obj, &jack_ops, s, "sgi-jack.regs",
                          SGI_JACK_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->regs_mr);
}

static void jack_realize(DeviceState *dev, Error **errp)
{
    g_assert(sgi_jack_size() == sizeof(SGIJackCore));
}

static const VMStateDescription jack_vmstate = {
    .name = "sgi-jack",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(core.reg, SGIJackState, SGI_JACK_SIZE / 4),
        VMSTATE_UINT32(core.phase, SGIJackState),
        VMSTATE_UINT32(core.chip, SGIJackState),
        VMSTATE_UINT32(core.pointer, SGIJackState),
        VMSTATE_UINT8_ARRAY(core.decoder, SGIJackState, 0x20),
        VMSTATE_UINT8_ARRAY(core.encoder, SGIJackState, 0x80),
        VMSTATE_UINT32(core.expander, SGIJackState),
        VMSTATE_END_OF_LIST()
    }
};

static void jack_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "SGI Visual Workstation analog video chips";
    dc->realize = jack_realize;
    dc->vmsd = &jack_vmstate;
    rc->phases.hold = jack_reset_hold;
}

static const TypeInfo jack_type = {
    .name = TYPE_SGI_JACK,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SGIJackState),
    .instance_init = jack_init,
    .class_init = jack_class_init,
};

static void jack_register_types(void)
{
    type_register_static(&jack_type);
}

type_init(jack_register_types)
