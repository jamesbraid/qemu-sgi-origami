/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * SGI Altix 3000: a C-brick of two SHub 1 nodes (3300) or a CR-brick of four
 * and two NL4 routers (3700 Bx2), sharing one L1, and one IX-brick on two of
 * the nodes' XIO links, carrying the IO9.
 */

#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "hw/core/boards.h"
#include "hw/core/qdev-properties.h"
#include "net/net.h"
#include "net/util.h"
#include "system/address-spaces.h"
#include "system/blockdev.h"
#include "system/qtest.h"
#include "system/reset.h"
#include "system/system.h"
#include "hw/ia64/sgi-sn2-fabric.h"
#include "hw/ia64/sgi-sn2-node.h"
#include "hw/misc/sgi-ioc4.h"
#include "hw/misc/sgi-l1-sn2.h"
#include "hw/misc/sgi-nl4-router.h"
#include "hw/misc/sgi-xio-link.h"
#include "hw/mips/sgi/net-cable.h"
#include "hw/mips/sgi/sgi-board-mac.h"
#include "hw/mips/sgi/sgi-selection.h"
#include "hw/mips/sgi/sgi-storage.h"
#include "hw/mips/sgi/sgi-board-tod.h"
#include "hw/pci-host/sgi-pic.h"

#define TYPE_ALTIX3000_MACHINE MACHINE_TYPE_NAME("altix3000")
OBJECT_DECLARE_SIMPLE_TYPE(Altix3000State, ALTIX3000_MACHINE)

#define ALTIX3000_MAX_NODES 4
#define ALTIX3000_MAX_ROUTERS 2
#define ALTIX3000_NODE_RAM (2 * GiB)
/* What the L1 answers for the attached IX-brick: '=' (controller type 4). */
#define ALTIX3000_IO_BRICK_TYPE 0x3d
/* The node's place in the rack: the L1 reports it and SH_SCRATCH2 holds it. */
#define ALTIX3000_RACK 1
#define ALTIX3000_BAY 1
#define ALTIX3000_PARTITION 0
/* XIO 10 and 11 reach the crossbar's host ports A and B (links 10 and 11). */
#define ALTIX3000_HOST_PORT 10
/* The two outer PICs hang off crossbar ports 12 and 13. */
#define ALTIX3000_BOTTOM_PORT 12
#define ALTIX3000_TOP_PORT 13

enum { PIC_MIDDLE, PIC_BOTTOM, PIC_TOP, PIC_COUNT };

typedef struct Altix3000Topology {
    const char *name;
    unsigned nodes;
    unsigned routers;
    /* The L1's type character: '5' for a C-brick, '@' for a CR-brick. */
    uint32_t brick_type;
    /* The nodes on XIO 10 and XIO 11. */
    unsigned host[2];
} Altix3000Topology;

static const Altix3000Topology altix3000_topologies[] = {
    { "altix3300", 2, 0, 0x35, { 0, 1 } },
    { "altix3700bx2", 4, 2, 0x40, { 1, 3 } },
};

/*
 * CR-brick NI cables: node, NI, router (0 is A), router port (1 is A). The NI
 * of nodes 2 and 3 is a guess.
 */
static const struct {
    uint8_t node, ni, router, port;
} altix3700bx2_cables[] = {
    { 0, 0, 0, 4 }, { 1, 0, 0, 3 }, { 2, 1, 0, 2 }, { 3, 1, 0, 5 },
    { 2, 0, 1, 4 }, { 3, 0, 1, 3 }, { 0, 1, 1, 2 }, { 1, 1, 1, 5 },
};

static const char *const altix3000_pic_names[PIC_COUNT] = {
    "pic-middle", "pic-bottom", "pic-top",
};

struct Altix3000State {
    MachineState parent_obj;
    const Altix3000Topology *topology;
    /* nodes= as given; init refuses a count the topology lacks. */
    uint32_t nodes;
    bool nodes_given;
    bool io9_ethernet_first;
    MemoryRegion node_ram[ALTIX3000_MAX_NODES];
    DeviceState *l1;
    SGIXioLink host_link[2];
    SGIXioLink outer_link[2];
    /* mac= and emu-id=: the NIC's station address when -nic gives none. */
    char *mac;
    SGIBoardIdentityInputs identity;
    /* Catalogue storage item name -> the block node it binds (node0-flash). */
    GHashTable *storage;
    /* population= and processor=. */
    SGISelection selection;
};

