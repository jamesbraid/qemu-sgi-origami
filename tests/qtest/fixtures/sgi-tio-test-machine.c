/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * One SHub 1 at NASID 0 on a cable to a TIO's port 0, and with "peer" a second
 * SHub on its port 1. With -smp 2 the second processor has id 0x100. Nodes 0
 * and 2 each have 1 MiB of memory, and the TIO's coretalk space is mapped at
 * CORETALK_BASE. "with-tioca" puts a TIOCA on corelet 2 that stores into the
 * coretalk space. "probe" ("r,ADDR,SIZE" or "w,ADDR,SIZE,VALUE") makes one
 * system-space access: see "probe-result". "try-realize" ("REVISION,LINK", "-"
 * for unset, "m" for the link set) realizes a spare TIO: "try-result".
 * "l1-chardev" names the -chardev the TIO's controller word link uses.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/cutils.h"
#include "hw/core/boards.h"
#include "hw/core/cpu.h"
#include "chardev/char.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/ia64/sapic.h"
#include "hw/ia64/sgi-shub.h"
#include "hw/ia64/sgi-shub-regs.h"
#include "hw/ia64/sgi-sn2-nasid-target.h"
#include "hw/ia64/sgi-tio.h"
#include "hw/mips/sgi/net-cable.h"
#include "hw/pci-host/sgi-tioca.h"
#include "migration/vmstate.h"
#include "qapi/qapi-builtin-type-infos.h"
#include "qapi/visitor.h"
#include "system/address-spaces.h"

#define TYPE_TIO_TEST_MACHINE MACHINE_TYPE_NAME("x-tio-test")

#define TEST_PEER_NASID 2
#define TEST_RAM_SIZE 0x100000
#define CORETALK_BASE (1ULL << 56)

typedef struct TioTestState {
    MachineState parent_obj;

    uint32_t revision;
    uint32_t peer;
    uint32_t tio_port;
    uint32_t tioca;
    uint32_t probe_result;
    uint64_t probe_data;
    uint32_t try_result;
    char *l1_chardev;
    MemoryRegion ram[2];
    MemoryRegion coretalk_alias;
} TioTestState;

OBJECT_DECLARE_SIMPLE_TYPE(TioTestState, TIO_TEST_MACHINE)

