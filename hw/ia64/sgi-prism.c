/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * SGI Prism: a test configuration of a base compute module with the IO9 and an
 * XG2N module whose two TIOs each carry a TIOCA with a graphics slot.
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
#include "hw/usb/usb.h"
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

#define PRISM_NODES 2
#define PRISM_NODE_RAM (2 * GiB)
/* The base compute module's L1 letter: the one its PIC attach accepts. */
#define PRISM_BASE_BRICK_TYPE 'O'
#define PRISM_RACK 1
#define PRISM_PARTITION 0
/* The XG2N's L1 letter: a real Prism's graphics brick is named 001b02. */
#define PRISM_XG2N_BRICK_TYPE 'b'
#define PRISM_TIOS 2
/* A real TIO's port 0 joins the other TIO and its port 1 a node. */
#define PRISM_TIO_PEER_PORT 0
#define PRISM_TIO_NODE_PORT 1
/* The XG2N's L1: link 0 is the node's UART, then each TIO's word link. */
#define PRISM_TIO_L1_LINK(tio) ((tio) + 1)
#define PRISM_TIO_REVISION 2

enum { MODULE_BASE, MODULE_XG2N };

struct PrismState {
    MachineState parent_obj;
    /* l1-type-code as given, one entry a module, and the XG2N's code. */
    strList *l1_type_list;
    uint32_t l1_type_code;
    MemoryRegion node_ram[PRISM_NODES];
    SGIXioLink pic_link;
    /* mac= and emu-id=: the IO9 NIC's station address when -nic gives none. */
    char *mac;
    SGIBoardIdentityInputs identity;
    /* Catalogue storage item name -> the block node it binds (node0-flash). */
    GHashTable *storage;
    /* What the machine properties ask for, and the machine they give. */
    SGISelection selection;
    SGIMachineBuild *build;
    /* The XG2N's pipes: the catalogue's slot of each TIOCA. */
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
        /* The TIOs' links have no CPU or DIMM. */
        qdev_prop_set_uint32(l1, "links", PRISM_TIO_L1_LINK(PRISM_TIOS));
        qdev_prop_set_uint32(l1, "link1-cpus", 0);
        qdev_prop_set_bit(l1, "link1-dimms", false);
        qdev_prop_set_uint32(l1, "link2-cpus", 0);
        qdev_prop_set_bit(l1, "link2-dimms", false);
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

/* One OHCI function stands for the USB card, with its keyboard and pointer. */
static void prism_add_usb(PrismState *s, SGIPICState *pic)
{
    const SGIModelTopology *t = s->build->record;
    const SGIModelIoBoardList *board;
    const SGIModelPciFunction *fn;
    PCIDevice *ohci;
    USBBus *usb;
    unsigned head;

    /* The card's place is the catalogue's, so the two cannot differ. */
    for (board = t->io_boards; board; board = board->next) {
        if (board->value->preset == SGI_MODEL_IO_BOARD_PRESET_PCI_CARD) {
            break;
        }
    }
    g_assert(board);
    fn = board->value->pci_functions ?
         board->value->pci_functions->value : NULL;
    /* The INTx wiring is the PROM's rule, so the record must agree with it. */
    if (!board->value->has_pci_head || !fn || !fn->has_pci_device ||
        !fn->has_pic_input || fn->pic_input != fn->pci_device - 1) {
        error_setg(&error_fatal, "prism: the catalogue's USB card needs "
                   "pci-head, pci-functions, pci-device and a pic-input of "
                   "pci-device - 1");
    }
    head = board->value->pci_head;
    g_assert(fn->kind == SGI_MODEL_PCI_FUNCTION_KIND_NEC_OHCI);
    ohci = pci_new(PCI_DEVFN(fn->pci_device, 0), "nec-ohci");

    /* The card's four ports, so no hub is added for the second device. */
    qdev_prop_set_uint32(DEVICE(ohci), "num-ports", 4);
    pci_realize_and_unref(ohci, sgi_pic_pci_bus(pic, head), &error_fatal);
    /* The revision a real Prism reports; nec-ohci itself says 0x43. */
    pci_set_byte(ohci->config + PCI_REVISION_ID, fn->revision);
    sgi_pic_wire_prom_intx(pic, head, OBJECT(pic), "usb");
    if (defaults_enabled()) {
        usb = USB_BUS(object_resolve_type_unambiguous(TYPE_USB_BUS,
                                                      &error_abort));
        usb_create_simple(usb, "usb-kbd");
        /* Absolute, so a viewer's pointer needs no grab. */
        usb_create_simple(usb, "usb-tablet");
    }
}

/*
 * TIO @index with its cables, and its TIOCA on corelet 2, realized first: it
 * takes the TIO's coretalk space as its DMA target.
 */
static void prism_add_tio(PrismState *s, unsigned index, DeviceState *tio,
                          DeviceState *peer_cable, DeviceState *node_cable,
                          DeviceState *xg2n_l1)
{
    MemoryRegion *coretalk = MEMORY_REGION(object_resolve_path_component(
        OBJECT(tio), "sgi-tio.coretalk[0]"));
    DeviceState *tioca = qdev_new(TYPE_SGI_TIOCA);

    object_property_add_child(OBJECT(s), index ? "tioca1" : "tioca",
                              OBJECT(tioca));
    object_property_set_link(OBJECT(tioca), "dma-memory", OBJECT(coretalk),
                             &error_abort);
    qdev_prop_set_string(tioca, "bus-name", index ? "tioca1-pci" :
                                                    "tioca-pci");
    sysbus_realize_and_unref(SYS_BUS_DEVICE(tioca), &error_fatal);
    object_property_set_link(OBJECT(tio), "port0-cable", OBJECT(peer_cable),
                             &error_abort);
    object_property_set_link(OBJECT(tio), "port1-cable", OBJECT(node_cable),
                             &error_abort);
    object_property_set_link(OBJECT(tio), "corelet-2", OBJECT(tioca),
                             &error_abort);
    qdev_prop_set_uint8(tio, "revision", PRISM_TIO_REVISION);
    qdev_prop_set_chr(tio, "chardev",
                      sgi_l1_sn2_link_at(SGI_L1_SN2(xg2n_l1),
                                         PRISM_TIO_L1_LINK(index)));
    object_property_set_link(OBJECT(tio), "dma-memory",
                             OBJECT(get_system_memory()), &error_abort);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(tio), &error_fatal);
}

