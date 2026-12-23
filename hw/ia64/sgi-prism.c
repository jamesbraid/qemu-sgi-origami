/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * SGI Prism: a test configuration of a base compute module with the IO9 and an
 * XG2N module whose TIO carries one TIOCA on an empty bus.
 */

#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/cutils.h"
#include "qapi/error.h"
#include "qapi/qapi-visit-common.h"
#include "qapi/visitor.h"
#include "hw/core/boards.h"
#include "hw/core/qdev-properties.h"
#include "hw/pci/pci.h"
#include "net/net.h"
#include "net/util.h"
#include "system/address-spaces.h"
#include "system/blockdev.h"
#include "system/qtest.h"
#include "system/reset.h"
#include "system/system.h"
#include "hw/ia64/sgi-shub.h"
#include "hw/ia64/sgi-sn2-fabric.h"
#include "hw/ia64/sgi-sn2-node.h"
#include "hw/ia64/sgi-tio.h"
#include "hw/misc/sgi-ioc4.h"
#include "hw/misc/sgi-l1-sn2.h"
#include "hw/misc/sgi-xio-link.h"
#include "hw/mips/sgi/net-cable.h"
#include "hw/mips/sgi/sgi-board-mac.h"
#include "hw/mips/sgi/sgi-board-tod.h"
#include "hw/mips/sgi/sgi-graphics.h"
#include "hw/mips/sgi/sgi-machines.h"
#include "hw/mips/sgi/sgi-selection.h"
#include "hw/mips/sgi/sgi-storage.h"
#include "hw/pci-host/sgi-pic.h"
#include "hw/pci-host/sgi-tioca.h"

#define TYPE_PRISM_MACHINE MACHINE_TYPE_NAME("prism")
OBJECT_DECLARE_SIMPLE_TYPE(PrismState, PRISM_MACHINE)

#define PRISM_TOPOLOGY "prism-power"
#define PRISM_NODES 2
#define PRISM_NODE_RAM (2 * GiB)
/* The base compute module's L1 letter: the one its PIC attach accepts. */
#define PRISM_BASE_BRICK_TYPE 'O'
#define PRISM_RACK 1
#define PRISM_PARTITION 0
/* The TIO's NUMAlink port that joins the XG2N node's NI1. */
#define PRISM_TIO_PORT 0
/* The XG2N L1 letter a qtest start takes when none is given: 'l' (108). */
#define PRISM_QTEST_L1_TYPE 'l'
/* The XG2N L1's link that carries the TIO's controller word link. */
#define PRISM_TIO_L1_LINK 1
/* The lowest TIO revision the PROM attaches a TIOCA for (approximation). */
#define PRISM_TIO_REVISION 2

enum { MODULE_BASE, MODULE_XG2N };

struct PrismState {
    MachineState parent_obj;
    uint32_t nodes;
    /* l1-type-code as given, one entry a module, and the XG2N's code. */
    strList *l1_type_list;
    uint32_t l1_type_code;
    bool l1_type_given;
    MemoryRegion node_ram[PRISM_NODES];
    SGIXioLink pic_link;
    /* mac= and emu-id=: the IO9 NIC's station address when -nic gives none. */
    char *mac;
    SGIBoardIdentityInputs identity;
    /* Catalogue storage item name -> the block node it binds (node0-flash). */
    GHashTable *storage;
    /* population= and processor=. */
    SGISelection selection;
    /* The XG2N's R350 pipe: the catalogue's one slot, fitted by default. */
    SGIGraphicsPipes pipes;
    Notifier machine_done;
};

/* The L1 types the PROM's TIOCA attach accepts: 'l', '^' and 'b'. */
static bool prism_l1_type_code_legal(uint32_t code)
{
    return code == 'l' || code == '^' || code == 'b';
}

