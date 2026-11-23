/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * The memory claims of an SN2 machine: one alias of each node's RAM in the
 * shared space, at its NASID's cacheable address. Only derived state.
 */

#include "qemu/osdep.h"
#include "qemu/notify.h"
#include "system/memory.h"
#include "hw/ia64/sgi-sn2-fabric.h"
#include "hw/mips/sgi/net-cable.h"

typedef struct SGISN2CableWatch {
    Notifier notifier;
    SGISN2Fabric *fabric;
} SGISN2CableWatch;

typedef struct SGISN2Claim {
    SGISN2Fabric *fabric;
    SGISN2NodeState *node;
    MemoryRegion alias;
    Notifier notifier;
    SGISN2CableWatch cable[2];
} SGISN2Claim;

struct SGISN2Fabric {
    MemoryRegion *space;
    GPtrArray *claims;
};

static unsigned claim_nasid(const SGISN2Claim *c)
{
    return sgi_sn2_node_nasid(c->node);
}

/* Every cable down cuts a node off; a node with no cable is a lone node. */
static bool claim_cut_off(const SGISN2Claim *c)
{
    bool wired = false;

    for (unsigned i = 0; i < 2; i++) {
        SGINetCableState *cable = sgi_sn2_node_ni_cable(c->node, i);

        if (cable) {
            wired = true;
            if (sgi_net_cable_up(cable)) {
                return false;
            }
        }
    }
    return wired;
}

/*
 * Two nodes on one NASID would be ambiguous: neither claim answers. Nor does
 * a NASID the node's address mode has no bits for.
 */
static void sgi_sn2_fabric_render(SGISN2Fabric *f)
{
    memory_region_transaction_begin();
    for (unsigned i = 0; i < f->claims->len; i++) {
        SGISN2Claim *c = g_ptr_array_index(f->claims, i);
        bool unique = true;

        for (unsigned j = 0; j < f->claims->len; j++) {
            SGISN2Claim *other = g_ptr_array_index(f->claims, j);

            if (other != c && claim_nasid(other) == claim_nasid(c)) {
                unique = false;
            }
        }
        if (sgi_sn2_node_ram(c->node)) {
            memory_region_set_address(&c->alias, sgi_sn2_node_memory_address(
                                      c->node, claim_nasid(c)));
            memory_region_set_enabled(&c->alias, unique &&
                                      sgi_sn2_node_nasid_in_range(c->node) &&
                                      !claim_cut_off(c));
        }
    }
    memory_region_transaction_commit();
}

static void sgi_sn2_fabric_nasid_changed(Notifier *n, void *data)
{
    SGISN2Claim *c = container_of(n, SGISN2Claim, notifier);

    sgi_sn2_fabric_render(c->fabric);
}

static void sgi_sn2_fabric_cable_changed(Notifier *n, void *data)
{
    sgi_sn2_fabric_render(container_of(n, SGISN2CableWatch, notifier)->fabric);
}

SGISN2Fabric *sgi_sn2_fabric_new(MemoryRegion *space)
{
    SGISN2Fabric *f = g_new0(SGISN2Fabric, 1);

    f->space = space;
    f->claims = g_ptr_array_new();
    return f;
}

void sgi_sn2_fabric_add_node(SGISN2Fabric *f, SGISN2NodeState *node)
{
    SGISN2Claim *c = g_new0(SGISN2Claim, 1);
    MemoryRegion *ram = sgi_sn2_node_ram(node);

    c->fabric = f;
    c->node = node;
    if (ram) {
        memory_region_init_alias(&c->alias, OBJECT(node), "sgi-sn2-node.claim",
                                 ram, 0, memory_region_size(ram));
        memory_region_add_subregion(f->space, sgi_sn2_node_memory_address(
                                    node, claim_nasid(c)), &c->alias);
    }
    g_ptr_array_add(f->claims, c);
    c->notifier.notify = sgi_sn2_fabric_nasid_changed;
    sgi_sn2_node_add_nasid_notifier(node, &c->notifier);
    /* A cable going down or up, or loaded, can cut the node off or join it. */
    for (unsigned i = 0; i < 2; i++) {
        SGINetCableState *cable = sgi_sn2_node_ni_cable(node, i);

        if (cable) {
            c->cable[i].fabric = f;
            c->cable[i].notifier.notify = sgi_sn2_fabric_cable_changed;
            sgi_net_cable_add_change_notifier(cable, &c->cable[i].notifier);
        }
    }
    sgi_sn2_fabric_render(f);
}
