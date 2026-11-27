/* SPDX-License-Identifier: BSD-3-Clause */
/* Test hook: qom-set "purge" (va,ps,rid,alat) purges CPU 0. */
/* "init" N, "irq" N,vector and "reset" N act on CPU N. */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/cutils.h"
#include "qemu/module.h"
#include "hw/core/cpu.h"
#include "hw/core/qdev.h"
#include "hw/core/resettable.h"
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

/* Parse "N[,vector]": the CPU, and a vector when @vector is not NULL. */
static CPUState *cpu_and_vector(const char *value, uint64_t *vector,
                                Error **errp)
{
    g_auto(GStrv) f = g_strsplit(value, ",", 2);
    uint64_t n;

    if (qemu_strtou64(f[0], NULL, 0, &n) ||
        (vector && (!f[1] || qemu_strtou64(f[1], NULL, 0, vector))) ||
        !qemu_get_cpu(n)) {
        error_setg(errp, "expected a CPU%s", vector ? " and a vector" : "");
        return NULL;
    }
    return qemu_get_cpu(n);
}

static void init_set(Object *obj, const char *value, Error **errp)
{
    CPUState *cs = cpu_and_vector(value, NULL, errp);

    if (cs) {
        ia64_sapic_set_init(cs, 0);
    }
}

static void irq_set(Object *obj, const char *value, Error **errp)
{
    uint64_t vector;
    CPUState *cs = cpu_and_vector(value, &vector, errp);

    if (cs) {
        ia64_sapic_set_irq(cs, vector);
    }
}

static void reset_set(Object *obj, const char *value, Error **errp)
{
    CPUState *cs = cpu_and_vector(value, NULL, errp);

    if (cs) {
        resettable_reset(OBJECT(cs), RESET_TYPE_COLD);
    }
}

static void purge_init(Object *obj)
{
    object_property_add_str(obj, "purge", NULL, purge_set);
    object_property_add_str(obj, "init", NULL, init_set);
    object_property_add_str(obj, "irq", NULL, irq_set);
    object_property_add_str(obj, "reset", NULL, reset_set);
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
