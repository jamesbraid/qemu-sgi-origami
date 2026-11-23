/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * A machine of up to four SN2 nodes with RAM and a processor count each, for
 * the node builder's qtests. Each SHub 1 gets a reset NASID from the machine
 * option; a SHub 2 resets to NASID 0. It is a test fixture, not an SGI
 * machine.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/bswap.h"
#include "qemu/cutils.h"
#include "qemu/units.h"
#include "hw/core/boards.h"
#include "hw/core/qdev-properties.h"
#include "system/address-spaces.h"
#include "hw/ia64/sgi-sn2-fabric.h"
#include "hw/ia64/sgi-sn2-node.h"
#include "hw/misc/sgi-l1-sn2.h"
#include "hw/mips/sgi/net-cable.h"
#include "hw/mips/sgi-net-port.h"
#include "hw/ia64/sgi-shub2.h"
#include "system/reset.h"

#define TYPE_SN2_NODE_TEST_MACHINE MACHINE_TYPE_NAME("x-sn2-node-test")

#define TEST_MAX_NODES 4
#define TEST_RAM_SIZE 0x100000
/* Word at offset o of a SHub 2 node's image: 'SHB2' above the offset. */
#define TEST_IMAGE_SIZE (12 * MiB)
#define TEST_IMAGE_WORD(o) (0x5348423200000000ULL | (o))
/* Windows in the shared space onto each node's SHub registers and RAM. */
#define TEST_SHUB_WINDOW(k) ((1ULL << 50) + (uint64_t)(k) * SGI_SHUB_MMR_SIZE)
#define TEST_RAM_WINDOW(k) ((1ULL << 51) + (uint64_t)(k) * 0x1000000)

typedef struct Sn2NodeTestState {
    MachineState parent_obj;

    /* ":"-separated, one per node. */
    char *nasids;
    char *cpus;
    /* "1" for a node with memory, "0" for one without. */
    char *rams;
    /* ":"-separated "a-b": a cable from node a to b, on next free ports. */
    char *cables;
    bool l1;
    /* The generation of every node, and the SHub 2 address mode. */
    char *shub_type;
    uint8_t address_mode;
    /* Bytes of the SHub 2 firmware image; 0 is the full window. */
    uint32_t image_size;
    MemoryRegion ram[TEST_MAX_NODES];
    MemoryRegion ram_window[TEST_MAX_NODES];
    MemoryRegion shub_window[TEST_MAX_NODES];
} Sn2NodeTestState;

OBJECT_DECLARE_SIMPLE_TYPE(Sn2NodeTestState, SN2_NODE_TEST_MACHINE)

/* A cable end that is only a network port: a SHub 2 has none of its own yet. */
#define TYPE_SN2_TEST_PORT "x-sn2-test-port"

static const TypeInfo sn2_test_port_type = {
    .name = TYPE_SN2_TEST_PORT,
    .parent = TYPE_OBJECT,
    .interfaces = (const InterfaceInfo[]) {
        { TYPE_SGI_NET_PORT }, { }
    },
};

static bool sn2_test_shub2(const Sn2NodeTestState *st)
{
    return st->shub_type && !strcmp(st->shub_type, TYPE_SGI_SHUB2);
}

/* The list's @index-th number, or an error naming @what. */
static unsigned sn2_test_number(char **list, unsigned index, const char *what)
{
    unsigned long value;

    if (!list[index] || qemu_strtoul(list[index], NULL, 10, &value) ||
        value > 2047) {
        error_setg(&error_fatal, "x-sn2-node-test: bad %s list", what);
    }
    return value;
}