static DeviceState *altix3000_new_pic(Altix3000State *s, unsigned which)
{
    DeviceState *pic = qdev_new(TYPE_SGI_PIC);

    object_property_add_child(OBJECT(s), altix3000_pic_names[which],
                              OBJECT(pic));
    object_unref(OBJECT(pic));
    object_property_set_str(OBJECT(pic), "compatibility-profile",
                            "pic-rev3-shub-compat", &error_abort);
    qdev_prop_set_bit(pic, "enclosure", true);
    return pic;
}

static DeviceState *altix3000_add_outer_pic(Altix3000State *s,
                                            DeviceState *middle,
                                            unsigned which, unsigned port)
{
    DeviceState *pic = altix3000_new_pic(s, which);
    SGIXioLink *link = &s->outer_link[which - PIC_BOTTOM];
    g_autofree char *name =
        g_strdup_printf("%s-link", altix3000_pic_names[which]);

    qdev_prop_set_bit(pic, "io9-ethernet-first", s->io9_ethernet_first);
    sgi_xio_link_init(link, OBJECT(s), name, OBJECT(middle), port,
                      OBJECT(pic), 0);
    /* The two connects close the link around the realize, as a board does. */
    sgi_xio_link_connect(link, &error_fatal);
    sysbus_realize(SYS_BUS_DEVICE(pic), &error_fatal);
    sgi_xio_link_connect(link, &error_fatal);
    return pic;
}

/* Middle PIC: the crossbar XIO 10 and 11 enter. The others hang off it. */
static DeviceState *altix3000_add_ix_brick(Altix3000State *s,
                                           SGISN2NodeState *node[])
{
    static const unsigned widgets[] = { 0, 12, 13, 15 };
    DeviceState *middle = altix3000_new_pic(s, PIC_MIDDLE);
    DeviceState *bottom;

    /* Each call exits through error_fatal on failure. */
    sgi_pic_enable_enclosure_crossbar(SGI_PIC(middle), 1ULL << 32,
                                      &error_fatal);
    sgi_pic_enclosure_add_host_b(SGI_PIC(middle), &error_fatal);
    for (unsigned i = 0; i < 2; i++) {
        unsigned n = s->topology->host[i];
        g_autofree char *name = g_strdup_printf("node%u-xio", n);

        sgi_xio_link_init(&s->host_link[i], OBJECT(s), name,
                          OBJECT(sgi_sn2_node_shub(node[n])), 0,
                          OBJECT(middle), ALTIX3000_HOST_PORT + i);
        sgi_xio_link_connect(&s->host_link[i], &error_fatal);
    }
    sysbus_realize(SYS_BUS_DEVICE(middle), &error_fatal);
    for (unsigned i = 0; i < 2; i++) {
        sgi_xio_link_connect(&s->host_link[i], &error_fatal);
    }
    bottom = altix3000_add_outer_pic(s, middle, PIC_BOTTOM,
                                     ALTIX3000_BOTTOM_PORT);
    altix3000_add_outer_pic(s, middle, PIC_TOP, ALTIX3000_TOP_PORT);
    for (unsigned i = 0; i < 2; i++) {
        SGIShubState *shub = sgi_sn2_node_shub(node[s->topology->host[i]]);

        for (unsigned w = 0; w < ARRAY_SIZE(widgets); w++) {
            memory_region_add_subregion(
                sgi_shub_widget_window(shub, widgets[w]), 0,
                sgi_pic_enclosure_host_view(SGI_PIC(middle),
                                            ALTIX3000_HOST_PORT + i,
                                            widgets[w], &error_fatal));
        }
    }
    return bottom;
}

/* The IO9 on the bottom PIC's head 0 and what hangs off it. */
static void altix3000_add_io9(Altix3000State *s, DeviceState *bottom)
{
    g_autofree char *text = NULL;
    MACAddr address;
    MemoryRegion *tod = sgi_board_tod_new(OBJECT(s), "altix3000.tod", 0);
    PCIDevice *ioc4;

    text = sgi_board_mac(s->mac, &s->identity.id, 0, &error_fatal);
    net_parse_macaddr(address.a, text);
    ioc4 = sgi_pic_add_io9(SGI_PIC(bottom), tod, address.a, &error_fatal);
    /* The ATA channel takes the first two "-drive if=ide" drives. */
    sgi_ioc4_ata_init_drives(ioc4, drive_get(IF_IDE, 0, 0),
                             drive_get(IF_IDE, 0, 1));
}

