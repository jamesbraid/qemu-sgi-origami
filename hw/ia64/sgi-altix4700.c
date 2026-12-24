/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * SGI Altix 4700: one IRU holding a base I/O blade (a TIO, its two TIOCP PCI-X
 * bridges, a SAS controller and an optional NIC) and a two-processor compute
 * blade on a SHub 2 node, cabled through the IRU's four NUMAlink 4 routers.
 */

#include "qemu/osdep.h"
#include "qemu/datadir.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "hw/core/boards.h"
#include "hw/core/qdev-properties.h"
#include "system/address-spaces.h"
#include "system/qtest.h"
#include "system/reset.h"
#include "system/system.h"
#include "hw/ia64/sgi-shub2.h"
#include "hw/ia64/sgi-sn2-fabric.h"
#include "hw/ia64/sgi-sn2-node.h"
#include "hw/misc/sgi-l1-sn2.h"
#include "hw/misc/sgi-nl4-router.h"
#include "hw/ia64/sgi-tio.h"
#include "hw/pci/pci_device.h"
#include "net/net.h"
#include "net/util.h"
#include "hw/pci-host/sgi-tiocp.h"
#include "hw/scsi/scsi.h"
#include "hw/mips/sgi/net-cable.h"
#include "hw/mips/sgi/sgi-board-mac.h"

#define TYPE_ALTIX4700_MACHINE MACHINE_TYPE_NAME("altix4700")
OBJECT_DECLARE_SIMPLE_TYPE(Altix4700State, ALTIX4700_MACHINE)

#define ALTIX4700_TOPOLOGY "altix4700-iru"
/* The left plane's two routers, then the right plane's. */
enum { L_N0F0, L_E1F0, R_N0F0, R_E1F0, ALTIX4700_ROUTERS };
/* The base I/O blade fills the first slot, the compute blade the second. */
#define ALTIX4700_BASEIO_SLOT 0
#define ALTIX4700_COMPUTE_SLOT 1
#define ALTIX4700_TIO_REVISION 2
#define ALTIX4700_PROM_SIZE (12 * MiB)
/* The IRU's L1 type letter is 'c'; its rack and slot numbers are a guess. */
#define ALTIX4700_BRICK_TYPE 'c'
/* SGI's L1 board code for the IP63 blade, one of four the PROM accepts. */
#define ALTIX4700_BOARD_TYPE 0x0200
/* What the PROM names IBblade. */
#define ALTIX4700_BASEIO_BOARD_TYPE 0x0300
#define ALTIX4700_RACK 1
#define ALTIX4700_BAY 1
#define ALTIX4700_PARTITION 0
/*
 * The base I/O blade's devices on the first PCI-X bus, by SGI's scan-test
 * interconnect lists and the lspci listing of a real machine.
 */
#define ALTIX4700_SAS_DEVICE 1
#define ALTIX4700_NIC_DEVICE 2

struct Altix4700State {
    MachineState parent_obj;
    uint32_t nodes;
    /* mac= and emu-id=: checked, then unused, as the machine has no NIC. */
    char *mac;
    SGIBoardIdentityInputs identity;
};

/*
 * The ten-slot backplane, from SGI's scan-test link lists: the router and its
 * port, 1 for connector A, that each slot's NI0 and NI1 reach.
 */
static const struct {
    uint8_t router, port;
} altix4700_slots[10][2] = {
    { { L_N0F0, 6 }, { R_E1F0, 2 } }, { { L_N0F0, 5 }, { R_E1F0, 3 } },
    { { L_N0F0, 4 }, { R_E1F0, 4 } }, { { L_N0F0, 3 }, { R_E1F0, 5 } },
    { { L_N0F0, 2 }, { R_E1F0, 6 } }, { { L_E1F0, 6 }, { R_N0F0, 2 } },
    { { L_E1F0, 5 }, { R_N0F0, 3 } }, { { L_E1F0, 4 }, { R_N0F0, 4 } },
    { { L_E1F0, 3 }, { R_N0F0, 5 } }, { { L_E1F0, 2 }, { R_N0F0, 6 } },
};