/* Join nodes @a and @b by one cable, each on its next free NUMAlink port. */
static void sn2_test_add_cable(Sn2NodeTestState *st, Object *machine,
                               DeviceState **node, unsigned *ports,
                               unsigned index, unsigned a, unsigned b)
{
    DeviceState *cable = qdev_new(TYPE_SGI_NET_CABLE);
    g_autofree char *name = g_strdup_printf("cable%u", index);
    unsigned end[2] = { a, b };

    /* A link is set by path, so the cable needs its place in the tree. */
    object_property_add_child(machine, name, OBJECT(cable));
    for (unsigned i = 0; i < 2; i++) {
        unsigned port = ports[end[i]]++;
        Object *end_port;

        if (port > 1) {
            error_setg(&error_fatal, "x-sn2-node-test: node %u has no free "
                       "port", end[i]);
        }
        if (sn2_test_shub2(st)) {
            g_autofree char *stub = g_strdup_printf("port%u-%u", index, i);

            end_port = object_new(TYPE_SN2_TEST_PORT);
            object_property_add_child(machine, stub, end_port);
            object_unref(end_port);
        } else {
            end_port = OBJECT(sgi_sn2_node_shub(SGI_SN2_NODE(node[end[i]])));
        }
        sgi_net_cable_set_end(SGI_NET_CABLE(cable), i, end_port, port);
        object_property_set_link(OBJECT(node[end[i]]),
                                 port ? "ni1-cable" : "ni0-cable",
                                 OBJECT(cable), &error_abort);
    }
    qdev_realize_and_unref(cable, NULL, &error_fatal);
}

