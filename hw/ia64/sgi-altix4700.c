/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * SGI Altix 4700: one IRU holding one two-processor compute blade on a SHub 2
 * node, the IRU's L1 and its four NUMAlink 4 routers, left uncabled. No base
 * I/O blade is fitted: its chips are not known.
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
#include "hw/mips/sgi/sgi-board-mac.h"

#define TYPE_ALTIX4700_MACHINE MACHINE_TYPE_NAME("altix4700")
OBJECT_DECLARE_SIMPLE_TYPE(Altix4700State, ALTIX4700_MACHINE)

#define ALTIX4700_TOPOLOGY "altix4700-iru"
#define ALTIX4700_ROUTERS 4
#define ALTIX4700_PROM_SIZE (12 * MiB)
/* The IRU's L1 type letter is 'c'; its rack and slot numbers are a guess. */
#define ALTIX4700_BRICK_TYPE 'c'
/* SGI's L1 board code for the IP63 blade, one of four the PROM accepts. */
#define ALTIX4700_BOARD_TYPE 0x0200
#define ALTIX4700_RACK 1
#define ALTIX4700_BAY 1
#define ALTIX4700_PARTITION 0

struct Altix4700State {
    MachineState parent_obj;
    uint32_t nodes;
    /* mac= and emu-id=: checked, then unused, as the machine has no NIC. */
    char *mac;
    SGIBoardIdentityInputs identity;
};

static void altix4700_init(MachineState *machine)
{
    Altix4700State *s = ALTIX4700_MACHINE(machine);
    MemoryRegion *memory = get_system_memory();
    g_autofree char *filename = NULL;
    g_autofree char *image = NULL;
    gsize image_len = 0;
    SGISN2NodeState *node;
    DeviceState *l1;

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

    /* One L1 answers the PROM's requests; its link is the SHub 2's. */
    l1 = qdev_new(TYPE_SGI_L1_SN2);
    object_property_add_child(OBJECT(machine), "l1", OBJECT(l1));
    if (serial_hd(0)) {
        qdev_prop_set_chr(l1, "chardev", serial_hd(0));
    }
    qdev_prop_set_uint32(l1, "cpus", machine->smp.cpus);
    qdev_prop_set_uint32(l1, "brick-type", ALTIX4700_BRICK_TYPE);
    qdev_prop_set_uint32(l1, "board-type", ALTIX4700_BOARD_TYPE);
    qdev_prop_set_uint32(l1, "rack", ALTIX4700_RACK);
    qdev_prop_set_uint32(l1, "bay", ALTIX4700_BAY);
    qdev_prop_set_uint32(l1, "partition", ALTIX4700_PARTITION);
    qdev_realize_and_unref(l1, NULL, &error_fatal);
    /* The L1 resets with the machine, as the sibling machines' L1s do. */
    qemu_register_resettable(OBJECT(l1));

    /* The IRU's routers: which port a blade uses is unknown, so no cables. */
    for (unsigned r = 0; r < ALTIX4700_ROUTERS; r++) {
        g_autofree char *name = g_strdup_printf("router%u", r);
        DeviceState *router = qdev_new(TYPE_SGI_NL4_ROUTER);

        object_property_add_child(OBJECT(machine), name, OBJECT(router));
        sysbus_realize_and_unref(SYS_BUS_DEVICE(router), &error_fatal);
    }

    node = SGI_SN2_NODE(qdev_new(TYPE_SGI_SN2_NODE));
    object_property_add_child(OBJECT(machine), "node0", OBJECT(node));
    qdev_prop_set_uint32(DEVICE(node), "index", 0);
    qdev_prop_set_string(DEVICE(node), "shub-type", TYPE_SGI_SHUB2);
    qdev_prop_set_uint32(DEVICE(node), "nr-cpus", machine->smp.cpus);
    qdev_prop_set_string(DEVICE(node), "cpu-type", machine->cpu_type);
    object_property_set_link(OBJECT(node), "ram", OBJECT(machine->ram),
                             &error_abort);
    object_property_set_link(OBJECT(node), "fabric", OBJECT(memory),
                             &error_abort);
    qdev_prop_set_uint32(DEVICE(node), "rack", ALTIX4700_RACK);
    qdev_prop_set_uint32(DEVICE(node), "bay", ALTIX4700_BAY);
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
        "A NIC's station address; the machine has no NIC, so nothing reads "
        "it");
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
