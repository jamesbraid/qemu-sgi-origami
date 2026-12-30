/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * A machine with one SHub 2 and up to two processors, for the device's
 * qtests. It is a test fixture, not an SGI machine.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/cutils.h"
#include "chardev/char.h"
#include "hw/core/boards.h"
#include "hw/core/cpu.h"
#include "hw/core/qdev.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "migration/vmstate.h"
#include "qemu/notify.h"
#include "system/address-spaces.h"
#include "system/block-backend.h"
#include "system/blockdev.h"
#include "hw/ia64/sgi-shub2.h"

#define TYPE_SHUB2_TEST_MACHINE MACHINE_TYPE_NAME("x-shub2-test")

typedef struct Shub2TestState {
    MachineState parent_obj;

    char *slice_cpus;
    char *l1_chardev;
    bool migratable;
    uint8_t address_mode;
    Notifier nasid_notifier;
    uint32_t nasid_notified;
    uint32_t nasid_seen;
    uint32_t probe_result;
} Shub2TestState;

OBJECT_DECLARE_SIMPLE_TYPE(Shub2TestState, SHUB2_TEST_MACHINE)

static void shub2_test_nasid_changed(Notifier *n, void *data)
{
    Shub2TestState *st = container_of(n, Shub2TestState, nasid_notifier);

    st->nasid_notified++;
    st->nasid_seen = sgi_shub2_nasid(data);
}

/* "slice-cpus": one character per slice, a CPU index or '-' for none. */
static void shub2_test_link_slices(Shub2TestState *st, DeviceState *dev,
                                   CPUState **cpus, unsigned count)
{
    for (unsigned slice = 0; st->slice_cpus && st->slice_cpus[slice] &&
         slice < 2; slice++) {
        g_autofree char *name = g_strdup_printf("slice%u-cpu", slice);
        unsigned cpu = st->slice_cpus[slice] - '0';

        if (st->slice_cpus[slice] != '-') {
            g_assert(cpu < count);
            object_property_set_link(OBJECT(dev), name, OBJECT(cpus[cpu]),
                                     &error_abort);
        }
    }
}

static char *shub2_test_get_slice_cpus(Object *obj, Error **errp)
{
    return g_strdup(SHUB2_TEST_MACHINE(obj)->slice_cpus);
}

static void shub2_test_set_slice_cpus(Object *obj, const char *value,
                                      Error **errp)
{
    Shub2TestState *st = SHUB2_TEST_MACHINE(obj);

    g_free(st->slice_cpus);
    st->slice_cpus = g_strdup(value);
}

/* "l1-chardev": the id of the -chardev the SHub 2's L1 link uses. */
static char *shub2_test_get_l1_chardev(Object *obj, Error **errp)
{
    return g_strdup(SHUB2_TEST_MACHINE(obj)->l1_chardev);
}

static void shub2_test_set_l1_chardev(Object *obj, const char *value,
                                      Error **errp)
{
    Shub2TestState *st = SHUB2_TEST_MACHINE(obj);

    g_free(st->l1_chardev);
    st->l1_chardev = g_strdup(value);
}

/* "migratable": drop the processor's unmigratable state, so the SHub 2 can. */
static bool shub2_test_get_migratable(Object *obj, Error **errp)
{
    return SHUB2_TEST_MACHINE(obj)->migratable;
}

static void shub2_test_set_migratable(Object *obj, bool value, Error **errp)
{
    SHUB2_TEST_MACHINE(obj)->migratable = value;
}

/*
 * "probe": "r|w,address,size[,value]". Does the access and keeps its
 * MemTxResult in "probe-result", which a qtest read cannot show.
 */