/* A cable from port @ai of @a to connector @port of @router, realized. */
static Object *altix4700_add_cable(Altix4700State *s, const char *name,
                                   Object *a, unsigned ai, DeviceState *router,
                                   unsigned port)
{
    DeviceState *cable = qdev_new(TYPE_SGI_NET_CABLE);
    g_autofree char *link = g_strdup_printf("port%u-cable", port);

    object_property_add_child(OBJECT(s), name, OBJECT(cable));
    sgi_net_cable_set_end(SGI_NET_CABLE(cable), 0, a, ai);
    sgi_net_cable_set_end(SGI_NET_CABLE(cable), 1, OBJECT(router), port);
    object_property_set_link(OBJECT(router), link, OBJECT(cable),
                             &error_abort);
    qdev_realize_and_unref(cable, NULL, &error_fatal);
    return OBJECT(cable);
}

/* Join the two network ports of the blade in @slot to the backplane. */
static void altix4700_plug_blade(Altix4700State *s, DeviceState **router,
                                 unsigned slot, DeviceState *dev, Object *end,
                                 const char *props)
{
    for (unsigned i = 0; i < 2; i++) {
        g_autofree char *name = g_strdup_printf("blade%u-ni%u", slot, i);
        g_autofree char *prop = g_strdup_printf(props, i);

        object_property_set_link(OBJECT(dev), prop,
            altix4700_add_cable(s, name, end, i,
                                router[altix4700_slots[slot][i].router],
                                altix4700_slots[slot][i].port), &error_abort);
    }
}

/*
 * The IRU's L1 as the chip in @slot sees it. Each has a device of its own; only
 * the compute blade's has processors and the console.
 */
static DeviceState *altix4700_add_l1(Altix4700State *s, const char *name,
                                     unsigned slot, unsigned board_type,
                                     unsigned cpus)
{
    DeviceState *l1 = qdev_new(TYPE_SGI_L1_SN2);

    object_property_add_child(OBJECT(s), name, OBJECT(l1));
    if (cpus && serial_hd(0)) {
        qdev_prop_set_chr(l1, "chardev", serial_hd(0));
    }
    qdev_prop_set_uint32(l1, "cpus", cpus);
    qdev_prop_set_bit(l1, "dimms", cpus);
    qdev_prop_set_uint32(l1, "slot", slot);
    qdev_prop_set_uint32(l1, "brick-type", ALTIX4700_BRICK_TYPE);
    qdev_prop_set_uint32(l1, "board-type", board_type);
    qdev_prop_set_uint32(l1, "rack", ALTIX4700_RACK);
    qdev_prop_set_uint32(l1, "bay", ALTIX4700_BAY);
    qdev_prop_set_uint32(l1, "partition", ALTIX4700_PARTITION);
    qdev_realize_and_unref(l1, NULL, &error_fatal);
    /* The L1 resets with the machine, as the sibling machines' L1s do. */
    qemu_register_resettable(OBJECT(l1));
    return l1;
}

/* The two PCI-X corelets of @tio, which goes in unrealized. */
static void altix4700_add_tiocp(Altix4700State *s, DeviceState *tio,
                                DeviceState *cp[2])
{
    Object *coretalk = object_resolve_path_component(OBJECT(tio),
                                                     "sgi-tio.coretalk[0]");

    for (unsigned n = 0; n < 2; n++) {
        g_autofree char *name = g_strdup_printf("tiocp%u", n);
        g_autofree char *link = g_strdup_printf("corelet-%u", n);

        cp[n] = qdev_new(TYPE_SGI_TIOCP);
        object_property_add_child(OBJECT(s), name, OBJECT(cp[n]));
        qdev_prop_set_uint32(cp[n], "corelet", n);
        object_property_set_link(OBJECT(cp[n]), "dma-memory", coretalk,
                                 &error_abort);
        sysbus_realize_and_unref(SYS_BUS_DEVICE(cp[n]), &error_fatal);
        object_property_set_link(OBJECT(tio), link, OBJECT(cp[n]),
                                 &error_abort);
    }
}

