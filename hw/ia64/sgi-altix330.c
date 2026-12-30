/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * SGI Altix 330: one SHub 1 module on the IP67 board, with its L1 and base
 * I/O PIC. Only the SAS controller, the DVD-ROM's IDE controller and, when a
 * "-nic" names it, the Ethernet pair are fitted: no other part is identified.
 */

#include "qemu/osdep.h"
#include "qemu/datadir.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "hw/core/boards.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/loader.h"
#include "net/net.h"
#include "net/util.h"
#include "system/address-spaces.h"
#include "system/qtest.h"
#include "system/reset.h"
#include "system/system.h"
#include "hw/ia64/sgi-shub.h"
#include "hw/ia64/sgi-sn2-fabric.h"
#include "hw/ia64/sgi-sn2-node.h"
#include "hw/misc/sgi-l1-sn2.h"
#include "hw/misc/sgi-xio-link.h"
#include "hw/pci-host/sgi-pic.h"
#include "hw/ide/pci.h"
#include "hw/pci/pci.h"
#include "hw/scsi/scsi.h"
#include "hw/mips/sgi/sgi-board-mac.h"
#include "hw/mips/sgi/sgi-selection.h"
#include "hw/mips/sgi/sgi-storage.h"

#define TYPE_ALTIX330_MACHINE MACHINE_TYPE_NAME("altix330")
OBJECT_DECLARE_SIMPLE_TYPE(Altix330State, ALTIX330_MACHINE)

#define ALTIX330_FLASH_SIZE (6 * MiB)
/* The module's rack place: the L1 reports it and SH_SCRATCH2 holds it. */
#define ALTIX330_RACK 1
#define ALTIX330_BAY 1
#define ALTIX330_PARTITION 0
/* The L1's brick-type letter for the IP67 board. */
#define ALTIX330_BRICK_TYPE 'M'

struct Altix330State {
    MachineState parent_obj;
    SGIXioLink pic_link;
    /* mac= and emu-id=: the first Ethernet port's address. */
    char *mac;
    SGIBoardIdentityInputs identity;
    /* Catalogue storage item name -> the block node it binds (node0-flash). */
    GHashTable *storage;
    SGISelection selection;
};

/*
 * The base I/O PIC on the SHub's XIO port, wired as the Altix 350's riser PIC
 * is.
 */
static SGIPICState *altix330_add_pic(Altix330State *s, SGISN2NodeState *node)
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

/* The SAS controller: device 1 of head 0, bus 01 in the guest (inferred). */
static void altix330_add_sas(Altix330State *s, SGIPICState *pic)
{
    PCIDevice *sas = pci_new(PCI_DEVFN(1, 0), "mptsas1064");

    pci_realize_and_unref(sas, sgi_pic_pci_bus(pic, 0), &error_fatal);
    /* The controller's SCSI bus is its only child bus. */
    scsi_bus_legacy_handle_cmdline(
        SCSI_BUS(QLIST_FIRST(&DEVICE(sas)->child_bus)));
    sgi_pic_wire_prom_intx(pic, 0, OBJECT(s), "pic");
}

/* One two-function BCM5704 at device 1 of head 1, fitted only for a -nic. */
static void altix330_add_nic(Altix330State *s, SGIPICState *pic)
{
    g_autofree char *text = NULL;
    MACAddr address;
    PCIDevice *nic;
    NICInfo *nd = qemu_find_nic_info("bcm570x", false, NULL);

    if (!nd) {
        return;
    }
    nic = pci_new(PCI_DEVFN(1, 0), "bcm570x");
    qdev_prop_set_string(DEVICE(nic), "model", "bcm5704");
    /* No pci-x: the 66 MHz bus is conventional PCI (inferred). */
    qdev_prop_set_bit(DEVICE(nic), "pm-cap", true);
    qdev_prop_set_bit(DEVICE(nic), "link-change-status", true);
    text = sgi_board_mac(s->mac, &s->identity.id, 0, &error_fatal);
    net_parse_macaddr(address.a, text);
    if (!nd->mac_generated && memcmp(nd->macaddr.a, address.a, 6)) {
        error_setg(&error_fatal, "altix330: -nic mac= conflicts with the "
                   "machine's address %s; set the machine's mac= instead",
                   text);
    }
    qemu_configure_nic_device(DEVICE(nic), false, NULL);
    qdev_prop_set_macaddr(DEVICE(nic), "mac", address.a);
    pci_realize_and_unref(nic, sgi_pic_pci_bus(pic, 1), &error_fatal);
}

