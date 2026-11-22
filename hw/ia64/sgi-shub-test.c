/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * A machine with one SHub 1, one or two processors, a 16550 on the junk bus,
 * the PROM flash window and RAM for two nodes, for the device's qtests. It
 * is a test fixture, not an SGI machine.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "hw/core/boards.h"
#include "hw/core/cpu.h"
#include "hw/core/qdev-properties.h"
#include "qemu/notify.h"
#include "system/address-spaces.h"
#include "hw/ia64/sapic.h"
#include "hw/ia64/sgi-shub.h"
#include "hw/ia64/sgi-shub-uart.h"
#include "hw/ia64/sgi-shub-regs.h"
#include "hw/mips/sgi/net-cable.h"

#define TYPE_SHUB_TEST_MACHINE MACHINE_TYPE_NAME("x-shub1-test")

/* Node 0's RAM, and a peer's at NASID 2's cacheable address. */
#define TEST_RAM_SIZE 0x100000
#define TEST_PEER_NASID 2
#define TEST_PEER_RAM \
    (((uint64_t)TEST_PEER_NASID << SGI_SHUB_NASID_SHIFT) | \
     SGI_SHUB_CACHEABLE_BASE)
/* A PIC's upstream address: above the NASID space, so MMIO 2 misses it. */
#define TEST_PACKET_FACE (1ULL << 50)

typedef struct ShubTestState {
    MachineState parent_obj;

    char *slice_cpus;
    bool no_cpus;
    /* A second SHub at peer_nasid, its port peer_port on NI0's cable. */
    bool peer;
    uint32_t peer_port;
    uint32_t peer_nasid;
    /* The peer has a processor, on slice 0; peer2 adds a third SHub on NI1. */
    bool peer_cpu;
    bool peer2;
    MemoryRegion ram[3];
    Notifier nasid_notifier;
    uint32_t nasid_notified;
    uint32_t nasid_seen;
} ShubTestState;

OBJECT_DECLARE_SIMPLE_TYPE(ShubTestState, SHUB_TEST_MACHINE)

static void shub_test_nasid_changed(Notifier *n, void *data)
{
    ShubTestState *st = container_of(n, ShubTestState, nasid_notifier);

    st->nasid_notified++;
    st->nasid_seen = sgi_shub_nasid(data);
}

/* "slice-cpus": one character per slice, a CPU index or '-' for none. */
static void shub_test_link_slices(ShubTestState *st, DeviceState *dev,
                                  CPUState **cpus, unsigned count)
{
    for (unsigned slice = 0; st->slice_cpus && st->slice_cpus[slice] &&
         slice < 4; slice++) {
        g_autofree char *name = g_strdup_printf("slice%u-cpu", slice);
        unsigned cpu = st->slice_cpus[slice] - '0';

        if (st->slice_cpus[slice] != '-') {
            g_assert(cpu < count);
            object_property_set_link(OBJECT(dev), name, OBJECT(cpus[cpu]),
                                     &error_abort);
        }
    }
}

static char *shub_test_get_slice_cpus(Object *obj, Error **errp)
{
    return g_strdup(SHUB_TEST_MACHINE(obj)->slice_cpus);
}

static void shub_test_set_slice_cpus(Object *obj, const char *value,
                                     Error **errp)
{
    ShubTestState *st = SHUB_TEST_MACHINE(obj);

    g_free(st->slice_cpus);
    st->slice_cpus = g_strdup(value);
}

static bool shub_test_get_no_cpus(Object *obj, Error **errp)
{
    return SHUB_TEST_MACHINE(obj)->no_cpus;
}

static void shub_test_set_no_cpus(Object *obj, bool value, Error **errp)
{
    SHUB_TEST_MACHINE(obj)->no_cpus = value;
}

static bool shub_test_get_peer(Object *obj, Error **errp)
{
    return SHUB_TEST_MACHINE(obj)->peer;
}

static void shub_test_set_peer(Object *obj, bool value, Error **errp)
{
    SHUB_TEST_MACHINE(obj)->peer = value;
}

static bool shub_test_get_peer_cpu(Object *obj, Error **errp)
{
    return SHUB_TEST_MACHINE(obj)->peer_cpu;
}

static void shub_test_set_peer_cpu(Object *obj, bool value, Error **errp)
{
    SHUB_TEST_MACHINE(obj)->peer_cpu = value;
}

static bool shub_test_get_peer2(Object *obj, Error **errp)
{
    return SHUB_TEST_MACHINE(obj)->peer2;
}

