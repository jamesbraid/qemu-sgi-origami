/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The Bedrock machine types. They differ only in catalogue data;
 * sn1-node.c owns Bedrock CPUs, L1, XBridge, PROM policy, and PCI population.
 */

#include "qemu/osdep.h"
#include "hw/core/boards.h"
#include "hw/mips/sgi/sn-machine.h"

static void sn1_machine_class_init(ObjectClass *oc, const void *data)
{
    MACHINE_CLASS(oc)->default_ram_id = "sn1.ram";
    sgi_machine_class_set_product(oc, data);
}

static void origin3200_class_init(ObjectClass *oc, const void *data)
{
    sn1_machine_class_init(oc, data);
    MACHINE_CLASS(oc)->alias = "origin3000";
}

#define SN1_MACHINE(type, family)               \
    {                                           \
        .name = MACHINE_TYPE_NAME(type),        \
        .parent = TYPE_SGI_SN_MACHINE,          \
        .class_init = sn1_machine_class_init,   \
        .class_data = family,                   \
    }

static const TypeInfo sn1_machine_types[] = {
    {
        .name = MACHINE_TYPE_NAME("origin3200"),
        .parent = TYPE_SGI_SN_MACHINE,
        .class_init = origin3200_class_init,
        .class_data = "origin3000",
    },
    SN1_MACHINE("origin3400", "origin3000"),
    SN1_MACHINE("origin3800", "origin3000"),
    SN1_MACHINE("origin3900", "origin3000"),
    SN1_MACHINE("onyx3000", "origin3000"),
    SN1_MACHINE("onyx3400", "origin3000"),
    SN1_MACHINE("origin300", "origin300"),
    SN1_MACHINE("origin350", "origin350"),
    SN1_MACHINE("onyx350", "onyx350"),
    SN1_MACHINE("onyx4", "onyx4"),
    SN1_MACHINE("onyx4-g2", "onyx4"),
    SN1_MACHINE("tezro", "tezro"),
    SN1_MACHINE("tezro-rack", "tezro"),
    SN1_MACHINE("fuel", "fuel"),
};

DEFINE_TYPES(sn1_machine_types)
