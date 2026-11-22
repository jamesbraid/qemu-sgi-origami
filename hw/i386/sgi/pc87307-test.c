/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * A machine with an ISA bus, its DMA controllers and one PC87307, for the
 * device's qtests. It is a test fixture, not the Visual Workstation.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "hw/core/boards.h"
#include "hw/dma/i8257.h"
#include "hw/isa/isa.h"
#include "system/address-spaces.h"
#include "pc87307.h"

#define TYPE_PC87307_TEST_MACHINE MACHINE_TYPE_NAME("x-pc87307-test")

static void pc87307_test_init(MachineState *machine)
{
    ISABus *bus = isa_bus_new(NULL, get_system_memory(), get_system_io(),
                              &error_abort);
    ISADevice *sio = isa_new(TYPE_PC87307);

    i8257_dma_init(OBJECT(machine), bus, false);
    object_property_add_child(OBJECT(machine), "sio", OBJECT(sio));
    isa_realize_and_unref(sio, bus, &error_fatal);
}

static void pc87307_test_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "PC87307 test fixture";
    mc->init = pc87307_test_init;
    mc->max_cpus = 1;
    mc->default_ram_size = 0;
    mc->default_ram_id = "x-pc87307-test.ram";
    mc->no_floppy = true;
    mc->no_cdrom = true;
    mc->no_parallel = true;
    mc->no_serial = true;
}

static const TypeInfo pc87307_test_type = {
    .name = TYPE_PC87307_TEST_MACHINE,
    .parent = TYPE_MACHINE,
    .class_init = pc87307_test_class_init,
};

static void pc87307_test_register_types(void)
{
    type_register_static(&pc87307_test_type);
}

type_init(pc87307_test_register_types)
