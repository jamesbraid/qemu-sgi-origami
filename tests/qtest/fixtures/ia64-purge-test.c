/* SPDX-License-Identifier: BSD-3-Clause */
/* Test hook: qom-set "purge" to "va,ps,rid,alat" purges CPU 0. */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/cutils.h"
#include "qemu/module.h"
#include "hw/core/cpu.h"
#include "hw/core/qdev.h"
#include "hw/ia64/sapic.h"

#define TYPE_IA64_PURGE_TEST "ia64-purge-test"

static void purge_set(Object *obj, const char *value, Error **errp)
{
    g_auto(GStrv) f = g_strsplit(value, ",", 4);
    CPUState *cs = qemu_get_cpu(0);
    uint64_t va, ps, rid, alat;

    if (!cs || g_strv_length(f) != 4 || qemu_strtou64(f[0], NULL, 0, &va) ||
        qemu_strtou64(f[1], NULL, 0, &ps) ||
        qemu_strtou64(f[2], NULL, 0, &rid) ||
        qemu_strtou64(f[3], NULL, 0, &alat)) {
        error_setg(errp, "expected va,ps,rid,alat and a CPU");
        return;
    }
    ia64_cpu_purge_tc(cs, va, ps, rid, alat);
}

static void purge_init(Object *obj)
{
    object_property_add_str(obj, "purge", NULL, purge_set);
}

static const TypeInfo purge_type = {
    .name = TYPE_IA64_PURGE_TEST,
    .parent = TYPE_DEVICE,
    .instance_init = purge_init,
};

static void purge_register_types(void)
{
    type_register_static(&purge_type);
}

type_init(purge_register_types)