/* The base I/O blade's SAS controller, device 1 of bus 0. */
static void altix4700_add_sas(DeviceState *cp)
{
    PCIDevice *sas = pci_new(PCI_DEVFN(ALTIX4700_SAS_DEVICE, 0),
                             "sgi-mptsas1068");

    pci_realize_and_unref(sas, sgi_tiocp_pci_bus(SGI_TIOCP(cp)),
                          &error_fatal);
    /* The controller's SCSI bus is its only child bus. */
    scsi_bus_legacy_handle_cmdline(
        SCSI_BUS(QLIST_FIRST(&DEVICE(sas)->child_bus)));
}

/* The base I/O blade's dual-port NIC, fitted when a -nic names bcm570x. */
static void altix4700_add_nic(Altix4700State *s, DeviceState *cp)
{
    g_autofree char *text = NULL;
    PCIDevice *nic;
    NICInfo *nd;
    MACAddr address;

    nd = qemu_find_nic_info("bcm570x", false, NULL);
    if (!nd) {
        return;
    }
    text = sgi_board_mac(s->mac, &s->identity.id, 0, &error_fatal);
    net_parse_macaddr(address.a, text);
    if (!nd->mac_generated &&
        memcmp(nd->macaddr.a, address.a, sizeof(address.a))) {
        error_setg(&error_fatal, "altix4700: -nic mac= conflicts with the "
                   "machine's address %s; set the machine's mac= instead",
                   text);
    }
    nic = pci_new(PCI_DEVFN(ALTIX4700_NIC_DEVICE, 0), "bcm570x");
    qdev_prop_set_string(DEVICE(nic), "model", "bcm5704");
    /* "Dual Port Gigabit Ethernet (IA-blade)". */
    qdev_prop_set_uint16(DEVICE(nic), "subsystem-id", 0x801a);
    /* As on the Altix 350: what Linux's tg3 needs on a PCI-X bus. */
    qdev_prop_set_bit(DEVICE(nic), "pci-x", true);
    qdev_prop_set_bit(DEVICE(nic), "link-change-status", true);
    qdev_prop_set_bit(DEVICE(nic), "pm-cap", true);
    qemu_configure_nic_device(DEVICE(nic), true, NULL);
    qdev_prop_set_macaddr(DEVICE(nic), "mac", address.a);
    pci_realize_and_unref(nic, sgi_tiocp_pci_bus(SGI_TIOCP(cp)),
                          &error_fatal);
}

