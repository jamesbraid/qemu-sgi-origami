/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * SGI Altix 350: modules of a SHub 1, one or two Madison processors and an IO9
 * card each, cabled as the topology says. Undescribed accesses are refused.
 */

#include "qemu/osdep.h"
#include "qemu/datadir.h"
#include "qemu/error-report.h"
#include "qemu/log.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "hw/core/boards.h"
#include "system/blockdev.h"
#include "net/net.h"
#include "net/util.h"
#include "hw/core/qdev-properties.h"
#include "system/system.h"
#include "system/qtest.h"
#include "hw/core/loader.h"
#include "system/address-spaces.h"
#include "system/rtc.h"
#include "hw/ia64/sgi-shub.h"
#include "hw/ia64/sgi-sn2-fabric.h"
#include "hw/ia64/sgi-sn2-node.h"
#include "system/reset.h"
#include "hw/misc/sgi-l1-sn2.h"
#include "hw/misc/sgi-nl4-router.h"
#include "hw/misc/sgi-xio-link.h"
#include "hw/pci-host/sgi-pic.h"
#include "hw/misc/sgi-ioc4.h"
#include "hw/scsi/qlogic-isp.h"
#include "hw/pci/pci.h"
#include "hw/core/or-irq.h"
#include "migration/vmstate.h"
#include "hw/mips/sgi/sgi-board-mac.h"
#include "hw/mips/sgi/net-cable.h"
#include "hw/mips/sgi/sgi-storage.h"
#include "qapi/visitor.h"

#define TYPE_ALTIX350_MACHINE MACHINE_TYPE_NAME("altix350")
OBJECT_DECLARE_SIMPLE_TYPE(Altix350State, ALTIX350_MACHINE)

#define ALTIX350_FLASH_SIZE (6 * MiB)

#define ALTIX350_TOD_SIZE 0x8000
/* Modules sit in one rack; module n is bay n, a single module bay 1. */
#define ALTIX350_RACK 1
#define ALTIX350_BAY 1
#define ALTIX350_PARTITION 0
/* The 16-module layouts are the largest printed. */
#define ALTIX350_MAX_MODULES 16
#define ALTIX350_MAX_ROUTERS 2
#define ALTIX350_NODE_RAM (2 * GiB)

/* One module: a node, its L1 and its IO9 riser. */
typedef struct Altix350Module {
    MemoryRegion tod;
    uint8_t tod_ram[ALTIX350_TOD_SIZE];
    MemoryRegion ram;
    DeviceState *l1;
    SGIXioLink pic_link;
    DeviceState *pic;
} Altix350Module;

struct Altix350State {
    MachineState parent_obj;
    Altix350Module module[ALTIX350_MAX_MODULES];
    /* mac= and emu-id=: the NIC's station address when -nic gives none. */
    char *mac;
    /* Whether a "-nic" names a bcm570x: then every riser has a NIC. */
    bool nics;
    SGIBoardIdentityInputs identity;
    /* Catalogue storage item name -> the block node it binds (node0-flash). */
    GHashTable *storage;
    char *topology_name;
    uint32_t nodes_requested;
};

static const VMStateDescription vmstate_altix350_tod = {
    .name = "altix350/tod",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_BUFFER(tod_ram, Altix350Module),
        VMSTATE_END_OF_LIST()
    }
};

/*
 * The IOC4's byte bus carries the PROM's time-of-day chip: 32 KiB of RAM with
 * the clock in the top eight bytes, read as host UTC.
 */
static unsigned altix350_tod_bcd(unsigned value)
{
    return ((value / 10) % 10) << 4 | value % 10;
}

static uint64_t altix350_tod_read(void *opaque, hwaddr addr, unsigned size)
{
    Altix350Module *m = opaque;
    unsigned reg = addr;
    struct tm tm;

    if (reg < 0x7ff9 || reg == 0x7ffc) {
        return m->tod_ram[reg];
    }
    qemu_get_timedate(&tm, 0);
    switch (reg) {
    case 0x7ff9:
        return altix350_tod_bcd(tm.tm_sec);
    case 0x7ffa:
        return altix350_tod_bcd(tm.tm_min);
    case 0x7ffb:
        return altix350_tod_bcd(tm.tm_hour);
    case 0x7ffd:
        return altix350_tod_bcd(tm.tm_mday);
    case 0x7ffe:
        return altix350_tod_bcd(tm.tm_mon + 1);
    default:
        /* Years since 1970, the PROM's base; tm_year counts from 1900. */
        return altix350_tod_bcd(tm.tm_year - 70);
    }
}

