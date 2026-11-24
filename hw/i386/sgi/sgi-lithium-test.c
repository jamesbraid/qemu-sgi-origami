/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * A machine with one Lithium and RAM, for the device's qtests. It is a test
 * fixture, not the Visual Workstation.
 */

#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "hw/core/boards.h"
#include "system/address-spaces.h"
#include "target/i386/cpu-qom.h"
#include "hw/core/registerfields.h"
#include "sgi-lithium.h"
#include "lithium.h"

#define TYPE_LITHIUM_TEST_MACHINE MACHINE_TYPE_NAME("x-lithium-test")

static void lithium_test_init(MachineState *machine)
{
    MemoryRegion *memory = get_system_memory();
    MemoryRegion *io = get_system_io();
    DeviceState *dev = qdev_new(TYPE_SGI_LITHIUM);
    DeviceState *audio;
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);
    Object *cpu;

    /* qtest reads and writes memory through the first processor. */
    cpu = object_new(machine->cpu_type);
    object_property_set_uint(cpu, "apic-id", 0, &error_fatal);
    qdev_realize_and_unref(DEVICE(cpu), NULL, &error_fatal);
    memory_region_add_subregion(memory, 0, machine->ram);
    object_property_add_child(OBJECT(machine), "lithium", OBJECT(dev));
    object_property_set_link(OBJECT(dev), "dma-memory", OBJECT(memory),
                             &error_abort);
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map(sbd, SGI_LITHIUM_MMIO_WINDOW_A,
                    LITHIUM_PCI_A_PHYS);
    sysbus_mmio_map(sbd, SGI_LITHIUM_MMIO_WINDOW_B,
                    LITHIUM_PCI_B_PHYS);
    sysbus_mmio_map(sbd, SGI_LITHIUM_MMIO_PCI_MEM_A,
                    LITHIUM_BRIDGE_A_PCI_MEM_PHYS);
    sysbus_mmio_map(sbd, SGI_LITHIUM_MMIO_PCI_MEM_B,
                    LITHIUM_BRIDGE_B_PCI_MEM_PHYS);
    sysbus_mmio_map(sbd, SGI_LITHIUM_MMIO_GENERATION,
                    LITHIUM_STAMP_PHYS);
    audio = qdev_new(TYPE_SGI_LITHIUM_AUDIO);
    object_property_add_child(OBJECT(machine), "lithium-audio",
                              OBJECT(audio));
    object_property_set_link(OBJECT(audio), "dma-memory", OBJECT(memory),
                             &error_abort);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(audio), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(audio), SGI_LITHIUM_AUDIO_MMIO_REGS,
                    LITHIUM_AUDIO_PHYS);
    sysbus_mmio_map(SYS_BUS_DEVICE(audio), SGI_LITHIUM_AUDIO_MMIO_SILENCE,
                    LITHIUM_AUDIO_PAGE1);
    sysbus_mmio_map(SYS_BUS_DEVICE(audio), SGI_LITHIUM_AUDIO_MMIO_WORDS,
                    LITHIUM_AUDIO_PAGE2);
    sysbus_mmio_map(SYS_BUS_DEVICE(audio), SGI_LITHIUM_AUDIO_MMIO_WINDOW,
                    LITHIUM_TABLE_WINDOW_PHYS);
    memory_region_add_subregion(io, SGI_LITHIUM_PCI_IO_A_BASE,
        sysbus_mmio_get_region(sbd, SGI_LITHIUM_MMIO_PCI_IO_A));
    memory_region_add_subregion(io, SGI_LITHIUM_PCI_IO_B_BASE,
        sysbus_mmio_get_region(sbd, SGI_LITHIUM_MMIO_PCI_IO_B));
    memory_region_add_subregion(io, SGI_LITHIUM_CFG_ADDR_PORT,
        sysbus_mmio_get_region(sbd, SGI_LITHIUM_MMIO_CFG_ADDR));
    memory_region_add_subregion(io, SGI_LITHIUM_CFG_DATA_PORT,
        sysbus_mmio_get_region(sbd, SGI_LITHIUM_MMIO_CFG_DATA));
}

static void lithium_test_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "SGI Lithium test fixture";
    mc->init = lithium_test_init;
    mc->default_cpu_type = X86_CPU_TYPE_NAME("pentium3");
    mc->default_cpus = 1;
    mc->min_cpus = 1;
    mc->max_cpus = 1;
    mc->default_ram_size = 16 * MiB;
    mc->default_ram_id = "x-lithium-test.ram";
    mc->no_floppy = true;
    mc->no_cdrom = true;
    mc->no_parallel = true;
    mc->no_serial = true;
}

static const TypeInfo lithium_test_type = {
    .name = TYPE_LITHIUM_TEST_MACHINE,
    .parent = TYPE_MACHINE,
    .class_init = lithium_test_class_init,
};

static void lithium_test_register_types(void)
{
    type_register_static(&lithium_test_type);
}

type_init(lithium_test_register_types)