static void altix4700_init(MachineState *machine)
{
    Altix4700State *s = ALTIX4700_MACHINE(machine);
    MemoryRegion *memory = get_system_memory();
    g_autofree char *filename = NULL;
    g_autofree char *image = NULL;
    gsize image_len = 0;
    SGISN2NodeState *node;
    DeviceState *l1, *tio, *cp[2], *router[ALTIX4700_ROUTERS];

    if (s->nodes != 1) {
        error_setg(&error_fatal, "altix4700: nodes=%u is not supported; the "
                   "%s topology has one node", s->nodes, ALTIX4700_TOPOLOGY);
    }
    if (machine->ram_size != 2 * GiB) {
        error_setg(&error_fatal,
                   "altix4700: the machine requires exactly 2 GiB RAM");
    }
    if (machine->kernel_filename || machine->initrd_filename ||
        (machine->kernel_cmdline && machine->kernel_cmdline[0])) {
        error_setg(&error_fatal,
                   "altix4700: direct kernel loading is not supported");
    }
    /* There is no flash store to bind yet; only a qtest may run bare. */
    if (!machine->firmware && !qtest_enabled()) {
        error_setg(&error_fatal, "altix4700: no boot PROM: pass -bios");
    }
    if (machine->firmware) {
        filename = qemu_find_file(QEMU_FILE_TYPE_BIOS, machine->firmware);
        if (!filename) {
            error_setg(&error_fatal, "altix4700: cannot find -bios file '%s'",
                       machine->firmware);
        }
        if (!g_file_get_contents(filename, &image, &image_len, NULL)) {
            error_setg(&error_fatal,
                       "altix4700: failed to read the PROM image");
        }
        if (image_len > ALTIX4700_PROM_SIZE) {
            error_setg(&error_fatal, "altix4700: -bios is at most a 12 MiB "
                       "SHub 2 PROM image");
        }
    }
    if (!machine->cpu_type) {
        error_setg(&error_fatal,
                   "altix4700: an Itanium 2 CPU model is required");
    }

    l1 = altix4700_add_l1(s, "l1", ALTIX4700_COMPUTE_SLOT,
                          ALTIX4700_BOARD_TYPE, machine->smp.cpus);

    /* The IRU's routers, realized once their cables are on. */
    for (unsigned r = 0; r < ALTIX4700_ROUTERS; r++) {
        g_autofree char *name = g_strdup_printf("router%u", r);

        g_autofree char *l1_name = g_strdup_printf("router%u-l1", r);

        router[r] = qdev_new(TYPE_SGI_NL4_ROUTER);
        qdev_prop_set_chr(router[r], "chardev", sgi_l1_sn2_link(SGI_L1_SN2(
            altix4700_add_l1(s, l1_name, r, 0, 0))));
        object_property_add_child(OBJECT(machine), name, OBJECT(router[r]));
    }
    for (unsigned r = 0; r < ALTIX4700_ROUTERS; r += 2) {
        object_property_set_link(OBJECT(router[r]), "port1-cable",
            altix4700_add_cable(s, r ? "router-link1" : "router-link0",
                                OBJECT(router[r]), 1, router[r + 1], 1),
            &error_abort);
    }

    node = SGI_SN2_NODE(qdev_new(TYPE_SGI_SN2_NODE));
    object_property_add_child(OBJECT(machine), "node0", OBJECT(node));
    qdev_prop_set_uint32(DEVICE(node), "index", 0);
    qdev_prop_set_string(DEVICE(node), "shub-type", TYPE_SGI_SHUB2);
    altix4700_plug_blade(s, router, ALTIX4700_COMPUTE_SLOT, DEVICE(node),
                         sgi_sn2_node_net_port(node), "ni%u-cable");
    tio = qdev_new(TYPE_SGI_TIO);
    object_property_add_child(OBJECT(machine), "tio", OBJECT(tio));
    altix4700_plug_blade(s, router, ALTIX4700_BASEIO_SLOT, tio, OBJECT(tio),
                         "port%u-cable");
    for (unsigned r = 0; r < ALTIX4700_ROUTERS; r++) {
        sysbus_realize_and_unref(SYS_BUS_DEVICE(router[r]), &error_fatal);
    }
    qdev_prop_set_uint8(tio, "revision", ALTIX4700_TIO_REVISION);
    qdev_prop_set_bit(tio, "shub2", true);
    qdev_prop_set_uint64(tio, "scratch2-reset",
                         sgi_l1_sn2_identity_word_blade(ALTIX4700_RACK,
                             ALTIX4700_BAY, ALTIX4700_BASEIO_SLOT, 0,
                             ALTIX4700_PARTITION));
    qdev_prop_set_chr(tio, "chardev", sgi_l1_sn2_link(SGI_L1_SN2(
        altix4700_add_l1(s, "tio-l1", ALTIX4700_BASEIO_SLOT,
                         ALTIX4700_BASEIO_BOARD_TYPE, 0))));
    object_property_set_link(OBJECT(tio), "dma-memory", OBJECT(memory),
                             &error_abort);
    altix4700_add_tiocp(s, tio, cp);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(tio), &error_fatal);
    altix4700_add_sas(cp[0]);
    sgi_board_identity_resolve(&s->identity, SGI_BOARD_FAMILY_TEXT, s->mac,
                               &error_fatal);
    altix4700_add_nic(s, cp[0]);
    qdev_prop_set_uint32(DEVICE(node), "nr-cpus", machine->smp.cpus);
    qdev_prop_set_string(DEVICE(node), "cpu-type", machine->cpu_type);
    object_property_set_link(OBJECT(node), "ram", OBJECT(machine->ram),
                             &error_abort);
    object_property_set_link(OBJECT(node), "fabric", OBJECT(memory),
                             &error_abort);
    qdev_prop_set_uint32(DEVICE(node), "rack", ALTIX4700_RACK);
    qdev_prop_set_uint32(DEVICE(node), "bay", ALTIX4700_BAY);
    qdev_prop_set_uint32(DEVICE(node), "slot", ALTIX4700_COMPUTE_SLOT);
    qdev_prop_set_uint32(DEVICE(node), "partition", ALTIX4700_PARTITION);
    object_property_set_link(OBJECT(node), "l1", OBJECT(l1), &error_abort);
    if (image) {
        sgi_sn2_node_set_prom_image(node, image, image_len);
    }
    qdev_realize_and_unref(DEVICE(node), NULL, &error_fatal);
    sgi_sn2_fabric_add_node(sgi_sn2_fabric_new(memory), node);
}