static void altix350_tod_write(void *opaque, hwaddr addr, uint64_t value,
                               unsigned size)
{
    Altix350Module *m = opaque;
    unsigned reg = addr;

    if (reg < 0x7ff9 || reg == 0x7ffc) {
        m->tod_ram[reg] = value;
    } else {
        qemu_log_mask(LOG_UNIMP, "altix350: write to the time-of-day clock "
                      "register 0x%x ignored\n", reg);
    }
}

static const MemoryRegionOps altix350_tod_ops = {
    .read = altix350_tod_read,
    .write = altix350_tod_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 1 },
};

/* Module @module's PIC on its SHub (windows 0 and 15), IDE channel and NIC. */
static void altix350_add_io9_riser(Altix350State *s, SGISN2NodeState *node,
                                   unsigned module)
{
    Altix350Module *m = &s->module[module];
    SGIShubState *shub = sgi_sn2_node_shub(node);
    SGIPICState *pic;
    PCIDevice *isp, *ioc4, *nic;
    DeviceState *head;
    NICInfo *nd;
    /* The PIC's name makes its buses' names: module 0 keeps pic-head-0.0. */
    g_autofree char *name = module ? g_strdup_printf("pic%u", module) :
                                     g_strdup("pic");
    g_autofree char *link_name = NULL;
    g_autofree char *text = NULL;
    MACAddr address;

    m->pic = qdev_new(TYPE_SGI_PIC);
    pic = SGI_PIC(m->pic);
    object_property_add_child(OBJECT(s), name, OBJECT(pic));
    object_unref(OBJECT(pic));
    object_property_set_str(OBJECT(pic), "compatibility-profile",
                            "pic-rev3-shub-compat", &error_abort);
    link_name = g_strdup_printf("%s-link", name);
    sgi_xio_link_init(&m->pic_link, OBJECT(s), link_name, OBJECT(shub), 0,
                      OBJECT(pic), 0);
    /* Each call exits through error_fatal on failure. */
    sgi_pic_enable_pxbow_experiment(pic, 1ULL << 32, &error_fatal);
    sgi_xio_link_connect(&m->pic_link, &error_fatal);
    sgi_pic_attach_pxbow_packet_endpoint(
        pic, sgi_xio_port_packet_face(OBJECT(shub), 0), &error_fatal);
    sysbus_realize(SYS_BUS_DEVICE(pic), &error_fatal);
    sgi_xio_link_connect(&m->pic_link, &error_fatal);
    memory_region_add_subregion(sgi_shub_widget_window(shub, 0), 0,
                                sgi_pic_pxbow_widget_zero(pic));
    memory_region_add_subregion(sgi_shub_widget_window(shub, 15), 0,
                                sgi_pic_routed_widget(pic, 15, &error_fatal));
    /* PROM slot 0 (device 1) of head 0: the IOC4 the PROM scans for. */
    ioc4 = pci_new(PCI_DEVFN(1, 0), TYPE_SGI_IOC4);
    qdev_prop_set_bit(DEVICE(ioc4), "attach-compat", true);
    memory_region_init_io(&m->tod, OBJECT(s), &altix350_tod_ops, m,
                          "altix350.tod", ALTIX350_TOD_SIZE);
    vmstate_register(NULL, module, &vmstate_altix350_tod, m);
    object_property_set_link(OBJECT(ioc4), "clock", OBJECT(&m->tod),
                             &error_abort);
    pci_realize_and_unref(ioc4, sgi_pic_pci_bus(pic, 0), &error_fatal);
    /* The ATA channel takes index 2 * module and the next "-drive if=ide". */
    sgi_ioc4_ata_init_drives(ioc4, drive_get(IF_IDE, module, 0),
                             drive_get(IF_IDE, module, 1));
    /* The IO9's SCSI adapter, in window 3 (device 3) of head 0. */
    isp = pci_new(PCI_DEVFN(3, 0), TYPE_QLOGIC_ISP12160);
    /* The EFI driver stores bit 3 and requires it to read back. */
    qdev_prop_set_bit(DEVICE(isp), "cfg1-sxp-select", true);
    pci_realize_and_unref(isp, sgi_pic_pci_bus(pic, 0), &error_fatal);
    /* Device 4 is the NIC of every riser when any -nic names a bcm570x. */
    if (s->nics) {
        nic = pci_new(PCI_DEVFN(4, 0), "bcm570x");
        qdev_prop_set_string(DEVICE(nic), "model", "bcm5701");
        /* The PIC is a PCI-X bus: the driver wants the PCI-X capability. */
        qdev_prop_set_bit(DEVICE(nic), "pci-x", true);
        /* tg3 learns of link changes from the status block. */
        qdev_prop_set_bit(DEVICE(nic), "link-change-status", true);
        /* Linux's tg3 needs a power-management capability to probe. */
        qdev_prop_set_bit(DEVICE(nic), "pm-cap", true);
        nd = qemu_find_nic_info("bcm570x", true, NULL);
        text = sgi_board_mac(s->mac, &s->identity.id, module, &error_fatal);
        net_parse_macaddr(address.a, text);
        if (nd && !nd->mac_generated &&
            memcmp(nd->macaddr.a, address.a, sizeof(address.a))) {
            error_setg(&error_fatal, "altix350: -nic mac= conflicts with the "
                       "machine's address %s; set the machine's mac= instead",
                       text);
        }
        qemu_configure_nic_device(DEVICE(nic), true, NULL);
        qdev_prop_set_macaddr(DEVICE(nic), "mac", address.a);
        pci_realize_and_unref(nic, sgi_pic_pci_bus(pic, 0), &error_fatal);
    }
    /*
     * PROM rule: INTA and INTC of device d go to input d - 1, INTB and INTD
     * to (d + 3) & 7. An OR gate joins the two lines on each input.
     */
    head = sgi_pic_head_device(pic, 0);
    for (unsigned input = 0; input < 8; input++) {
        unsigned dev = input < 4 ? input + 1 : input - 3;
        unsigned first = input < 4 ? 0 : 1;
        DeviceState *gate = qdev_new(TYPE_OR_IRQ);
        g_autofree char *gate_name =
            g_strdup_printf("%s-intx-or[%u]", name, input);

        object_property_add_child(OBJECT(s), gate_name, OBJECT(gate));
        object_unref(OBJECT(gate));
        qdev_prop_set_uint16(gate, "num-lines", 2);
        qdev_realize(gate, NULL, &error_fatal);
        qdev_connect_gpio_out(gate, 0, qdev_get_gpio_in(head, input));
        for (unsigned k = 0; k < 2; k++) {
            qdev_connect_gpio_out_named(head, "pci-intx",
                                        dev * PCI_NUM_PINS + first + 2 * k,
                                        qdev_get_gpio_in(gate, k));
        }
    }
}