/* The C-brick's internal NUMAlink: NI0 of node 0 to NI0 of node 1. */
static void altix3000_add_internal_link(Altix3000State *s,
                                        SGISN2NodeState *node[])
{
    DeviceState *cable = qdev_new(TYPE_SGI_NET_CABLE);

    /* A link is set by path, so the cable needs its place in the tree. */
    object_property_add_child(OBJECT(s), "cbrick-internal-link",
                              OBJECT(cable));
    qdev_prop_set_uint32(cable, "kind", SGI_NET_CABLE_KIND_MIDPLANE);
    for (unsigned i = 0; i < 2; i++) {
        sgi_net_cable_set_end(SGI_NET_CABLE(cable), i,
                              OBJECT(sgi_sn2_node_shub(node[i])), 0);
        object_property_set_link(OBJECT(node[i]), "ni0-cable", OBJECT(cable),
                                 &error_abort);
    }
    qdev_realize_and_unref(cable, NULL, &error_fatal);
}

/*
 * The CR-brick's routers, each with an L1 of its own that has no console, and
 * the NI cables to them. The rear ports stay uncabled.
 */
static void altix3000_add_routers(Altix3000State *s, SGISN2NodeState *node[])
{
    DeviceState *router[ALTIX3000_MAX_ROUTERS];

    for (unsigned r = 0; r < s->topology->routers; r++) {
        g_autofree char *name = g_strdup_printf("cbrick-router-%c", 'a' + r);
        g_autofree char *l1_name = g_strdup_printf("%s-l1", name);
        DeviceState *l1 = qdev_new(TYPE_SGI_L1_SN2);

        object_property_add_child(OBJECT(s), l1_name, OBJECT(l1));
        qdev_prop_set_uint32(l1, "brick-type", s->topology->brick_type);
        qdev_prop_set_uint32(l1, "rack", ALTIX3000_RACK);
        qdev_prop_set_uint32(l1, "bay", ALTIX3000_BAY);
        qdev_prop_set_uint32(l1, "partition", ALTIX3000_PARTITION);
        qdev_realize_and_unref(l1, NULL, &error_fatal);
        qemu_register_resettable(OBJECT(l1));
        router[r] = qdev_new(TYPE_SGI_NL4_ROUTER);
        object_property_add_child(OBJECT(s), name, OBJECT(router[r]));
        qdev_prop_set_chr(router[r], "chardev",
                          sgi_l1_sn2_link(SGI_L1_SN2(l1)));
    }
    for (unsigned i = 0; i < ARRAY_SIZE(altix3700bx2_cables); i++) {
        unsigned n = altix3700bx2_cables[i].node;
        unsigned ni = altix3700bx2_cables[i].ni;
        unsigned port = altix3700bx2_cables[i].port;
        DeviceState *r = router[altix3700bx2_cables[i].router];
        DeviceState *cable = qdev_new(TYPE_SGI_NET_CABLE);
        g_autofree char *name = g_strdup_printf("cbrick-node%u-ni%u-link", n,
                                                ni);
        g_autofree char *node_prop = g_strdup_printf("ni%u-cable", ni);
        g_autofree char *router_prop = g_strdup_printf("port%u-cable", port);

        object_property_add_child(OBJECT(s), name, OBJECT(cable));
        qdev_prop_set_uint32(cable, "kind", SGI_NET_CABLE_KIND_MIDPLANE);
        sgi_net_cable_set_end(SGI_NET_CABLE(cable), 0,
                              OBJECT(sgi_sn2_node_shub(node[n])), ni);
        sgi_net_cable_set_end(SGI_NET_CABLE(cable), 1, OBJECT(r), port);
        object_property_set_link(OBJECT(node[n]), node_prop, OBJECT(cable),
                                 &error_abort);
        object_property_set_link(OBJECT(r), router_prop, OBJECT(cable),
                                 &error_abort);
        qdev_realize_and_unref(cable, NULL, &error_fatal);
    }
    for (unsigned r = 0; r < s->topology->routers; r++) {
        sysbus_realize_and_unref(SYS_BUS_DEVICE(router[r]), &error_fatal);
    }
}