static void sn2_test_init(MachineState *machine)
{
    Sn2NodeTestState *st = SN2_NODE_TEST_MACHINE(machine);
    MemoryRegion *memory = get_system_memory();
    SGISN2Fabric *fabric = sgi_sn2_fabric_new(memory);
    g_auto(GStrv) nasids = g_strsplit(st->nasids ? st->nasids : "0:2:4", ":",
                                      -1);
    g_auto(GStrv) cpus = NULL;
    g_auto(GStrv) rams = g_strsplit(st->rams ? st->rams : "1:1:1:1", ":", -1);
    g_auto(GStrv) cables = g_strsplit(st->cables ? st->cables : "", ":", -1);
    unsigned nodes = g_strv_length(nasids), total = 0;
    DeviceState *devs[TEST_MAX_NODES] = { };
    unsigned ports[TEST_MAX_NODES] = { };
    DeviceState *l1 = NULL;

    if (nodes > TEST_MAX_NODES) {
        error_setg(&error_fatal, "x-sn2-node-test: at most %d nodes",
                   TEST_MAX_NODES);
    }
    /* Node 0 has the one processor qtest reaches memory through. */
    cpus = g_strsplit(st->cpus ? st->cpus : "1:0:0:0", ":",
                      -1);
    if (st->l1) {
        /* One brick L1 with a link for each of the first two nodes. */
        l1 = qdev_new(TYPE_SGI_L1_SN2);
        object_property_add_child(OBJECT(machine), "l1", OBJECT(l1));
        qdev_prop_set_uint32(l1, "links", 2);
        qdev_prop_set_uint32(l1, "brick-type", 0x35);
        qdev_prop_set_uint32(l1, "rack", 1);
        qdev_prop_set_uint32(l1, "bay", 1);
        qdev_realize_and_unref(l1, NULL, &error_fatal);
        qemu_register_resettable(OBJECT(l1));
    }
    for (unsigned k = 0; k < nodes; k++) {
        g_autofree char *name = g_strdup_printf("node%u", k);

        devs[k] = qdev_new(TYPE_SGI_SN2_NODE);
        object_property_add_child(OBJECT(machine), name, OBJECT(devs[k]));
    }
    /* Cables first: one not yet realized reads as down until the next reset. */
    for (unsigned c = 0; st->cables && cables[c]; c++) {
        g_auto(GStrv) ends = g_strsplit(cables[c], "-", -1);
        unsigned a = sn2_test_number(ends, 0, "cables");
        unsigned b = sn2_test_number(ends, 1, "cables");

        if (a >= nodes || b >= nodes) {
            error_setg(&error_fatal, "x-sn2-node-test: bad cables list");
        }
        sn2_test_add_cable(st, OBJECT(machine), devs, ports, c, a, b);
    }
    for (unsigned k = 0; k < nodes; k++) {
        DeviceState *dev = devs[k];
        SGISN2NodeState *node = SGI_SN2_NODE(dev);
        g_autofree char *ram = g_strdup_printf("x-sn2-node-test.ram%u", k);
        unsigned nr_cpus = sn2_test_number(cpus, k, "cpus");

        bool has_ram = sn2_test_number(rams, k, "rams");
        Object *hub;

        total += nr_cpus;
        if (has_ram) {
            memory_region_init_ram(&st->ram[k], NULL, ram, TEST_RAM_SIZE,
                                   &error_fatal);
        }
        qdev_prop_set_uint32(dev, "index", k);
        if (st->shub_type) {
            qdev_prop_set_string(dev, "shub-type", st->shub_type);
        }
        if (st->address_mode) {
            qdev_prop_set_uint8(dev, "address-mode", st->address_mode);
        }
        qdev_prop_set_uint32(dev, "nr-cpus", nr_cpus);
        qdev_prop_set_string(dev, "cpu-type", machine->cpu_type);
        if (has_ram) {
            object_property_set_link(OBJECT(dev), "ram", OBJECT(&st->ram[k]),
                                     &error_abort);
        }
        object_property_set_link(OBJECT(dev), "fabric", OBJECT(memory),
                                 &error_abort);
        qdev_prop_set_uint32(dev, "rack", 1);
        qdev_prop_set_uint32(dev, "bay", 1);
        qdev_prop_set_uint32(dev, "slab", k);
        if (l1 && k < 2) {
            object_property_set_link(OBJECT(dev), "l1", OBJECT(l1),
                                     &error_abort);
            qdev_prop_set_uint32(dev, "l1-link", k);
        }
        if (sn2_test_shub2(st)) {
            /* A SHub 2 resets to NASID 0; a test writes the node word. */
            uint32_t size = st->image_size ? st->image_size : TEST_IMAGE_SIZE;
            g_autofree uint8_t *image = g_malloc(size);

            for (uint64_t o = 0; o < size; o += 8) {
                stq_le_p(image + o, TEST_IMAGE_WORD(o));
            }
            sgi_sn2_node_set_prom_image(node, image, size);
            hub = object_resolve_path_component(OBJECT(node), "shub2");
        } else {
            /* The SHub's reset NASID, which a machine never sets. */
            hub = OBJECT(sgi_sn2_node_shub(node));
            object_property_set_uint(hub, "shub-id", SGI_SHUB_ID_DEFAULT |
                                     (uint64_t)sn2_test_number(nasids, k,
                                                               "nasids") << 32,
                                     &error_abort);
        }
        qdev_realize_and_unref(dev, NULL, &error_fatal);
        sgi_sn2_fabric_add_node(fabric, node);
        if (has_ram) {
            memory_region_init_alias(&st->ram_window[k], OBJECT(machine),
                                     "x-sn2-node-test.ram-window",
                                     &st->ram[k], 0, TEST_RAM_SIZE);
            memory_region_add_subregion(memory, TEST_RAM_WINDOW(k),
                                        &st->ram_window[k]);
        }
        memory_region_init_alias(&st->shub_window[k], OBJECT(machine),
                                 "x-sn2-node-test.shub-window",
                                 sysbus_mmio_get_region(SYS_BUS_DEVICE(hub),
                                                        0), 0,
                                 sn2_test_shub2(st) ? SGI_SHUB2_MMR_SIZE :
                                                      SGI_SHUB_MMR_SIZE);
        memory_region_add_subregion(memory, TEST_SHUB_WINDOW(k),
                                    &st->shub_window[k]);
    }
    if (total != machine->smp.cpus) {
        error_setg(&error_fatal, "x-sn2-node-test: cpus lists %u processors "
                   "but -smp is %u", total, machine->smp.cpus);
    }
}

static char *sn2_test_get_nasids(Object *obj, Error **errp)
{
    return g_strdup(SN2_NODE_TEST_MACHINE(obj)->nasids);
}

static void sn2_test_set_nasids(Object *obj, const char *value, Error **errp)
{
    Sn2NodeTestState *st = SN2_NODE_TEST_MACHINE(obj);

    g_free(st->nasids);
    st->nasids = g_strdup(value);
}