/* The catalogue's altix350 topology @name, resolved to its @nodes modules. */
static const SGIModelTopology *altix350_resolve(Altix350State *s, Error **errp)
{
    const char *name = s->topology_name ? s->topology_name : "altix350";
    const SGIModelTopology *chassis =
        sgi_model_find_product_topology("altix350", name);

    if (!chassis) {
        g_autoptr(GString) known = g_string_new(NULL);

        for (const SGIModelTopologyList *e = sgi_model_partial_topologies(); e;
             e = e->next) {
            if (sgi_model_topology_matches_product(e->value, "altix350")) {
                g_string_append_printf(known, "%s%s", known->len ? ", " : "",
                                       e->value->name);
            }
        }
        error_setg(errp, "altix350: unknown topology '%s'; the topologies "
                   "are %s", name, known->str);
        return NULL;
    }
    return sgi_model_resolve_population(chassis, s->nodes_requested, errp);
}

/* The processors a module holds for -smp @cpus, in module order. */
static const SGIModelCpuPopulation *altix350_population(
    const SGIModelTopology *t, unsigned cpus, Error **errp)
{
    const SGIModelNodePopulation *row = t->node_populations->value;
    g_autoptr(GString) accepted = g_string_new(NULL);
    const uint32List *n;

    for (const SGIModelCpuPopulationList *e = row->supported_cpu_populations;
         e; e = e->next) {
        unsigned total = 0;

        for (n = e->value->cpus_per_node; n; n = n->next) {
            total += n->value;
        }
        if (total == cpus) {
            return e->value;
        }
        g_string_append_printf(accepted, "%s%u", accepted->len ? " or " : "",
                               total);
    }
    error_setg(errp, "altix350: topology '%s' with %zu module%s takes -smp "
               "%s, not %u", t->name, QAPI_LIST_LENGTH(t->nodes),
               QAPI_LIST_LENGTH(t->nodes) == 1 ? "" : "s", accepted->str,
               cpus);
    return NULL;
}

