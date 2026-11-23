/* SPDX-License-Identifier: BSD-3-Clause */
/* The NASID target interface; see the header for the contract. */

#include "qemu/osdep.h"
#include "hw/ia64/sgi-sn2-nasid-target.h"

/*
 * Shared by every NASID holder in the process, as the qtests and the machine
 * run one set of nodes. It starts at 1 so a map never built reads as stale.
 */
static uint64_t sgi_sn2_nasid_gen = 1;

void sgi_sn2_nasid_changed(void)
{
    sgi_sn2_nasid_gen++;
}

uint64_t sgi_sn2_nasid_generation(void)
{
    return sgi_sn2_nasid_gen;
}

static const TypeInfo sgi_sn2_nasid_target_types[] = {
    {
        .name = TYPE_SGI_SN2_NASID_TARGET,
        .parent = TYPE_INTERFACE,
        .class_size = sizeof(SGISn2NasidTargetClass),
    },
};

DEFINE_TYPES(sgi_sn2_nasid_target_types)