static void tio_test_probe(Object *obj, const char *value, Error **errp)
{
    TioTestState *st = TIO_TEST_MACHINE(obj);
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

static void tio_test_try_realize(Object *obj, const char *value, Error **errp)
{
    TioTestState *st = TIO_TEST_MACHINE(obj);
    g_auto(GStrv) f = g_strsplit(value, ",", 2);
    DeviceState *tio = qdev_new(TYPE_SGI_TIO);
    uint64_t revision;

    if (!f[0] || !f[1] || (strcmp(f[0], "-") &&
                           qemu_strtou64(f[0], NULL, 0, &revision))) {
        error_setg(errp, "expected REVISION,LINK");
        return;
    }
    if (strcmp(f[0], "-")) {
        qdev_prop_set_uint8(tio, "revision", revision);
    }
    if (!strcmp(f[1], "m")) {
        object_property_set_link(OBJECT(tio), "dma-memory",
                                 OBJECT(get_system_memory()), &error_abort);
    }
    st->try_result = sysbus_realize_and_unref(SYS_BUS_DEVICE(tio), NULL);
}

static void tio_test_set_l1_chardev(Object *obj, const char *value,
                                    Error **errp)
{
    TioTestState *st = TIO_TEST_MACHINE(obj);

    g_free(st->l1_chardev);
    st->l1_chardev = g_strdup(value);
}

/* How often the NASID map was told to rebuild; loads and resets add to it. */
static void tio_test_get_generation(Object *obj, Visitor *v, const char *name,
                                    void *opaque, Error **errp)
{
    uint64_t generation = sgi_sn2_nasid_generation();

    visit_type_uint64(v, name, &generation, errp);
}

static void tio_test_init(MachineState *machine)
{
    TioTestState *st = TIO_TEST_MACHINE(machine);
    MemoryRegion *memory = get_system_memory();
    DeviceState *shub = qdev_new(TYPE_SGI_SHUB);
    DeviceState *tio = qdev_new(TYPE_SGI_TIO);
    DeviceState *cable = qdev_new(TYPE_SGI_NET_CABLE);
    DeviceState *peer = st->peer ? qdev_new(TYPE_SGI_SHUB) : NULL;
    MemoryRegion *coretalk = MEMORY_REGION(object_resolve_path_component(
        OBJECT(tio), "sgi-tio.coretalk[0]"));

    for (unsigned i = 0; i < machine->smp.cpus; i++) {
        CPUState *cpu = cpu_create(machine->cpu_type);

        ia64_cpu_set_sapic_id(cpu, i << 8);
        /* Processors are qtest's way in: let the nodes migrate. */
        vmstate_unregister(VMSTATE_IF(cpu), qdev_get_vmsd(DEVICE(cpu)), cpu);
    }
    object_property_add_child(OBJECT(machine), "shub", OBJECT(shub));
    object_property_add_child(OBJECT(machine), "tio", OBJECT(tio));
    object_property_add_child(OBJECT(machine), "cable", OBJECT(cable));
    object_property_set_link(OBJECT(shub), "dma-memory", OBJECT(memory),
                             &error_abort);
    sgi_net_cable_set_end(SGI_NET_CABLE(cable), 0, OBJECT(shub), 1);
    sgi_net_cable_set_end(SGI_NET_CABLE(cable), 1, OBJECT(tio), !!st->tio_port);
    object_property_set_link(OBJECT(shub), "ni1-cable", OBJECT(cable),
                             &error_abort);
    object_property_set_link(OBJECT(tio), st->tio_port ? "port1-cable" :
                             "port0-cable", OBJECT(cable), &error_abort);
    qdev_realize_and_unref(cable, NULL, &error_fatal);
    qdev_prop_set_uint8(tio, "revision", st->revision);
    object_property_set_link(OBJECT(tio), "dma-memory", OBJECT(memory),
                             &error_abort);
    if (st->l1_chardev) {
        qdev_prop_set_chr(tio, "chardev", qemu_chr_find(st->l1_chardev));
    }
    if (st->tioca) {
        DeviceState *tioca = qdev_new(TYPE_SGI_TIOCA);

        object_property_add_child(OBJECT(machine), "tioca", OBJECT(tioca));
        object_property_set_link(OBJECT(tioca), "dma-memory",
                                 OBJECT(coretalk), &error_abort);
        sysbus_realize_and_unref(SYS_BUS_DEVICE(tioca), &error_fatal);
        object_property_set_link(OBJECT(tio), "corelet-2", OBJECT(tioca),
                                 &error_abort);
    }
    if (peer) {
        DeviceState *cable2 = qdev_new(TYPE_SGI_NET_CABLE);

        object_property_add_child(OBJECT(machine), "peer-shub", OBJECT(peer));
        object_property_add_child(OBJECT(machine), "cable2", OBJECT(cable2));
        qdev_prop_set_bit(peer, "no-cpus", true);
        qdev_prop_set_uint64(peer, "shub-id", SGI_SHUB_ID_DEFAULT |
                             (uint64_t)TEST_PEER_NASID <<
                             SHUB_SHUB_ID_NASID_SHIFT);
        object_property_set_link(OBJECT(peer), "dma-memory", OBJECT(memory),
                                 &error_abort);
        sgi_net_cable_set_end(SGI_NET_CABLE(cable2), 0, OBJECT(tio), 1);
        sgi_net_cable_set_end(SGI_NET_CABLE(cable2), 1, OBJECT(peer), 0);
        object_property_set_link(OBJECT(tio), "port1-cable", OBJECT(cable2),
                                 &error_abort);
        object_property_set_link(OBJECT(peer), "ni0-cable", OBJECT(cable2),
                                 &error_abort);
        qdev_realize_and_unref(cable2, NULL, &error_fatal);
        sysbus_realize_and_unref(SYS_BUS_DEVICE(peer), &error_fatal);
    }
    sysbus_realize_and_unref(SYS_BUS_DEVICE(tio), &error_fatal);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(shub), &error_fatal);
    for (unsigned n = 0; n < 2; n++) {
        g_autofree char *name = g_strdup_printf("tio-test.ram%u", n);

        memory_region_init_ram(&st->ram[n], NULL, name, TEST_RAM_SIZE,
                               &error_fatal);
        memory_region_add_subregion(memory, SGI_SHUB_CACHEABLE_BASE +
                                    ((uint64_t)n * TEST_PEER_NASID <<
                                     SGI_SHUB_NASID_SHIFT), &st->ram[n]);
    }
    memory_region_init_alias(&st->coretalk_alias, OBJECT(st), "coretalk-alias",
                             coretalk, 0, 1ULL << 54);
    memory_region_add_subregion(memory, CORETALK_BASE, &st->coretalk_alias);
    memory_region_add_subregion(memory, SGI_SHUB_LOCAL_MMR_BASE,
                                sysbus_mmio_get_region(SYS_BUS_DEVICE(shub),
                                                       0));
    memory_region_add_subregion(memory, SGI_SHUB_GLOBAL_MMR_BASE,
                                sysbus_mmio_get_region(SYS_BUS_DEVICE(shub),
                                                       1));
    memory_region_add_subregion_overlap(memory, 0,
                                        sysbus_mmio_get_region(
                                            SYS_BUS_DEVICE(shub), 2), -2);
}