/* The catalogue's module number of the module holding @node, else bay 1. */
static unsigned altix350_module_number(const SGIModelTopology *t,
                                       unsigned node)
{
    const uint32List *n;

    for (const SGIModelModuleList *m = t->modules; m; m = m->next) {
        for (n = m->value->nodes; n; n = n->next) {
            if (n->value == node) {
                return m->value->initial_module_number;
            }
        }
    }
    return ALTIX350_BAY;
}

/* The catalogue's module number of the module that holds router @r. */
static unsigned altix350_router_bay(const SGIModelTopology *t,
                                    const SGIModelRouter *r)
{
    const SGIModelModuleList *m = t->modules;

    for (unsigned i = 0; m && i < r->module_index; i++) {
        m = m->next;
    }
    return m ? m->value->initial_module_number : ALTIX350_BAY;
}

/* A module's L1; @chr is its console, NULL for a router's. */
static DeviceState *altix350_add_l1(Altix350State *s, const char *name,
                                    unsigned bay, unsigned cpus, Chardev *chr)
{
    DeviceState *l1 = qdev_new(TYPE_SGI_L1_SN2);

    object_property_add_child(OBJECT(s), name, OBJECT(l1));
    if (chr) {
        qdev_prop_set_chr(l1, "chardev", chr);
    }
    qdev_prop_set_uint32(l1, "cpus", cpus);
    qdev_prop_set_uint32(l1, "rack", ALTIX350_RACK);
    qdev_prop_set_uint32(l1, "bay", bay);
    qdev_prop_set_uint32(l1, "partition", ALTIX350_PARTITION);
    qdev_realize_and_unref(l1, NULL, &error_fatal);
    /* An L1 is released with its node, after the SHub has been reset. */
    qemu_register_resettable(OBJECT(l1));
    return l1;
}

/* One cable end: the SHub's NI port, or a router connector. */
static void altix350_cable_end(SGINetCableState *cable, unsigned side,
                               const SGIModelLinkEnd *end,
                               DeviceState **node, DeviceState **router)
{
    Object *port, *owner;
    g_autofree char *prop = NULL;

    switch (end->kind) {
    case SGI_MODEL_LINK_END_KIND_NODE:
        if (end->port > 1) {
            error_setg(&error_fatal, "altix350: a SHub has NI ports 0 and 1, "
                       "not %u", end->port);
        }
        owner = OBJECT(node[end->index]);
        port = OBJECT(sgi_sn2_node_shub(SGI_SN2_NODE(node[end->index])));
        prop = g_strdup_printf("ni%u-cable", end->port);
        break;
    case SGI_MODEL_LINK_END_KIND_ROUTER:
        if (end->port < 1 || end->port > SGI_NL4_ROUTER_PORTS) {
            error_setg(&error_fatal, "altix350: a router has ports 1 to %d, "
                       "not %u", SGI_NL4_ROUTER_PORTS, end->port);
        }
        owner = port = OBJECT(router[end->index]);
        prop = g_strdup_printf("port%u-cable", end->port);
        break;
    default:
        error_setg(&error_fatal, "altix350: a cable end is a node or a "
                   "router");
        return;
    }
    sgi_net_cable_set_end(cable, side, port, end->port);
    object_property_set_link(owner, prop, OBJECT(cable), &error_abort);
}

