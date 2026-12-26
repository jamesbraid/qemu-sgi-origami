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

/* The two machines differ in their enclosure only: see Altix4700Enclosure. */
#define TYPE_ALTIX4700_BASE_MACHINE MACHINE_TYPE_NAME("altix4700-base")
OBJECT_DECLARE_TYPE(Altix4700State, Altix4700Class, ALTIX4700_BASE_MACHINE)

#define ALTIX4700_MAX_ROUTERS 4
#define ALTIX4700_MAX_SLOTS 10
#define ALTIX4700_MAX_NODES 4
#define ALTIX4700_NODE_CPUS 2
#define ALTIX4700_NODE_RAM (2 * GiB)
/* The base I/O blade fills the first slot, compute blades the next ones. */
#define ALTIX4700_BASEIO_SLOT 0
#define ALTIX4700_COMPUTE_SLOT(node) ((node) + 1)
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
    MemoryRegion node_ram[ALTIX4700_MAX_NODES];
};

/*
 * An individual rack unit's backplane, from SGI's scan-test link lists: the
 * router and its port, 1 for connector A, that each slot's NI0 and NI1 reach.
 */
typedef struct Altix4700Enclosure {
    const char *topology;
    unsigned max_nodes;
    unsigned routers;
    /* Each side's routers come in a pair joined at connector A. */
    bool paired;
    struct {
        uint8_t router, port;
    } slot[ALTIX4700_MAX_SLOTS][2];
} Altix4700Enclosure;

struct Altix4700Class {
    MachineClass parent_class;
    const Altix4700Enclosure *enclosure;
};

/* Ten slots; the left side's two routers, then the right side's. */
enum { L_N0F0, L_E1F0, R_N0F0, R_E1F0 };
static const Altix4700Enclosure altix4700_iru = {
    .topology = "altix4700-iru",
    .max_nodes = 1,
    .routers = 4,
    .paired = true,
    .slot = {
        { { L_N0F0, 6 }, { R_E1F0, 2 } }, { { L_N0F0, 5 }, { R_E1F0, 3 } },
        { { L_N0F0, 4 }, { R_E1F0, 4 } }, { { L_N0F0, 3 }, { R_E1F0, 5 } },
        { { L_N0F0, 2 }, { R_E1F0, 6 } }, { { L_E1F0, 6 }, { R_N0F0, 2 } },
        { { L_E1F0, 5 }, { R_N0F0, 3 } }, { { L_E1F0, 4 }, { R_N0F0, 4 } },
        { { L_E1F0, 3 }, { R_N0F0, 5 } }, { { L_E1F0, 2 }, { R_N0F0, 6 } },
    },
};

/* Five slots; the left router, then the right one, which are not joined. */
static const Altix4700Enclosure altix450_iru = {
    .topology = "altix450-iru",
    .max_nodes = 4,
    .routers = 2,
    .slot = {
        { { 0, 6 }, { 1, 2 } }, { { 0, 5 }, { 1, 3 } }, { { 0, 4 }, { 1, 4 } },
        { { 0, 3 }, { 1, 5 } }, { { 0, 2 }, { 1, 6 } },
    },
};

static const Altix4700Enclosure *altix4700_enclosure(Altix4700State *s)
{
    return ALTIX4700_BASE_MACHINE_GET_CLASS(s)->enclosure;
}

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
    const Altix4700Enclosure *e = altix4700_enclosure(s);

    for (unsigned i = 0; i < 2; i++) {
        g_autofree char *name = g_strdup_printf("blade%u-ni%u", slot, i);
        g_autofree char *prop = g_strdup_printf(props, i);

        object_property_set_link(OBJECT(dev), prop,
            altix4700_add_cable(s, name, end, i,
                                router[e->slot[slot][i].router],
                                e->slot[slot][i].port), &error_abort);
    }
}

/*
 * The IRU's L1 as the chip in @slot sees it. Each has a device of its own; only
 * a compute blade's has processors and a console, @chr.
 */
