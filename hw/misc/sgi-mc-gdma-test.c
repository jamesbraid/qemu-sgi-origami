/* SPDX-License-Identifier: BSD-3-Clause */
/* Test board for the MC's and PIC1's graphics DMA: RAM window and counters. */
#include "qemu/osdep.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/sysbus.h"
#include "hw/misc/sgi-mc.h"
#include "hw/misc/sgi-pic1.h"
#include "qapi/error.h"
#include "system/address-spaces.h"
#include "qom/object.h"

#define TYPE_SGI_MC_GDMA_TEST "sgi-mc-gdma-test"
OBJECT_DECLARE_SIMPLE_TYPE(SGIMCGdmaTest, SGI_MC_GDMA_TEST)

/* Registers, one word each: transactions, last address, last length, refuse. */
#define REG_COUNT   0x0
#define REG_ADDR    0x4
#define REG_LEN     0x8
#define REG_REFUSE  0xc

struct SGIMCGdmaTest {
    SysBusDevice parent_obj;
    MemoryRegion ram;
    MemoryRegion regs;
    uint32_t gio_base;
    uint32_t ram_size;
    uint32_t reg_base;
    uint32_t count;
    uint32_t last_addr;
    uint32_t last_len;
    uint32_t refuse;
};

static bool gdma_test_access(SGIMCGdmaTest *s, uint32_t addr, uint32_t len,
                             uint8_t **at)
{
    uint32_t off = addr - s->gio_base;

    s->count++;
    s->last_addr = addr;
    s->last_len = len;
    if (s->refuse || off > s->ram_size || len > s->ram_size - off) {
        return false;
    }
    *at = memory_region_get_ram_ptr(&s->ram) + off;
    return true;
}

static bool gdma_test_write(void *opaque, uint32_t addr, const uint8_t *data,
                            uint32_t len)
{
    uint8_t *at;

    if (!gdma_test_access(opaque, addr, len, &at)) {
        return false;
    }
    memcpy(at, data, len);
    return true;
}

static bool gdma_test_read(void *opaque, uint32_t addr, uint8_t *data,
                           uint32_t len)
{
    uint8_t *at;

    if (!gdma_test_access(opaque, addr, len, &at)) {
        return false;
    }
    memcpy(data, at, len);
    return true;
}

static const SGIMCGdmaOps gdma_test_ops = {
    .write = gdma_test_write,
    .read = gdma_test_read,
};

static uint64_t gdma_test_reg_read(void *opaque, hwaddr addr, unsigned size)
{
    SGIMCGdmaTest *s = opaque;

    switch (addr) {
    case REG_COUNT:
        return s->count;
    case REG_ADDR:
        return s->last_addr;
    case REG_LEN:
        return s->last_len;
    case REG_REFUSE:
        return s->refuse;
    }
    return 0;
}

static void gdma_test_reg_write(void *opaque, hwaddr addr, uint64_t data,
                                unsigned size)
{
    SGIMCGdmaTest *s = opaque;

    if (addr == REG_REFUSE) {
        s->refuse = data;
    }
}

static const MemoryRegionOps gdma_test_reg_ops = {
    .read = gdma_test_reg_read,
    .write = gdma_test_reg_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static void gdma_test_realize(DeviceState *dev, Error **errp)
{
    SGIMCGdmaTest *s = SGI_MC_GDMA_TEST(dev);
    Object *mc = object_resolve_path_type("", TYPE_SGI_MC, NULL);
    Object *pic1 = object_resolve_path_type("", TYPE_SGI_PIC1, NULL);
    MemoryRegion *system = get_system_memory();
    g_autofree char *ram_name = NULL;

    if (!mc && !pic1) {
        error_setg(errp, "sgi-mc-gdma-test needs a machine with an sgi-mc "
                   "or an sgi-pic1");
        return;
    }
    if (!s->ram_size || (s->ram_size & 3) ||
        (mc ? !sgi_mc_gdma_register_target(SGI_MC(mc), s->gio_base,
                                           s->ram_size, &gdma_test_ops, s)
            : !sgi_pic1_gdma_register_target(SGI_PIC1(pic1), s->gio_base,
                                             s->ram_size, &gdma_test_ops, s))) {
        error_setg(errp, "sgi-mc-gdma-test: bad or overlapping window");
        return;
    }
    /* Named by window, so that several boards can stand side by side. */
    ram_name = g_strdup_printf("sgi-mc-gdma-test.ram.%x", s->gio_base);
    memory_region_init_ram(&s->ram, OBJECT(s), ram_name, s->ram_size,
                           &error_abort);
    memory_region_add_subregion(system, s->gio_base, &s->ram);
    memory_region_init_io(&s->regs, OBJECT(s), &gdma_test_reg_ops, s,
                          "sgi-mc-gdma-test.regs", 0x10);
    memory_region_add_subregion(system, s->reg_base, &s->regs);
}

static const Property gdma_test_props[] = {
    DEFINE_PROP_UINT32("gio-base", SGIMCGdmaTest, gio_base, 0x1f06a000),
    DEFINE_PROP_UINT32("ram-size", SGIMCGdmaTest, ram_size, 0x10000),
    DEFINE_PROP_UINT32("reg-base", SGIMCGdmaTest, reg_base, 0x1f800000),
};

static void gdma_test_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = gdma_test_realize;
    dc->user_creatable = true;
    dc->desc = "Test board for the SGI MC and PIC1 graphics DMA";
    device_class_set_props(dc, gdma_test_props);
}

static const TypeInfo gdma_test_info = {
    .name = TYPE_SGI_MC_GDMA_TEST,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SGIMCGdmaTest),
    .class_init = gdma_test_class_init,
};

static void gdma_test_register_types(void)
{
    type_register_static(&gdma_test_info);
}

type_init(gdma_test_register_types)