/* The catalogue's cables, each named for it, joining the nodes and routers. */
static void altix350_add_cables(Altix350State *s, const SGIModelTopology *t,
                                DeviceState **node, DeviceState **router)
{
    for (const SGIModelCableList *e = t->cables; e; e = e->next) {
        const SGIModelLinkEndList *end = e->value->ends;
        DeviceState *dev = qdev_new(TYPE_SGI_NET_CABLE);

        object_property_add_child(OBJECT(s), e->value->name, OBJECT(dev));
        altix350_cable_end(SGI_NET_CABLE(dev), 0, end->value, node, router);
        altix350_cable_end(SGI_NET_CABLE(dev), 1, end->next->value, node,
                           router);
        qdev_realize_and_unref(dev, NULL, &error_fatal);
    }
}

/* A bound node<N>-flash is the PROM itself; -bios fills one flash only. */
static unsigned altix350_check_flash(Altix350State *s,
                                     const SGIModelTopology *t, unsigned nodes)
{
    const char *name = MACHINE_GET_CLASS(s)->name;
    bool bios = !!MACHINE(s)->firmware;
    unsigned bound = 0;

    for (unsigned i = 0; i < nodes; i++) {
        g_autofree char *item = g_strdup_printf("node%u-flash", i);

        bound += !!sgi_storage_node(s->storage, item);
    }
    /* Each call exits through error_fatal on failure. */
    if (nodes > 1 && bios) {
        error_setg(&error_fatal, "%s: -bios fills one flash; bind node<N>-"
                   "flash for each of the %u modules", name, nodes);
    }
    if (nodes > 1 && bound != nodes && (bound || !qtest_enabled())) {
        error_setg(&error_fatal, "%s: %u of %u boot flashes are bound; bind "
                   "node<N>-flash for every module", name, bound, nodes);
    }
    if (sgi_storage_node(s->storage, "node0-flash")) {
        if (drive_get(IF_PFLASH, 0, 0)) {
            error_setg(&error_fatal, "%s: node0-flash and -drive if=pflash "
                       "both back the flash", name);
        }
    }
    sgi_storage_check(s->storage, name, "altix350", t, &error_fatal);
    if (bound) {
        sgi_storage_check_boot_prom(name, bios, bound, nodes, false,
                                    &error_fatal);
    } else {
        /* Only a qtest may start with no PROM; pflash drives do not count. */
        sgi_storage_check_boot_prom(name, bios, 0, nodes, qtest_enabled(),
                                    &error_fatal);
    }
    return bound;
}