/* Module @module's L1; @cpus is the processors its node holds. */
static DeviceState *prism_add_l1(PrismState *s, unsigned module,
                                 uint32_t brick_type, unsigned cpus)
{
    g_autofree char *name = g_strdup_printf("node%u-l1", module);
    DeviceState *l1 = qdev_new(TYPE_SGI_L1_SN2);

    object_property_add_child(OBJECT(s), name, OBJECT(l1));
    if (serial_hd(module)) {
        qdev_prop_set_chr(l1, "chardev", serial_hd(module));
    }
    qdev_prop_set_uint32(l1, "cpus", cpus);
    qdev_prop_set_uint32(l1, "brick-type", brick_type);
    qdev_prop_set_uint32(l1, "rack", PRISM_RACK);
    qdev_prop_set_uint32(l1, "bay", module + 1);
    qdev_prop_set_uint32(l1, "partition", PRISM_PARTITION);
    if (module == MODULE_XG2N) {
        /* Link 0 is the node's UART, link 1 the TIO's: no CPU or DIMM. */
        qdev_prop_set_uint32(l1, "links", PRISM_TIO_L1_LINK + 1);
        qdev_prop_set_uint32(l1, "link1-cpus", 0);
        qdev_prop_set_bit(l1, "link1-dimms", false);
    }
    qdev_realize_and_unref(l1, NULL, &error_fatal);
    /* An L1 is released with its node, after the SHub has been reset. */
    qemu_register_resettable(OBJECT(l1));
    return l1;
}

/* A cable between @a (index @ai) and @b (index @bi), named @name. */
static DeviceState *prism_add_cable(PrismState *s, const char *name, Object *a,
                                    unsigned ai, Object *b, unsigned bi)
{
    DeviceState *cable = qdev_new(TYPE_SGI_NET_CABLE);

    object_property_add_child(OBJECT(s), name, OBJECT(cable));
    sgi_net_cable_set_end(SGI_NET_CABLE(cable), 0, a, ai);
    sgi_net_cable_set_end(SGI_NET_CABLE(cable), 1, b, bi);
    return cable;
}

/* The base module's PIC on its SHub's XIO port 0, wired as the 350's is. */
static SGIPICState *prism_add_pic(PrismState *s, SGISN2NodeState *node)
{
    SGIShubState *shub = sgi_sn2_node_shub(node);
    DeviceState *dev = qdev_new(TYPE_SGI_PIC);
    SGIPICState *pic = SGI_PIC(dev);

    object_property_add_child(OBJECT(s), "pic", OBJECT(pic));
    object_unref(OBJECT(pic));
    object_property_set_str(OBJECT(pic), "compatibility-profile",
                            "pic-rev3-shub-compat", &error_abort);
    sgi_xio_link_init(&s->pic_link, OBJECT(s), "pic-link", OBJECT(shub), 0,
                      OBJECT(pic), 0);
    /* Each call exits through error_fatal on failure. */
    sgi_pic_enable_pxbow_experiment(pic, 1ULL << 32, &error_fatal);
    sgi_xio_link_connect(&s->pic_link, &error_fatal);
    sgi_pic_attach_pxbow_packet_endpoint(
        pic, sgi_xio_port_packet_face(OBJECT(shub), 0), &error_fatal);
    sysbus_realize(SYS_BUS_DEVICE(pic), &error_fatal);
    sgi_xio_link_connect(&s->pic_link, &error_fatal);
    memory_region_add_subregion(sgi_shub_widget_window(shub, 0), 0,
                                sgi_pic_pxbow_widget_zero(pic));
    memory_region_add_subregion(sgi_shub_widget_window(shub, 15), 0,
                                sgi_pic_routed_widget(pic, 15, &error_fatal));
    return pic;
}

/* The IO9 on the PIC's head 0: the optional card of the base module. */
static void prism_add_io9(PrismState *s, SGIPICState *pic)
{
    g_autofree char *text = NULL;
    MACAddr address;
    MemoryRegion *tod = sgi_board_tod_new(OBJECT(s), "prism.tod", 0);
    PCIDevice *ioc4;

    text = sgi_board_mac(s->mac, &s->identity.id, 0, &error_fatal);
    net_parse_macaddr(address.a, text);
    ioc4 = sgi_pic_add_io9(pic, tod, address.a, &error_fatal);
    /* The ATA channel takes the first two "-drive if=ide" drives. */
    sgi_ioc4_ata_init_drives(ioc4, drive_get(IF_IDE, 0, 0),
                             drive_get(IF_IDE, 0, 1));
}

