/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * An IX-brick under two SHubs (NASID 0 and 2), one processor each, for
 * sgi-pic-test. A test fixture, not an SGI machine.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "hw/core/boards.h"
#include "hw/core/cpu.h"
#include "hw/core/qdev-properties.h"
#include "system/address-spaces.h"
#include "hw/ia64/sapic.h"
#include "hw/ia64/sgi-shub.h"
#include "hw/ia64/sgi-shub-regs.h"
#include "hw/misc/sgi-xio-link.h"
#include "hw/pci-host/sgi-pic.h"

#define TYPE_IX_BRICK_TEST_MACHINE MACHINE_TYPE_NAME("x-ix-brick-test")

#define TEST_RAM_SIZE 0x100000
#define TEST_NASID(node) ((node) * 2)

typedef struct IXBrickTestState {
    MachineState parent_obj;

    bool io9_ethernet_first;
    /* What to get wrong, for the refusals: see ix_test_init(). */
    uint32_t fault;
    DeviceState *shub[2];
    DeviceState *pic[3];
    SGIXioLink host_link[2];
    SGIXioLink outer_link[2];
    MemoryRegion ram[2];
} IXBrickTestState;

OBJECT_DECLARE_SIMPLE_TYPE(IXBrickTestState, IX_BRICK_TEST_MACHINE)

enum { PIC_MIDDLE, PIC_BOTTOM, PIC_TOP };

static const char *const pic_names[] = {
    "pic-middle", "pic-bottom", "pic-top",
};
static const uint8_t io9_mac[6] = { 0x08, 0x00, 0x69, 0xe1, 0x00, 0x00 };

/* A fault the fixture builds in, to see the PIC refuse it. */
enum {
    FAULT_NONE,
    FAULT_NO_ENCLOSURE,     /* the SHub profile with no enclosure=on */
    FAULT_BEDROCK_ENCLOSURE, /* enclosure=on with a Bedrock profile */
};

static DeviceState *ix_test_new_pic(IXBrickTestState *st, unsigned which)
{
    DeviceState *pic = qdev_new(TYPE_SGI_PIC);

    object_property_add_child(OBJECT(st), pic_names[which], OBJECT(pic));
    object_unref(OBJECT(pic));
    object_property_set_str(OBJECT(pic), "compatibility-profile",
                            st->fault == FAULT_BEDROCK_ENCLOSURE ?
                            "pic-rev3-bedrock-compat" :
                            "pic-rev3-shub-compat", &error_abort);
    qdev_prop_set_bit(pic, "enclosure", st->fault != FAULT_NO_ENCLOSURE);
    return pic;
}

static void ix_test_add_shub(IXBrickTestState *st, MachineState *machine,
                             unsigned node)
{
    MemoryRegion *memory = get_system_memory();
    DeviceState *dev = qdev_new(TYPE_SGI_SHUB);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);
    CPUState *cpu = cpu_create(machine->cpu_type);
    g_autofree char *name = g_strdup_printf("shub%u", node);
    hwaddr nasid_base = (hwaddr)TEST_NASID(node) << SGI_SHUB_NASID_SHIFT;

    ia64_cpu_set_sapic_id(cpu, node ? 0x200 : 0);
    object_property_add_child(OBJECT(st), name, OBJECT(dev));
    object_property_set_link(OBJECT(dev), "slice0-cpu", OBJECT(cpu),
                             &error_abort);
    qdev_prop_set_uint64(dev, "shub-id", SGI_SHUB_ID_DEFAULT |
                         (uint64_t)TEST_NASID(node) <<
                         SHUB_SHUB_ID_NASID_SHIFT);
    object_property_set_link(OBJECT(dev), "dma-memory", OBJECT(memory),
                             &error_abort);
    sysbus_realize_and_unref(sbd, &error_fatal);
    st->shub[node] = dev;
    /* Node memory, where a PIC's DMA lands. */
    memory_region_init_ram(&st->ram[node], NULL, node ? "ix-test.ram1" :
                           "ix-test.ram0", TEST_RAM_SIZE, &error_fatal);
    memory_region_add_subregion(memory, nasid_base | SGI_SHUB_CACHEABLE_BASE,
                                &st->ram[node]);
    /* Node 0 has the local window; both have the global one at its NASID. */
    if (!node) {
        memory_region_add_subregion(memory, SGI_SHUB_LOCAL_MMR_BASE,
                                    sysbus_mmio_get_region(sbd, 0));
    }
    memory_region_add_subregion(memory, SGI_SHUB_GLOBAL_MMR_BASE + nasid_base,
                                sysbus_mmio_get_region(sbd, 1));
}