static void shub_test_set_peer2(Object *obj, bool value, Error **errp)
{
    SHUB_TEST_MACHINE(obj)->peer2 = value;
}

/*
 * A SHub joined to the first one's NI @port by a cable, at its own port
 * @peer_port, with @cpu on slice 0 or none. It has no windows: only the
 * network reaches its registers.
 */
static DeviceState *shub_test_add_peer(ShubTestState *st, DeviceState *dev,
                                       MemoryRegion *memory, unsigned port,
                                       unsigned peer_port, CPUState *cpu)
{
    DeviceState *peer = qdev_new(TYPE_SGI_SHUB);
    DeviceState *cable = qdev_new(TYPE_SGI_NET_CABLE);

    object_property_add_child(OBJECT(st), port ? "peer2-shub" : "peer-shub",
                              OBJECT(peer));
    if (cpu) {
        object_property_set_link(OBJECT(peer), "slice0-cpu", OBJECT(cpu),
                                 &error_abort);
    } else {
        qdev_prop_set_bit(peer, "no-cpus", true);
    }
    qdev_prop_set_uint64(peer, "shub-id", SGI_SHUB_ID_DEFAULT |
                         (uint64_t)st->peer_nasid << SHUB_SHUB_ID_NASID_SHIFT);
    qdev_prop_set_uint64(peer, "scratch2-reset", 0x0411006c);
    object_property_set_link(OBJECT(peer), "dma-memory", OBJECT(memory),
                             &error_abort);
    /* A link is set by path, so the cable needs its place in the tree. */
    object_property_add_child(OBJECT(st), port ? "cable1" : "cable",
                              OBJECT(cable));
    sgi_net_cable_set_end(SGI_NET_CABLE(cable), 0, OBJECT(dev), port);
    sgi_net_cable_set_end(SGI_NET_CABLE(cable), 1, OBJECT(peer), peer_port);
    object_property_set_link(OBJECT(dev), port ? "ni1-cable" : "ni0-cable",
                             OBJECT(cable), &error_abort);
    object_property_set_link(OBJECT(peer),
                             peer_port ? "ni1-cable" : "ni0-cable",
                             OBJECT(cable), &error_abort);
    qdev_realize_and_unref(cable, NULL, &error_fatal);
    return peer;
}

/* As a node does: a mapped window re-renders when its NASID moves. */
static void shub_test_map_window(MemoryRegion *memory, DeviceState *shub)
{
    memory_region_add_subregion_overlap(memory, SGI_SHUB_GLOBAL_MMR_BASE,
        sysbus_mmio_get_region(SYS_BUS_DEVICE(shub), 1), -5);
}