static void shub2_test_set_probe(Object *obj, const char *value, Error **errp)
{
    Shub2TestState *st = SHUB2_TEST_MACHINE(obj);
    g_auto(GStrv) f = g_strsplit(value, ",", 4);
    uint64_t addr, size, data = 0;
    uint8_t buf[8];

    if (g_strv_length(f) < 3 || qemu_strtou64(f[1], NULL, 0, &addr) ||
        qemu_strtou64(f[2], NULL, 0, &size) || size < 1 || size > 8 ||
        (f[3] && qemu_strtou64(f[3], NULL, 0, &data))) {
        error_setg(errp, "bad probe '%s'", value);
        return;
    }
    if (f[0][0] == 'w') {
        stn_le_p(buf, size, data);
        st->probe_result = address_space_write(&address_space_memory, addr,
                                               MEMTXATTRS_UNSPECIFIED, buf,
                                               size);
    } else {
        st->probe_result = address_space_read(&address_space_memory, addr,
                                              MEMTXATTRS_UNSPECIFIED, buf,
                                              size);
    }
}

static void shub2_test_init(MachineState *machine)
{
    Shub2TestState *st = SHUB2_TEST_MACHINE(machine);
    MemoryRegion *memory = get_system_memory();
    DeviceState *dev = qdev_new(TYPE_SGI_SHUB2);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);
    DriveInfo *flash = drive_get(IF_PFLASH, 0, 0);
    CPUState *cpus[2];

    for (unsigned i = 0; i < machine->smp.cpus; i++) {
        cpus[i] = cpu_create(machine->cpu_type);
        if (st->migratable) {
            vmstate_unregister(VMSTATE_IF(cpus[i]),
                               qdev_get_vmsd(DEVICE(cpus[i])), cpus[i]);
        }
    }
    object_property_add_child(OBJECT(st), "shub", OBJECT(dev));
    shub2_test_link_slices(st, dev, cpus, machine->smp.cpus);
    if (flash) {
        qdev_prop_set_drive_err(dev, "flash", blk_by_legacy_dinfo(flash),
                                &error_fatal);
    }
    qdev_prop_set_uint8(dev, "address-mode", st->address_mode);
    if (st->l1_chardev) {
        Chardev *chr = qemu_chr_find(st->l1_chardev);

        if (!chr) {
            error_setg(&error_fatal, "no chardev '%s'", st->l1_chardev);
        }
        qdev_prop_set_chr(dev, "chardev", chr);
    }
    st->nasid_notifier.notify = shub2_test_nasid_changed;
    sgi_shub2_add_nasid_notifier(SGI_SHUB2(dev), &st->nasid_notifier);
    sysbus_realize_and_unref(sbd, &error_fatal);
    /* The device moves its global window itself when the NASID changes. */
    memory_region_add_subregion(memory, SGI_SHUB2_LOCAL_MMR_BASE,
                                sysbus_mmio_get_region(sbd, 0));
    memory_region_add_subregion(memory, SGI_SHUB2_GLOBAL_MMR_BASE,
                                sysbus_mmio_get_region(sbd, 1));
}

static void shub2_test_instance_init(Object *obj)
{
    Shub2TestState *st = SHUB2_TEST_MACHINE(obj);

    object_property_add_uint8_ptr(obj, "address-mode", &st->address_mode,
                                  OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "nasid-notified", &st->nasid_notified,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "nasid-seen", &st->nasid_seen,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "probe-result", &st->probe_result,
                                   OBJ_PROP_FLAG_READ);
}

static void shub2_test_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "SGI SHub 2 test fixture";
    object_class_property_add_str(oc, "slice-cpus", shub2_test_get_slice_cpus,
                                  shub2_test_set_slice_cpus);
    object_class_property_add_str(oc, "l1-chardev",
                                  shub2_test_get_l1_chardev,
                                  shub2_test_set_l1_chardev);
    object_class_property_add_bool(oc, "migratable", shub2_test_get_migratable,
                                   shub2_test_set_migratable);
    object_class_property_add_str(oc, "probe", NULL, shub2_test_set_probe);
    mc->init = shub2_test_init;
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

static const TypeInfo shub2_test_type = {
    .name = TYPE_SHUB2_TEST_MACHINE,
    .parent = TYPE_MACHINE,
    .instance_size = sizeof(Shub2TestState),
    .instance_init = shub2_test_instance_init,
    .class_init = shub2_test_class_init,
};

static void shub2_test_register_types(void)
{
    type_register_static(&shub2_test_type);
}

type_init(shub2_test_register_types)
