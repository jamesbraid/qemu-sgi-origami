/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * A SHub cabled to an NL3 router, with an optional second SHub and an L1: a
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
#include "hw/misc/sgi-l1.h"
#include "hw/misc/sgi-sn1-router.h"
#include "migration/vmstate.h"

#define TYPE_NL3_TEST_MACHINE MACHINE_TYPE_NAME("x-nl3-router-test")

#define TEST_PEER_NASID 2

typedef struct Nl3TestState {
    MachineState parent_obj;

    uint32_t router_port;
    uint32_t peer_router_port;
    uint32_t peer;
    uint32_t l1;
    /* Off leaves the router as the Origin 3000 machines build it. */
    uint32_t sn2;
    /* Also gives the router an Origin 3000 UART window, which must fail. */
    uint32_t l1_uart;
    /* 1: synthetic diagnostics after the SN2 mode, 2: before it. Must fail. */
    uint32_t diag;
} Nl3TestState;

OBJECT_DECLARE_SIMPLE_TYPE(Nl3TestState, NL3_TEST_MACHINE)

static void nl3_test_cable(Nl3TestState *st, const char *name,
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

static void nl3_test_init(MachineState *machine)
{
    Nl3TestState *st = NL3_TEST_MACHINE(machine);
    MemoryRegion *memory = get_system_memory();
    DeviceState *shub = qdev_new(TYPE_SGI_SHUB);
    DeviceState *router = qdev_new(TYPE_SGI_SN1_ROUTER);
    DeviceState *peer = NULL;
    DeviceState *l1 = NULL;
    CPUState *cpu = cpu_create(machine->cpu_type);

    ia64_cpu_set_sapic_id(cpu, 0);
    /* The processor is only qtest's way into memory: let the router migrate. */
    vmstate_unregister(VMSTATE_IF(cpu), qdev_get_vmsd(DEVICE(cpu)), cpu);
    object_property_add_child(OBJECT(st), "shub", OBJECT(shub));
    object_property_add_child(OBJECT(st), "router", OBJECT(router));
    if (st->diag == 2) {
        sgi_sn1_router_enable_synthetic_diagnostics(SGI_SN1_ROUTER(router));
    }
    if (st->sn2) {
        sgi_sn1_router_enable_sn2_mode(SGI_SN1_ROUTER(router));
        sgi_sn1_router_enable_sn2_mode(SGI_SN1_ROUTER(router));
    }
    if (st->diag == 1) {
        sgi_sn1_router_enable_synthetic_diagnostics(SGI_SN1_ROUTER(router));
    }
    if (st->l1_uart) {
        DeviceState *ctl = qdev_new(TYPE_SGI_L1);
        DeviceState *uart = qdev_new(TYPE_SGI_L1_UART);

        object_property_add_child(OBJECT(st), "ctl", OBJECT(ctl));
        object_property_add_child(OBJECT(st), "uart", OBJECT(uart));
        qdev_realize(ctl, NULL, &error_fatal);
        object_property_set_link(OBJECT(uart), "controller", OBJECT(ctl),
                                 &error_abort);
        sysbus_realize(SYS_BUS_DEVICE(uart), &error_fatal);
        object_property_set_link(OBJECT(router), "l1-uart", OBJECT(uart),
                                 &error_abort);
    }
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
    if (st->l1 && st->sn2) {
        l1 = qdev_new(TYPE_SGI_L1_SN2);
        object_property_add_child(OBJECT(st), "router-l1", OBJECT(l1));
        qdev_realize_and_unref(l1, NULL, &error_fatal);
        qdev_prop_set_chr(router, "chardev",
                          sgi_l1_sn2_link(SGI_L1_SN2(l1)));
    }
    nl3_test_cable(st, "cable", shub, router, st->router_port);
    if (peer) {
        nl3_test_cable(st, "peer-cable", peer, router, st->peer_router_port);
    }
    sysbus_realize_and_unref(SYS_BUS_DEVICE(router), &error_fatal);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(shub), &error_fatal);
    if (peer) {
        sysbus_realize_and_unref(SYS_BUS_DEVICE(peer), &error_fatal);
    }
    memory_region_add_subregion(memory, SGI_SHUB_LOCAL_MMR_BASE,
                                sysbus_mmio_get_region(SYS_BUS_DEVICE(shub),
                                                       0));
    memory_region_add_subregion(memory, SGI_SHUB_GLOBAL_MMR_BASE,
                                sysbus_mmio_get_region(SYS_BUS_DEVICE(shub),
                                                       1));
    /* Every address no nearer region claims: another node's window. */
    memory_region_add_subregion_overlap(memory, 0,
        sysbus_mmio_get_region(SYS_BUS_DEVICE(shub), 2), -2);
}

static void nl3_test_instance_init(Object *obj)
{
    Nl3TestState *st = NL3_TEST_MACHINE(obj);

    st->sn2 = 1;
    st->router_port = 1;
    st->peer_router_port = 2;
    object_property_add_uint32_ptr(obj, "peer", &st->peer,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "l1", &st->l1,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "sn2", &st->sn2,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "l1-uart", &st->l1_uart,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "diag", &st->diag,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "router-port", &st->router_port,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "peer-router-port",
                                   &st->peer_router_port,
                                   OBJ_PROP_FLAG_READWRITE);
}

static void nl3_test_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "SGI NUMAlink 3 router test fixture";
    mc->init = nl3_test_init;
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

static const TypeInfo nl3_test_type = {
    .name = TYPE_NL3_TEST_MACHINE,
    .parent = TYPE_MACHINE,
    .instance_size = sizeof(Nl3TestState),
    .instance_init = nl3_test_instance_init,
    .class_init = nl3_test_class_init,
};

static void nl3_test_register_types(void)
{
    type_register_static(&nl3_test_type);
}

type_init(nl3_test_register_types)
