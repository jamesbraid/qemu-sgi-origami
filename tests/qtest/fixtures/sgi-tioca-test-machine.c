/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * One TIOCA, or on x-tiocp-test one TIOCP, RAM as dma-memory, no TIO. "probe"
 * ("r,ADDR,SIZE" or "w,ADDR,SIZE,VALUE") makes one system-space access: see
 * "probe-result".
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/cutils.h"
#include "hw/core/boards.h"
#include "hw/core/cpu.h"
#include "hw/ia64/sapic.h"
#include "hw/core/qdev-properties.h"
#include "hw/pci-host/sgi-tioca.h"
#include "hw/pci-host/sgi-tiocp.h"
#include "migration/vmstate.h"
#include "system/address-spaces.h"

#define TYPE_TIOCA_TEST_MACHINE MACHINE_TYPE_NAME("x-tioca-test")
#define TYPE_TIOCP_TEST_MACHINE MACHINE_TYPE_NAME("x-tiocp-test")

#define TEST_RAM_SIZE 0x1000000
#define TEST_TIOCA_BASE 0x100000000ULL

typedef struct TiocaTestState {
    MachineState parent_obj;

    MemoryRegion ram;
    uint32_t probe_result;
    uint64_t probe_data;
} TiocaTestState;

OBJECT_DECLARE_SIMPLE_TYPE(TiocaTestState, TIOCA_TEST_MACHINE)

static void tioca_test_probe(Object *obj, const char *value, Error **errp)
{
    TiocaTestState *st = TIOCA_TEST_MACHINE(obj);
    g_auto(GStrv) f = g_strsplit(value, ",", 4);
    uint64_t addr, size, data = 0;
    bool write = f[0] && f[0][0] == 'w';
    uint8_t bytes[8] = { };

    if (!f[0] || !f[1] || !f[2] || (write && !f[3]) ||
        qemu_strtou64(f[1], NULL, 0, &addr) ||
        qemu_strtou64(f[2], NULL, 0, &size) || size > 8 ||
        (write && qemu_strtou64(f[3], NULL, 0, &data))) {
        error_setg(errp, "expected r,ADDR,SIZE or w,ADDR,SIZE,VALUE");
        return;
    }
    stq_le_p(bytes, data);
    st->probe_result = address_space_rw(&address_space_memory, addr,
                                        MEMTXATTRS_UNSPECIFIED, bytes, size,
                                        write);
    st->probe_data = ldn_le_p(bytes, size);
}

static void tioca_test_init(MachineState *machine)
{
    TiocaTestState *st = TIOCA_TEST_MACHINE(machine);
    MemoryRegion *memory = get_system_memory();
    bool cp = object_dynamic_cast(OBJECT(machine), TYPE_TIOCP_TEST_MACHINE);
    DeviceState *dev = qdev_new(cp ? TYPE_SGI_TIOCP : TYPE_SGI_TIOCA);
    CPUState *cpu = cpu_create(machine->cpu_type);

    ia64_cpu_set_sapic_id(cpu, 0);
    /* The processor is only qtest's way into memory: let the bridge migrate. */
    vmstate_unregister(VMSTATE_IF(cpu), qdev_get_vmsd(DEVICE(cpu)), cpu);
    memory_region_init_ram(&st->ram, NULL, "tioca-test.ram", TEST_RAM_SIZE,
                           &error_fatal);
    memory_region_add_subregion(memory, 0, &st->ram);
    object_property_add_child(OBJECT(machine), cp ? "tiocp" : "tioca",
                              OBJECT(dev));
    object_property_set_link(OBJECT(dev), "dma-memory", OBJECT(&st->ram),
                             &error_abort);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    memory_region_add_subregion(memory, TEST_TIOCA_BASE,
                                sysbus_mmio_get_region(SYS_BUS_DEVICE(dev),
                                                       0));
}

static void tioca_test_instance_init(Object *obj)
{
    TiocaTestState *st = TIOCA_TEST_MACHINE(obj);

    object_property_add_str(obj, "probe", NULL, tioca_test_probe);
    object_property_add_uint32_ptr(obj, "probe-result", &st->probe_result,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "probe-data", &st->probe_data,
                                   OBJ_PROP_FLAG_READ);
}

static void tioca_test_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "SGI TIOCA test fixture";
    mc->init = tioca_test_init;
    mc->default_cpu_type = "madison-1600-3m-ia64-cpu";
    mc->default_cpus = 1;
    mc->min_cpus = 1;
    mc->max_cpus = 1;
    mc->default_ram_size = 0;
    mc->no_floppy = true;
    mc->no_cdrom = true;
    mc->no_parallel = true;
    mc->no_serial = true;
}

static const TypeInfo tioca_test_type = {
    .name = TYPE_TIOCA_TEST_MACHINE,
    .parent = TYPE_MACHINE,
    .instance_size = sizeof(TiocaTestState),
    .instance_init = tioca_test_instance_init,
    .class_init = tioca_test_class_init,
};

static void tiocp_test_class_init(ObjectClass *oc, const void *data)
{
    MACHINE_CLASS(oc)->desc = "SGI TIOCP test fixture";
}

static const TypeInfo tiocp_test_type = {
    .name = TYPE_TIOCP_TEST_MACHINE,
    .parent = TYPE_TIOCA_TEST_MACHINE,
    .class_init = tiocp_test_class_init,
};

static void tioca_test_register_types(void)
{
    type_register_static(&tioca_test_type);
    type_register_static(&tiocp_test_type);
}

type_init(tioca_test_register_types)