static const char *const altix4700_valid_cpu_types[] = {
    "madison-1600-3m-ia64-cpu",
    NULL
};

static char *altix4700_get_topology(Object *obj, Error **errp)
{
    return g_strdup(ALTIX4700_TOPOLOGY);
}

static void altix4700_set_topology(Object *obj, const char *value,
                                   Error **errp)
{
    if (strcmp(value, ALTIX4700_TOPOLOGY)) {
        error_setg(errp, "altix4700: topology '%s' is not supported; the "
                   "only topology is %s", value, ALTIX4700_TOPOLOGY);
    }
}

/* init refuses a count the topology lacks. */
static void altix4700_visit_nodes(Object *obj, Visitor *v, const char *name,
                                  void *opaque, Error **errp)
{
    visit_type_uint32(v, name, &ALTIX4700_MACHINE(obj)->nodes, errp);
}

static void altix4700_instance_init(Object *obj)
{
    ALTIX4700_MACHINE(obj)->nodes = 1;
}

static void altix4700_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "SGI Altix 4700";
    mc->init = altix4700_init;
    mc->default_cpu_type = "madison-1600-3m-ia64-cpu";
    mc->valid_cpu_types = altix4700_valid_cpu_types;
    mc->default_cpus = 2;
    mc->min_cpus = 2;
    mc->max_cpus = 2;
    mc->default_ram_size = 2 * GiB;
    mc->default_ram_id = "altix4700.ram";
    mc->no_floppy = true;
    mc->no_cdrom = true;
    mc->no_parallel = true;
    mc->no_serial = true;
    object_class_property_add_str(oc, "topology", altix4700_get_topology,
                                  altix4700_set_topology);
    object_class_property_set_description(oc, "topology",
        "Catalogue topology to build: altix4700-iru, the only one");
    object_class_property_add(oc, "nodes", "uint32", NULL,
                              altix4700_visit_nodes, altix4700_visit_nodes,
                              NULL, NULL);
    object_class_property_set_description(oc, "nodes",
        "SHub 2 nodes to fit: 1, the only count");
    sgi_board_mac_class_add_property(oc, offsetof(Altix4700State, mac),
        "The station address of the base I/O blade's first Ethernet port "
        "(default derived from emu-id)");
    sgi_board_identity_class_add_properties(oc,
        offsetof(Altix4700State, identity), NULL);
}

static const TypeInfo altix4700_type = {
    .name = TYPE_ALTIX4700_MACHINE,
    .parent = TYPE_MACHINE,
    .instance_size = sizeof(Altix4700State),
    .instance_init = altix4700_instance_init,
    .class_init = altix4700_class_init,
};

static void altix4700_register_types(void)
{
    type_register_static(&altix4700_type);
}

type_init(altix4700_register_types)