/*
 * The ring a three-module Prism's topology file shows, less its third module:
 * base NI0 - TIO 1 - TIO 0 - XG2N NI1, and XG2N NI0 - base NI1.
 */
static void prism_add_ring(PrismState *s, DeviceState *const node[],
                           DeviceState *xg2n_l1)
{
    Object *base = OBJECT(sgi_sn2_node_shub(SGI_SN2_NODE(node[MODULE_BASE])));
    Object *xg2n = OBJECT(sgi_sn2_node_shub(SGI_SN2_NODE(node[MODULE_XG2N])));
    DeviceState *tio[PRISM_TIOS], *numalink, *peer, *link[PRISM_TIOS];

    for (unsigned i = 0; i < PRISM_TIOS; i++) {
        tio[i] = qdev_new(TYPE_SGI_TIO);
        object_property_add_child(OBJECT(s), i ? "tio1" : "tio",
                                  OBJECT(tio[i]));
    }
    numalink = prism_add_cable(s, "numalink0", xg2n, 0, base, 1);
    peer = prism_add_cable(s, "tio-peer", OBJECT(tio[0]), PRISM_TIO_PEER_PORT,
                           OBJECT(tio[1]), PRISM_TIO_PEER_PORT);
    link[0] = prism_add_cable(s, "tio-link", xg2n, 1, OBJECT(tio[0]),
                              PRISM_TIO_NODE_PORT);
    link[1] = prism_add_cable(s, "tio1-link", base, 0, OBJECT(tio[1]),
                              PRISM_TIO_NODE_PORT);
    object_property_set_link(OBJECT(node[MODULE_BASE]), "ni0-cable",
                             OBJECT(link[1]), &error_abort);
    object_property_set_link(OBJECT(node[MODULE_BASE]), "ni1-cable",
                             OBJECT(numalink), &error_abort);
    object_property_set_link(OBJECT(node[MODULE_XG2N]), "ni0-cable",
                             OBJECT(numalink), &error_abort);
    object_property_set_link(OBJECT(node[MODULE_XG2N]), "ni1-cable",
                             OBJECT(link[0]), &error_abort);
    /* Cables first: one not yet realized reads as down until the next reset. */
    qdev_realize_and_unref(numalink, NULL, &error_fatal);
    qdev_realize_and_unref(peer, NULL, &error_fatal);
    for (unsigned i = 0; i < PRISM_TIOS; i++) {
        qdev_realize_and_unref(link[i], NULL, &error_fatal);
    }
    for (unsigned i = 0; i < PRISM_TIOS; i++) {
        prism_add_tio(s, i, tio[i], peer, link[i], xg2n_l1);
    }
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
    if (!sgi_graphics_pipes_init(&s->pipes, MACHINE_GET_CLASS(s)->name,
                                 s->build->record, false, &error_fatal)) {
        return;
    }
    s->machine_done.notify = prism_machine_done;
    qemu_add_machine_init_done_notifier(&s->machine_done);
}