static DeviceState *altix4700_add_l1(Altix4700State *s, const char *name,
                                     unsigned slot, unsigned board_type,
                                     unsigned cpus, Chardev *chr)
{
    DeviceState *l1 = qdev_new(TYPE_SGI_L1_SN2);

    object_property_add_child(OBJECT(s), name, OBJECT(l1));
    if (chr) {
        qdev_prop_set_chr(l1, "chardev", chr);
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
        error_setg(&error_fatal, "%s: -nic mac= conflicts with the "
                   "machine's address %s; set the machine's mac= instead",
                   MACHINE_GET_CLASS(s)->name, text);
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

/* What the machine cannot build; each call exits through error_fatal. */
static void altix4700_check(Altix4700State *s, const Altix4700Enclosure *e)
{
    MachineState *machine = MACHINE(s);
    const char *name = MACHINE_GET_CLASS(s)->name;

    if (!s->nodes || s->nodes > e->max_nodes) {
        error_setg(&error_fatal, "%s: nodes=%u is not supported; the "
                   "%s topology has %s%u node%s", name, s->nodes, e->topology,
                   e->max_nodes == 1 ? "" : "1 to ", e->max_nodes,
                   e->max_nodes == 1 ? "" : "s");
    }
    if (machine->smp.cpus != s->nodes * ALTIX4700_NODE_CPUS) {
        error_setg(&error_fatal, "%s: %u node%s take -smp %u, not %u", name,
                   s->nodes, s->nodes == 1 ? "" : "s",
                   s->nodes * ALTIX4700_NODE_CPUS, machine->smp.cpus);
    }
    if (machine->ram_size != s->nodes * ALTIX4700_NODE_RAM) {
        error_setg(&error_fatal, "%s: the machine requires exactly %" PRIu64
                   " GiB RAM", name, s->nodes * ALTIX4700_NODE_RAM / GiB);
    }
    if (machine->kernel_filename || machine->initrd_filename ||
        (machine->kernel_cmdline && machine->kernel_cmdline[0])) {
        error_setg(&error_fatal, "%s: direct kernel loading is not supported",
                   name);
    }
    /* There is no flash store to bind yet; only a qtest may run bare. */
    if (!machine->firmware && !qtest_enabled()) {
        error_setg(&error_fatal, "%s: no boot PROM: pass -bios", name);
    }
    if (!machine->cpu_type) {
        error_setg(&error_fatal, "%s: an Itanium 2 CPU model is required",
                   name);
    }
}

/* The -bios image, which every blade's flash holds; NULL without one. */
static char *altix4700_load_prom(MachineState *machine, gsize *len)
{
    const char *name = MACHINE_GET_CLASS(machine)->name;
    g_autofree char *filename = NULL;
    char *image = NULL;

    if (!machine->firmware) {
        return NULL;
    }
    filename = qemu_find_file(QEMU_FILE_TYPE_BIOS, machine->firmware);
    if (!filename) {
        error_setg(&error_fatal, "%s: cannot find -bios file '%s'", name,
                   machine->firmware);
    }
    if (!g_file_get_contents(filename, &image, len, NULL)) {
        error_setg(&error_fatal, "%s: failed to read the PROM image", name);
    }
    if (*len > ALTIX4700_PROM_SIZE) {
        error_setg(&error_fatal, "%s: -bios is at most a 12 MiB SHub 2 PROM "
                   "image", name);
    }
    return image;
}

/* The routers and the cables that join them, for the caller to realize. */
static void altix4700_add_routers(Altix4700State *s,
                                  const Altix4700Enclosure *e,
                                  DeviceState **router)
{
    for (unsigned r = 0; r < e->routers; r++) {
        g_autofree char *name = g_strdup_printf("router%u", r);
        g_autofree char *l1_name = g_strdup_printf("router%u-l1", r);

        router[r] = qdev_new(TYPE_SGI_NL4_ROUTER);
        qdev_prop_set_chr(router[r], "chardev", sgi_l1_sn2_link(SGI_L1_SN2(
            altix4700_add_l1(s, l1_name, r, 0, 0, NULL))));
        object_property_add_child(OBJECT(s), name, OBJECT(router[r]));
    }
    for (unsigned r = 0; e->paired && r < e->routers; r += 2) {
        object_property_set_link(OBJECT(router[r]), "port1-cable",
            altix4700_add_cable(s, r ? "router-link1" : "router-link0",
                                OBJECT(router[r]), 1, router[r + 1], 1),
            &error_abort);
    }
}

/* The base I/O blade: a TIO, its PCI-X bridges and what is on the first. */
static void altix4700_add_baseio(Altix4700State *s, DeviceState *tio)
{
    DeviceState *cp[2];

    qdev_prop_set_uint8(tio, "revision", ALTIX4700_TIO_REVISION);
    qdev_prop_set_bit(tio, "shub2", true);
    qdev_prop_set_uint64(tio, "scratch2-reset",
                         sgi_l1_sn2_identity_word_blade(ALTIX4700_RACK,
                             ALTIX4700_BAY, ALTIX4700_BASEIO_SLOT, 0,
                             ALTIX4700_PARTITION));
    qdev_prop_set_chr(tio, "chardev", sgi_l1_sn2_link(SGI_L1_SN2(
        altix4700_add_l1(s, "tio-l1", ALTIX4700_BASEIO_SLOT,
                         ALTIX4700_BASEIO_BOARD_TYPE, 0, NULL))));
    object_property_set_link(OBJECT(tio), "dma-memory",
                             OBJECT(get_system_memory()), &error_abort);
    altix4700_add_tiocp(s, tio, cp);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(tio), &error_fatal);
    altix4700_add_sas(cp[0]);
    altix4700_add_nic(s, cp[0]);
}

/* Compute blade @i's inputs; its cables are on. */
static void altix4700_setup_node(Altix4700State *s, unsigned i,
                                 DeviceState *node, DeviceState *l1)
{
    MachineState *machine = MACHINE(s);

    memory_region_init_alias(&s->node_ram[i], OBJECT(s), "altix4700.node.ram",
                             machine->ram, i * ALTIX4700_NODE_RAM,
                             ALTIX4700_NODE_RAM);
    qdev_prop_set_uint32(node, "nr-cpus", ALTIX4700_NODE_CPUS);
    qdev_prop_set_string(node, "cpu-type", machine->cpu_type);
    object_property_set_link(OBJECT(node), "ram", OBJECT(&s->node_ram[i]),
                             &error_abort);
    object_property_set_link(OBJECT(node), "fabric",
                             OBJECT(get_system_memory()), &error_abort);
    qdev_prop_set_uint32(node, "rack", ALTIX4700_RACK);
    qdev_prop_set_uint32(node, "bay", ALTIX4700_BAY);
    qdev_prop_set_uint32(node, "slot", ALTIX4700_COMPUTE_SLOT(i));
    qdev_prop_set_uint32(node, "partition", ALTIX4700_PARTITION);
    object_property_set_link(OBJECT(node), "l1", OBJECT(l1), &error_abort);
}

static void altix4700_init(MachineState *machine)
{
    Altix4700State *s = ALTIX4700_BASE_MACHINE(machine);
    const Altix4700Enclosure *e = altix4700_enclosure(s);
    g_autofree char *image = NULL;
    gsize image_len = 0;
    DeviceState *node[ALTIX4700_MAX_NODES], *l1[ALTIX4700_MAX_NODES], *tio;
    DeviceState *router[ALTIX4700_MAX_ROUTERS];
    SGISN2Fabric *fabric;

    altix4700_check(s, e);
    image = altix4700_load_prom(machine, &image_len);
    sgi_board_identity_resolve(&s->identity, SGI_BOARD_FAMILY_TEXT, s->mac,
                               &error_fatal);

    /* One node's L1 keeps the plain name; each takes the next -serial. */
    for (unsigned i = 0; i < s->nodes; i++) {
        g_autofree char *name = i ? g_strdup_printf("node%u-l1", i) :
                                    g_strdup("l1");

        l1[i] = altix4700_add_l1(s, name, ALTIX4700_COMPUTE_SLOT(i),
                                 ALTIX4700_BOARD_TYPE, ALTIX4700_NODE_CPUS,
                                 serial_hd(i));
    }
    /* The routers are realized once their cables are on. */
    altix4700_add_routers(s, e, router);
    for (unsigned i = 0; i < s->nodes; i++) {
        g_autofree char *name = g_strdup_printf("node%u", i);

        node[i] = qdev_new(TYPE_SGI_SN2_NODE);
        object_property_add_child(OBJECT(s), name, OBJECT(node[i]));
        qdev_prop_set_uint32(node[i], "index", i);
        qdev_prop_set_string(node[i], "shub-type", TYPE_SGI_SHUB2);
        altix4700_plug_blade(s, router, ALTIX4700_COMPUTE_SLOT(i), node[i],
                             sgi_sn2_node_net_port(SGI_SN2_NODE(node[i])),
                             "ni%u-cable");
    }
    tio = qdev_new(TYPE_SGI_TIO);
    object_property_add_child(OBJECT(s), "tio", OBJECT(tio));
    altix4700_plug_blade(s, router, ALTIX4700_BASEIO_SLOT, tio, OBJECT(tio),
                         "port%u-cable");
    for (unsigned r = 0; r < e->routers; r++) {
        sysbus_realize_and_unref(SYS_BUS_DEVICE(router[r]), &error_fatal);
    }
    altix4700_add_baseio(s, tio);
    fabric = sgi_sn2_fabric_new(get_system_memory());
    for (unsigned i = 0; i < s->nodes; i++) {
        altix4700_setup_node(s, i, node[i], l1[i]);
        if (image) {
            sgi_sn2_node_set_prom_image(SGI_SN2_NODE(node[i]), image,
                                        image_len);
        }
        qdev_realize_and_unref(node[i], NULL, &error_fatal);
        sgi_sn2_fabric_add_node(fabric, SGI_SN2_NODE(node[i]));
    }
}

static const char *const altix4700_valid_cpu_types[] = {
    "madison-1600-3m-ia64-cpu",
    NULL
};

static char *altix4700_get_topology(Object *obj, Error **errp)
{
    return g_strdup(altix4700_enclosure(ALTIX4700_BASE_MACHINE(obj))->topology);
}

static void altix4700_set_topology(Object *obj, const char *value,
                                   Error **errp)
{
    const char *only =
        altix4700_enclosure(ALTIX4700_BASE_MACHINE(obj))->topology;

    if (strcmp(value, only)) {
        error_setg(errp, "%s: topology '%s' is not supported; the only "
                   "topology is %s", MACHINE_GET_CLASS(obj)->name, value, only);
    }
}

/* init refuses a count the topology lacks. */
static void altix4700_visit_nodes(Object *obj, Visitor *v, const char *name,
                                  void *opaque, Error **errp)
{
    visit_type_uint32(v, name, &ALTIX4700_BASE_MACHINE(obj)->nodes, errp);
}

static void altix4700_instance_init(Object *obj)
{
    Altix4700State *s = ALTIX4700_BASE_MACHINE(obj);

    s->nodes = altix4700_enclosure(s)->max_nodes;
}

static void altix4700_base_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->init = altix4700_init;
    mc->default_cpu_type = "madison-1600-3m-ia64-cpu";
    mc->valid_cpu_types = altix4700_valid_cpu_types;
    mc->default_ram_id = "altix4700.ram";
    mc->no_floppy = true;
    mc->no_cdrom = true;
    mc->no_parallel = true;
    mc->no_serial = true;
    object_class_property_add_str(oc, "topology", altix4700_get_topology,
                                  altix4700_set_topology);
    object_class_property_set_description(oc, "topology",
        "Topology to build: altix4700-iru or altix450-iru, the machine's own");
    object_class_property_add(oc, "nodes", "uint32", NULL,
                              altix4700_visit_nodes, altix4700_visit_nodes,
                              NULL, NULL);
    object_class_property_set_description(oc, "nodes",
        "Compute blades, one SHub 2 node each: 1 on the Altix 4700, 1 to 4 on "
        "the Altix 450 (default 4)");
    sgi_board_mac_class_add_property(oc, offsetof(Altix4700State, mac),
        "The station address of the base I/O blade's first Ethernet port "
        "(default derived from emu-id)");
    sgi_board_identity_class_add_properties(oc,
        offsetof(Altix4700State, identity), NULL);
}