/*
 * The XG2N's TIO on NI1's cable and its TIOCA on corelet 2, realized first:
 * it takes the TIO's coretalk space as its DMA target.
 */
static void prism_add_tio(PrismState *s, DeviceState *tio_cable,
                          DeviceState *tio, DeviceState *xg2n_l1)
{
    MemoryRegion *coretalk = MEMORY_REGION(object_resolve_path_component(
        OBJECT(tio), "sgi-tio.coretalk[0]"));
    DeviceState *tioca = qdev_new(TYPE_SGI_TIOCA);

    object_property_add_child(OBJECT(s), "tioca", OBJECT(tioca));
    object_property_set_link(OBJECT(tioca), "dma-memory", OBJECT(coretalk),
                             &error_abort);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(tioca), &error_fatal);
    object_property_set_link(OBJECT(tio), "port0-cable", OBJECT(tio_cable),
                             &error_abort);
    object_property_set_link(OBJECT(tio), "corelet-2", OBJECT(tioca),
                             &error_abort);
    qdev_prop_set_uint8(tio, "revision", PRISM_TIO_REVISION);
    qdev_prop_set_chr(tio, "chardev",
                      sgi_l1_sn2_link_at(SGI_L1_SN2(xg2n_l1),
                                         PRISM_TIO_L1_LINK));
    object_property_set_link(OBJECT(tio), "dma-memory",
                             OBJECT(get_system_memory()), &error_abort);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(tio), &error_fatal);
}

/* Both stores are the PROM itself, so -bios has nothing to fill. */
static void prism_check_flash(PrismState *s, const char *const flash[])
{
    const char *name = MACHINE_GET_CLASS(s)->name;
    unsigned bound = !!flash[0] + !!flash[1];

    if (MACHINE(s)->firmware) {
        error_setg(&error_fatal, "%s: -bios is refused; bind node0-flash and "
                   "node1-flash, each holding the PROM", name);
    }
    if (flash[0] && drive_get(IF_PFLASH, 0, 0)) {
        error_setg(&error_fatal, "%s: node0-flash and -drive if=pflash both "
                   "back the flash", name);
    }
    /* Only a qtest may start with no PROM: the generic tests build bare. */
    if (bound != PRISM_NODES && (bound || !qtest_enabled())) {
        error_setg(&error_fatal, "%s: %u of %u boot flashes are bound; bind "
                   "node0-flash and node1-flash, each holding the PROM", name,
                   bound, PRISM_NODES);
    }
}

/* The machine judges the graphics pipe; every other device is its bus's. */
static const HotplugHandler *prism_get_hotplug_handler(MachineState *machine,
                                                       DeviceState *dev)
{
    SGIModelGraphicsFamilyKind family;

    return sgi_graphics_pipe_family(dev, &family) ?
           HOTPLUG_HANDLER(machine) : NULL;
}

static void prism_pre_plug(const HotplugHandler *hotplug_dev,
                           DeviceState *dev, Error **errp)
{
    sgi_graphics_pipes_pre_plug(&PRISM_MACHINE(hotplug_dev)->pipes, dev, errp);
}

static void prism_plug(const HotplugHandler *hotplug_dev, DeviceState *dev,
                       Error **errp)
{
    sgi_graphics_pipes_plug(&PRISM_MACHINE(hotplug_dev)->pipes, dev);
}

/* Fit the default pipe once every -device exists and none was a pipe. */
static void prism_machine_done(Notifier *notifier, void *data)
{
    sgi_graphics_pipes_done(&container_of(notifier, PrismState,
                                          machine_done)->pipes);
}

static void prism_init_graphics(PrismState *s)
{
    const SGIModelTopology *t =
        sgi_model_find_product_topology("prism", PRISM_TOPOLOGY);

    g_assert(t);
    if (!sgi_graphics_pipes_init(&s->pipes, MACHINE_GET_CLASS(s)->name, t,
                                 PRISM_NODES, false, &error_fatal)) {
        return;
    }
    s->machine_done.notify = prism_machine_done;
    qemu_add_machine_init_done_notifier(&s->machine_done);
}

