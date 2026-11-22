/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * A SHub cabled to an NL4 router, with an optional second SHub and an L1: a
 * qtest fixture, not an SGI machine.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "hw/core/boards.h"
#include "hw/core/cpu.h"
#include "hw/core/qdev-properties.h"
#include "system/address-spaces.h"
#include "hw/ia64/sapic.h"
#include "hw/ia64/sgi-shub.h"
#include "hw/ia64/sgi-shub-regs.h"
#include "hw/mips/sgi/net-cable.h"
#include "hw/misc/sgi-l1-sn2.h"
#include "hw/misc/sgi-nl4-router.h"

#define TYPE_NL4_TEST_MACHINE MACHINE_TYPE_NAME("x-nl4-router-test")

#define TEST_PEER_NASID 2

typedef struct Nl4TestState {
    MachineState parent_obj;

    /* The router port each SHub's NI0 cable lands on. */
    uint32_t router_port;
    uint32_t peer_router_port;
    bool peer;
    bool l1;
} Nl4TestState;

OBJECT_DECLARE_SIMPLE_TYPE(Nl4TestState, NL4_TEST_MACHINE)

static bool nl4_test_get_peer(Object *obj, Error **errp)
{
    return NL4_TEST_MACHINE(obj)->peer;
}

static void nl4_test_set_peer(Object *obj, bool value, Error **errp)
{
    NL4_TEST_MACHINE(obj)->peer = value;
}

static bool nl4_test_get_l1(Object *obj, Error **errp)
{
    return NL4_TEST_MACHINE(obj)->l1;
}

static void nl4_test_set_l1(Object *obj, bool value, Error **errp)
{
    NL4_TEST_MACHINE(obj)->l1 = value;
}

/* Join @shub's NI0 to @router's port @port. */
static void nl4_test_cable(Nl4TestState *st, const char *name,
                           DeviceState *shub, DeviceState *router,
                           unsigned port)
{
    DeviceState *cable = qdev_new(TYPE_SGI_NET_CABLE);
    g_autofree char *prop = g_strdup_printf("port%u-cable", port);

    /* A link is set by path, so the cable needs its place in the tree. */
    object_property_add_child(OBJECT(st), name, OBJECT(cable));
    sgi_net_cable_set_end(SGI_NET_CABLE(cable), 0, OBJECT(shub), 0);
    sgi_net_cable_set_end(SGI_NET_CABLE(cable), 1, OBJECT(router), port);
    object_property_set_link(OBJECT(shub), "ni0-cable", OBJECT(cable),
                             &error_abort);
    object_property_set_link(OBJECT(router), prop, OBJECT(cable),
                             &error_abort);
    qdev_realize_and_unref(cable, NULL, &error_fatal);
}

static void nl4_test_init(MachineState *machine)
{
    Nl4TestState *st = NL4_TEST_MACHINE(machine);
    MemoryRegion *memory = get_system_memory();
    DeviceState *shub = qdev_new(TYPE_SGI_SHUB);
    DeviceState *router = qdev_new(TYPE_SGI_NL4_ROUTER);
    DeviceState *peer = NULL;
    DeviceState *l1 = NULL;
    CPUState *cpu = cpu_create(machine->cpu_type);

    ia64_cpu_set_sapic_id(cpu, 0);
    object_property_add_child(OBJECT(st), "shub", OBJECT(shub));
    object_property_add_child(OBJECT(st), "router", OBJECT(router));
    object_property_set_link(OBJECT(shub), "dma-memory", OBJECT(memory),
                             &error_abort);
    if (st->peer) {
        peer = qdev_new(TYPE_SGI_SHUB);
        object_property_add_child(OBJECT(st), "peer-shub", OBJECT(peer));
        qdev_prop_set_bit(peer, "no-cpus", true);
        qdev_prop_set_uint64(peer, "shub-id", SGI_SHUB_ID_DEFAULT |
                             (uint64_t)TEST_PEER_NASID <<
                             SHUB_SHUB_ID_NASID_SHIFT);
        qdev_prop_set_uint64(peer, "scratch2-reset", 0x0411006c);
        object_property_set_link(OBJECT(peer), "dma-memory", OBJECT(memory),
                                 &error_abort);
    }
    if (st->l1) {
        l1 = qdev_new(TYPE_SGI_L1_SN2);
        object_property_add_child(OBJECT(st), "router-l1", OBJECT(l1));
        qdev_realize_and_unref(l1, NULL, &error_fatal);
        qdev_prop_set_chr(router, "chardev",
                          sgi_l1_sn2_link(SGI_L1_SN2(l1)));
    }
    nl4_test_cable(st, "cable", shub, router, st->router_port);
    if (peer) {
        nl4_test_cable(st, "peer-cable", peer, router, st->peer_router_port);
    }
    sysbus_realize_and_unref(SYS_BUS_DEVICE(router), &error_fatal);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(shub), &error_fatal);
    if (peer) {
        sysbus_realize_and_unref(SYS_BUS_DEVICE(peer), &error_fatal);
    }
    memory_region_add_subregion(memory, SGI_SHUB_LOCAL_MMR_BASE,
                                sysbus_mmio_get_region(SYS_BUS_DEVICE(shub),
                                                       0));
}

static void nl4_test_instance_init(Object *obj)
{
    Nl4TestState *st = NL4_TEST_MACHINE(obj);

    st->router_port = 1;
    st->peer_router_port = 2;
    object_property_add_uint32_ptr(obj, "router-port", &st->router_port,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "peer-router-port",
                                   &st->peer_router_port,
                                   OBJ_PROP_FLAG_READWRITE);
}

static void nl4_test_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "SGI NUMAlink 4 router test fixture";
    object_class_property_add_bool(oc, "peer", nl4_test_get_peer,
                                   nl4_test_set_peer);
    object_class_property_add_bool(oc, "l1", nl4_test_get_l1,
                                   nl4_test_set_l1);
    mc->init = nl4_test_init;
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

static const TypeInfo nl4_test_type = {
    .name = TYPE_NL4_TEST_MACHINE,
    .parent = TYPE_MACHINE,
    .instance_size = sizeof(Nl4TestState),
    .instance_init = nl4_test_instance_init,
    .class_init = nl4_test_class_init,
};

static void nl4_test_register_types(void)
{
    type_register_static(&nl4_test_type);
}

type_init(nl4_test_register_types)