static void tio_test_instance_init(Object *obj)
{
    TioTestState *st = TIO_TEST_MACHINE(obj);

    st->revision = 2;
    object_property_add_uint32_ptr(obj, "revision", &st->revision,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "peer", &st->peer,
                                   OBJ_PROP_FLAG_READWRITE);
    /* The TIO's port that joins the SHub: 1 leaves no room for a peer. */
    object_property_add_uint32_ptr(obj, "tio-port", &st->tio_port,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "with-tioca", &st->tioca,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_str(obj, "l1-chardev", NULL, tio_test_set_l1_chardev);
    object_property_add_str(obj, "probe", NULL, tio_test_probe);
    object_property_add_uint32_ptr(obj, "probe-result", &st->probe_result,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "probe-data", &st->probe_data,
                                   OBJ_PROP_FLAG_READ);
    object_property_add(obj, "nasid-generation", "uint64", &uint64_type_info,
                        tio_test_get_generation, NULL, NULL, NULL);
    object_property_add_str(obj, "try-realize", NULL, tio_test_try_realize);
    object_property_add_uint32_ptr(obj, "try-result", &st->try_result,
                                   OBJ_PROP_FLAG_READ);
}

static void tio_test_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "SGI TIO test fixture";
    mc->init = tio_test_init;
    mc->default_cpu_type = "madison-1600-3m-ia64-cpu";
    mc->default_cpus = 1;
    mc->min_cpus = 1;
    mc->max_cpus = 2;
    mc->default_ram_size = 0;
    mc->no_floppy = true;
    mc->no_cdrom = true;
    mc->no_parallel = true;
    mc->no_serial = true;
}

static const TypeInfo tio_test_type = {
    .name = TYPE_TIO_TEST_MACHINE,
    .parent = TYPE_MACHINE,
    .instance_size = sizeof(TioTestState),
    .instance_init = tio_test_instance_init,
    .class_init = tio_test_class_init,
};

static void tio_test_register_types(void)
{
    type_register_static(&tio_test_type);
}

type_init(tio_test_register_types)