static void prism_init(MachineState *machine)
{
    PrismState *s = PRISM_MACHINE(machine);
    MemoryRegion *memory = get_system_memory();
    const char *flash[PRISM_NODES];
    DeviceState *node[PRISM_NODES], *l1[PRISM_NODES];
    DeviceState *numalink, *tio_cable, *tio;
    SGISN2Fabric *fabric = sgi_sn2_fabric_new(memory);
    /* Both nodes hold two: the page says why the XG2N's are not none. */
    static const unsigned cpus[PRISM_NODES] = { 2, 2 };

    /* The generic qtest walks start every machine bare. */
    if (!s->l1_type_given && qtest_enabled()) {
        s->l1_type_code = PRISM_QTEST_L1_TYPE;
        s->l1_type_given = true;
    }
    if (!s->l1_type_given) {
        error_setg(&error_fatal, "prism: l1-type-code is required for module "
                   "%d, the XG2N's L1: 108 ('l'), 94 ('^') or 98 ('b')",
                   MODULE_XG2N);
    }
    if (s->nodes != PRISM_NODES) {
        error_setg(&error_fatal, "prism: nodes=%u is not supported; the %s "
                   "topology has %u nodes", s->nodes, PRISM_TOPOLOGY,
                   PRISM_NODES);
    }
    sgi_selection_check(&s->selection, machine, PRISM_TOPOLOGY, PRISM_NODES,
                        &error_fatal);
    if (machine->ram_size != PRISM_NODES * PRISM_NODE_RAM) {
        error_setg(&error_fatal, "prism: the machine requires exactly 4 GiB "
                   "RAM, 2 GiB a node");
    }
    if (machine->kernel_filename || machine->initrd_filename ||
        (machine->kernel_cmdline && machine->kernel_cmdline[0])) {
        error_setg(&error_fatal, "prism: direct kernel loading is not "
                   "supported");
    }
    if (!machine->cpu_type) {
        error_setg(&error_fatal, "prism: an Itanium 2 CPU model is required");
    }
    for (unsigned i = 0; i < PRISM_NODES; i++) {
        g_autofree char *item = g_strdup_printf("node%u-flash", i);

        flash[i] = sgi_storage_node(s->storage, item);
    }
    prism_check_flash(s, flash);

    /*
     * Before the TIOCA's bus exists: notifiers run last added first, and the
     * pipe must realize after the bus has set up the devices it holds.
     */
    prism_init_graphics(s);

    /* The family only picks the rule's carry check; no serial is modelled. */
    sgi_board_identity_resolve(&s->identity, SGI_BOARD_FAMILY_TEXT, s->mac,
                               &error_fatal);

    /* The base module keeps the letter its PIC wants; the XG2N's is set. */
    l1[MODULE_BASE] = prism_add_l1(s, MODULE_BASE, PRISM_BASE_BRICK_TYPE,
                                   cpus[MODULE_BASE]);
    l1[MODULE_XG2N] = prism_add_l1(s, MODULE_XG2N, s->l1_type_code,
                                   cpus[MODULE_XG2N]);

    for (unsigned i = 0; i < PRISM_NODES; i++) {
        g_autofree char *name = g_strdup_printf("node%u", i);
        g_autofree char *ram = g_strdup_printf("prism.node%u.ram", i);

        node[i] = qdev_new(TYPE_SGI_SN2_NODE);
        object_property_add_child(OBJECT(machine), name, OBJECT(node[i]));
        /* Node i's memory is the i-th 2 GiB of the machine's RAM. */
        memory_region_init_alias(&s->node_ram[i], OBJECT(machine), ram,
                                 machine->ram, i * PRISM_NODE_RAM,
                                 PRISM_NODE_RAM);
    }
    /* Cables first: one not yet realized reads as down until the next reset. */
    numalink = prism_add_cable(s, "numalink0",
                               OBJECT(sgi_sn2_node_shub(SGI_SN2_NODE(
                                   node[MODULE_BASE]))), 0,
                               OBJECT(sgi_sn2_node_shub(SGI_SN2_NODE(
                                   node[MODULE_XG2N]))), 0);
    object_property_set_link(OBJECT(node[MODULE_BASE]), "ni0-cable",
                             OBJECT(numalink), &error_abort);
    object_property_set_link(OBJECT(node[MODULE_XG2N]), "ni0-cable",
                             OBJECT(numalink), &error_abort);
    qdev_realize_and_unref(numalink, NULL, &error_fatal);
    tio = qdev_new(TYPE_SGI_TIO);
    object_property_add_child(OBJECT(machine), "tio", OBJECT(tio));
    tio_cable = prism_add_cable(s, "tio-link",
                                OBJECT(sgi_sn2_node_shub(SGI_SN2_NODE(
                                    node[MODULE_XG2N]))), 1,
                                OBJECT(tio), PRISM_TIO_PORT);
    object_property_set_link(OBJECT(node[MODULE_XG2N]), "ni1-cable",
                             OBJECT(tio_cable), &error_abort);
    qdev_realize_and_unref(tio_cable, NULL, &error_fatal);
    prism_add_tio(s, tio_cable, tio, l1[MODULE_XG2N]);

    for (unsigned i = 0; i < PRISM_NODES; i++) {
        DeviceState *dev = node[i];

        qdev_prop_set_uint32(dev, "index", i);
        qdev_prop_set_string(dev, "shub-type", TYPE_SGI_SHUB);
        qdev_prop_set_uint32(dev, "nr-cpus", cpus[i]);
        qdev_prop_set_string(dev, "cpu-type", machine->cpu_type);
        object_property_set_link(OBJECT(dev), "ram", OBJECT(&s->node_ram[i]),
                                 &error_abort);
        object_property_set_link(OBJECT(dev), "fabric", OBJECT(memory),
                                 &error_abort);
        qdev_prop_set_uint32(dev, "rack", PRISM_RACK);
        qdev_prop_set_uint32(dev, "bay", i + 1);
        qdev_prop_set_uint32(dev, "partition", PRISM_PARTITION);
        object_property_set_link(OBJECT(dev), "l1", OBJECT(l1[i]),
                                 &error_abort);
        if (flash[i]) {
            qdev_prop_set_string(dev, "flash-node", flash[i]);
        }
        qdev_realize_and_unref(dev, NULL, &error_fatal);
        sgi_sn2_fabric_add_node(fabric, SGI_SN2_NODE(dev));
    }
    prism_add_io9(s, prism_add_pic(s, SGI_SN2_NODE(node[MODULE_BASE])));
}