static void shub_test_init(MachineState *machine)
{
    ShubTestState *st = SHUB_TEST_MACHINE(machine);
    MemoryRegion *memory = get_system_memory();
    DeviceState *dev = qdev_new(TYPE_SGI_SHUB);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);
    DeviceState *uart = qdev_new(TYPE_SGI_SHUB_UART);
    DeviceState *peer = NULL, *peer2 = NULL;
    CPUState *cpus[2];
    /* With peer-cpu the last processor is the peer's: slice 0, id 0x0200. */
    unsigned own = machine->smp.cpus - (st->peer_cpu ? 1 : 0);

    for (unsigned i = 0; i < machine->smp.cpus; i++) {
        /* Slice 2 per the SHub: the second processor's id is 0x0100. */
        cpus[i] = cpu_create(machine->cpu_type);
        ia64_cpu_set_sapic_id(cpus[i], i < own ? i << 8 : 0x200);
    }
    object_property_add_child(OBJECT(st), "shub", OBJECT(dev));
    shub_test_link_slices(st, dev, cpus, own);
    qdev_prop_set_bit(dev, "no-cpus", st->no_cpus);
    if (st->peer) {
        peer = shub_test_add_peer(st, dev, memory, 0, st->peer_port,
                                  own < machine->smp.cpus ? cpus[own] : NULL);
    }
    if (st->peer2) {
        peer2 = shub_test_add_peer(st, dev, memory, 1, 0, NULL);
    }
    st->nasid_notifier.notify = shub_test_nasid_changed;
    sgi_shub_add_nasid_notifier(SGI_SHUB(dev), &st->nasid_notifier);
    memory_region_init_ram(&st->ram[0], NULL, "shub-test.ram0",
                           TEST_RAM_SIZE, &error_fatal);
    memory_region_add_subregion(memory, SGI_SHUB_CACHEABLE_BASE, &st->ram[0]);
    memory_region_init_ram(&st->ram[1], NULL, "shub-test.ram1",
                           TEST_RAM_SIZE, &error_fatal);
    memory_region_add_subregion(memory, TEST_PEER_RAM, &st->ram[1]);
    /* Low RAM for guest probes: their constants fit an adds immediate. */
    memory_region_init_ram(&st->ram[2], NULL, "shub-test.ram2",
                           TEST_RAM_SIZE, &error_fatal);
    memory_region_add_subregion(memory, 0, &st->ram[2]);
    object_property_set_link(OBJECT(dev), "dma-memory", OBJECT(memory),
                             &error_abort);
    sysbus_realize_and_unref(sbd, &error_fatal);
    if (peer) {
        sysbus_realize_and_unref(SYS_BUS_DEVICE(peer), &error_fatal);
        sgi_shub_add_prom_flash(SGI_SHUB(peer), NULL, NULL, 0, &error_fatal);
        shub_test_map_window(memory, peer);
    }
    if (peer2) {
        sysbus_realize_and_unref(SYS_BUS_DEVICE(peer2), &error_fatal);
        shub_test_map_window(memory, peer2);
    }
    memory_region_add_subregion(memory, SGI_SHUB_LOCAL_MMR_BASE,
                                sysbus_mmio_get_region(sbd, 0));
    memory_region_add_subregion(memory, SGI_SHUB_GLOBAL_MMR_BASE,
                                sysbus_mmio_get_region(sbd, 1));
    memory_region_add_subregion_overlap(memory, 0,
                                        sysbus_mmio_get_region(sbd, 2), -2);
    qdev_prop_set_uint32(uart, "baudbase", 115200);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(uart), &error_fatal);
    sysbus_connect_irq(SYS_BUS_DEVICE(uart), 0,
                       qdev_get_gpio_in_named(dev, "uart-irq", 0));
    sgi_shub_map_junk_bus(SGI_SHUB(dev), 4,
                          sysbus_mmio_get_region(SYS_BUS_DEVICE(uart), 0),
                          &error_fatal);
    sgi_shub_add_prom_flash(SGI_SHUB(dev), NULL, NULL, 0, &error_fatal);
    memory_region_add_subregion(memory, TEST_PACKET_FACE,
                                sgi_shub_xio_packet_face(SGI_SHUB(dev)));
}

static void shub_test_instance_init(Object *obj)
{
    ShubTestState *st = SHUB_TEST_MACHINE(obj);

    st->peer_nasid = TEST_PEER_NASID;
    object_property_add_uint32_ptr(obj, "peer-port", &st->peer_port,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "peer-nasid", &st->peer_nasid,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "nasid-notified", &st->nasid_notified,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "nasid-seen", &st->nasid_seen,
                                   OBJ_PROP_FLAG_READ);
}

static void shub_test_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "SGI SHub 1 test fixture";
    object_class_property_add_str(oc, "slice-cpus", shub_test_get_slice_cpus,
                                  shub_test_set_slice_cpus);
    object_class_property_add_bool(oc, "no-cpus", shub_test_get_no_cpus,
                                   shub_test_set_no_cpus);
    object_class_property_add_bool(oc, "peer", shub_test_get_peer,
                                   shub_test_set_peer);
    object_class_property_add_bool(oc, "peer-cpu", shub_test_get_peer_cpu,
                                   shub_test_set_peer_cpu);
    object_class_property_add_bool(oc, "peer2", shub_test_get_peer2,
                                   shub_test_set_peer2);
    mc->init = shub_test_init;
    mc->default_cpu_type = "madison-1600-3m-ia64-cpu";
    mc->default_cpus = 1;
    mc->min_cpus = 1;
    mc->max_cpus = 2;
    mc->default_ram_size = 0;
    mc->no_floppy = true;
    mc->no_cdrom = true;
    mc->no_parallel = true;
    mc->no_serial = true;
}

static const TypeInfo shub_test_type = {
    .name = TYPE_SHUB_TEST_MACHINE,
    .parent = TYPE_MACHINE,
    .instance_size = sizeof(ShubTestState),
    .instance_init = shub_test_instance_init,
    .class_init = shub_test_class_init,
};

static void shub_test_register_types(void)
{
    type_register_static(&shub_test_type);
}

type_init(shub_test_register_types)