static void altix4700_set_enclosure(ObjectClass *oc,
                                    const Altix4700Enclosure *e)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    ALTIX4700_BASE_MACHINE_CLASS(oc)->enclosure = e;
    mc->min_cpus = ALTIX4700_NODE_CPUS;
    mc->max_cpus = e->max_nodes * ALTIX4700_NODE_CPUS;
    mc->default_cpus = mc->max_cpus;
    mc->default_ram_size = e->max_nodes * ALTIX4700_NODE_RAM;
}

static void altix4700_class_init(ObjectClass *oc, const void *data)
{
    MACHINE_CLASS(oc)->desc = "SGI Altix 4700";
    altix4700_set_enclosure(oc, &altix4700_iru);
}

static void altix450_class_init(ObjectClass *oc, const void *data)
{
    MACHINE_CLASS(oc)->desc = "SGI Altix 450";
    altix4700_set_enclosure(oc, &altix450_iru);
}

static const TypeInfo altix4700_types[] = {
    {
        .name = TYPE_ALTIX4700_BASE_MACHINE,
        .parent = TYPE_MACHINE,
        .abstract = true,
        .instance_size = sizeof(Altix4700State),
        .class_size = sizeof(Altix4700Class),
        .instance_init = altix4700_instance_init,
        .class_init = altix4700_base_class_init,
    },
    {
        .name = MACHINE_TYPE_NAME("altix4700"),
        .parent = TYPE_ALTIX4700_BASE_MACHINE,
        .class_init = altix4700_class_init,
    },
    {
        .name = MACHINE_TYPE_NAME("altix450"),
        .parent = TYPE_ALTIX4700_BASE_MACHINE,
        .class_init = altix450_class_init,
    },
};

DEFINE_TYPES(altix4700_types)