/*
 * The SiI680 is device 4 of head 1 (inferred), its INTA on input 3 by the
 * PROM's rule. Only an if=ide CD at index 0 is claimed; QEMU refuses more.
 */
static void altix330_add_ide(Altix330State *s, SGIPICState *pic)
{
    PCIDevice *ide = pci_new(PCI_DEVFN(4, 0), "sii680");
    DriveInfo *dvd = drive_get(IF_IDE, 0, 0);

    pci_realize_and_unref(ide, sgi_pic_pci_bus(pic, 1), &error_fatal);
    if (dvd && dvd->media_cd) {
        ide_bus_create_drive(&PCI_IDE(ide)->bus[0], 0, dvd);
    }
    sgi_pic_wire_prom_intx(pic, 1, OBJECT(s), "pic1");
}

static void altix330_init(MachineState *machine)
{
    Altix330State *s = ALTIX330_MACHINE(machine);
    MemoryRegion *memory = get_system_memory();
    const char *name = MACHINE_GET_CLASS(machine)->name;
    g_autofree char *filename = NULL;
    g_autofree char *image = NULL;
    gsize image_len = 0;
    const char *flash_node;
    SGISN2NodeState *node;
    SGIPICState *pic;
    DeviceState *l1;

    if (machine->ram_size != 2 * GiB) {
        error_setg(&error_fatal,
                   "altix330: the machine requires exactly 2 GiB RAM");
    }
    if (machine->kernel_filename || machine->initrd_filename ||
        (machine->kernel_cmdline && machine->kernel_cmdline[0])) {
        error_setg(&error_fatal,
                   "altix330: direct kernel loading is not supported");
    }
    sgi_machine_build_free(sgi_selection_build(&s->selection, machine,
                                               &error_fatal));
    flash_node = sgi_storage_node(s->storage, "node0-flash");
    if (flash_node) {
        /* A bound node0-flash holds the PROM itself, so -bios is refused. */
        if (drive_get(IF_PFLASH, 0, 0)) {
            error_setg(&error_fatal, "%s: node0-flash and -drive if=pflash "
                       "both back the flash", name);
        }
        sgi_storage_check_boot_prom(name, !!machine->firmware, 1, 1, false,
                                    &error_fatal);
    } else {
        /* Only a qtest may start with no PROM. */
        sgi_storage_check_boot_prom(name, !!machine->firmware, 0, 1,
                                    qtest_enabled(), &error_fatal);
        if (machine->firmware) {
            filename = qemu_find_file(QEMU_FILE_TYPE_BIOS, machine->firmware);
            if (!filename) {
                error_setg(&error_fatal,
                           "altix330: cannot find -bios file '%s'",
                           machine->firmware);
            }
            if (get_image_size(filename, NULL) != ALTIX330_FLASH_SIZE) {
                error_setg(&error_fatal,
                           "altix330: -bios requires a 6 MiB SHub 1 PROM image");
            }
        }
    }
    if (!machine->cpu_type) {
        error_setg(&error_fatal,
                   "altix330: an Itanium 2 CPU model is required");
    }
    /* The family only picks the rule's carry check; no serial is modelled. */
    sgi_board_identity_resolve(&s->identity, SGI_BOARD_FAMILY_TEXT, s->mac,
                               &error_fatal);

    /* The SN2 L1 answers the PROM's requests; its link is the node's 16550. */
    l1 = qdev_new(TYPE_SGI_L1_SN2);
    object_property_add_child(OBJECT(machine), "l1", OBJECT(l1));
    /* The PROM's console text leaves through the L1 to the first -serial. */
    if (serial_hd(0)) {
        qdev_prop_set_chr(l1, "chardev", serial_hd(0));
    }
    qdev_prop_set_uint32(l1, "cpus", machine->smp.cpus);
    qdev_prop_set_uint32(l1, "brick-type", ALTIX330_BRICK_TYPE);
    qdev_prop_set_uint32(l1, "rack", ALTIX330_RACK);
    qdev_prop_set_uint32(l1, "bay", ALTIX330_BAY);
    qdev_prop_set_uint32(l1, "partition", ALTIX330_PARTITION);
    qdev_realize_and_unref(l1, NULL, &error_fatal);
    /* Registered before the sysbus root, so a reset enters the L1 first. */
    qemu_register_resettable(OBJECT(l1));

    node = SGI_SN2_NODE(qdev_new(TYPE_SGI_SN2_NODE));
    object_property_add_child(OBJECT(machine), "node0", OBJECT(node));
    qdev_prop_set_uint32(DEVICE(node), "index", 0);
    qdev_prop_set_string(DEVICE(node), "shub-type", TYPE_SGI_SHUB);
    qdev_prop_set_uint32(DEVICE(node), "nr-cpus", machine->smp.cpus);
    qdev_prop_set_string(DEVICE(node), "cpu-type", machine->cpu_type);
    object_property_set_link(OBJECT(node), "ram", OBJECT(machine->ram),
                             &error_abort);
    object_property_set_link(OBJECT(node), "fabric", OBJECT(memory),
                             &error_abort);
    qdev_prop_set_uint32(DEVICE(node), "rack", ALTIX330_RACK);
    qdev_prop_set_uint32(DEVICE(node), "bay", ALTIX330_BAY);
    qdev_prop_set_uint32(DEVICE(node), "partition", ALTIX330_PARTITION);
    object_property_set_link(OBJECT(node), "l1", OBJECT(l1), &error_abort);
    if (flash_node) {
        qdev_prop_set_string(DEVICE(node), "flash-node", flash_node);
    }
    /* A flash backend holds its own firmware, so -bios is not read then. */
    if (filename &&
        !g_file_get_contents(filename, &image, &image_len, NULL)) {
        error_setg(&error_fatal, "altix330: failed to read the PROM image");
    }
    if (image) {
        sgi_sn2_node_set_prom_image(node, image, image_len);
    }
    qdev_realize_and_unref(DEVICE(node), NULL, &error_fatal);
    sgi_sn2_fabric_add_node(sgi_sn2_fabric_new(memory), node);
    pic = altix330_add_pic(s, node);
    altix330_add_sas(s, pic);
    altix330_add_nic(s, pic);
    altix330_add_ide(s, pic);
}