/* "node0-flash and node1-flash", or "node0-flash to node3-flash". */
static char *altix3000_flash_names(unsigned nodes)
{
    return nodes == 2 ? g_strdup("node0-flash and node1-flash") :
           g_strdup_printf("node0-flash to node%u-flash", nodes - 1);
}

/* Both stores are the PROM itself, so -bios has nothing to fill. */
static void altix3000_check_flash(Altix3000State *s, const char *const flash[])
{
    const char *name = MACHINE_GET_CLASS(s)->name;
    const SGIModelTopology *t = sgi_model_find_topology(s->topology->name);
    g_autofree char *names = altix3000_flash_names(s->topology->nodes);
    unsigned bound = 0;

    for (unsigned i = 0; i < s->topology->nodes; i++) {
        bound += !!flash[i];
    }

    if (MACHINE(s)->firmware) {
        error_setg(&error_fatal, "%s: -bios is refused; bind %s, each holding "
                   "the PROM", name, names);
    }
    if (bound && drive_get(IF_PFLASH, 0, 0)) {
        error_setg(&error_fatal, "%s: node0-flash and -drive if=pflash both "
                   "back the flash", name);
    }
    if (s->storage && !t) {
        error_setg(&error_fatal, "%s: the %s topology is not in the "
                   "catalogue, so no flash store can be checked or bound",
                   name, s->topology->name);
    }
    sgi_storage_check(s->storage, name, t, &error_fatal);
    /* Only a qtest may start with no PROM: the generic tests build bare. */
    if (bound < s->topology->nodes && !qtest_enabled()) {
        error_setg(&error_fatal, "%s: bind %s, each holding the PROM", name,
                   names);
    }
}