/* Each SHub's widget @widget window shows what its own host port reaches. */
static void ix_test_map_widgets(IXBrickTestState *st)
{
    static const unsigned widgets[] = { 0, 12, 13, 15 };

    for (unsigned node = 0; node < 2; node++) {
        for (unsigned i = 0; i < ARRAY_SIZE(widgets); i++) {
            memory_region_add_subregion(
                sgi_shub_widget_window(SGI_SHUB(st->shub[node]), widgets[i]),
                0, sgi_pic_enclosure_host_view(SGI_PIC(st->pic[PIC_MIDDLE]),
                                               10 + node, widgets[i],
                                               &error_fatal));
        }
    }
}

static void ix_test_add_outer(IXBrickTestState *st, unsigned which,
                              unsigned port, unsigned interrupt_widget)
{
    DeviceState *pic = ix_test_new_pic(st, which);
    SGIXioLink *link = &st->outer_link[which - PIC_BOTTOM];
    g_autofree char *name = g_strdup_printf("%s-link", pic_names[which]);

    qdev_prop_set_uint8(pic, "enclosure-interrupt-widget", interrupt_widget);
    qdev_prop_set_bit(pic, "io9-ethernet-first", st->io9_ethernet_first);
    sgi_xio_link_init(link, OBJECT(st), name, OBJECT(st->pic[PIC_MIDDLE]),
                      port, OBJECT(pic), 0);
    /* The two connects close the link around the realize, as a board does. */
    sgi_xio_link_connect(link, &error_fatal);
    sysbus_realize(SYS_BUS_DEVICE(pic), &error_fatal);
    sgi_xio_link_connect(link, &error_fatal);
    st->pic[which] = pic;
}

static void ix_test_init(MachineState *machine)
{
    IXBrickTestState *st = IX_BRICK_TEST_MACHINE(machine);
    DeviceState *middle;
    Error *err = NULL;

    ix_test_add_shub(st, machine, 0);
    ix_test_add_shub(st, machine, 1);
    middle = ix_test_new_pic(st, PIC_MIDDLE);
    st->pic[PIC_MIDDLE] = middle;
    if (!sgi_pic_enable_enclosure_crossbar(SGI_PIC(middle), 1ULL << 32,
                                           &err) ||
        !sgi_pic_enclosure_add_host_b(SGI_PIC(middle), &err)) {
        error_report_err(err);
        exit(1);
    }
    for (unsigned node = 0; node < 2; node++) {
        g_autofree char *name = g_strdup_printf("host-link%u", node);

        sgi_xio_link_init(&st->host_link[node], OBJECT(st), name,
                          OBJECT(st->shub[node]), 0, OBJECT(middle),
                          10 + node);
        sgi_xio_link_connect(&st->host_link[node], &error_fatal);
    }
    if (!sysbus_realize(SYS_BUS_DEVICE(middle), &err)) {
        error_report_err(err);
        exit(1);
    }
    for (unsigned node = 0; node < 2; node++) {
        sgi_xio_link_connect(&st->host_link[node], &error_fatal);
    }
    /* The bottom PIC's interrupts leave by port A, the top PIC's by B. */
    ix_test_add_outer(st, PIC_BOTTOM, 12, 10);
    ix_test_add_outer(st, PIC_TOP, 13, 11);
    ix_test_map_widgets(st);
    sgi_pic_add_io9(SGI_PIC(st->pic[PIC_BOTTOM]), NULL, io9_mac,
                    &error_fatal);
}

static bool ix_test_get_io9_ethernet_first(Object *obj, Error **errp)
{
    return IX_BRICK_TEST_MACHINE(obj)->io9_ethernet_first;
}

static void ix_test_set_io9_ethernet_first(Object *obj, bool value,
                                           Error **errp)
{
    IX_BRICK_TEST_MACHINE(obj)->io9_ethernet_first = value;
}

static void ix_test_instance_init(Object *obj)
{
    object_property_add_uint32_ptr(obj, "fault",
                                   &IX_BRICK_TEST_MACHINE(obj)->fault,
                                   OBJ_PROP_FLAG_READWRITE);
}

static void ix_test_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "SGI IX-brick under two SHubs test fixture";
    object_class_property_add_bool(oc, "io9-ethernet-first",
                                   ix_test_get_io9_ethernet_first,
                                   ix_test_set_io9_ethernet_first);
    mc->init = ix_test_init;
    mc->default_cpu_type = "madison-1600-3m-ia64-cpu";
    mc->default_cpus = 2;
    mc->min_cpus = 2;
    mc->max_cpus = 2;
    mc->default_ram_size = 0;
    mc->no_floppy = true;
    mc->no_cdrom = true;
    mc->no_parallel = true;
    mc->no_serial = true;
}

static const TypeInfo ix_test_type = {
    .name = TYPE_IX_BRICK_TEST_MACHINE,
    .parent = TYPE_MACHINE,
    .instance_size = sizeof(IXBrickTestState),
    .instance_init = ix_test_instance_init,
    .class_init = ix_test_class_init,
};

static void ix_test_register_types(void)
{
    type_register_static(&ix_test_type);
}

type_init(ix_test_register_types)