static void altix330_instance_init(Object *obj)
{
    sgi_selection_init(MACHINE(obj));
}

static void altix330_finalize(Object *obj)
{
    sgi_selection_cleanup(&ALTIX330_MACHINE(obj)->selection);
}

static void altix330_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    sgi_selection_class_init(oc, offsetof(Altix330State, selection),
                             "-ia64-cpu");
    mc->init = altix330_init;
    mc->default_ram_size = 2 * GiB;
    mc->default_ram_id = "altix330.ram";
    mc->no_floppy = true;
    mc->no_cdrom = true;
    mc->no_parallel = true;
    mc->no_serial = true;
    sgi_board_mac_class_add_property(oc, offsetof(Altix330State, mac),
        "The first Ethernet port's station address; the second port's is the "
        "next one");
    sgi_board_identity_class_add_properties(oc,
        offsetof(Altix330State, identity), NULL);
    sgi_storage_class_add_property(oc, offsetof(Altix330State, storage),
                                   "node0-flash");
}

static const TypeInfo altix330_type = {
    .name = TYPE_ALTIX330_MACHINE,
    .parent = TYPE_MACHINE,
    .instance_size = sizeof(Altix330State),
    .instance_init = altix330_instance_init,
    .instance_finalize = altix330_finalize,
    .class_init = altix330_class_init,
};

static void altix330_register_types(void)
{
    type_register_static(&altix330_type);
}

type_init(altix330_register_types)