static const char *const prism_valid_cpu_types[] = {
    "madison-1600-3m-ia64-cpu",
    NULL
};

static char *prism_get_topology(Object *obj, Error **errp)
{
    return g_strdup(PRISM_TOPOLOGY);
}

static void prism_set_topology(Object *obj, const char *value, Error **errp)
{
    if (strcmp(value, PRISM_TOPOLOGY)) {
        error_setg(errp, "prism: topology '%s' is not supported; the only "
                   "topology is %s", value, PRISM_TOPOLOGY);
    }
}

/* init refuses a count the topology lacks. */
static void prism_visit_nodes(Object *obj, Visitor *v, const char *name,
                              void *opaque, Error **errp)
{
    visit_type_uint32(v, name, &PRISM_MACHINE(obj)->nodes, errp);
}

static void prism_get_l1_type_code(Object *obj, Visitor *v, const char *name,
                                   void *opaque, Error **errp)
{
    visit_type_strList(v, name, &PRISM_MACHINE(obj)->l1_type_list, errp);
}

/* Entry i is module i's code; "" leaves it alone, as in chassis-eeprom. */
static void prism_set_l1_type_code(Object *obj, Visitor *v, const char *name,
                                   void *opaque, Error **errp)
{
    PrismState *s = PRISM_MACHINE(obj);
    strList *list = NULL, *e;
    unsigned slot = 0, code = 0;

    if (!visit_type_strList(v, name, &list, errp)) {
        return;
    }
    for (e = list; e; e = e->next, slot++) {
        if (!e->value[0]) {
            continue;
        }
        if (slot != MODULE_XG2N) {
            error_setg(errp, "prism: l1-type-code.%u cannot be set: only "
                       "module %d, the XG2N's, takes one", slot, MODULE_XG2N);
            qapi_free_strList(list);
            return;
        }
        if (qemu_strtoui(e->value, NULL, 10, &code) ||
            !prism_l1_type_code_legal(code)) {
            error_setg(errp, "prism: l1-type-code %s is not accepted; it must "
                       "be 108 ('l'), 94 ('^') or 98 ('b')", e->value);
            qapi_free_strList(list);
            return;
        }
    }
    qapi_free_strList(s->l1_type_list);
    s->l1_type_list = list;
    s->l1_type_code = code;
    s->l1_type_given = code;
}

