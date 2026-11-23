/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * A machine with one Cobalt and its processors' local APICs, for the
 * device's qtests. It is a test fixture, not the Visual Workstation.
 */

#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "hw/core/boards.h"
#include "hw/core/cpu.h"
#include "hw/core/registerfields.h"
#include "hw/core/qdev-properties.h"
#include "system/reset.h"
#include "system/address-spaces.h"
#include "cpu.h"
#include "sgi-cobalt.h"
#include "cobalt.h"

#define TYPE_COBALT_TEST_MACHINE MACHINE_TYPE_NAME("x-cobalt-test")

static void cobalt_test_init(MachineState *machine)
{
    MemoryRegion *memory = get_system_memory();
    DeviceState *dev = qdev_new(TYPE_SGI_COBALT);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    for (unsigned i = 0; i < machine->smp.cpus; i++) {
        Object *cpu = object_new(machine->cpu_type);

        object_property_set_uint(cpu, "apic-id", i, &error_fatal);
        qdev_realize_and_unref(DEVICE(cpu), NULL, &error_fatal);
    }
    memory_region_add_subregion(memory, 0, machine->ram);
    object_property_add_child(OBJECT(machine), "cobalt", OBJECT(dev));
    qdev_prop_set_uint64(dev, "ram-size", machine->ram_size);
    object_property_set_link(OBJECT(dev), "apic-memory", OBJECT(memory),
                             &error_abort);
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map(sbd, SGI_COBALT_MMIO_IC, COBALT_APIC_PHYS);
    sysbus_mmio_map(sbd, SGI_COBALT_MMIO_CPU, COBALT_CPU_PHYS);
    sysbus_mmio_map(sbd, SGI_COBALT_MMIO_MC, SGI_COBALT_MC_BASE);
}

static void cobalt_test_reset(MachineState *machine, ResetType type)
{
    CPUState *cs;

    qemu_devices_reset(type);
    /* The local APICs reset after the devices, as on the PC. */
    CPU_FOREACH(cs) {
        x86_cpu_after_reset(X86_CPU(cs));
    }
}

static void cobalt_test_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "SGI Cobalt test fixture";
    mc->init = cobalt_test_init;
    mc->reset = cobalt_test_reset;
    mc->default_cpu_type = X86_CPU_TYPE_NAME("pentium3");
    mc->default_cpus = 1;
    mc->min_cpus = 1;
    mc->max_cpus = 4;
    mc->default_ram_size = 128 * MiB;
    mc->default_ram_id = "x-cobalt-test.ram";
    mc->no_floppy = true;
    mc->no_cdrom = true;
    mc->no_parallel = true;
    mc->no_serial = true;
}

static const TypeInfo cobalt_test_type = {
    .name = TYPE_COBALT_TEST_MACHINE,
    .parent = TYPE_MACHINE,
    .class_init = cobalt_test_class_init,
};

static void cobalt_test_register_types(void)
{
    type_register_static(&cobalt_test_type);
}

type_init(cobalt_test_register_types)