static void altix3000_init(MachineState *machine)
{
    Altix3000State *s = ALTIX3000_MACHINE(machine);
    MemoryRegion *memory = get_system_memory();
    const unsigned nodes = s->topology->nodes;
    const char *flash[ALTIX3000_MAX_NODES];
    SGISN2NodeState *node[ALTIX3000_MAX_NODES];
    SGISN2Fabric *fabric = sgi_sn2_fabric_new(memory);

    if (s->nodes_given && s->nodes != nodes) {
        error_setg(&error_fatal, "altix3000: nodes=%u is not supported; the "
                   "%s topology has %u nodes", s->nodes, s->topology->name,
                   nodes);
    }
    if (machine->ram_size != nodes * ALTIX3000_NODE_RAM) {
        error_setg(&error_fatal,
                   "altix3000: the machine requires exactly %u GiB RAM",
                   nodes * 2);
    }
    if (machine->smp.cpus != nodes * 2) {
        error_setg(&error_fatal, "altix3000: the %s topology requires -smp %u",
                   s->topology->name, nodes * 2);
    }
    sgi_selection_check(&s->selection, machine, s->topology->name, nodes,
                        &error_fatal);
    if (machine->kernel_filename || machine->initrd_filename ||
        (machine->kernel_cmdline && machine->kernel_cmdline[0])) {
        error_setg(&error_fatal,
                   "altix3000: direct kernel loading is not supported");
    }
    if (!machine->cpu_type) {
        error_setg(&error_fatal,
                   "altix3000: an Itanium 2 CPU model is required");
    }
    for (unsigned i = 0; i < nodes; i++) {
        g_autofree char *item = g_strdup_printf("node%u-flash", i);

        flash[i] = sgi_storage_node(s->storage, item);
    }
    altix3000_check_flash(s, flash);

    /* The family only picks the rule's carry check; no serial is modelled. */
    sgi_board_identity_resolve(&s->identity, SGI_BOARD_FAMILY_TEXT, s->mac,
                               &error_fatal);

    /* One L1 serves the brick, with a link for each node's 16550. */
    s->l1 = qdev_new(TYPE_SGI_L1_SN2);
    object_property_add_child(OBJECT(machine), "l1", OBJECT(s->l1));
    /* Both nodes' console text leaves through the L1 to the first -serial. */
    if (serial_hd(0)) {
        qdev_prop_set_chr(s->l1, "chardev", serial_hd(0));
    }
    qdev_prop_set_uint32(s->l1, "links", nodes);
    qdev_prop_set_uint32(s->l1, "brick-type", s->topology->brick_type);
    qdev_prop_set_uint32(s->l1, "io-brick-type", ALTIX3000_IO_BRICK_TYPE);
    qdev_prop_set_uint32(s->l1, "cpus", machine->smp.cpus / nodes);
    for (unsigned i = 1; i < nodes; i++) {
        g_autofree char *prop = g_strdup_printf("link%u-cpus", i);

        qdev_prop_set_uint32(s->l1, prop, machine->smp.cpus / nodes);
    }
    qdev_prop_set_uint32(s->l1, "rack", ALTIX3000_RACK);
    qdev_prop_set_uint32(s->l1, "bay", ALTIX3000_BAY);
    qdev_prop_set_uint32(s->l1, "partition", ALTIX3000_PARTITION);
    qdev_realize_and_unref(s->l1, NULL, &error_fatal);
    /* Registered before the sysbus root, so a reset enters the L1s first. */
    qemu_register_resettable(OBJECT(s->l1));

    for (unsigned i = 0; i < nodes; i++) {
        g_autofree char *name = g_strdup_printf("node%u", i);
        g_autofree char *ram = g_strdup_printf("altix3000.node%u.ram", i);

        node[i] = SGI_SN2_NODE(qdev_new(TYPE_SGI_SN2_NODE));
        object_property_add_child(OBJECT(machine), name, OBJECT(node[i]));
        /* Node i's memory is the i-th 2 GiB of the machine's RAM. */
        memory_region_init_alias(&s->node_ram[i], OBJECT(machine), ram,
                                 machine->ram, i * ALTIX3000_NODE_RAM,
                                 ALTIX3000_NODE_RAM);
    }
    /* The cable first: one not yet realized reads as down until reset. */
    if (s->topology->routers) {
        altix3000_add_routers(s, node);
    } else {
        altix3000_add_internal_link(s, node);
    }
    for (unsigned i = 0; i < nodes; i++) {
        DeviceState *dev = DEVICE(node[i]);

        qdev_prop_set_uint32(dev, "index", i);
        qdev_prop_set_string(dev, "shub-type", TYPE_SGI_SHUB);
        qdev_prop_set_uint32(dev, "nr-cpus", machine->smp.cpus / nodes);
        qdev_prop_set_string(dev, "cpu-type", machine->cpu_type);
        object_property_set_link(OBJECT(dev), "ram", OBJECT(&s->node_ram[i]),
                                 &error_abort);
        object_property_set_link(OBJECT(dev), "fabric", OBJECT(memory),
                                 &error_abort);
        qdev_prop_set_uint32(dev, "rack", ALTIX3000_RACK);
        qdev_prop_set_uint32(dev, "bay", ALTIX3000_BAY);
        /* The slab is the node's place in the brick: the L1 link and ID. */
        qdev_prop_set_uint32(dev, "slab", i);
        qdev_prop_set_uint32(dev, "partition", ALTIX3000_PARTITION);
        object_property_set_link(OBJECT(dev), "l1", OBJECT(s->l1),
                                 &error_abort);
        if (flash[i]) {
            qdev_prop_set_string(dev, "flash-node", flash[i]);
        }
        qdev_realize_and_unref(dev, NULL, &error_fatal);
        sgi_sn2_fabric_add_node(fabric, node[i]);
    }
    altix3000_add_io9(s, altix3000_add_ix_brick(s, node));
}

static const char *const altix3000_valid_cpu_types[] = {
    "madison-1600-3m-ia64-cpu",
    NULL
};

static char *altix3000_get_topology(Object *obj, Error **errp)
{
    return g_strdup(ALTIX3000_MACHINE(obj)->topology->name);
}

static void altix3000_set_topology(Object *obj, const char *value,
                                   Error **errp)
{
    Altix3000State *s = ALTIX3000_MACHINE(obj);

    for (unsigned i = 0; i < ARRAY_SIZE(altix3000_topologies); i++) {
        if (!strcmp(value, altix3000_topologies[i].name)) {
            s->topology = &altix3000_topologies[i];
            return;
        }
    }
    error_setg(errp, "altix3000: topology '%s' is not supported; the "
               "topologies are %s and %s", value, altix3000_topologies[0].name,
               altix3000_topologies[1].name);
}