static void prism_instance_init(Object *obj)
{
    PRISM_MACHINE(obj)->nodes = PRISM_NODES;
}

static void prism_instance_finalize(Object *obj)
{
    sgi_graphics_pipes_cleanup(&PRISM_MACHINE(obj)->pipes);
    qapi_free_strList(PRISM_MACHINE(obj)->l1_type_list);
    sgi_selection_cleanup(&PRISM_MACHINE(obj)->selection);
}

static void prism_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);
    HotplugHandlerClass *hc = HOTPLUG_HANDLER_CLASS(oc);

    mc->desc = "SGI Prism";
    mc->init = prism_init;
    mc->default_cpu_type = "madison-1600-3m-ia64-cpu";
    mc->valid_cpu_types = prism_valid_cpu_types;
    mc->default_cpus = 4;
    mc->min_cpus = 4;
    mc->max_cpus = 4;
    mc->default_ram_size = PRISM_NODES * PRISM_NODE_RAM;
    mc->default_ram_id = "prism.ram";
    mc->no_floppy = true;
    mc->no_cdrom = true;
    mc->no_parallel = true;
    mc->no_serial = true;
    /* The R350 pipe is a -device on the TIOCA's bus, judged by the machine. */
    mc->get_hotplug_handler = prism_get_hotplug_handler;
    hc->pre_plug = prism_pre_plug;
    hc->plug = prism_plug;
    object_class_property_add_str(oc, "topology", prism_get_topology,
                                  prism_set_topology);
    object_class_property_set_description(oc, "topology",
        "Catalogue topology to build: prism-power, the only one");
    object_class_property_add(oc, "nodes", "uint32", NULL, prism_visit_nodes,
                              prism_visit_nodes, NULL, NULL);
    object_class_property_set_description(oc, "nodes",
        "Nodes to fit: 2, the base module's and the XG2N's");
    sgi_selection_class_add_properties(oc, offsetof(PrismState, selection));
    object_class_property_add(oc, "l1-type-code", "strList", NULL,
                              prism_get_l1_type_code, prism_set_l1_type_code,
                              NULL, NULL);
    object_class_property_set_description(oc, "l1-type-code",
        "L1 type letters as ASCII codes, one entry a module: entry 1, the "
        "XG2N's, is 108 ('l'), 94 ('^') or 98 ('b') and is required; entry 0 "
        "stays empty, the base module's L1 keeping 'O'");
    sgi_board_mac_class_add_property(oc, offsetof(PrismState, mac),
        "The IO9 NIC's station address when -nic gives none (default derived "
        "from emu-id)");
    sgi_board_identity_class_add_properties(oc,
        offsetof(PrismState, identity), NULL);
    for (unsigned i = 0; i < PRISM_NODES; i++) {
        g_autofree char *item = g_strdup_printf("node%u-flash", i);

        sgi_storage_class_add_property(oc, offsetof(PrismState, storage),
                                       item);
    }
}

static const TypeInfo prism_type = {
    .name = TYPE_PRISM_MACHINE,
    .parent = TYPE_MACHINE,
    .instance_size = sizeof(PrismState),
    .instance_init = prism_instance_init,
    .instance_finalize = prism_instance_finalize,
    .class_init = prism_class_init,
    .interfaces = (const InterfaceInfo[]) {
        { TYPE_HOTPLUG_HANDLER },
        { }
    },
};

static void prism_register_types(void)
{
    type_register_static(&prism_type);
}

type_init(prism_register_types)
