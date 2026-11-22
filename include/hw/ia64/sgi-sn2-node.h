/* SPDX-License-Identifier: BSD-3-Clause */
/* An SN2 node: a SHub, its processors, memory, flash and junk-bus UART. */
#ifndef HW_IA64_SGI_SN2_NODE_H
#define HW_IA64_SGI_SN2_NODE_H

#include "hw/core/qdev.h"
#include "hw/ia64/sgi-shub.h"
#include "qom/object.h"

#define TYPE_SGI_SN2_NODE "sgi-sn2-node"
OBJECT_DECLARE_SIMPLE_TYPE(SGISN2NodeState, SGI_SN2_NODE)

/* The node's SHub; valid from instance init, so a board can set its inputs. */
SGIShubState *sgi_sn2_node_shub(SGISN2NodeState *node);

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
