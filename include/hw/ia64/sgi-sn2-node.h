/* SPDX-License-Identifier: BSD-3-Clause */
/* An SN2 node: a SHub of either generation, its processors, memory, flash. */
#ifndef HW_IA64_SGI_SN2_NODE_H
#define HW_IA64_SGI_SN2_NODE_H

#include "hw/core/qdev.h"
#include "hw/ia64/sgi-shub.h"
#include "hw/ia64/sgi-shub2.h"
#include "qom/object.h"

#define TYPE_SGI_SN2_NODE "sgi-sn2-node"
OBJECT_DECLARE_SIMPLE_TYPE(SGISN2NodeState, SGI_SN2_NODE)

/*
 * The node's SHub 1, valid from instance init so a board can set its inputs,
 * or NULL for a node whose shub-type is sgi-shub2: callers that can see
 * either generation use the accessors below.
 */
SGIShubState *sgi_sn2_node_shub(SGISN2NodeState *node);

/*
 * The node's SHub of either generation, whose two sgi-net-port ports are NI0
 * and NI1. Valid once shub-type is set, so a cable can name it as an end.
 */
Object *sgi_sn2_node_net_port(SGISN2NodeState *node);

/* After realize: the NASID the node's SHub holds now. */
unsigned sgi_sn2_node_nasid(SGISN2NodeState *node);

/* @notifier runs after every NASID write, reset or load, as the SHub's does. */
void sgi_sn2_node_add_nasid_notifier(SGISN2NodeState *node,
                                     Notifier *notifier);

/* The cable on NUMAlink port @port (0 or 1), or NULL; set before realize. */
SGINetCableState *sgi_sn2_node_ni_cable(SGISN2NodeState *node, unsigned port);

/* After realize: whether the NASID fits the address mode's NASID bits. */
bool sgi_sn2_node_nasid_in_range(SGISN2NodeState *node);

/* After realize: the view the node's processors use as their root. */
MemoryRegion *sgi_sn2_node_view(SGISN2NodeState *node);

/* The node's memory, or NULL for a node without any. */
MemoryRegion *sgi_sn2_node_ram(SGISN2NodeState *node);

/* After realize: the cacheable address of node memory for @nasid. */
hwaddr sgi_sn2_node_memory_address(SGISN2NodeState *node, unsigned nasid);

/* The PROM image for a flash with no store, copied; before realize. */
void sgi_sn2_node_set_prom_image(SGISN2NodeState *node, const void *image,
                                 size_t len);

#endif
