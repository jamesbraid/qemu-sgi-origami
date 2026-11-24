/*
 * SPDX-License-Identifier: BSD-3-Clause
 * SGI Visual Workstation IEEE 1394 link: a register window and a PHY control
 * word. Rated in docs/system/i386/sgi/ieee1394.rst; the state is in
 * rust/hw/i386/sgi-visws-io.
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "hw/core/irq.h"
#include "hw/core/resettable.h"
#include "migration/vmstate.h"
#include "system/memory.h"
#include "sgi-ieee1394.h"

struct SGIIEEE1394State {
    SysBusDevice parent_obj;

    MemoryRegion regs_mr;
    qemu_irq irq;
    SGIIEEE1394Core core;
};

static uint64_t link_read(void *opaque, hwaddr addr, unsigned size)
{
    SGIIEEE1394State *s = opaque;

    return extract32(sgi_ieee1394_read(&s->core, addr & ~3), (addr & 3) * 8,
                     size * 8);
}

static void link_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    SGIIEEE1394State *s = opaque;

    sgi_ieee1394_write(&s->core, addr & ~3, (uint32_t)val << ((addr & 3) * 8),
                       ((1u << size) - 1) << (addr & 3));
}

static const MemoryRegionOps link_ops = {
    .read = link_read,
    .write = link_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static void link_reset_hold(Object *obj, ResetType type)
{
    SGIIEEE1394State *s = SGI_IEEE1394(obj);

    sgi_ieee1394_reset(&s->core);
    qemu_set_irq(s->irq, 0);
}

static void link_init(Object *obj)
{
    SGIIEEE1394State *s = SGI_IEEE1394(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->regs_mr, obj, &link_ops, s, "sgi-ieee1394.regs",
                          SGI_IEEE1394_SIZE);
    sysbus_init_mmio(sbd, &s->regs_mr);
    sysbus_init_irq(sbd, &s->irq);
}

static void link_realize(DeviceState *dev, Error **errp)
{
    g_assert(sgi_ieee1394_size() == sizeof(SGIIEEE1394Core));
}

static const VMStateDescription link_vmstate = {
    .name = "sgi-ieee1394",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(core.reg, SGIIEEE1394State,
                             SGI_IEEE1394_SIZE / 4),
        VMSTATE_UINT8_ARRAY(core.phy, SGIIEEE1394State, 16),
        VMSTATE_END_OF_LIST()
    }
};

static void link_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "SGI Visual Workstation IEEE 1394 link";
    dc->realize = link_realize;
    dc->vmsd = &link_vmstate;
    rc->phases.hold = link_reset_hold;
}

static const TypeInfo link_type = {
    .name = TYPE_SGI_IEEE1394,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SGIIEEE1394State),
    .instance_init = link_init,
    .class_init = link_class_init,
};

static void link_register_types(void)
{
    type_register_static(&link_type);
}

type_init(link_register_types)
