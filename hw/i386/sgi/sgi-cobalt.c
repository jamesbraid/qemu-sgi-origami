/*
 * SPDX-License-Identifier: BSD-3-Clause
 * SGI Cobalt, the Visual Workstation system chip.
 *
 * Every register is rated in docs/system/i386/sgi/cobalt.rst.
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/log.h"
#include "qapi/error.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/resettable.h"
#include "hw/i386/apic-msidef.h"
#include "migration/vmstate.h"
#include "sgi-cobalt.h"

#define COBALT_APIC_BASE 0xfee00000
#define COBALT_BLOCK_SIZE 0x1000

/* Entry n is the words at 0x10 * n and 0x10 * n + 4. */
#define IC_ID 0xffc
#define IC_VECTOR 0xff
#define IC_MODE 0x700
#define IC_LOGICAL BIT(11)
#define IC_LEVEL BIT(15)
#define IC_MASK BIT(16)
#define IC_KEPT (IC_VECTOR | IC_MODE | IC_LOGICAL | IC_LEVEL | IC_MASK)
#define IC_DEST_SHIFT 24
#define ID_ENABLE BIT(8)
#define ID_FIELD 0x0f000000

struct SGICobaltState {
    SysBusDevice parent_obj;

    MemoryRegion ic_mr;
    MemoryRegion *apic_mr;
    AddressSpace apic_as;

    uint32_t lo[SGI_COBALT_LINES];
    uint32_t hi[SGI_COBALT_LINES];
    uint32_t id;
    uint32_t level;     /* the wires, by entry */
    uint32_t active;    /* entries already delivered while still on */
};

static void cobalt_unimp(const char *what, hwaddr addr, unsigned size,
                         bool write)
{
    qemu_log_mask(LOG_UNIMP, "sgi-cobalt: %s %s of %u bytes at 0x%"
                  HWADDR_PRIx " is not modelled\n", what,
                  write ? "write" : "read", size, addr);
}

static uint32_t cobalt_lines(SGICobaltState *s)
{
    return s->level;
}

/* One fixed, level-triggered message to the local APIC the entry names. */
static void cobalt_deliver(SGICobaltState *s, unsigned n)
{
    uint32_t dest = s->hi[n] >> IC_DEST_SHIFT;
    uint32_t lo = s->lo[n];
    /* Destination 0 is the boot processor whatever the mode bit says. */
    bool logical = dest && (lo & IC_LOGICAL);
    uint64_t addr = COBALT_APIC_BASE |
                    (uint64_t)dest << MSI_ADDR_DEST_ID_SHIFT |
                    (uint64_t)logical << MSI_ADDR_DEST_MODE_SHIFT;
    uint32_t data = (lo & IC_VECTOR) | BIT(MSI_DATA_TRIGGER_SHIFT);

    address_space_stl_le(&s->apic_as, addr, data, MEMTXATTRS_UNSPECIFIED,
                         NULL);
}

static bool cobalt_entry_on(SGICobaltState *s, unsigned n)
{
    return extract32(cobalt_lines(s), n, 1) && (s->id & ID_ENABLE) &&
           !(s->lo[n] & IC_MASK);
}

/* Delivery follows the line level and the mask: one message per rise. */
static void cobalt_ic_update(SGICobaltState *s)
{
    for (unsigned n = 0; n < SGI_COBALT_LINES; n++) {
        bool on = cobalt_entry_on(s, n);

        if (on == extract32(s->active, n, 1)) {
            continue;
        }
        if (on) {
            cobalt_deliver(s, n);
            on = cobalt_entry_on(s, n);
        }
        s->active = deposit32(s->active, n, 1, on);
    }
}

static void cobalt_set_line(void *opaque, int n, int level)
{
    SGICobaltState *s = opaque;

    s->level = deposit32(s->level, n, 1, level != 0);
    cobalt_ic_update(s);
}