static void altix350_init(MachineState *machine)
{
    Altix350State *s = ALTIX350_MACHINE(machine);
    MemoryRegion *memory = get_system_memory();
    g_autofree char *filename = NULL;
    g_autofree char *image = NULL;
    gsize image_len = 0;
    const SGIModelTopology *t = altix350_resolve(s, &error_fatal);
    const SGIModelCpuPopulation *cpus;
    const uint32List *per_node;
    SGISN2Fabric *fabric;
    DeviceState *node[ALTIX350_MAX_MODULES] = { };
    DeviceState *router[ALTIX350_MAX_ROUTERS] = { };
    unsigned nodes = QAPI_LIST_LENGTH(t->nodes);
    unsigned routers = QAPI_LIST_LENGTH(t->routers), r;

    if (nodes > ALTIX350_MAX_MODULES || routers > ARRAY_SIZE(router)) {
        error_setg(&error_fatal, "altix350: topology '%s' is larger than "
                   "the machine builds", t->name);
    }
    if (machine->ram_size != nodes * ALTIX350_NODE_RAM) {
        error_setg(&error_fatal, "altix350: topology '%s' with %u module%s "
                   "requires exactly %u MiB RAM, 2 GiB a module", t->name,
                   nodes, nodes == 1 ? "" : "s",
                   (unsigned)(nodes * ALTIX350_NODE_RAM / MiB));
    }
    if (machine->kernel_filename || machine->initrd_filename ||
        (machine->kernel_cmdline && machine->kernel_cmdline[0])) {
        error_setg(&error_fatal,
                   "altix350: direct kernel loading is not supported");
    }
    cpus = altix350_population(t, machine->smp.cpus, &error_fatal);
    if (altix350_check_flash(s, t, nodes) == 0 && machine->firmware) {
        filename = qemu_find_file(QEMU_FILE_TYPE_BIOS, machine->firmware);
        if (!filename) {
            error_setg(&error_fatal, "altix350: cannot find -bios file '%s'",
                       machine->firmware);
        }
        if (get_image_size(filename, NULL) != ALTIX350_FLASH_SIZE) {
            error_setg(&error_fatal,
                       "altix350: -bios requires a 6 MiB SHub 1 PROM image");
        }
    }
    if (!machine->cpu_type) {
        error_setg(&error_fatal,
                   "altix350: an Itanium 2 CPU model is required");
    }

    /* The family only picks the rule's carry check; no serial is modelled. */
    sgi_board_identity_resolve(&s->identity, SGI_BOARD_FAMILY_TEXT, s->mac,
                               &error_fatal);
    s->nics = !!qemu_find_nic_info("bcm570x", false, NULL);

    /* Each module's L1 serves its node's 16550 and takes the next -serial. */
    per_node = cpus->cpus_per_node;
    for (unsigned i = 0; i < nodes; i++, per_node = per_node->next) {
        g_autofree char *l1_name = g_strdup_printf("node%u-l1", i);
        g_autofree char *node_name = g_strdup_printf("node%u", i);

        s->module[i].l1 = altix350_add_l1(s, l1_name,
                                          altix350_module_number(t, i),
                                          per_node->value, serial_hd(i));
        node[i] = qdev_new(TYPE_SGI_SN2_NODE);
        object_property_add_child(OBJECT(machine), node_name, OBJECT(node[i]));
    }
    /* A router's L1 has no console: no processor runs behind it. */
    r = 0;
    for (const SGIModelRouterList *e = t->routers; e; e = e->next, r++) {
        g_autofree char *l1_name = g_strdup_printf("%s-l1", e->value->id);
        DeviceState *l1 = altix350_add_l1(
            s, l1_name, altix350_router_bay(t, e->value), 0, NULL);

        router[r] = qdev_new(TYPE_SGI_NL4_ROUTER);
        object_property_add_child(OBJECT(machine), e->value->id,
                                  OBJECT(router[r]));
        qdev_prop_set_chr(router[r], "chardev",
                          sgi_l1_sn2_link(SGI_L1_SN2(l1)));
    }
    /* Cables first: one not yet realized reads as down until the next reset. */
    altix350_add_cables(s, t, node, router);
    for (unsigned i = 0; i < routers; i++) {
        sysbus_realize_and_unref(SYS_BUS_DEVICE(router[i]), &error_fatal);
    }

    fabric = sgi_sn2_fabric_new(memory);
    per_node = cpus->cpus_per_node;
    for (unsigned i = 0; i < nodes; i++, per_node = per_node->next) {
        Altix350Module *m = &s->module[i];
        g_autofree char *flash = g_strdup_printf("node%u-flash", i);
        const char *flash_node = sgi_storage_node(s->storage, flash);

        memory_region_init_alias(&m->ram, OBJECT(machine), "altix350.node.ram",
                                 machine->ram, i * ALTIX350_NODE_RAM,
                                 ALTIX350_NODE_RAM);
        qdev_prop_set_uint32(node[i], "index", i);
        qdev_prop_set_string(node[i], "shub-type", TYPE_SGI_SHUB);
        qdev_prop_set_uint32(node[i], "nr-cpus", per_node->value);
        qdev_prop_set_string(node[i], "cpu-type", machine->cpu_type);
        object_property_set_link(OBJECT(node[i]), "ram", OBJECT(&m->ram),
                                 &error_abort);
        object_property_set_link(OBJECT(node[i]), "fabric", OBJECT(memory),
                                 &error_abort);
        qdev_prop_set_uint32(node[i], "rack", ALTIX350_RACK);
        qdev_prop_set_uint32(node[i], "bay", altix350_module_number(t, i));
        qdev_prop_set_uint32(node[i], "partition", ALTIX350_PARTITION);
        object_property_set_link(OBJECT(node[i]), "l1", OBJECT(m->l1),
                                 &error_abort);
        if (flash_node) {
            qdev_prop_set_string(node[i], "flash-node", flash_node);
        }
        /* A flash backend holds its own firmware, so -bios is not read then. */
        if (!i && filename &&
            !g_file_get_contents(filename, &image, &image_len, NULL)) {
            error_setg(&error_fatal, "altix350: failed to read the PROM image");
        }
        if (!i && image) {
            sgi_sn2_node_set_prom_image(SGI_SN2_NODE(node[i]), image,
                                        image_len);
        }
        qdev_realize_and_unref(node[i], NULL, &error_fatal);
        sgi_sn2_fabric_add_node(fabric, SGI_SN2_NODE(node[i]));
        altix350_add_io9_riser(s, SGI_SN2_NODE(node[i]), i);
    }
}

