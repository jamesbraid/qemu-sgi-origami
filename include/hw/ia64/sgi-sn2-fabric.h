/* SPDX-License-Identifier: BSD-3-Clause */
/* The shared address space of an SN2 machine and its nodes' memory claims. */
#ifndef HW_IA64_SGI_SN2_FABRIC_H
#define HW_IA64_SGI_SN2_FABRIC_H

#include "hw/ia64/sgi-sn2-node.h"

typedef struct SGISN2Fabric SGISN2Fabric;

/* @space is the machine's shared address space, get_system_memory(). */
SGISN2Fabric *sgi_sn2_fabric_new(MemoryRegion *space);

/*
 * Claim a realized node's memory at its NASID's cacheable address. A claim
 * is on only while its NASID is unique, and follows every NASID change.
 */
void sgi_sn2_fabric_add_node(SGISN2Fabric *fabric, SGISN2NodeState *node);

#endif