static void altix3000_get_nodes(Object *obj, Visitor *v, const char *name,
                                void *opaque, Error **errp)
{
    Altix3000State *s = ALTIX3000_MACHINE(obj);
    uint32_t value = s->nodes_given ? s->nodes : s->topology->nodes;

    visit_type_uint32(v, name, &value, errp);
}

static void altix3000_set_nodes(Object *obj, Visitor *v, const char *name,
                                void *opaque, Error **errp)
{
    Altix3000State *s = ALTIX3000_MACHINE(obj);

    if (visit_type_uint32(v, name, &s->nodes, errp)) {
        s->nodes_given = true;
    }
}

static bool altix3000_get_io9_ethernet_first(Object *obj, Error **errp)
{
    return ALTIX3000_MACHINE(obj)->io9_ethernet_first;
}

static void altix3000_set_io9_ethernet_first(Object *obj, bool value,
                                             Error **errp)
{
    ALTIX3000_MACHINE(obj)->io9_ethernet_first = value;
}

static void altix3000_instance_init(Object *obj)
{
    Altix3000State *s = ALTIX3000_MACHINE(obj);

    s->topology = &altix3000_topologies[0];
}

static void altix3000_finalize(Object *obj)
{
    sgi_selection_cleanup(&ALTIX3000_MACHINE(obj)->selection);
}

static void altix3000_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "SGI Altix 3000";
    mc->init = altix3000_init;
    mc->default_cpu_type = "madison-1600-3m-ia64-cpu";
    mc->valid_cpu_types = altix3000_valid_cpu_types;
    mc->default_cpus = 4;
    mc->min_cpus = 4;
    mc->max_cpus = 2 * ALTIX3000_MAX_NODES;
    mc->default_ram_size = 2 * ALTIX3000_NODE_RAM;
    mc->default_ram_id = "altix3000.ram";
    mc->no_floppy = true;
    mc->no_cdrom = true;
    mc->no_parallel = true;
    mc->no_serial = true;
    object_class_property_add_str(oc, "topology", altix3000_get_topology,
                                  altix3000_set_topology);
    object_class_property_set_description(oc, "topology",
        "Catalogue topology to build: altix3300 (default) or altix3700bx2");
    object_class_property_add(oc, "nodes", "uint32", NULL, altix3000_get_nodes,
                              altix3000_set_nodes, NULL, NULL);
    object_class_property_set_description(oc, "nodes",
        "SHub nodes to fit: the topology's own, 2 or 4");
    sgi_selection_class_add_properties(oc,
        offsetof(Altix3000State, selection));
    object_class_property_add_bool(oc, "io9-ethernet-first",
                                   altix3000_get_io9_ethernet_first,
                                   altix3000_set_io9_ethernet_first);
    object_class_property_set_description(oc, "io9-ethernet-first",
        "Put the IO9's Ethernet at device 3 and its SCSI at 4 (default: SCSI "
        "at 3, Ethernet at 4, as one console capture of a 3300 shows)");
    sgi_board_mac_class_add_property(oc, offsetof(Altix3000State, mac),
        "The IO9 NIC's station address when -nic gives none (default derived "
        "from emu-id)");
    sgi_board_identity_class_add_properties(oc,
        offsetof(Altix3000State, identity), NULL);
    for (unsigned i = 0; i < ALTIX3000_MAX_NODES; i++) {
        g_autofree char *item = g_strdup_printf("node%u-flash", i);

        sgi_storage_class_add_property(oc, offsetof(Altix3000State, storage),
                                       item);
    }
}

static const TypeInfo altix3000_type = {
    .name = TYPE_ALTIX3000_MACHINE,
    .parent = TYPE_MACHINE,
    .instance_size = sizeof(Altix3000State),
    .instance_init = altix3000_instance_init,
    .instance_finalize = altix3000_finalize,
    .class_init = altix3000_class_init,
};

static void altix3000_register_types(void)
{
    type_register_static(&altix3000_type);
}

type_init(altix3000_register_types)
