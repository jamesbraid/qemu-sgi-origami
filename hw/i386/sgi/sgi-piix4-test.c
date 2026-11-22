/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * A machine with a configuration mechanism 1 host bridge and one PIIX4 at
 * device 4, for the device's qtests. It is a test fixture, not the Visual
 * Workstation. The board's side of the PIIX4's output lines is a set of
 * read-only machine properties holding their levels.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "hw/core/boards.h"
#include "hw/core/irq.h"
#include "hw/pci/pci_bus.h"
#include "hw/pci/pci_device.h"
#include "hw/pci/pci_host.h"
#include "hw/core/sysbus.h"
#include "system/address-spaces.h"
#include "sgi-piix4.h"

#define TYPE_PIIX4_TEST_MACHINE MACHINE_TYPE_NAME("x-sgi-piix4-test")
#define TYPE_PIIX4_TEST_HOST "x-sgi-piix4-test-host"

static struct {
    uint32_t gpo;
    uint32_t bios;
    uint32_t intr;
} lines;

static void test_set_irq(void *opaque, int irq, int level)
{
}

static void test_host_realize(DeviceState *dev, Error **errp)
{
    PCIHostState *phb = PCI_HOST_BRIDGE(dev);

    phb->bus = pci_register_root_bus(dev, "pci", test_set_irq,
                                     pci_swizzle_map_irq_fn, NULL,
                                     get_system_memory(), get_system_io(), 0,
                                     4, TYPE_PCI_BUS);
    memory_region_init_io(&phb->conf_mem, OBJECT(dev), &pci_host_conf_le_ops,
                          phb, "pci-conf-idx", 4);
    memory_region_init_io(&phb->data_mem, OBJECT(dev), &pci_host_data_le_ops,
                          phb, "pci-conf-data", 4);
    memory_region_add_subregion(get_system_io(), 0xcf8, &phb->conf_mem);
    memory_region_add_subregion(get_system_io(), 0xcfc, &phb->data_mem);
}

static void test_host_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = test_host_realize;
}

static const TypeInfo test_host_info = {
    .name = TYPE_PIIX4_TEST_HOST,
    .parent = TYPE_PCI_HOST_BRIDGE,
    .class_init = test_host_class_init,
};

static void gpo_irq(void *opaque, int line, int level)
{
    lines.gpo = deposit32(lines.gpo, line, 1, level);
}

static void bios_irq(void *opaque, int line, int level)
{
    lines.bios = deposit32(lines.bios, line, 1, level);
}

static void intr_irq(void *opaque, int line, int level)
{
    lines.intr = level;
}

static void piix4_test_init(MachineState *machine)
{
    Object *obj = OBJECT(machine);
    DeviceState *host = qdev_new(TYPE_PIIX4_TEST_HOST);
    PCIDevice *piix;
    DeviceState *dev;

    sysbus_realize_and_unref(SYS_BUS_DEVICE(host), &error_fatal);
    piix = pci_new_multifunction(PCI_DEVFN(4, 0), TYPE_SGI_PIIX4);
    dev = DEVICE(piix);
    object_property_add_child(obj, "piix4", OBJECT(piix));
    pci_realize_and_unref(piix, PCI_HOST_BRIDGE(host)->bus, &error_fatal);

    for (int i = 0; i < SGI_PIIX4_GPO_LINES; i++) {
        qdev_connect_gpio_out_named(dev, "gpo", i,
                                    qemu_allocate_irq(gpo_irq, NULL, i));
    }
    for (int i = 0; i < SGI_PIIX4_BIOS_LINES; i++) {
        qdev_connect_gpio_out_named(dev, "bios-decode", i,
                                    qemu_allocate_irq(bios_irq, NULL, i));
    }
    qdev_connect_gpio_out_named(dev, "intr", 0,
                                qemu_allocate_irq(intr_irq, NULL, 0));
    object_property_add_uint32_ptr(obj, "x-gpo", &lines.gpo,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "x-bios-decode", &lines.bios,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "x-intr", &lines.intr,
                                   OBJ_PROP_FLAG_READ);
}

/* The power management function sizes its processor hot-plug block. */
static const CPUArchIdList *piix4_test_cpu_arch_ids(MachineState *ms)
{
    if (!ms->possible_cpus) {
        ms->possible_cpus = g_malloc0(sizeof(CPUArchIdList) +
                                      sizeof(CPUArchId));
        ms->possible_cpus->len = 1;
    }
    return ms->possible_cpus;
}

static void piix4_test_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "SGI PIIX4 test fixture";
    mc->init = piix4_test_init;
    mc->max_cpus = 1;
    mc->possible_cpu_arch_ids = piix4_test_cpu_arch_ids;
    mc->default_ram_size = 0;
    mc->default_ram_id = "x-sgi-piix4-test.ram";
    mc->no_floppy = true;
    mc->no_cdrom = true;
    mc->no_parallel = true;
    mc->no_serial = true;
}

static const TypeInfo piix4_test_type = {
    .name = TYPE_PIIX4_TEST_MACHINE,
    .parent = TYPE_MACHINE,
    .class_init = piix4_test_class_init,
};

static void piix4_test_register_types(void)
{
    type_register_static(&test_host_info);
    type_register_static(&piix4_test_type);
}

type_init(piix4_test_register_types)