static char *sn2_test_get_rams(Object *obj, Error **errp)
{
    return g_strdup(SN2_NODE_TEST_MACHINE(obj)->rams);
}

static void sn2_test_set_rams(Object *obj, const char *value, Error **errp)
{
    Sn2NodeTestState *st = SN2_NODE_TEST_MACHINE(obj);

    g_free(st->rams);
    st->rams = g_strdup(value);
}

static char *sn2_test_get_cables(Object *obj, Error **errp)
{
    return g_strdup(SN2_NODE_TEST_MACHINE(obj)->cables);
}

static void sn2_test_set_cables(Object *obj, const char *value, Error **errp)
{
    Sn2NodeTestState *st = SN2_NODE_TEST_MACHINE(obj);

    g_free(st->cables);
    st->cables = g_strdup(value);
}

static char *sn2_test_get_cpus(Object *obj, Error **errp)
{
    return g_strdup(SN2_NODE_TEST_MACHINE(obj)->cpus);
}

static void sn2_test_set_cpus(Object *obj, const char *value, Error **errp)
{
    Sn2NodeTestState *st = SN2_NODE_TEST_MACHINE(obj);

    g_free(st->cpus);
    st->cpus = g_strdup(value);
}

static char *sn2_test_get_shub_type(Object *obj, Error **errp)
{
    return g_strdup(SN2_NODE_TEST_MACHINE(obj)->shub_type);
}

static void sn2_test_set_shub_type(Object *obj, const char *value,
                                   Error **errp)
{
    Sn2NodeTestState *st = SN2_NODE_TEST_MACHINE(obj);

    g_free(st->shub_type);
    st->shub_type = g_strdup(value);
}

static void sn2_test_instance_init(Object *obj)
{
    Sn2NodeTestState *st = SN2_NODE_TEST_MACHINE(obj);

    object_property_add_uint8_ptr(obj, "address-mode", &st->address_mode,
                                  OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "image-size", &st->image_size,
                                   OBJ_PROP_FLAG_READWRITE);
}

static bool sn2_test_get_l1(Object *obj, Error **errp)
{
    return SN2_NODE_TEST_MACHINE(obj)->l1;
}

static void sn2_test_set_l1(Object *obj, bool value, Error **errp)
{
    SN2_NODE_TEST_MACHINE(obj)->l1 = value;
}

static void sn2_test_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "SGI SN2 node builder test fixture";
    object_class_property_add_str(oc, "nasids", sn2_test_get_nasids,
                                  sn2_test_set_nasids);
    object_class_property_add_str(oc, "cpus", sn2_test_get_cpus,
                                  sn2_test_set_cpus);
    object_class_property_add_str(oc, "rams", sn2_test_get_rams,
                                  sn2_test_set_rams);
    object_class_property_add_str(oc, "cables", sn2_test_get_cables,
                                  sn2_test_set_cables);
    object_class_property_add_str(oc, "shub-type", sn2_test_get_shub_type,
                                  sn2_test_set_shub_type);
    object_class_property_add_bool(oc, "with-l1", sn2_test_get_l1,
                                   sn2_test_set_l1);
    mc->init = sn2_test_init;
    mc->default_cpu_type = "madison-1600-3m-ia64-cpu";
    mc->default_cpus = 1;
    mc->min_cpus = 1;
    mc->max_cpus = 8;
    mc->default_ram_size = 0;
    mc->no_floppy = true;
    mc->no_cdrom = true;
    mc->no_parallel = true;
    mc->no_serial = true;
}

static const TypeInfo sn2_test_type = {
    .name = TYPE_SN2_NODE_TEST_MACHINE,
    .parent = TYPE_MACHINE,
    .instance_size = sizeof(Sn2NodeTestState),
    .instance_init = sn2_test_instance_init,
    .class_init = sn2_test_class_init,
};

static void sn2_test_register_types(void)
{
    type_register_static(&sn2_test_type);
    type_register_static(&sn2_test_port_type);
}

type_init(sn2_test_register_types)