static void prism_init(MachineState *machine)
{
    PrismState *s = PRISM_MACHINE(machine);
    SGIPICState *pic;
    MemoryRegion *memory = get_system_memory();
    const char *flash[PRISM_NODES];
    DeviceState *node[PRISM_NODES], *l1[PRISM_NODES];
    SGISN2Fabric *fabric = sgi_sn2_fabric_new(memory);
    /* Both nodes hold two: the page says why the XG2N's are not none. */
    static const unsigned cpus[PRISM_NODES] = { 2, 2 };

    s->build = sgi_selection_build(&s->selection, machine, &error_fatal);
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
    prism_add_ring(s, node, l1[MODULE_XG2N]);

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
    pic = prism_add_pic(s, SGI_SN2_NODE(node[MODULE_BASE]));
    prism_add_io9(s, pic);
    prism_add_usb(s, pic);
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
    unsigned slot = 0, code = PRISM_XG2N_BRICK_TYPE;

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
}

static void prism_instance_init(Object *obj)
{
    PRISM_MACHINE(obj)->l1_type_code = PRISM_XG2N_BRICK_TYPE;
}

static void prism_instance_finalize(Object *obj)
{
    sgi_graphics_pipes_cleanup(&PRISM_MACHINE(obj)->pipes);
    qapi_free_strList(PRISM_MACHINE(obj)->l1_type_list);
    sgi_machine_build_free(PRISM_MACHINE(obj)->build);
    sgi_selection_cleanup(&PRISM_MACHINE(obj)->selection);
}

static void prism_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);
    HotplugHandlerClass *hc = HOTPLUG_HANDLER_CLASS(oc);

    sgi_selection_class_init(oc, offsetof(PrismState, selection),
                             "-ia64-cpu");
    mc->init = prism_init;
    mc->default_ram_size = PRISM_NODES * PRISM_NODE_RAM;
    mc->default_ram_id = "prism.ram";
    mc->no_floppy = true;
    mc->no_cdrom = true;
    mc->no_parallel = true;
    mc->no_serial = true;
    /* A pipe is a -device on a TIOCA's bus, judged by the machine. */
    mc->get_hotplug_handler = prism_get_hotplug_handler;
    hc->pre_plug = prism_pre_plug;
    hc->plug = prism_plug;
    object_class_property_add(oc, "l1-type-code", "strList", NULL,
                              prism_get_l1_type_code, prism_set_l1_type_code,
                              NULL, NULL);
    object_class_property_set_description(oc, "l1-type-code",
        "L1 type letters as ASCII codes, one entry a module: entry 1, the "
        "XG2N's, is 98 ('b', the default), 108 ('l') or 94 ('^'); entry 0 "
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