static const char *const altix350_valid_cpu_types[] = {
    "madison-1600-3m-ia64-cpu",
    NULL
};

static char *altix350_get_topology(Object *obj, Error **errp)
{
    Altix350State *s = ALTIX350_MACHINE(obj);

    return g_strdup(s->topology_name ? s->topology_name : "altix350");
}

static void altix350_set_topology(Object *obj, const char *value, Error **errp)
{
    Altix350State *s = ALTIX350_MACHINE(obj);

    g_free(s->topology_name);
    s->topology_name = g_strdup(value);
}

/* nodes= names a row of the topology; absent, the row with most modules. */
static void altix350_get_nodes(Object *obj, Visitor *v, const char *name,
                               void *opaque, Error **errp)
{
    Altix350State *s = ALTIX350_MACHINE(obj);
    const SGIModelTopology *chassis = sgi_model_find_product_topology(
        "altix350", s->topology_name ? s->topology_name : "altix350");
    const SGIModelNodePopulation *row =
        chassis ? sgi_model_default_population(chassis) : NULL;
    uint32_t value = s->nodes_requested ? s->nodes_requested :
                     row ? QAPI_LIST_LENGTH(row->nodes) : 0;

    visit_type_uint32(v, name, &value, errp);
}

static void altix350_set_nodes(Object *obj, Visitor *v, const char *name,
                               void *opaque, Error **errp)
{
    Altix350State *s = ALTIX350_MACHINE(obj);
    uint32_t value;

    if (!visit_type_uint32(v, name, &value, errp)) {
        return;
    }
    if (!value) {
        error_setg(errp, "nodes must be at least 1");
        return;
    }
    s->nodes_requested = value;
}

static void altix350_finalize(Object *obj)
{
    g_free(ALTIX350_MACHINE(obj)->topology_name);
}

static void altix350_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "SGI Altix 350";
    mc->init = altix350_init;
    mc->default_cpu_type = "madison-1600-3m-ia64-cpu";
    mc->valid_cpu_types = altix350_valid_cpu_types;
    mc->default_cpus = 1;
    mc->min_cpus = 1;
    mc->max_cpus = 2 * ALTIX350_MAX_MODULES;
    mc->default_ram_size = 2 * GiB;
    mc->default_ram_id = "altix350.ram";
    mc->no_floppy = true;
    mc->no_cdrom = true;
    mc->no_parallel = true;
    mc->no_serial = true;
    sgi_board_mac_class_add_property(oc, offsetof(Altix350State, mac),
        "The IO9 NIC's station address when -nic gives none (default derived "
        "from emu-id)");
    sgi_board_identity_class_add_properties(oc,
        offsetof(Altix350State, identity), NULL);
    for (unsigned i = 0; i < ALTIX350_MAX_MODULES; i++) {
        g_autofree char *flash = g_strdup_printf("node%u-flash", i);

        sgi_storage_class_add_property(oc, offsetof(Altix350State, storage),
                                       flash);
    }
    object_class_property_add_str(oc, "topology", altix350_get_topology,
                                  altix350_set_topology);
    object_class_property_set_description(oc, "topology",
        "The wiring: altix350 (one module), altix350-ring, "
        "altix350-single-plane or altix350-dual-plane");
    object_class_property_add(oc, "nodes", "uint32", NULL, altix350_get_nodes,
                              altix350_set_nodes, NULL, NULL);
    object_class_property_set_description(oc, "nodes",
        "How many modules the topology builds; defaults to the most it "
        "prints");
}

static const TypeInfo altix350_type = {
    .name = TYPE_ALTIX350_MACHINE,
    .parent = TYPE_MACHINE,
    .instance_size = sizeof(Altix350State),
    .instance_finalize = altix350_finalize,
    .class_init = altix350_class_init,
};

static void altix350_register_types(void)
{
    type_register_static(&altix350_type);
}

type_init(altix350_register_types)