static uint64_t cobalt_ic_read(void *opaque, hwaddr addr, unsigned size)
{
    SGICobaltState *s = opaque;
    unsigned n = addr >> 4;

    if (size == 4 && addr == IC_ID) {
        return s->id;
    }
    if (size == 4 && n < SGI_COBALT_LINES && !(addr & 0xb)) {
        return addr & 4 ? s->hi[n] : s->lo[n];
    }
    /* The firmware tests a byte of an entry's high word. */
    if (size == 1 && n < SGI_COBALT_LINES && (addr & 0xc) == 4) {
        return extract32(s->hi[n], (addr & 3) * 8, 8);
    }
    cobalt_unimp("interrupt controller", addr, size, false);
    return 0;
}

static void cobalt_ic_write(void *opaque, hwaddr addr, uint64_t val,
                            unsigned size)
{
    SGICobaltState *s = opaque;
    unsigned n = addr >> 4;

    if (size == 4 && addr == IC_ID) {
        s->id = val & (ID_ENABLE | ID_FIELD);
    } else if (size == 4 && n < SGI_COBALT_LINES && !(addr & 0xb)) {
        if (addr & 4) {
            s->hi[n] = val;
        } else {
            s->lo[n] = val & IC_KEPT;
        }
    } else {
        cobalt_unimp("interrupt controller", addr, size, true);
        return;
    }
    cobalt_ic_update(s);
}

static const MemoryRegionOps cobalt_ic_ops = {
    .read = cobalt_ic_read,
    .write = cobalt_ic_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

static void cobalt_reset_hold(Object *obj, ResetType type)
{
    SGICobaltState *s = SGI_COBALT(obj);

    for (unsigned n = 0; n < SGI_COBALT_LINES; n++) {
        s->lo[n] = IC_MASK;
        s->hi[n] = 0;
    }
    s->id = 0;
    s->active = 0;
}

static void cobalt_init(Object *obj)
{
    SGICobaltState *s = SGI_COBALT(obj);

    memory_region_init_io(&s->ic_mr, obj, &cobalt_ic_ops, s,
                          "sgi-cobalt.ic", COBALT_BLOCK_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->ic_mr);
    qdev_init_gpio_in(DEVICE(obj), cobalt_set_line, SGI_COBALT_LINES);
}

static void cobalt_realize(DeviceState *dev, Error **errp)
{
    SGICobaltState *s = SGI_COBALT(dev);

    if (!s->apic_mr) {
        error_setg(errp, "sgi-cobalt: the apic-memory link is not set");
        return;
    }
    address_space_init(&s->apic_as, s->apic_mr, "sgi-cobalt.apic");
}

static void cobalt_finalize(Object *obj)
{
    SGICobaltState *s = SGI_COBALT(obj);

    if (s->apic_as.root) {
        address_space_destroy(&s->apic_as);
    }
}

static const Property cobalt_properties[] = {
    DEFINE_PROP_LINK("apic-memory", SGICobaltState, apic_mr,
                     TYPE_MEMORY_REGION, MemoryRegion *),
};

static const VMStateDescription cobalt_vmstate = {
    .name = "sgi-cobalt",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(lo, SGICobaltState, SGI_COBALT_LINES),
        VMSTATE_UINT32_ARRAY(hi, SGICobaltState, SGI_COBALT_LINES),
        VMSTATE_UINT32(id, SGICobaltState),
        VMSTATE_UINT32(level, SGICobaltState),
        VMSTATE_UINT32(active, SGICobaltState),
        VMSTATE_END_OF_LIST()
    }
};

static void cobalt_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "SGI Cobalt system chip";
    dc->realize = cobalt_realize;
    dc->vmsd = &cobalt_vmstate;
    device_class_set_props(dc, cobalt_properties);
    rc->phases.hold = cobalt_reset_hold;
}

static const TypeInfo cobalt_type = {
    .name = TYPE_SGI_COBALT,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SGICobaltState),
    .instance_init = cobalt_init,
    .instance_finalize = cobalt_finalize,
    .class_init = cobalt_class_init,
};

static void cobalt_register_types(void)
{
    type_register_static(&cobalt_type);
}

type_init(cobalt_register_types)
