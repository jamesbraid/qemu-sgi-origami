/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Validate machine endpoints, resolve a machine selection to the catalogue
 * topology it builds, and project structural population views.
 */
#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qapi/util.h"
#include "qemu/cutils.h"
#include "qemu/keyval.h"
#include "qobject/qdict.h"
#include "hw/mips/sgi/sgi-machines.h"
#include "hw/nvram/sgi-elsc-nvram.h"

/* The @index'th element of a QAPI list, which the caller has range-checked. */
#define SGI_MODEL_NTH(list, index) ({                                  \
    typeof_strip_qual(list) nth_ = (list);                              \
    for (size_t i_ = 0; i_ < (index); i_++) {                           \
        nth_ = nth_->next;                                              \
    }                                                                   \
    nth_->value;                                                        \
})

static bool sgi_model_check_xio_cables(const SGIModelTopology *t,
                                       Error **errp);

bool sgi_model_check_runtime_endpoints(const SGIModelTopology *t, Error **errp)
{
    const SGIModelIoAssemblyList *entry;
    const SGIModelCableList *link;
    size_t peers = QAPI_LIST_LENGTH(t->io_peers);
    size_t nodes = QAPI_LIST_LENGTH(t->nodes);
    size_t modules = QAPI_LIST_LENGTH(t->modules);
    size_t controllers = QAPI_LIST_LENGTH(t->controllers);
    size_t routers = QAPI_LIST_LENGTH(t->routers);
    const SGIModelRouterList *router;
    bool vbrick = false, g2brick = false;
    g_autofree bool *router_ports = g_new0(bool, MAX(routers * 8, 1));
    g_autofree bool *assigned = g_new0(bool, MAX(peers, 1));
    g_autofree bool *connected = g_new0(bool, MAX(peers, 1));
    g_autofree bool *node_connected = g_new0(bool, MAX(nodes, 1));

    if (!sgi_model_check_xio_cables(t, errp)) {
        return false;
    }
    for (const SGIModelIoBoardList *board = t->io_boards; board;
         board = board->next) {
        vbrick |= board->value->populated &&
                  board->value->preset == SGI_MODEL_IO_BOARD_PRESET_VBRICK;
    }
    for (const SGIModelControllerList *c = t->controllers; c; c = c->next) {
        g2brick |= c->value->l1 && c->value->l1->has_profile &&
                   c->value->l1->profile == SGI_MODEL_L1_PROFILE_G2BRICK;
    }
    for (const SGIModelNodeList *n = t->nodes; n; n = n->next) {
        const SGIModelNode *node = n->value;

        if (!node->has_option_intx_map) {
            continue;
        }
        /*
         * The catalogue generator admits a map only on the topology whose
         * product layer authors one; here it must still fit the board.
         */
        if (node->asic_kind != SGI_MODEL_ASIC_KIND_BEDROCK ||
            QAPI_LIST_LENGTH(node->option_intx_map) != 8) {
            error_setg(errp, "compute option INTx map requires a Bedrock "
                       "board and eight head inputs");
            return false;
        }
        for (const uint8List *pin = node->option_intx_map; pin;
             pin = pin->next) {
            if (pin->value >= 8) {
                error_setg(errp, "compute option INTx map has no head input %u",
                           pin->value);
                return false;
            }
        }
    }

    if (t->generation == SGI_MODEL_GENERATION_SN1) {
        for (link = t->cables; link; link = link->next) {
            for (const SGIModelLinkEndList *end_entry = link->value->ends;
                 end_entry; end_entry = end_entry->next) {
                const SGIModelLinkEnd *end = end_entry->value;

                if (end->kind != SGI_MODEL_LINK_END_KIND_NODE) {
                    continue;
                }
                if (end->index >= nodes || end->port ||
                    node_connected[end->index]) {
                    goto unsupported;
                }
                node_connected[end->index] = true;
            }
        }
    }

    if (!peers && !t->io_assemblies && !t->l1_management &&
        !(t->generation == SGI_MODEL_GENERATION_SN1 && routers)) {
        const SGIModelModuleList *module;

        for (module = t->modules; module; module = module->next) {
            if (module->value->io_peers) {
                goto unsupported;
            }
        }
        for (link = t->cables; link; link = link->next) {
            const SGIModelLinkEndList *end;

            for (end = link->value->ends; end; end = end->next) {
                if (end->value->kind == SGI_MODEL_LINK_END_KIND_IO_PEER) {
                    goto unsupported;
                }
            }
        }
        return true;
    }
    /*
     * An I/O peer, the V-brick or a G2 brick needs the L1 management
     * registry; SN1 routers alone are built without one.
     */
    if (t->generation != SGI_MODEL_GENERATION_SN1 ||
        (routers && nodes < 2) ||
        QAPI_LIST_LENGTH(t->io_assemblies) != peers ||
        (t->l1_management ?
         (!peers && !vbrick && !g2brick) ||
         QAPI_LIST_LENGTH(t->l1_management->owners) != controllers :
         peers || vbrick || g2brick)) {
        goto unsupported;
    }
    for (router = t->routers; router; router = router->next) {
        const SGIModelRouter *r = router->value;
        const SGIModelModule *module;
        const SGIModelController *controller;
        bool cx;

        if (r->part != 0x3017 || r->revision != 1 || r->chip_inputs ||
            r->module_index >= modules) {
            goto unsupported;
        }
        module = SGI_MODEL_NTH(t->modules, r->module_index);
        if (module->io_peers || module->controller_index < 0 ||
            module->controller_index >= controllers) {
            goto unsupported;
        }
        controller = SGI_MODEL_NTH(t->controllers, module->controller_index);
        /*
         * A Cx-brick's router sits in the brick with its nodes, and its one
         * L1 is the brick's; any other router has a brick of its own.
         */
        cx = controller->has_profile &&
             controller->profile == SGI_MODEL_MODULE_L1_PROFILE_CX_BRICK;
        if ((module->nodes && !cx) ||
            controller->kind != SGI_MODEL_CONTROLLER_KIND_L1 ||
            controller->module_index != r->module_index ||
            (controller->l1 && !cx)) {
            goto unsupported;
        }
        for (const SGIModelRouterList *other = t->routers; other != router;
             other = other->next) {
            if (other->value->module_index == r->module_index) {
                goto unsupported;
            }
        }
    }
    for (entry = t->io_assemblies; entry; entry = entry->next) {
        const SGIModelIoAssembly *a = entry->value;
        const SGIModelIoPeer *peer;
        const SGIModelModule *module;
        const SGIModelController *controller;
        const uint8List *port, *other_port;
        const SGIModelIoAssemblyList *other;
        const uint8List *pin;

        if (a->version != 1 ||
            a->kind != SGI_MODEL_IO_ASSEMBLY_KIND_ORIGIN300_PCI_EXPANSION ||
            a->peer_index >= peers || assigned[a->peer_index] ||
            a->module_index >= modules || a->controller_index >= controllers ||
            a->placement < nodes || a->placement >= 128 ||
            a->initial_node_number >= 128 || a->bedrock_revision != 2 ||
            a->xbridge_revision != 2 || !a->controller_profile ||
            strcmp(a->controller_profile, "pci-expansion") ||
            a->has_main_power != a->has_initial_main_power ||
            (a->has_main_power &&
             a->main_power != SGI_MODEL_MAIN_POWER_FUNCTIONAL_EXPERIMENT) ||
            (a->has_configuration_storage &&
             (!a->has_main_power ||
              a->configuration_storage !=
                  SGI_MODEL_CONFIGURATION_STORAGE_BEDROCK_FLASH_EXPERIMENT)) ||
            (a->bic_identity & 0xf000) != 0xc000 ||
            QAPI_LIST_LENGTH(a->head_ports) != 4 ||
            (a->has_intx_map && QAPI_LIST_LENGTH(a->intx_map) != 48)) {
            goto unsupported;
        }
        peer = SGI_MODEL_NTH(t->io_peers, a->peer_index);
        module = SGI_MODEL_NTH(t->modules, a->module_index);
        controller = SGI_MODEL_NTH(t->controllers, a->controller_index);
        if (peer->asic_kind != SGI_MODEL_ASIC_KIND_BEDROCK ||
            peer->module_index != a->module_index || module->nodes ||
            QAPI_LIST_LENGTH(module->io_peers) != 1 ||
            module->io_peers->value != a->peer_index ||
            module->controller_index != a->controller_index ||
            controller->kind != SGI_MODEL_CONTROLLER_KIND_L1 ||
            controller->module_index != a->module_index) {
            goto unsupported;
        }
        if (a->has_power_command_issuer) {
            const SGIModelController *issuer;
            const SGIModelModule *issuer_module;

            if (!a->has_main_power || a->power_command_issuer >= controllers) {
                goto unsupported;
            }
            issuer = SGI_MODEL_NTH(t->controllers, a->power_command_issuer);
            if (issuer->kind != SGI_MODEL_CONTROLLER_KIND_L1 ||
                issuer->module_index >= modules) {
                goto unsupported;
            }
            issuer_module = SGI_MODEL_NTH(t->modules, issuer->module_index);
            if (!issuer_module->nodes ||
                issuer_module->controller_index != a->power_command_issuer) {
                goto unsupported;
            }
        }
        for (other = t->io_assemblies; other != entry; other = other->next) {
            if (other->value->placement == a->placement ||
                other->value->module_index == a->module_index ||
                other->value->controller_index == a->controller_index ||
                (a->has_power_command_issuer &&
                 other->value->has_power_command_issuer &&
                 other->value->power_command_issuer ==
                 a->power_command_issuer)) {
                goto unsupported;
            }
        }
        for (port = a->head_ports; port; port = port->next) {
            if (port->value != 8 && port->value != 9 &&
                port->value != 12 && port->value != 13) {
                goto unsupported;
            }
            for (other_port = a->head_ports; other_port != port;
                 other_port = other_port->next) {
                if (other_port->value == port->value) {
                    goto unsupported;
                }
            }
        }
        for (pin = a->intx_map; pin; pin = pin->next) {
            if (pin->value >= 8) {
                goto unsupported;
            }
        }
        assigned[a->peer_index] = true;
    }
    for (link = t->cables; link; link = link->next) {
        const SGIModelLinkEnd *ends[2];

        if (QAPI_LIST_LENGTH(link->value->ends) != 2) {
            goto unsupported;
        }
        ends[0] = link->value->ends->value;
        ends[1] = link->value->ends->next->value;
        for (unsigned side = 0; side < 2; side++) {
            const SGIModelLinkEnd *end = ends[side];
            const SGIModelLinkEnd *other = ends[side ^ 1];

            switch (end->kind) {
            case SGI_MODEL_LINK_END_KIND_NODE:
                break;
            case SGI_MODEL_LINK_END_KIND_IO_PEER:
                if (end->index >= peers || end->port || connected[end->index] ||
                    (other->kind != SGI_MODEL_LINK_END_KIND_NODE &&
                     other->kind != SGI_MODEL_LINK_END_KIND_ROUTER)) {
                    goto unsupported;
                }
                if (other->kind == SGI_MODEL_LINK_END_KIND_ROUTER &&
                    (other->port < 2 || other->port > 5)) {
                    goto unsupported;
                }
                connected[end->index] = true;
                break;
            case SGI_MODEL_LINK_END_KIND_ROUTER:
                if (end->index >= routers || end->port < 1 || end->port > 8 ||
                    router_ports[end->index * 8 + end->port - 1]) {
                    goto unsupported;
                }
                router_ports[end->index * 8 + end->port - 1] = true;
                break;
            default:
                goto unsupported;
            }
        }
    }
    for (size_t i = 0; i < peers; i++) {
        if (!connected[i]) {
            goto unsupported;
        }
    }
    return true;

unsupported:
    error_setg(errp, "topology '%s' has an unsupported runtime endpoint "
               "configuration", t->name);
    return false;
}

/*
 * The position each chassis-wide list entry takes among the entries a
 * row keeps, or -1 for one it leaves out; false, with @errp set, for a
 * row naming an entry twice or out of range.
 */
static bool sgi_model_position_map(const uint32List *kept, int *map,
                                   size_t total, const char *what,
                                   const char *topology, Error **errp)
{
    const uint32List *entry;
    int next = 0;
    size_t i;

    for (i = 0; i < total; i++) {
        map[i] = -1;
    }
    for (entry = kept; entry; entry = entry->next) {
        if (entry->value >= total || map[entry->value] >= 0) {
            error_setg(errp, "topology '%s' names %s %u twice or out of "
                       "range in a node-population row", topology, what,
                       entry->value);
            return false;
        }
        map[entry->value] = next++;
    }
    return true;
}

static bool sgi_model_kept(const int *map, size_t total, int64_t index)
{
    return index >= 0 && (uint64_t)index < total && map[index] >= 0;
}

/*
 * Whether each of @t's xio_attachments is its node's own host entry: a
 * Crossbow-attached node's first entry is, and any later one places one
 * of io_boards[] (the rule sgi_machine_index_xio_attachments applies).
 */
static bool *sgi_model_host_attachments(const SGIModelTopology *t,
                                        size_t node_total)
{
    size_t total = QAPI_LIST_LENGTH(t->xio_attachments);
    bool *host = g_new0(bool, total ? total : 1);
    g_autofree bool *seen = g_new0(bool, node_total ? node_total : 1);
    const SGIModelXioAttachmentList *entry;
    size_t i = 0;

    for (entry = t->xio_attachments; entry; entry = entry->next, i++) {
        uint32_t node = entry->value->node_index;

        if (entry->value->crossbar_index >= 0 && node < node_total &&
            !seen[node]) {
            seen[node] = true;
            host[i] = true;
        }
    }
    return host;
}

/*
 * For each of @t's xio_attachments that places one of io_boards[] (every
 * entry @host does not mark), that board's position in io_boards[], or -1.
 */
static int *sgi_model_attachment_boards(const SGIModelTopology *t,
                                        const bool *host)
{
    size_t total = QAPI_LIST_LENGTH(t->xio_attachments);
    int *board = g_new(int, total ? total : 1);
    int next = 0;

    for (size_t i = 0; i < total; i++) {
        board[i] = host[i] ? -1 : next++;
    }
    return board;
}

/*
 * Whether io_boards[] entry @index is a KONA pipe record: a graphics slot
 * the machine fits only when a pipe claims it, which a row whose node
 * board does not fit leaves out, as it leaves out an empty XIO slot.
 */
static bool sgi_model_pipe_record(const SGIModelTopology *t, int index)
{
    const SGIModelIoBoardList *entry = t->io_boards;

    for (; entry && index > 0; index--) {
        entry = entry->next;
    }
    return index == 0 && entry &&
           entry->value->preset == SGI_MODEL_IO_BOARD_PRESET_KONA;
}

/* Whether @end's index fits the list its kind names in @t. */
static bool sgi_model_xio_end_valid(const SGIModelTopology *t,
                                    const SGIModelXioEnd *end)
{
    switch (end->kind) {
    case SGI_MODEL_XIO_END_KIND_NODE:
        return !end->has_port && end->index < QAPI_LIST_LENGTH(t->nodes);
    case SGI_MODEL_XIO_END_KIND_CROSSBAR:
        return end->has_port && end->index < QAPI_LIST_LENGTH(t->crossbars);
    case SGI_MODEL_XIO_END_KIND_IO_BOARD:
        return !end->has_port && end->index < QAPI_LIST_LENGTH(t->io_boards);
    default:
        return false;
    }
}

/* Every XIO cable has two ends, each in range for its kind. */
static bool sgi_model_check_xio_cables(const SGIModelTopology *t,
                                       Error **errp)
{
    const SGIModelXioCableList *cable;

    for (cable = t->xio_cables; cable; cable = cable->next) {
        const SGIModelXioEndList *end;

        if (QAPI_LIST_LENGTH(cable->value->ends) != 2) {
            error_setg(errp, "topology '%s' XIO cable '%s' does not have "
                       "two ends", t->name, cable->value->name);
            return false;
        }
        for (end = cable->value->ends; end; end = end->next) {
            if (!sgi_model_xio_end_valid(t, end->value)) {
                error_setg(errp, "topology '%s' XIO cable '%s' names an end "
                           "out of range or with a port its kind does not "
                           "take", t->name, cable->value->name);
                return false;
            }
        }
    }
    return true;
}

/*
 * Whether @end survives a view that keeps nodes, crossbars and boards by
 * @node_map, @crossbar_map and @board_map; NULL @board_map keeps no board.
 */
static bool sgi_model_xio_end_kept(const SGIModelTopology *t,
                                   const SGIModelXioEnd *end,
                                   const int *node_map,
                                   const int *crossbar_map,
                                   const int *board_map)
{
    switch (end->kind) {
    case SGI_MODEL_XIO_END_KIND_NODE:
        return sgi_model_kept(node_map, QAPI_LIST_LENGTH(t->nodes),
                              end->index);
    case SGI_MODEL_XIO_END_KIND_CROSSBAR:
        return sgi_model_kept(crossbar_map, QAPI_LIST_LENGTH(t->crossbars),
                              end->index);
    case SGI_MODEL_XIO_END_KIND_IO_BOARD:
        return board_map &&
               sgi_model_kept(board_map, QAPI_LIST_LENGTH(t->io_boards),
                              end->index);
    default:
        return false;
    }
}

/*
 * Keep each crossbar an XIO cable joins to a kept node, directly or
 * through other cabled crossbars, as a Crossbow a kept node's Hub
 * reaches is kept. A crossbar marked here gets a non-negative entry
 * before renumbering.
 */
static void sgi_model_keep_cabled_crossbars(const SGIModelTopology *t,
                                            const int *node_map,
                                            int *crossbar_map)
{
    bool changed;

    do {
        const SGIModelXioCableList *cable;

        changed = false;
        for (cable = t->xio_cables; cable; cable = cable->next) {
            const SGIModelXioEnd *ends[2] = {
                cable->value->ends->value,
                cable->value->ends->next->value,
            };

            for (unsigned side = 0; side < 2; side++) {
                const SGIModelXioEnd *peer = ends[side ^ 1];

                if (ends[side]->kind != SGI_MODEL_XIO_END_KIND_CROSSBAR ||
                    crossbar_map[ends[side]->index] >= 0) {
                    continue;
                }
                if ((peer->kind == SGI_MODEL_XIO_END_KIND_NODE ||
                     peer->kind == SGI_MODEL_XIO_END_KIND_CROSSBAR) &&
                    sgi_model_xio_end_kept(t, peer, node_map, crossbar_map,
                                           NULL)) {
                    crossbar_map[ends[side]->index] = 0;
                    changed = true;
                }
            }
        }
    } while (changed);
}

/*
 * Checks everything sgi_model_build_view relies on before it allocates
 * anything, so the build itself cannot fail half way: every index a kept
 * record holds must survive renumbering.
 */
static bool sgi_model_check_row(const SGIModelTopology *t,
                                const SGIModelNodePopulation *row,
                                const int *node_map, const int *router_map,
                                const int *crossbar_map, const bool *host,
                                Error **errp)
{
    size_t node_total = QAPI_LIST_LENGTH(t->nodes);
    size_t router_total = QAPI_LIST_LENGTH(t->routers);
    size_t peer_total = QAPI_LIST_LENGTH(t->io_peers);
    size_t crossbar_total = QAPI_LIST_LENGTH(t->crossbars);
    size_t cable_total = QAPI_LIST_LENGTH(t->cables);
    size_t slot_total = QAPI_LIST_LENGTH(t->xio_slots);
    size_t attachment_total = QAPI_LIST_LENGTH(t->xio_attachments);
    size_t pci_host_total = QAPI_LIST_LENGTH(t->pci_host_bridges);
    const SGIModelXioAttachmentList *attachment;
    const SGIModelPciHostBridgeList *pci_host;
    const SGIModelIoBoardList *io_board;
    const SGIModelPopulationSlotList *usable;
    const uint32List *cable;
    g_autofree bool *pci_host_attachment =
        g_new0(bool, attachment_total ? attachment_total : 1);
    g_autofree int *boards = sgi_model_attachment_boards(t, host);
    size_t i;

    for (cable = row->cables; cable; cable = cable->next) {
        const SGIModelLinkEndList *end;

        if (cable->value >= cable_total) {
            error_setg(errp, "topology '%s' names cable %u out of range in a "
                       "node-population row", t->name, cable->value);
            return false;
        }
        for (end = SGI_MODEL_NTH(t->cables, cable->value)->ends; end;
             end = end->next) {
            bool kept;
            const char *kind;

            switch (end->value->kind) {
            case SGI_MODEL_LINK_END_KIND_NODE:
                kept = sgi_model_kept(node_map, node_total, end->value->index);
                kind = "node";
                break;
            case SGI_MODEL_LINK_END_KIND_ROUTER:
                kept = sgi_model_kept(router_map, router_total,
                                      end->value->index);
                kind = "Router";
                break;
            case SGI_MODEL_LINK_END_KIND_IO_PEER:
                kept = end->value->index < peer_total;
                kind = "I/O peer";
                break;
            default:
                kept = false;
                kind = "supported endpoint";
                break;
            }
            if (!kept) {
                error_setg(errp, "topology '%s' fits cable %u without the "
                           "%s at one of its ends", t->name, cable->value,
                           kind);
                return false;
            }
        }
    }
    for (pci_host = t->pci_host_bridges; pci_host;
         pci_host = pci_host->next) {
        uint32_t index = pci_host->value->xio_attachment_index;

        if (index >= attachment_total) {
            error_setg(errp, "topology '%s' gives PCI host '%s' an XIO "
                       "attachment index out of range", t->name,
                       pci_host->value->id);
            return false;
        }
        if (pci_host_attachment[index]) {
            error_setg(errp, "topology '%s' assigns XIO attachment %u to "
                       "more than one PCI host", t->name, index);
            return false;
        }
        pci_host_attachment[index] = true;
    }
    for (attachment = t->xio_attachments, i = 0; attachment;
         attachment = attachment->next, i++) {
        const SGIModelXioAttachment *a = attachment->value;

        if (host[i] || pci_host_attachment[i] ||
            sgi_model_pipe_record(t, boards[i])) {
            continue;
        }
        if (!sgi_model_kept(node_map, node_total, a->node_index) ||
            (a->crossbar_index >= 0 &&
             !sgi_model_kept(crossbar_map, crossbar_total,
                             a->crossbar_index))) {
            error_setg(errp, "topology '%s': an I/O board needs node %u, "
                       "which a node-population row leaves out", t->name,
                       a->node_index);
            return false;
        }
    }
    for (usable = row->xio_slots; usable; usable = usable->next) {
        const SGIModelXioSlot *slot;

        if (usable->value->slot >= slot_total) {
            error_setg(errp, "topology '%s' names XIO slot %u out of range "
                       "in a node-population row", t->name,
                       usable->value->slot);
            return false;
        }
        slot = SGI_MODEL_NTH(t->xio_slots, usable->value->slot);
        if (!sgi_model_kept(node_map, node_total,
                            usable->value->controlling_node) ||
            !sgi_model_kept(crossbar_map, crossbar_total,
                            slot->crossbar_index)) {
            error_setg(errp, "topology '%s' gives XIO slot %s to a node its "
                       "row does not fit, or on a Crossbow none reaches",
                       t->name, slot->label);
            return false;
        }
    }
    for (io_board = t->io_boards; io_board; io_board = io_board->next) {
        if (io_board->value->has_pci_host_index &&
            io_board->value->pci_host_index >= pci_host_total) {
            error_setg(errp, "topology '%s' gives I/O board '%s' a PCI host "
                       "index out of range", t->name, io_board->value->id);
            return false;
        }
    }
    if (!sgi_model_kept(node_map, node_total, t->console)) {
        error_setg(errp, "topology '%s' leaves out its console node in a "
                   "node-population row", t->name);
        return false;
    }
    return true;
}

/*
 * The view shares every record it keeps unchanged with the catalogue
 * (nodes, Routers, Crossbows, boards, controllers) and copies only those
 * whose indices it renumbers. Views live as long as the catalogue, so
 * nothing here is ever freed.
 */
static SGIModelTopology *sgi_model_build_view(const SGIModelTopology *t,
                                              const SGIModelNodePopulation *row,
                                              Error **errp)
{
    size_t node_total = QAPI_LIST_LENGTH(t->nodes);
    size_t router_total = QAPI_LIST_LENGTH(t->routers);
    size_t crossbar_total = QAPI_LIST_LENGTH(t->crossbars);
    size_t attachment_total = QAPI_LIST_LENGTH(t->xio_attachments);
    size_t pci_host_total = QAPI_LIST_LENGTH(t->pci_host_bridges);
    g_autofree int *node_map = g_new(int, node_total ? node_total : 1);
    g_autofree int *router_map = g_new(int, router_total ? router_total : 1);
    g_autofree int *crossbar_map =
        g_new(int, crossbar_total ? crossbar_total : 1);
    g_autofree int *attachment_map =
        g_new(int, attachment_total ? attachment_total : 1);
    g_autofree int *pci_host_map =
        g_new(int, pci_host_total ? pci_host_total : 1);
    size_t board_total = QAPI_LIST_LENGTH(t->io_boards);
    g_autofree int *board_map = g_new(int, board_total ? board_total : 1);
    g_autofree bool *host = NULL;
    const SGIModelXioAttachmentList *attachment;
    const SGIModelPciHostBridgeList *pci_host;
    const SGIModelIoBoardList *io_board;
    const SGIModelPopulationSlotList *usable;
    const SGIModelModuleList *module;
    const SGIModelRouterList *router;
    const SGIModelCrossbarList *crossbar;
    const uint32List *entry;
    SGIModelTopology *view;
    SGIModelNodePopulation *own;
    size_t i;
    int next;

    if (t->io_peers) {
        size_t cable_total = QAPI_LIST_LENGTH(t->cables);
        g_autofree int *cable_map = g_new(int, cable_total ? cable_total : 1);

        if (QAPI_LIST_LENGTH(row->nodes) != node_total ||
            QAPI_LIST_LENGTH(row->routers) != router_total ||
            QAPI_LIST_LENGTH(row->cables) != cable_total) {
            error_setg(errp, "topology '%s' with I/O peers requires its "
                       "complete population", t->name);
            return NULL;
        }
        if (!sgi_model_position_map(row->cables, cable_map, cable_total,
                                    "cable", t->name, errp)) {
            return NULL;
        }
    }
    if (!sgi_model_position_map(row->nodes, node_map, node_total, "node",
                                t->name, errp) ||
        !sgi_model_position_map(row->routers, router_map, router_total,
                                "router", t->name, errp) ||
        !sgi_model_check_xio_cables(t, errp)) {
        return NULL;
    }
    host = sgi_model_host_attachments(t, node_total);
    /*
     * A Crossbow stays only while a fitted node board's Hub reaches it:
     * with none, nothing can address it, and its widgets are
     * unreachable anyway.
     */
    for (i = 0; i < crossbar_total; i++) {
        crossbar_map[i] = -1;
    }
    for (i = 0; i < attachment_total; i++) {
        attachment_map[i] = -1;
    }
    for (i = 0; i < pci_host_total; i++) {
        pci_host_map[i] = -1;
    }
    for (attachment = t->xio_attachments, i = 0; attachment;
         attachment = attachment->next, i++) {
        const SGIModelXioAttachment *a = attachment->value;

        if (host[i] && sgi_model_kept(node_map, node_total, a->node_index) &&
            a->crossbar_index < crossbar_total) {
            crossbar_map[a->crossbar_index] = 0;
        }
    }
    sgi_model_keep_cabled_crossbars(t, node_map, crossbar_map);
    for (i = 0, next = 0; i < crossbar_total; i++) {
        if (crossbar_map[i] >= 0) {
            crossbar_map[i] = next++;
        }
    }
    if (!sgi_model_check_row(t, row, node_map, router_map, crossbar_map, host,
                             errp)) {
        return NULL;
    }

    view = g_new0(SGIModelTopology, 1);
    view->name = t->name;
    view->product = t->product;
    view->generation = t->generation;
    view->description = t->description;
    view->has_pci_host_bridges = t->has_pci_host_bridges;
    view->controllers = t->controllers;
    view->has_io_peers = t->has_io_peers;
    view->io_peers = t->io_peers;
    view->has_io_assemblies = t->has_io_assemblies;
    view->io_assemblies = t->io_assemblies;
    view->l1_management = t->l1_management;
    view->has_l1_peer_links = t->has_l1_peer_links;
    view->l1_peer_links = t->l1_peer_links;
    view->ip27_firmware = t->ip27_firmware;
    view->ip35_firmware = t->ip35_firmware;
    view->has_processor_options = t->has_processor_options;
    view->processor_options = t->processor_options;
    view->graphics = t->graphics;
    view->ip53_runtime = t->ip53_runtime;
    view->has_machine_default = t->has_machine_default;
    view->machine_default = t->machine_default;
    view->board = t->board;
    view->console = node_map[t->console];
    view->junk_uart = sgi_model_kept(node_map, node_total, t->junk_uart) ?
                      node_map[t->junk_uart] : -1;

    {
        SGIModelNodeList **tail = &view->nodes;

        /* Node boards in the row's fill order, n1 first. */
        for (entry = row->nodes; entry; entry = entry->next) {
            QAPI_LIST_APPEND(tail, SGI_MODEL_NTH(t->nodes, entry->value));
        }
    }
    {
        SGIModelRouterList **tail = &view->routers;

        for (router = t->routers, i = 0; router; router = router->next, i++) {
            if (router_map[i] >= 0) {
                QAPI_LIST_APPEND(tail, router->value);
            }
        }
    }
    {
        SGIModelCrossbarList **tail = &view->crossbars;

        for (crossbar = t->crossbars, i = 0; crossbar;
             crossbar = crossbar->next, i++) {
            if (crossbar_map[i] >= 0) {
                QAPI_LIST_APPEND(tail, crossbar->value);
            }
        }
    }
    {
        SGIModelModuleList **tail = &view->modules;

        for (module = t->modules; module; module = module->next) {
            SGIModelModule *copy = g_memdup2(module->value, sizeof(*copy));
            uint32List **node_tail = &copy->nodes;

            copy->nodes = NULL;
            for (entry = module->value->nodes; entry; entry = entry->next) {
                if (sgi_model_kept(node_map, node_total, entry->value)) {
                    QAPI_LIST_APPEND(node_tail, node_map[entry->value]);
                }
            }
            QAPI_LIST_APPEND(tail, copy);
        }
    }
    {
        SGIModelCableList **tail = &view->cables;

        for (entry = row->cables; entry; entry = entry->next) {
            const SGIModelCable *cable = SGI_MODEL_NTH(t->cables, entry->value);
            SGIModelCable *copy = g_memdup2(cable, sizeof(*copy));
            SGIModelLinkEndList **end_tail = &copy->ends;
            const SGIModelLinkEndList *end;

            copy->ends = NULL;
            for (end = cable->ends; end; end = end->next) {
                SGIModelLinkEnd *renumbered = g_memdup2(end->value,
                                                        sizeof(*renumbered));

                if (renumbered->kind == SGI_MODEL_LINK_END_KIND_NODE) {
                    renumbered->index = node_map[renumbered->index];
                } else if (renumbered->kind == SGI_MODEL_LINK_END_KIND_ROUTER) {
                    renumbered->index = router_map[renumbered->index];
                }
                QAPI_LIST_APPEND(end_tail, renumbered);
            }
            QAPI_LIST_APPEND(tail, copy);
        }
    }
    {
        SGIModelXioAttachmentList **tail = &view->xio_attachments;

        for (attachment = t->xio_attachments, i = 0; attachment;
             attachment = attachment->next, i++) {
            SGIModelXioAttachment *copy;

            if (!sgi_model_kept(node_map, node_total,
                                attachment->value->node_index)) {
                /* An absent node board's own host link: not present. */
                continue;
            }
            copy = g_memdup2(attachment->value, sizeof(*copy));
            copy->node_index = node_map[copy->node_index];
            if (copy->crossbar_index >= 0) {
                copy->crossbar_index = crossbar_map[copy->crossbar_index];
            }
            attachment_map[i] = QAPI_LIST_LENGTH(view->xio_attachments);
            QAPI_LIST_APPEND(tail, copy);
        }
    }
    {
        SGIModelPciHostBridgeList **tail = &view->pci_host_bridges;

        for (pci_host = t->pci_host_bridges, i = 0; pci_host;
             pci_host = pci_host->next, i++) {
            int new_attachment = attachment_map[
                pci_host->value->xio_attachment_index];
            SGIModelPciHostBridge *copy;

            if (new_attachment < 0) {
                continue;
            }
            pci_host_map[i] = QAPI_LIST_LENGTH(view->pci_host_bridges);
            if (new_attachment == pci_host->value->xio_attachment_index) {
                QAPI_LIST_APPEND(tail, pci_host->value);
            } else {
                copy = g_memdup2(pci_host->value, sizeof(*copy));
                copy->xio_attachment_index = new_attachment;
                QAPI_LIST_APPEND(tail, copy);
            }
        }
    }
    {
        SGIModelIoBoardList **tail = &view->io_boards;
        g_autofree int *boards = sgi_model_attachment_boards(t, host);
        g_autofree bool *absent = g_new0(bool, board_total ? board_total : 1);

        /* A pipe record whose node the row leaves out goes with its node. */
        for (i = 0; i < attachment_total; i++) {
            if (boards[i] >= 0 && (size_t)boards[i] < board_total &&
                attachment_map[i] < 0 && sgi_model_pipe_record(t, boards[i])) {
                absent[boards[i]] = true;
            }
        }
        for (io_board = t->io_boards, i = 0; io_board;
             io_board = io_board->next, i++) {
            SGIModelIoBoard *copy;

            board_map[i] = -1;
            if (absent[i]) {
                continue;
            }
            if (io_board->value->has_pci_host_index &&
                pci_host_map[io_board->value->pci_host_index] < 0) {
                continue;
            }
            board_map[i] = QAPI_LIST_LENGTH(view->io_boards);
            if (!io_board->value->has_pci_host_index) {
                QAPI_LIST_APPEND(tail, io_board->value);
                continue;
            }
            if (pci_host_map[io_board->value->pci_host_index] ==
                io_board->value->pci_host_index) {
                QAPI_LIST_APPEND(tail, io_board->value);
            } else {
                copy = g_memdup2(io_board->value, sizeof(*copy));
                copy->pci_host_index =
                    pci_host_map[io_board->value->pci_host_index];
                QAPI_LIST_APPEND(tail, copy);
            }
        }
    }
    {
        SGIModelXioCableList **tail = &view->xio_cables;
        const SGIModelXioCableList *cable;

        /*
         * A cable to a node board, crossbar or board the row leaves out
         * is not present, as that node board's own host link is not.
         */
        for (cable = t->xio_cables; cable; cable = cable->next) {
            const SGIModelXioEndList *end;
            SGIModelXioEndList **end_tail;
            SGIModelXioCable *copy;
            bool kept = true;

            for (end = cable->value->ends; end; end = end->next) {
                kept &= sgi_model_xio_end_kept(t, end->value, node_map,
                                               crossbar_map, board_map);
            }
            if (!kept) {
                continue;
            }
            copy = g_memdup2(cable->value, sizeof(*copy));
            copy->ends = NULL;
            end_tail = &copy->ends;
            for (end = cable->value->ends; end; end = end->next) {
                SGIModelXioEnd *renumbered =
                    g_memdup2(end->value, sizeof(*renumbered));

                switch (renumbered->kind) {
                case SGI_MODEL_XIO_END_KIND_NODE:
                    renumbered->index = node_map[renumbered->index];
                    break;
                case SGI_MODEL_XIO_END_KIND_CROSSBAR:
                    renumbered->index = crossbar_map[renumbered->index];
                    break;
                default:
                    renumbered->index = board_map[renumbered->index];
                    break;
                }
                QAPI_LIST_APPEND(end_tail, renumbered);
            }
            QAPI_LIST_APPEND(tail, copy);
        }
        view->has_xio_cables = t->has_xio_cables;
    }
    {
        SGIModelXioSlotList **tail = &view->xio_slots;

        for (usable = row->xio_slots; usable; usable = usable->next) {
            SGIModelXioSlot *copy =
                g_memdup2(SGI_MODEL_NTH(t->xio_slots, usable->value->slot),
                          sizeof(*copy));

            copy->controlling_node = node_map[usable->value->controlling_node];
            copy->crossbar_index = crossbar_map[copy->crossbar_index];
            QAPI_LIST_APPEND(tail, copy);
        }
    }

    /* The view's own one row, in its own positions. */
    own = g_new0(SGIModelNodePopulation, 1);
    {
        uint32List **tail = &own->nodes;

        for (i = 0; i < QAPI_LIST_LENGTH(row->nodes); i++) {
            QAPI_LIST_APPEND(tail, i);
        }
        tail = &own->routers;
        for (i = 0; i < QAPI_LIST_LENGTH(row->routers); i++) {
            QAPI_LIST_APPEND(tail, i);
        }
        tail = &own->cables;
        for (i = 0; i < QAPI_LIST_LENGTH(row->cables); i++) {
            QAPI_LIST_APPEND(tail, i);
        }
    }
    {
        SGIModelPopulationSlotList **tail = &own->xio_slots;
        const SGIModelXioSlotList *kept;

        for (kept = view->xio_slots, i = 0; kept; kept = kept->next, i++) {
            SGIModelPopulationSlot *place = g_new0(SGIModelPopulationSlot, 1);

            place->slot = i;
            place->controlling_node = kept->value->controlling_node;
            QAPI_LIST_APPEND(tail, place);
        }
    }
    own->supported_cpu_populations = row->supported_cpu_populations;
    own->grade = row->grade;
    QAPI_LIST_PREPEND(view->node_populations, own);
    return view;
}

const SGIModelTopology *sgi_model_population_view(
    const SGIModelTopology *t, const SGIModelNodePopulation *row,
    Error **errp)
{
    static GHashTable *views;
    SGIModelTopology *view;

    if (!views) {
        views = g_hash_table_new(NULL, NULL);
    }
    view = g_hash_table_lookup(views, row);
    if (!view) {
        view = sgi_model_build_view(t, row, errp);
        if (!view) {
            return NULL;
        }
        g_hash_table_insert(views, (gpointer)row, view);
    }
    return view;
}

const SGIModelNodePopulation *sgi_model_find_population(
    const SGIModelTopology *t, unsigned int nodes)
{
    const SGIModelNodePopulationList *entry;

    for (entry = t->node_populations; entry; entry = entry->next) {
        if (QAPI_LIST_LENGTH(entry->value->nodes) == nodes) {
            return entry->value;
        }
    }
    return NULL;
}

const SGIModelNodePopulation *sgi_model_default_population(
    const SGIModelTopology *t)
{
    const SGIModelNodePopulationList *entry;
    const SGIModelNodePopulation *largest = NULL;

    for (entry = t->node_populations; entry; entry = entry->next) {
        if (!largest || QAPI_LIST_LENGTH(entry->value->nodes) >
                        QAPI_LIST_LENGTH(largest->nodes)) {
            largest = entry->value;
        }
    }
    return largest;
}

/*
 * A topology belongs to the product its catalogue record names, or, for a
 * hand-built record, the product its name starts with. The Origin 3200
 * topology belongs to the origin3000 machine, which its name does not
 * start with.
 */
bool sgi_model_topology_matches_product(const SGIModelTopology *t,
                                        const char *product)
{
    size_t len = strlen(product);
    size_t name_len = strlen(t->name);

    if (t->product && !strcmp(t->product, product)) {
        return true;
    }
    return name_len >= len && !strncmp(t->name, product, len) &&
           (t->name[len] == '\0' || t->name[len] == '-');
}

const SGIModelTopology *sgi_model_product_topology(
    const SGIMachines *machines, const char *product, const char *name)
{
    const SGIModelTopologyList *entry;

    for (entry = machines->topologies; entry; entry = entry->next) {
        if (!strcmp(entry->value->name, name)) {
            return sgi_model_topology_matches_product(entry->value, product) ?
                   entry->value : NULL;
        }
    }
    return NULL;
}

/* "1, 2, 3 or 4": a chassis's accepted node counts, for a refusal. */
static char *sgi_model_accepted_node_counts(const SGIModelTopology *t)
{
    GString *out = g_string_new(NULL);
    const SGIModelNodePopulationList *entry;

    for (entry = t->node_populations; entry; entry = entry->next) {
        if (out->len) {
            g_string_append(out, entry->next ? ", " : " or ");
        }
        g_string_append_printf(out, "%zu",
                               QAPI_LIST_LENGTH(entry->value->nodes));
    }
    return g_string_free(out, false);
}

const SGIModelTopology *sgi_model_resolve_population(
    const SGIModelTopology *chassis, unsigned int nodes, Error **errp)
{
    const SGIModelNodePopulation *row;

    if (!sgi_model_check_runtime_endpoints(chassis, errp)) {
        return NULL;
    }
    row = nodes ? sgi_model_find_population(chassis, nodes) :
        sgi_model_default_population(chassis);
    if (!row) {
        g_autofree char *counts = sgi_model_accepted_node_counts(chassis);

        error_setg(errp, "topology '%s' fits %s node board%s, not %u",
                   chassis->name, counts,
                   g_str_equal(counts, "1") ? "" : "s", nodes);
        return NULL;
    }
    if (row->grade == SGI_MODEL_EVIDENCE_GRADE_UNKNOWN) {
        size_t count = QAPI_LIST_LENGTH(row->nodes);

        error_setg(errp, "topology '%s' with %zu node board%s rests on "
                   "evidence that does not settle its wiring; it is not "
                   "built", chassis->name, count, count == 1 ? "" : "s");
        return NULL;
    }
    return sgi_model_population_view(chassis, row, errp);
}

const SGIModelProcessorOption *sgi_model_find_processor_option(
    const SGIModelTopology *t, const char *id, Error **errp)
{
    const SGIModelProcessorOptionList *entry;
    GString *ids;

    for (entry = t->processor_options; entry; entry = entry->next) {
        if (g_str_equal(entry->value->assembly->id, id)) {
            return entry->value;
        }
    }
    if (!t->processor_options) {
        error_setg(errp, "topology '%s' offers no processor choice", t->name);
        return NULL;
    }
    ids = g_string_new(NULL);
    for (entry = t->processor_options; entry; entry = entry->next) {
        g_string_append_printf(ids, "%s%s", ids->len ? ", " : "",
                               entry->value->assembly->id);
    }
    error_setg(errp, "topology '%s' offers no processor '%s'; it offers %s",
               t->name, id, ids->str);
    g_string_free(ids, true);
    return NULL;
}

/*
 * A node whose fitted processors @option replaces: every slot that holds
 * one gets the option's assembly, so the board's slots stay as wired.
 */
static SGIModelNode *sgi_model_fit_node(const SGIModelNode *node,
                                        const SGIModelProcessorOption *option)
{
    SGIModelProcessor *fitted = option->assembly;
    SGIModelNode *copy = g_memdup2(node, sizeof(*node));
    SGIModelCpuSlotList **tail;
    const SGIModelCpuSlotList *entry;

    /* A C-brick's PIMM sets the board identity its Bedrock reports. */
    if (option->has_board_id_word && node->bedrock) {
        copy->bedrock = g_memdup2(node->bedrock, sizeof(*node->bedrock));
        copy->bedrock->has_board_id_word = true;
        copy->bedrock->board_id_word = option->board_id_word;
    }
    copy->cpu_slots = NULL;
    tail = &copy->cpu_slots;
    for (entry = node->cpu_slots; entry; entry = entry->next) {
        SGIModelCpuSlot *slot = g_memdup2(entry->value, sizeof(*slot));

        if (slot->assembly) {
            slot->assembly = fitted;
        }
        QAPI_LIST_APPEND(tail, slot);
    }
    return copy;
}

const SGIModelTopology *sgi_model_fit_processor_option(
    const SGIModelTopology *view, const SGIModelProcessorOption *option)
{
    SGIModelTopology *fitted = g_memdup2(view, sizeof(*view));
    SGIModelProcessor *assembly = option->assembly;
    const SGIModelNodeList *node;
    const SGIModelControllerList *controller;
    SGIModelNodeList **node_tail = &fitted->nodes;
    SGIModelControllerList **controller_tail = &fitted->controllers;

    fitted->nodes = NULL;
    for (node = view->nodes; node; node = node->next) {
        const SGIModelCpuSlotList *slot = node->value->cpu_slots;
        bool replaced = false;

        for (; slot; slot = slot->next) {
            replaced |= slot->value->assembly != NULL;
        }
        QAPI_LIST_APPEND(node_tail, replaced ?
                         sgi_model_fit_node(node->value, option) :
                         node->value);
    }

    if (option->has_firmware_word && view->ip35_firmware) {
        SGIModelIp35FirmwareConfig *firmware =
            g_memdup2(view->ip35_firmware, sizeof(*firmware));

        firmware->cpu_mode_word = option->firmware_word;
        fitted->ip35_firmware = firmware;
    }

    /* An L1's CPU context repeats the flash word and the processor clock. */
    fitted->controllers = NULL;
    for (controller = view->controllers; controller;
         controller = controller->next) {
        SGIModelController *copy = controller->value;

        if (copy->l1 && copy->l1->cpu_context) {
            SGIModelL1CPUContext *context =
                g_memdup2(copy->l1->cpu_context, sizeof(*context));

            copy = g_memdup2(copy, sizeof(*copy));
            copy->l1 = g_memdup2(copy->l1, sizeof(*copy->l1));
            copy->l1->cpu_context = context;
            if (option->has_firmware_word) {
                context->cpu_mode_word = option->firmware_word;
            }
            context->cpu_clock_hz = assembly->clock_hz;
        }
        QAPI_LIST_APPEND(controller_tail, copy);
    }

    if (option->node_board && view->ip53_runtime) {
        SGIModelIp53Runtime *runtime =
            g_memdup2(view->ip53_runtime, sizeof(*runtime));
        const SGIModelIp53NodeBoardList *board;
        SGIModelIp53NodeBoardList **board_tail = &runtime->node_boards;

        runtime->has_node_boards = true;
        runtime->node_boards = NULL;
        for (board = view->ip53_runtime->node_boards; board;
             board = board->next) {
            QAPI_LIST_APPEND(board_tail,
                             board->value->processors ==
                             option->node_board->processors ?
                             option->node_board : board->value);
        }
        fitted->ip53_runtime = runtime;
    }
    return fitted;
}

/* The topology @product builds with no topology=, as its offerings name. */
static const char *sgi_model_offered_default(const SGIMachines *machines,
                                             const char *product)
{
    const SGIModelOfferingList *entry;

    for (entry = machines->offerings; entry; entry = entry->next) {
        if (g_str_equal(entry->value->product, product)) {
            return entry->value->default_topology;
        }
    }
    return NULL;
}

/* Whether @offering's per-node CPU counts are @text's ("4:2"). */
static bool sgi_model_offering_has_population(
    const SGIModelOffering *offering, const char *text)
{
    const uint32List *count;
    const char *at = text;

    for (count = offering->cpus_per_node; count; count = count->next) {
        const char *end;
        uint64_t value;

        if (qemu_strtou64(at, &end, 10, &value) < 0 ||
            value != count->value ||
            (count->next ? *end != ':' : *end != '\0')) {
            return false;
        }
        at = count->next ? end + 1 : end;
    }
    return true;
}

const SGIModelOffering *sgi_model_resolve_options(const SGIMachines *machines,
                                                  const char *options,
                                                  Error **errp)
{
    g_autoptr(QDict) args = keyval_parse(options, "type", NULL, errp);
    const SGIModelOfferingList *entry;
    const SGIModelTopology *chassis, *view;
    const QDictEntry *option;
    const char *product, *name, *nodes_text, *processor;
    const char *population;
    uint64_t nodes = 0;

    if (!args) {
        return NULL;
    }
    for (option = qdict_first(args); option;
         option = qdict_next(args, option)) {
        const char *key = qdict_entry_key(option);

        if (!g_str_equal(key, "type") && !g_str_equal(key, "topology") &&
            !g_str_equal(key, "nodes") && !g_str_equal(key, "processor") &&
            !g_str_equal(key, "population")) {
            error_setg(errp, "machine option '%s' is not part of a "
                       "catalogue selection; give only the machine, "
                       "topology=, nodes=, population= or processor=", key);
            return NULL;
        }
    }
    product = qdict_get_try_str(args, "type");
    if (!product) {
        error_setg(errp, "no machine named in '%s'", options);
        return NULL;
    }
    name = qdict_get_try_str(args, "topology");
    if (!name) {
        name = sgi_model_offered_default(machines, product);
        if (!name) {
            error_setg(errp, "unknown machine '%s'", product);
            return NULL;
        }
    }
    nodes_text = qdict_get_try_str(args, "nodes");
    if (nodes_text &&
        (qemu_strtou64(nodes_text, NULL, 10, &nodes) < 0 || !nodes ||
         nodes > UINT32_MAX)) {
        error_setg(errp, "nodes must be a node board count, not '%s'",
                   nodes_text);
        return NULL;
    }
    chassis = sgi_model_product_topology(machines, product, name);
    if (!chassis) {
        error_setg(errp, "%s has no topology '%s'", product, name);
        return NULL;
    }
    population = qdict_get_try_str(args, "population");
    if (!population && qdict_haskey(args, "population")) {
        error_setg(errp, "population must be a string");
        return NULL;
    }
    view = sgi_model_resolve_population(chassis, nodes, errp);
    if (!view) {
        return NULL;
    }
    processor = qdict_get_try_str(args, "processor");
    if (processor) {
        if (!sgi_model_find_processor_option(view, processor, errp)) {
            return NULL;
        }
    } else {
        processor = view->nodes->value->cpu_slots->value->assembly->id;
    }
    for (entry = machines->offerings; entry; entry = entry->next) {
        const SGIModelOffering *offering = entry->value;

        if (g_str_equal(offering->product, product) &&
            g_str_equal(offering->topology, chassis->name) &&
            offering->nodes == QAPI_LIST_LENGTH(view->nodes) &&
            g_str_equal(offering->processor->id, processor) &&
            (!population ||
             sgi_model_offering_has_population(offering, population))) {
            return offering;
        }
    }
    error_setg(errp, "topology '%s' with %zu node board%s is not offered",
               chassis->name, QAPI_LIST_LENGTH(view->nodes),
               QAPI_LIST_LENGTH(view->nodes) == 1 ? "" : "s");
    return NULL;
}

bool sgi_model_io_board_has_io_flash(const SGIModelIoBoard *board)
{
    switch (board->preset) {
    case SGI_MODEL_IO_BOARD_PRESET_IO6:
    case SGI_MODEL_IO_BOARD_PRESET_IO6G:
    case SGI_MODEL_IO_BOARD_PRESET_GIGACHANNEL:
        return true;
    default:
        return false;
    }
}

/*
 * A selected system Timekeeper, or a base I/O design whose IOC3 is fitted
 * (and so carries the board's Timekeeper); an add-in card's IOC3 has none.
 */
bool sgi_model_io_board_has_nvram(const SGIModelIoBoard *board)
{
    if (board->system_timekeeper) {
        return true;
    }
    switch (board->preset) {
    case SGI_MODEL_IO_BOARD_PRESET_IP29_IO:
    case SGI_MODEL_IO_BOARD_PRESET_IP29_IO_CROSSTOWN:
    case SGI_MODEL_IO_BOARD_PRESET_IO6:
    case SGI_MODEL_IO_BOARD_PRESET_IO6G:
    case SGI_MODEL_IO_BOARD_PRESET_IO8:
    case SGI_MODEL_IO_BOARD_PRESET_IO9:
        return board->has_ioc3_serial;
    default:
        return false;
    }
}

/* Whether @module's controller is a listed Origin 2000-family MSC. */
static bool sgi_model_module_has_msc(const SGIModelTopology *t,
                                     const SGIModelModule *module)
{
    return module->controller_index >= 0 &&
           (size_t)module->controller_index <
           QAPI_LIST_LENGTH(t->controllers) &&
           SGI_MODEL_NTH(t->controllers, module->controller_index)->kind ==
           SGI_MODEL_CONTROLLER_KIND_MSC;
}

bool sgi_model_module_has_nvram(const SGIModelTopology *t,
                                const SGIModelModule *module)
{
    size_t nodes = QAPI_LIST_LENGTH(t->nodes);
    const uint32List *entry;

    if (sgi_model_module_has_msc(t, module)) {
        return true;
    }
    for (entry = module->nodes; entry; entry = entry->next) {
        const SGIModelNode *node;

        if (entry->value >= nodes) {
            continue;
        }
        node = SGI_MODEL_NTH(t->nodes, entry->value);
        if (node->identity && node->identity->system_controller) {
            return true;
        }
    }
    return false;
}

unsigned int sgi_model_module_nvram_index(const SGIModelTopology *t,
                                          const SGIModelModule *module)
{
    const SGIModelModuleList *entry;
    unsigned int index = 0;

    for (entry = t->modules; entry && entry->value != module;
         entry = entry->next) {
        index += sgi_model_module_has_nvram(t, entry->value);
    }
    return index;
}

void sgi_model_module_nvram_seed(const SGIModelTopology *t,
                                 const SGIModelModule *module,
                                 uint8_t *config, uint8_t *module_number,
                                 uint8_t *clock)
{
    if (sgi_model_module_has_msc(t, module)) {
        *config = 0;
        *module_number = module->initial_module_number;
        *clock = 0;
    } else {
        /*
         * The Origin 200 build: automatic power-up, no module number, and
         * the full-clock midplane type it always assumes.
         */
        *config = SGI_ELSC_NVRAM_CONFIG_AUTO_POWER;
        *module_number = 0;
        *clock = SGI_ELSC_NVRAM_CLOCK_FULL;
    }
}

unsigned int sgi_model_io_board_index(
    const SGIModelTopology *t, const SGIModelIoBoard *board,
    bool (*has)(const SGIModelIoBoard *board))
{
    const SGIModelIoBoardList *entry;
    unsigned int index = 0;

    for (entry = t->io_boards; entry && entry->value != board;
         entry = entry->next) {
        index += has(entry->value);
    }
    return index;
}

/* Index tables built once per caller from QAPI linked lists. */
#define SGI_MODEL_DEFINE_LIST_ARRAY(Type, name) \
const Type **sgi_model_##name##_array(const Type##List *list, size_t *count) \
{ \
    const Type##List *entry; \
    Type **array; \
    size_t i = 0, n = 0; \
\
    for (entry = list; entry; entry = entry->next) { \
        n++; \
    } \
    array = g_new(Type *, n ? n : 1); \
    for (entry = list; entry; entry = entry->next) { \
        array[i++] = entry->value; \
    } \
    *count = n; \
    return (const Type **)array; \
}

SGI_MODEL_DEFINE_LIST_ARRAY(SGIModelNode, node)
SGI_MODEL_DEFINE_LIST_ARRAY(SGIModelModule, module)
SGI_MODEL_DEFINE_LIST_ARRAY(SGIModelRouter, router)
SGI_MODEL_DEFINE_LIST_ARRAY(SGIModelCable, cable)
SGI_MODEL_DEFINE_LIST_ARRAY(SGIModelCrossbar, crossbar)
SGI_MODEL_DEFINE_LIST_ARRAY(SGIModelPciHostBridge, pci_host_bridge)
SGI_MODEL_DEFINE_LIST_ARRAY(SGIModelXioAttachment, xio_attachment)
SGI_MODEL_DEFINE_LIST_ARRAY(SGIModelXioSlot, xio_slot)
SGI_MODEL_DEFINE_LIST_ARRAY(SGIModelIoBoard, io_board)
SGI_MODEL_DEFINE_LIST_ARRAY(SGIModelPciFunction, pci_function)
SGI_MODEL_DEFINE_LIST_ARRAY(SGIModelController, controller)
#undef SGI_MODEL_DEFINE_LIST_ARRAY

unsigned int *sgi_model_array_uint32(const uint32List *list, size_t *count)
{
    const uint32List *entry;
    unsigned int *array;
    size_t i = 0, n = 0;

    for (entry = list; entry; entry = entry->next) {
        n++;
    }
    array = g_new(unsigned int, n ? n : 1);
    for (entry = list; entry; entry = entry->next) {
        array[i++] = entry->value;
    }
    *count = n;
    return array;
}

uint64_t *sgi_model_array_uint64(const uint64List *list, size_t *count)
{
    const uint64List *entry;
    uint64_t *array;
    size_t i = 0, n = 0;

    for (entry = list; entry; entry = entry->next) {
        n++;
    }
    array = g_new(uint64_t, n ? n : 1);
    for (entry = list; entry; entry = entry->next) {
        array[i++] = entry->value;
    }
    *count = n;
    return array;
}

bool sgi_model_controller_module_owned(const SGIModelController *c)
{
    return c->has_owner && c->owner == SGI_MODEL_CONTROLLER_OWNER_MODULE;
}

bool sgi_model_controller_cx(const SGIModelController *c)
{
    return c->has_profile &&
           c->profile == SGI_MODEL_MODULE_L1_PROFILE_CX_BRICK;
}

bool sgi_model_node_is_memory(const SGIModelNode *node)
{
    return node->has_role && node->role == SGI_MODEL_NODE_ROLE_MEMORY;
}

static bool sgi_model_node_is_ip35(const SGIModelNode *node)
{
    return node->has_board_kind &&
           node->board_kind == SGI_MODEL_BOARD_KIND_IP35;
}

static bool sgi_model_node_is_cx(const SGIModelNode *node)
{
    return node->has_board_kind &&
           node->board_kind == SGI_MODEL_BOARD_KIND_IP53_CX;
}

bool sgi_model_node_is_cabled(const SGIModelNode *node)
{
    return sgi_model_node_is_ip35(node) || sgi_model_node_is_cx(node);
}

bool sgi_model_topology_has_ip53(const SGIModelTopology *t)
{
    const SGIModelNodeList *entry;

    for (entry = t->nodes; entry; entry = entry->next) {
        const SGIModelNode *node = entry->value;

        if (node->has_board_kind &&
            node->board_kind == SGI_MODEL_BOARD_KIND_IP53) {
            return true;
        }
    }
    return false;
}

SGIModelPicCompatibilityProfile sgi_model_ip53_pic_profile(
    const SGIModelTopology *t, bool runtime)
{
    if (runtime) {
        g_assert(t->ip53_runtime);
        return t->ip53_runtime->pic_profile;
    }
    return SGI_MODEL_PIC_COMPATIBILITY_PROFILE_PIC_REV3_BEDROCK;
}

uint8_t sgi_model_ip53_host_widget(const SGIModelTopology *t)
{
    return t->ip53_runtime && t->ip53_runtime->has_host_widget ?
           t->ip53_runtime->host_widget : 10;
}

uint64_t *sgi_model_node_accepted_mib(
    const SGIModelNode *node, const SGIModelProcessorOption *option,
    size_t *count)
{
    g_autofree uint64_t *bank_mib = NULL;
    uint64_t *shipped;
    size_t bank_count, bank;

    if (option) {
        return sgi_model_array_uint64(option->accepted_memory_mib, count);
    }
    if (node->accepted_memory_mib) {
        return sgi_model_array_uint64(node->accepted_memory_mib, count);
    }
    bank_mib = sgi_model_array_uint64(node->bank_mib, &bank_count);
    shipped = g_new0(uint64_t, 1);
    for (bank = 0; bank < bank_count; bank++) {
        *shipped += bank_mib[bank];
    }
    *count = 1;
    return shipped;
}

const SGIModelNode *sgi_model_refuse_memory_population(
    const SGIModelTopology *t, const SGIModelProcessorOption *option,
    uint64_t per_node_mib)
{
    g_autofree const SGIModelNode **nodes = NULL;
    size_t node_count, node_index;

    nodes = sgi_model_node_array(t->nodes, &node_count);
    for (node_index = 0; node_index < node_count; node_index++) {
        size_t accepted_count, i;
        g_autofree uint64_t *accepted =
            sgi_model_node_accepted_mib(nodes[node_index], option,
                                        &accepted_count);
        bool found = false;

        for (i = 0; i < accepted_count; i++) {
            if (accepted[i] == per_node_mib) {
                found = true;
                break;
            }
        }
        if (!found) {
            return nodes[node_index];
        }
    }
    return NULL;
}

char *sgi_model_accepted_memory(
    const SGIModelNode *node, const SGIModelProcessorOption *option)
{
    GString *out = g_string_new(NULL);
    size_t count, i;
    g_autofree uint64_t *accepted =
        sgi_model_node_accepted_mib(node, option, &count);

    for (i = 0; i < count; i++) {
        g_string_append_printf(out, "%s%" PRIu64,
                               i == 0 ? "" : i + 1 == count ? " or " : ", ",
                               accepted[i]);
    }
    return g_string_free(out, false);
}

static bool sgi_model_validate_memory_node(const SGIModelTopology *t,
                                           unsigned int index,
                                           const SGIModelNode *n,
                                           Error **errp)
{
    const uint64List *bank;
    bool banked = false;

    if (n->asic_kind != SGI_MODEL_ASIC_KIND_BEDROCK) {
        error_setg(errp, "topology '%s' memory node '%s' is not a Bedrock "
                   "node", t->name, n->id);
        return false;
    }
    if ((int64_t)index == t->console) {
        error_setg(errp, "topology '%s' memory node '%s' cannot be the "
                   "console node", t->name, n->id);
        return false;
    }
    for (const SGIModelCpuSlotList *slot = n->cpu_slots; slot;
         slot = slot->next) {
        if (slot->value->assembly) {
            error_setg(errp, "topology '%s' memory node '%s' has a fitted "
                       "processor", t->name, n->id);
            return false;
        }
    }
    for (bank = n->bank_mib; bank; bank = bank->next) {
        banked |= bank->value != 0;
    }
    if (!banked) {
        error_setg(errp, "topology '%s' memory node '%s' has no populated "
                   "memory bank", t->name, n->id);
        return false;
    }
    return true;
}

static bool sgi_model_validate_cx_l1(const SGIModelTopology *t,
                                     const SGIModelController *c,
                                     const SGIModelModule *m, Error **errp)
{
    g_autofree const SGIModelNode **nodes = NULL;
    const uint32List *entry;
    size_t node_count;
    unsigned int seen = 0;

    nodes = sgi_model_node_array(t->nodes, &node_count);
    if (QAPI_LIST_LENGTH(m->nodes) > SGI_MODEL_L1_CX_BOARDS) {
        error_setg(errp, "topology '%s' controller '%s' is a Cx-brick L1 for "
                   "module '%s', which lists %zu nodes; it serves one to "
                   "four", t->name, c->id, m->id,
                   (size_t)QAPI_LIST_LENGTH(m->nodes));
        return false;
    }
    for (entry = m->nodes; entry; entry = entry->next) {
        const SGIModelNode *n = entry->value < node_count ?
                                nodes[entry->value] : NULL;

        if (!n || !n->has_board_kind ||
            (n->board_kind != SGI_MODEL_BOARD_KIND_IP53 &&
             n->board_kind != SGI_MODEL_BOARD_KIND_IP53_CX)) {
            error_setg(errp, "topology '%s' controller '%s' is a Cx-brick "
                       "L1; module '%s' lists a node that is not an IP53 "
                       "board", t->name, c->id, m->id);
            return false;
        }
        if (n->slot >= SGI_MODEL_L1_CX_BOARDS || (seen & (1u << n->slot))) {
            error_setg(errp, "topology '%s' Cx-brick node '%s' has slot %u; "
                       "each board takes a distinct slot 0 to 3", t->name,
                       n->id, n->slot);
            return false;
        }
        seen |= 1u << n->slot;
    }
    return true;
}

bool sgi_model_refuse_unbuilt_records(const SGIModelTopology *t, Error **errp)
{
    const SGIModelNodeList *node;
    const SGIModelModuleList *module;
    const SGIModelControllerList *controller;
    g_autofree const SGIModelModule **modules = NULL;
    size_t module_count;
    unsigned int index = 0;

    modules = sgi_model_module_array(t->modules, &module_count);
    for (node = t->nodes; node; node = node->next, index++) {
        const SGIModelNode *n = node->value;

        if (sgi_model_node_is_memory(n) &&
            !sgi_model_validate_memory_node(t, index, n, errp)) {
            return false;
        }
        if (!n->flash) {
            error_setg(errp, "topology '%s' node '%s' has no boot flash",
                       t->name, n->id);
            return false;
        }
    }
    for (module = t->modules; module; module = module->next) {
        const SGIModelModule *m = module->value;
        const SGIModelControllerList *owner = t->controllers;

        for (int64_t i = 0; owner && i < m->controller_index; i++) {
            owner = owner->next;
        }
        if (m->brick_type &&
            !(m->controller_index >= 0 && owner && owner->value->l1 &&
              owner->value->l1->has_profile &&
              ((!strcmp(m->brick_type, "C") &&
                owner->value->l1->profile == SGI_MODEL_L1_PROFILE_CBRICK) ||
               (!strcmp(m->brick_type, "X") &&
                owner->value->l1->profile == SGI_MODEL_L1_PROFILE_VBRICK) ||
               (!strcmp(m->brick_type, "P") &&
                owner->value->l1->profile == SGI_MODEL_L1_PROFILE_PBRICK) ||
               (!strcmp(m->brick_type, "#") &&
                owner->value->l1->profile == SGI_MODEL_L1_PROFILE_PXBRICK) ||
               (!strcmp(m->brick_type, "=") &&
                owner->value->l1->profile == SGI_MODEL_L1_PROFILE_IXBRICK)))) {
            error_setg(errp, "topology '%s' module '%s' names L1 brick type "
                       "'%s'; brick types from the catalogue are not built "
                       "yet", t->name, m->id, m->brick_type);
            return false;
        }
    }
    for (controller = t->controllers; controller;
         controller = controller->next) {
        const SGIModelController *c = controller->value;
        const SGIModelModule *m;
        size_t nodes;

        if (sgi_model_controller_cx(c) &&
            !sgi_model_controller_module_owned(c)) {
            error_setg(errp, "topology '%s' controller '%s' has the Cx-brick "
                       "L1 profile but is not owned by its module", t->name,
                       c->id);
            return false;
        }
        if (!sgi_model_controller_module_owned(c)) {
            continue;
        }
        m = c->module_index < module_count ? modules[c->module_index] : NULL;
        if (t->generation != SGI_MODEL_GENERATION_SN1 ||
            c->kind != SGI_MODEL_CONTROLLER_KIND_L1 || !m) {
            error_setg(errp, "topology '%s' controller '%s' is owned by its "
                       "module, which only an SN1 module's L1 builds",
                       t->name, c->id);
            return false;
        }
        nodes = QAPI_LIST_LENGTH(m->nodes);
        if (!nodes) {
            error_setg(errp, "topology '%s' controller '%s' is owned by "
                       "module '%s', which lists no node to link it into",
                       t->name, c->id, m->id);
            return false;
        }
        if (sgi_model_controller_cx(c)) {
            if (!sgi_model_validate_cx_l1(t, c, m, errp)) {
                return false;
            }
            continue;
        }
        if (nodes > 1) {
            error_setg(errp, "topology '%s' controller '%s' is owned by "
                       "module '%s', which lists %zu nodes; no reviewed L1 "
                       "attachment for several nodes", t->name, c->id, m->id,
                       nodes);
            return false;
        }
    }
    return true;
}

bool sgi_model_validate_module_controllers(const SGIModelTopology *t,
                                           Error **errp)
{
    const SGIModelModuleList *entry;

    for (entry = t->modules; entry; entry = entry->next) {
        const SGIModelModule *m = entry->value;

        if (m->has_controller) {
            if (t->generation != SGI_MODEL_GENERATION_SN1) {
                error_setg(errp, "topology '%s' module '%s' has controller: "
                           "absent, which only an SN1 topology builds",
                           t->name, m->id);
                return false;
            }
            if (m->nodes || m->io_peers) {
                error_setg(errp, "topology '%s' module '%s' has controller: "
                           "absent but lists a node or I/O peer", t->name,
                           m->id);
                return false;
            }
            if (m->controller_index != -1) {
                error_setg(errp, "topology '%s' module '%s' has controller: "
                           "absent but controller index %" PRId64, t->name,
                           m->id, m->controller_index);
                return false;
            }
        } else if (t->generation == SGI_MODEL_GENERATION_SN1 &&
                   m->controller_index < 0) {
            error_setg(errp, "topology '%s' module '%s' has controller index "
                       "-1 and no controller record; an SN1 module has a "
                       "controller or is marked absent", t->name, m->id);
            return false;
        }
    }
    return true;
}

static bool sgi_model_router_takes_node(const SGIModelRouter *router,
                                        unsigned int port)
{
    const uint8List *entry;

    if (!router->node_ports) {
        return true;
    }
    for (entry = router->node_ports; entry; entry = entry->next) {
        if (entry->value == port) {
            return true;
        }
    }
    return false;
}

bool sgi_model_validate_router_ports(const SGIModelTopology *t, Error **errp)
{
    g_autofree const SGIModelNode **nodes = NULL;
    g_autofree const SGIModelRouter **routers = NULL;
    const SGIModelCableList *entry;
    const uint8List *port;
    size_t node_count, router_count, i;

    nodes = sgi_model_node_array(t->nodes, &node_count);
    routers = sgi_model_router_array(t->routers, &router_count);
    for (i = 0; i < router_count; i++) {
        for (port = routers[i]->node_ports; port; port = port->next) {
            if (port->value < 1 || port->value > SGI_MODEL_SN1_ROUTER_PORTS) {
                error_setg(errp, "router '%s' names node port %u, which it "
                           "does not have", routers[i]->id, port->value);
                return false;
            }
        }
        for (port = routers[i]->disabled_ports; port; port = port->next) {
            if (port->value < 1 || port->value > SGI_MODEL_SN1_ROUTER_PORTS) {
                error_setg(errp, "router '%s' disables port %u, which it "
                           "does not have", routers[i]->id, port->value);
                return false;
            }
        }
    }
    for (entry = t->cables; entry; entry = entry->next) {
        for (const SGIModelLinkEndList *e = entry->value->ends; e;
             e = e->next) {
            const SGIModelLinkEnd *end = e->value;

            if (end->kind != SGI_MODEL_LINK_END_KIND_ROUTER ||
                end->index >= router_count) {
                continue;
            }
            for (port = routers[end->index]->disabled_ports; port;
                 port = port->next) {
                if (port->value == end->port) {
                    error_setg(errp, "cable '%s' ends on port %u of router "
                               "'%s', which is disabled", entry->value->name,
                               end->port, routers[end->index]->id);
                    return false;
                }
            }
        }
    }
    for (entry = t->cables; entry; entry = entry->next) {
        const SGIModelLinkEnd *ends[2];

        if (QAPI_LIST_LENGTH(entry->value->ends) != 2) {
            continue;
        }
        ends[0] = entry->value->ends->value;
        ends[1] = entry->value->ends->next->value;
        for (unsigned int side = 0; side < 2; side++) {
            const SGIModelLinkEnd *router = ends[side];
            const SGIModelLinkEnd *node = ends[side ^ 1];
            g_autoptr(GString) allowed = NULL;

            if (router->kind != SGI_MODEL_LINK_END_KIND_ROUTER ||
                node->kind != SGI_MODEL_LINK_END_KIND_NODE ||
                router->index >= router_count || node->index >= node_count ||
                sgi_model_router_takes_node(routers[router->index],
                                            router->port)) {
                continue;
            }
            allowed = g_string_new(NULL);
            for (port = routers[router->index]->node_ports; port;
                 port = port->next) {
                g_string_append_printf(allowed, "%s%u",
                                       allowed->len ? ", " : "", port->value);
            }
            error_setg(errp, "node '%s' is cabled to router '%s' port %u; "
                       "it takes a node only on ports %s",
                       nodes[node->index]->id, routers[router->index]->id,
                       router->port, allowed->str);
            return false;
        }
    }
    return true;
}

static bool sgi_model_enclosure_board_preset(SGIModelIoBoardPreset preset)
{
    switch (preset) {
    case SGI_MODEL_IO_BOARD_PRESET_PCI_CARRIER:
    case SGI_MODEL_IO_BOARD_PRESET_PCI_SHOEHORN:
    case SGI_MODEL_IO_BOARD_PRESET_MENET:
    case SGI_MODEL_IO_BOARD_PRESET_MSCSI:
    case SGI_MODEL_IO_BOARD_PRESET_PIC:
    case SGI_MODEL_IO_BOARD_PRESET_ODYSSEY:
    case SGI_MODEL_IO_BOARD_PRESET_KONA:
        return true;
    default:
        return false;
    }
}

static bool sgi_model_validate_board_cable(
    const SGIModelTopology *t, const SGIModelXioCable *cable,
    const SGIModelXioEnd *board_end, const SGIModelXioEnd *port_end,
    const SGIModelCrossbar **crossbars,
    const SGIModelXioAttachment **attachments, size_t attachment_count,
    const SGIModelIoBoard **boards, bool *board_cabled, Error **errp)
{
    const SGIModelIoBoard *board = boards[board_end->index];
    const SGIModelCrossbar *crossbar = crossbars[port_end->index];
    const SGIModelXioAttachment *a = NULL;
    bool pic_crossbar = crossbar->kind == SGI_MODEL_CROSSBAR_KIND_PIC;

    if (pic_crossbar && port_end->port != 0xc && port_end->port != 0xd) {
        error_setg(errp, "topology '%s' XIO cable '%s' meets PIC crossbar "
                   "'%s' at port 0x%x; its outer PICs are on ports 0xc and "
                   "0xd, and no other port has a link", t->name, cable->name,
                   crossbar->id, port_end->port);
        return false;
    }
    if (port_end->port < SGI_MODEL_XIO_LINK_FIRST ||
        port_end->port > SGI_MODEL_XIO_LINK_LAST) {
        error_setg(errp, "topology '%s' XIO cable '%s' meets crossbar '%s' "
                   "at port 0x%x; a board's cable meets a link port, 0x%x "
                   "to 0x%x", t->name, cable->name, crossbar->id,
                   port_end->port, SGI_MODEL_XIO_LINK_FIRST,
                   SGI_MODEL_XIO_LINK_LAST);
        return false;
    }
    if (board_cabled[board_end->index]) {
        error_setg(errp, "topology '%s' I/O board '%s' carries more than one "
                   "XIO cable", t->name, board->id);
        return false;
    }
    board_cabled[board_end->index] = true;
    if (board->has_attachment && board->attachment < attachment_count) {
        a = attachments[board->attachment];
    }
    if (!a || a->crossbar_index != (int64_t)port_end->index ||
        a->widget != port_end->port) {
        error_setg(errp, "topology '%s' XIO cable '%s' meets I/O board '%s' "
                   "at crossbar '%s' port 0x%x, but the board's XIO "
                   "attachment is not there", t->name, cable->name,
                   board->id, crossbar->id, port_end->port);
        return false;
    }
    if (board->populated &&
        (!sgi_model_enclosure_board_preset(board->preset) ||
         pic_crossbar != (board->preset == SGI_MODEL_IO_BOARD_PRESET_PIC))) {
        error_setg(errp, "topology '%s' I/O board '%s' is cabled to crossbar "
                   "'%s'; preset '%s' is not built on an enclosure crossbar "
                   "yet", t->name, board->id, crossbar->id,
                   SGIModelIoBoardPreset_str(board->preset));
        return false;
    }
    if (board->populated && board->preset == SGI_MODEL_IO_BOARD_PRESET_KONA &&
        !board->label) {
        error_setg(errp, "topology '%s' pipe '%s' on crossbar '%s' has no "
                   "slot label for a pipe to claim", t->name, board->id,
                   crossbar->id);
        return false;
    }
    return true;
}

bool sgi_model_validate_xio_cables(const SGIModelTopology *t, Error **errp)
{
    g_autofree const SGIModelNode **nodes = NULL;
    g_autofree const SGIModelCrossbar **crossbars = NULL;
    g_autofree const SGIModelXioAttachment **attachments = NULL;
    g_autofree const SGIModelIoBoard **boards = NULL;
    g_autofree bool *node_cabled = NULL;
    g_autofree bool *port_cabled = NULL;
    g_autofree bool *chained = NULL;
    g_autofree int64_t *host = NULL;
    g_autofree bool *board_cabled = NULL;
    bool ip53 = false;
    const SGIModelXioCableList *entry;
    size_t node_count, crossbar_count, attachment_count, board_count, i;

    nodes = sgi_model_node_array(t->nodes, &node_count);
    crossbars = sgi_model_crossbar_array(t->crossbars, &crossbar_count);
    attachments = sgi_model_xio_attachment_array(t->xio_attachments,
                                                 &attachment_count);
    boards = sgi_model_io_board_array(t->io_boards, &board_count);
    if (t->generation != SGI_MODEL_GENERATION_SN1) {
        if (t->xio_cables) {
            error_setg(errp, "topology '%s' has XIO cables, which only an "
                       "SN1 topology builds", t->name);
            return false;
        }
        return true;
    }
    node_cabled = g_new0(bool, MAX(node_count, 1));
    port_cabled = g_new0(bool, MAX(crossbar_count, 1) * SGI_MODEL_XIO_WIDGETS);
    chained = g_new0(bool, MAX(crossbar_count, 1));
    board_cabled = g_new0(bool, MAX(board_count, 1));
    host = g_new(int64_t, MAX(crossbar_count, 1));
    for (i = 0; i < MAX(crossbar_count, 1); i++) {
        host[i] = -1;
    }

    for (entry = t->xio_cables; entry; entry = entry->next) {
        const SGIModelXioCable *cable = entry->value;
        const SGIModelXioEnd *ends[2] = {
            cable->ends->value, cable->ends->next->value,
        };
        const SGIModelXioEnd *node_end = NULL, *peer_end = NULL;

        for (unsigned int side = 0; side < 2; side++) {
            const SGIModelXioEnd *end = ends[side];

            if (end->kind == SGI_MODEL_XIO_END_KIND_CROSSBAR) {
                bool *used;

                if (end->port >= SGI_MODEL_XIO_WIDGETS) {
                    error_setg(errp, "topology '%s' XIO cable '%s' names "
                               "crossbar port 0x%x, past a crossbar's ports",
                               t->name, cable->name, end->port);
                    return false;
                }
                used = &port_cabled[end->index * SGI_MODEL_XIO_WIDGETS +
                                    end->port];
                if (*used) {
                    error_setg(errp, "topology '%s' crossbar '%s' port 0x%x "
                               "carries more than one XIO cable", t->name,
                               crossbars[end->index]->id, end->port);
                    return false;
                }
                *used = true;
            } else if (end->kind == SGI_MODEL_XIO_END_KIND_NODE) {
                if (node_cabled[end->index]) {
                    error_setg(errp, "topology '%s' node '%s' carries more "
                               "than one XIO cable", t->name,
                               nodes[end->index]->id);
                    return false;
                }
                node_cabled[end->index] = true;
                if (!node_end) {
                    node_end = end;
                    peer_end = ends[side ^ 1];
                }
            }
        }
        if (node_end) {
            const SGIModelNode *node = nodes[node_end->index];

            switch (peer_end->kind) {
            case SGI_MODEL_XIO_END_KIND_NODE:
                error_setg(errp, "topology '%s' XIO cable '%s' joins node "
                           "'%s' to node '%s'; a node's cable meets an "
                           "XBridge port A or B", t->name, cable->name,
                           node->id, nodes[peer_end->index]->id);
                return false;
            case SGI_MODEL_XIO_END_KIND_IO_BOARD:
                error_setg(errp, "topology '%s' XIO cable '%s' joins node "
                           "'%s' to I/O board '%s'; a node's cable meets an "
                           "XBridge port A or B", t->name, cable->name,
                           node->id, boards[peer_end->index]->id);
                return false;
            default:
                break;
            }
            if (crossbars[peer_end->index]->kind ==
                SGI_MODEL_CROSSBAR_KIND_PIC) {
                if (node->has_board_kind &&
                    node->board_kind == SGI_MODEL_BOARD_KIND_IP53) {
                    error_setg(errp, "topology '%s' node '%s' is an Origin "
                               "350 compute module; it cannot be named as "
                               "an I/O attachment of PIC crossbar '%s'",
                               t->name, node->id,
                               crossbars[peer_end->index]->id);
                    return false;
                }
                if (peer_end->port != 0xa) {
                    error_setg(errp, "topology '%s' XIO cable '%s' meets PIC "
                               "crossbar '%s' at port 0x%x; only single "
                               "attachment at port 0xa is built, and no "
                               "contract gives dual attachment", t->name,
                               cable->name, crossbars[peer_end->index]->id,
                               peer_end->port);
                    return false;
                }
            }
            if (!sgi_model_node_is_cabled(node)) {
                error_setg(errp, "topology '%s' node '%s' has an XBridge on "
                           "its own board; only an IP35 or Cx-brick node "
                           "takes an XIO cable", t->name, node->id);
                return false;
            }
            if (peer_end->port != 0xa && peer_end->port != 0xb) {
                error_setg(errp, "topology '%s' XIO cable '%s' meets crossbar "
                           "'%s' at port 0x%x; a node's cable meets port A "
                           "or B", t->name, cable->name,
                           crossbars[peer_end->index]->id, peer_end->port);
                return false;
            }
            if (host[peer_end->index] >= 0) {
                error_setg(errp, "topology '%s' XBridge '%s' takes one host "
                           "node; node '%s' on port 0x%x would be a second",
                           t->name, crossbars[peer_end->index]->id, node->id,
                           peer_end->port);
                return false;
            }
            host[peer_end->index] = node_end->index;
        } else if (ends[0]->kind == SGI_MODEL_XIO_END_KIND_CROSSBAR &&
                   ends[1]->kind == SGI_MODEL_XIO_END_KIND_CROSSBAR) {
            chained[ends[0]->index] = chained[ends[1]->index] = true;
        } else if (ends[0]->kind == SGI_MODEL_XIO_END_KIND_CROSSBAR ||
                   ends[1]->kind == SGI_MODEL_XIO_END_KIND_CROSSBAR) {
            bool board_first = ends[0]->kind == SGI_MODEL_XIO_END_KIND_IO_BOARD;

            if (!sgi_model_validate_board_cable(
                    t, cable, ends[!board_first], ends[board_first],
                    crossbars, attachments, attachment_count, boards,
                    board_cabled, errp)) {
                return false;
            }
        } else {
            error_setg(errp, "topology '%s' XIO cable '%s' joins two I/O "
                       "boards", t->name, cable->name);
            return false;
        }
    }

    for (i = 0; i < node_count; i++) {
        ip53 |= nodes[i]->has_board_kind &&
                nodes[i]->board_kind == SGI_MODEL_BOARD_KIND_IP53;
    }
    for (i = 0; !ip53 && i < crossbar_count; i++) {
        bool attached = false;

        for (size_t a = 0; a < attachment_count; a++) {
            attached |= attachments[a]->crossbar_index == (int64_t)i;
        }
        if (crossbars[i]->kind != SGI_MODEL_CROSSBAR_KIND_XBRIDGE &&
            crossbars[i]->kind != SGI_MODEL_CROSSBAR_KIND_PIC) {
            error_setg(errp, "topology '%s' crossbar '%s' is not an XBridge; "
                       "an SN1 crossbar record is an I/O brick's XBridge",
                       t->name, crossbars[i]->id);
            return false;
        }
        if (host[i] < 0 && !chained[i]) {
            error_setg(errp, "topology '%s' crossbar '%s' has %sno XIO cable "
                       "from a node", t->name, crossbars[i]->id,
                       attached ? "XIO attachments and " : "");
            return false;
        }
    }
    for (i = 0; i < attachment_count; i++) {
        const SGIModelXioAttachment *a = attachments[i];

        if (a->crossbar_index < 0) {
            if (a->node_index < node_count &&
                sgi_model_node_is_cabled(nodes[a->node_index])) {
                error_setg(errp, "topology '%s' node '%s' has an XIO "
                           "attachment on its own board; an IP35 or "
                           "Cx-brick board has no XBridge", t->name,
                           nodes[a->node_index]->id);
                return false;
            }
            continue;
        }
        if (ip53) {
            continue;
        }
        if ((size_t)a->crossbar_index >= crossbar_count ||
            a->node_index >= node_count) {
            error_setg(errp, "topology '%s' XIO attachment %zu names a "
                       "crossbar or node out of range", t->name, i);
            return false;
        }
        if (host[a->crossbar_index] != a->node_index) {
            error_setg(errp, "topology '%s' XIO attachment on crossbar '%s' "
                       "names node '%s', which no XIO cable joins to it",
                       t->name, crossbars[a->crossbar_index]->id,
                       nodes[a->node_index]->id);
            return false;
        }
    }
    for (i = 0; !ip53 && i < board_count; i++) {
        const SGIModelXioAttachment *a;

        if (!boards[i]->has_attachment ||
            boards[i]->attachment >= attachment_count || board_cabled[i]) {
            continue;
        }
        a = attachments[boards[i]->attachment];
        if (a->crossbar_index >= 0 && a->widget >= SGI_MODEL_XIO_LINK_FIRST &&
            a->widget <= SGI_MODEL_XIO_LINK_LAST) {
            error_setg(errp, "topology '%s' I/O board '%s' sits at crossbar "
                       "'%s' port 0x%x, which no XIO cable reaches", t->name,
                       boards[i]->id, crossbars[a->crossbar_index]->id,
                       a->widget);
            return false;
        }
    }
    for (i = 0; i < node_count; i++) {
        if (sgi_model_node_is_ip35(nodes[i]) &&
            nodes[i]->has_option_intx_map) {
            error_setg(errp, "topology '%s' IP35 node '%s' selects an option "
                       "INTx map; an IP35 board has no option slots",
                       t->name, nodes[i]->id);
            return false;
        }
    }
    for (i = 0; t->xio_cables && i < board_count; i++) {
        if (boards[i]->populated &&
            boards[i]->preset == SGI_MODEL_IO_BOARD_PRESET_VBRICK) {
            error_setg(errp, "the experimental vbrick preset is Origin "
                       "300-only, and topology '%s' has XIO cables", t->name);
            return false;
        }
    }
    return true;
}

static const SGIModelIo9PciKind sgi_model_io9_pci_kinds[] = {
    { SGI_MODEL_PCI_FUNCTION_KIND_IOC4, "sgi-ioc4", 0x53, false },
    { SGI_MODEL_PCI_FUNCTION_KIND_ISP12160, "qlogic-isp12160", 0x06, false },
    { SGI_MODEL_PCI_FUNCTION_KIND_BCM5701, "bcm570x", 0x00, false },
    { SGI_MODEL_PCI_FUNCTION_KIND_TI_PCI2050, "ti-pci2050", 0x01, true },
    { SGI_MODEL_PCI_FUNCTION_KIND_ICE1724, "sgi-dm8", 0x01, false },
    { SGI_MODEL_PCI_FUNCTION_KIND_NEC_OHCI, "nec-ohci", 0x43, false },
    { SGI_MODEL_PCI_FUNCTION_KIND_NEC_EHCI, "nec-ehci", 0x04, false },
};

const SGIModelIo9PciKind *sgi_model_io9_pci_kind(SGIModelPciFunctionKind kind)
{
    for (size_t i = 0; i < ARRAY_SIZE(sgi_model_io9_pci_kinds); i++) {
        if (sgi_model_io9_pci_kinds[i].kind == kind) {
            return &sgi_model_io9_pci_kinds[i];
        }
    }
    return NULL;
}

static const SGIModelPciFunction *sgi_model_io9_bridge_of(
    const SGIModelIoBoard *board, const SGIModelPciFunction *function)
{
    const SGIModelPciFunctionList *entry;

    for (entry = board->pci_functions; entry && entry->value != function;
         entry = entry->next) {
        const SGIModelPciFunction *other = entry->value;
        const SGIModelIo9PciKind *kind = sgi_model_io9_pci_kind(other->kind);

        if (kind && kind->bridge && !other->has_behind &&
            other->has_pci_device && other->pci_device == function->behind) {
            return other;
        }
    }
    return NULL;
}

/* device - 1, plus 4 for INTB and INTD (pic.rst). */
static unsigned int sgi_model_io9_pic_input(unsigned int device,
                                            unsigned int pin)
{
    unsigned int slot = device - 1;

    QEMU_BUILD_BUG_ON(SGI_MODEL_PCI_INTX_PIN_INTA != 0 ||
                      SGI_MODEL_PCI_INTX_PIN_INTB != 1);
    return pin & 1 ? (slot + 4) & 7 : slot;
}

unsigned int sgi_model_io9_functions_at(const SGIModelIoBoard *board,
                                        const SGIModelPciFunction *function)
{
    const SGIModelPciFunctionList *entry;
    unsigned int count = 0;

    for (entry = board->pci_functions; entry; entry = entry->next) {
        const SGIModelPciFunction *other = entry->value;

        count += other->has_behind == function->has_behind &&
                 other->behind == function->behind &&
                 other->pci_device == function->pci_device;
    }
    return count;
}

const SGIModelPciFunction *sgi_model_io9_ehci_of(
    const SGIModelIoBoard *board, const SGIModelPciFunction *ohci)
{
    const SGIModelPciFunctionList *entry;

    for (entry = board->pci_functions; entry; entry = entry->next) {
        const SGIModelPciFunction *other = entry->value;

        if (other->kind == SGI_MODEL_PCI_FUNCTION_KIND_NEC_EHCI &&
            !other->has_behind && other->pci_device == ohci->pci_device) {
            return other;
        }
    }
    return NULL;
}

static bool sgi_model_io9_pin_ok(const SGIModelPciFunction *function)
{
    switch (function->kind) {
    case SGI_MODEL_PCI_FUNCTION_KIND_NEC_OHCI:
        return function->pci_function <= 1 && !function->has_behind &&
               (unsigned)function->intx_pin == function->pci_function;
    case SGI_MODEL_PCI_FUNCTION_KIND_NEC_EHCI:
        return !function->has_behind &&
               function->intx_pin == SGI_MODEL_PCI_INTX_PIN_INTC;
    default:
        return function->intx_pin == SGI_MODEL_PCI_INTX_PIN_INTA;
    }
}

static unsigned int sgi_model_io9_route_input(
    const SGIModelPciFunction *function)
{
    return function->has_behind ?
        sgi_model_io9_pic_input(function->behind, function->head_pin) :
        sgi_model_io9_pic_input(function->pci_device, function->intx_pin);
}

static unsigned int sgi_model_io9_head_pin(
    const SGIModelPciFunction *function)
{
    QEMU_BUILD_BUG_ON(SGI_MODEL_PCI_INTX_PIN_INTA != 0 ||
                      SGI_MODEL_PCI_INTX_PIN_INTD != 3);
    return ((unsigned)function->intx_pin + function->pci_device) % 4;
}

unsigned int sgi_model_io9_irq_line(const SGIModelPciFunction *function)
{
    return function->has_behind ?
           function->behind * 4 + function->head_pin :
           function->pci_device * 4 + function->intx_pin;
}

bool sgi_model_validate_board_kinds(const SGIModelTopology *t,
                                    bool allow_ip53, bool runtime,
                                    Error **errp)
{
    const SGIModelNodeList *entry;

    for (entry = t->nodes; entry; entry = entry->next) {
        const SGIModelNode *node = entry->value;

        if (!node->has_board_kind) {
            continue;
        }
        if (node->asic_kind != SGI_MODEL_ASIC_KIND_BEDROCK) {
            error_setg(errp, "topology '%s' node '%s' has board-kind on a "
                       "non-Bedrock node", t->name, node->id);
            return false;
        }
        if (node->board_kind == SGI_MODEL_BOARD_KIND_IP53) {
            if (!allow_ip53) {
                error_setg(errp, "topology '%s' node '%s' selects unsupported "
                           "board kind 'ip53'", t->name, node->id);
                return false;
            }
            if (!node->identity || !node->identity->has_clock_hz ||
                !node->identity->clock_hz) {
                error_setg(errp, "topology '%s' IP53 node '%s' requires "
                           "an explicitly compiled positive Bedrock clock",
                           t->name, node->id);
                return false;
            }
            if (runtime && node->identity->clock_hz != 200000000) {
                error_setg(errp, "IP53 runtime profile requires a "
                           "200000000 Hz Bedrock clock");
                return false;
            }
        }
    }
    return true;
}

bool sgi_model_preflight_io_descriptors(
    const SGIModelTopology *t, bool allow_ip53_fixture,
    bool allow_ip53_runtime, bool second_pic, Error **errp)
{
    g_autofree const SGIModelIoBoard **boards = NULL;
    g_autofree const SGIModelPciHostBridge **hosts = NULL;
    g_autofree const SGIModelXioAttachment **attachments = NULL;
    g_autofree const SGIModelCrossbar **crossbars = NULL;
    g_autofree const SGIModelNode **nodes = NULL;
    g_autofree bool *owned_attachments = NULL;
    g_autofree bool *owned_heads = NULL;
    g_autofree bool *owned_devfns = NULL;
    g_autofree bool *owned_routes = NULL;
    size_t board_count, host_count, attachment_count, crossbar_count;
    size_t node_count, i;
    size_t io9_count = 0;
    bool has_io9 = false;
    bool has_ip53 = false;
    bool all_ip53 = true;
    size_t expected_host_count = second_pic ? 0 : 1;
    const SGIModelNodeList *node_entry;

    for (node_entry = t->nodes; node_entry; node_entry = node_entry->next) {
        const SGIModelNode *node = node_entry->value;
        bool ip53 = node->has_board_kind &&
            node->board_kind == SGI_MODEL_BOARD_KIND_IP53;

        has_ip53 |= ip53;
        all_ip53 &= ip53;
    }

    boards = sgi_model_io_board_array(t->io_boards, &board_count);
    hosts = sgi_model_pci_host_bridge_array(t->pci_host_bridges, &host_count);
    if (second_pic && allow_ip53_runtime) {
        if (host_count == 0 || host_count > 2) {
            error_setg(errp, "IP53 runtime profile requires one or two "
                       "PIC hosts");
            return false;
        }
        expected_host_count = host_count;
    }
    attachments = sgi_model_xio_attachment_array(t->xio_attachments,
                                                 &attachment_count);
    crossbars = sgi_model_crossbar_array(t->crossbars, &crossbar_count);
    nodes = sgi_model_node_array(t->nodes, &node_count);
    owned_attachments = g_new0(bool, attachment_count ? attachment_count : 1);
    owned_heads = g_new0(bool, host_count ? host_count * 2 : 1);
    owned_devfns = g_new0(bool, MAX(host_count * 2 * 256, 1));
    owned_routes = g_new0(bool, MAX(host_count * 2 * 128, 1));

    if (has_ip53 && crossbar_count) {
        error_setg(errp, "topology '%s' IP53 construction does not support "
                   "XIO crossbars", t->name);
        return false;
    }

    for (i = 0; i < host_count; i++) {
        const SGIModelPciHostBridge *host = hosts[i];
        unsigned int attachment = host->xio_attachment_index;

        if (host->kind != SGI_MODEL_PCI_HOST_KIND_PIC) {
            error_setg(errp, "topology '%s' PCI host '%s' has unsupported kind",
                       t->name, host->id);
            return false;
        }
        if (host->has_compatibility_profile &&
            host->compatibility_profile !=
                sgi_model_ip53_pic_profile(t, allow_ip53_runtime)) {
            if (allow_ip53_runtime) {
                error_setg(errp, "topology '%s' PCI host '%s' must select "
                           "its authored runtime PIC profile", t->name,
                           host->id);
            } else {
                error_setg(errp, "topology '%s' PCI host '%s' has unsupported "
                           "compatibility profile", t->name, host->id);
            }
            return false;
        }
        if (attachment >= attachment_count) {
            error_setg(errp, "topology '%s' PCI host '%s' has out-of-range "
                       "XIO attachment index %u", t->name, host->id,
                       attachment);
            return false;
        }
        if (owned_attachments[attachment]) {
            error_setg(errp, "topology '%s' PCI hosts share XIO attachment "
                       "index %u", t->name, attachment);
            return false;
        }
        owned_attachments[attachment] = true;
        if (has_ip53) {
            const SGIModelXioAttachment *selected = attachments[attachment];
            size_t other;

            if (selected->node_index >= node_count ||
                selected->widget == 0 ||
                selected->widget >= SGI_MODEL_XIO_WIDGETS ||
                selected->crossbar_index != -1 ||
                !nodes[selected->node_index]->has_board_kind ||
                nodes[selected->node_index]->board_kind !=
                    SGI_MODEL_BOARD_KIND_IP53) {
                error_setg(errp, "topology '%s' PCI host '%s' has an "
                           "unsupported node, widget, or Crossbow "
                           "attachment", t->name, host->id);
                return false;
            }
            for (other = 0; other < i; other++) {
                const SGIModelXioAttachment *prior =
                    attachments[hosts[other]->xio_attachment_index];

                if (prior->node_index == selected->node_index &&
                    prior->widget == selected->widget) {
                    error_setg(errp, "topology '%s' PCI hosts share node %u "
                               "widget %u", t->name, selected->node_index,
                               selected->widget);
                    return false;
                }
            }
        }
    }

    if (has_ip53) {
        for (i = 0; i < attachment_count; i++) {
            if (!owned_attachments[i]) {
                error_setg(errp, "topology '%s' IP53 construction has "
                           "unowned XIO attachment %zu", t->name, i);
                return false;
            }
        }
    }

    for (i = 0; i < board_count; i++) {
        const SGIModelIoBoard *board = boards[i];
        bool io9 = board->preset == SGI_MODEL_IO_BOARD_PRESET_IO9;

        if (board->system_timekeeper &&
            board->system_timekeeper->kind ==
            SGI_MODEL_SYSTEM_TIMEKEEPER_KIND_DS1744 && !io9 &&
            board->preset != SGI_MODEL_IO_BOARD_PRESET_PIC) {
            error_setg(errp, "DS1744 timekeeper is only supported on IO9 "
                       "and enclosure PIC boards (found '%s')", board->id);
            return false;
        }

        if (io9) {
            size_t host_index;
            size_t key;

            has_io9 = true;
            io9_count++;
            if (board->has_attachment || !board->has_pci_host_index ||
                !board->has_pci_head) {
                error_setg(errp, "topology '%s' IO9 board '%s' has "
                           "inconsistent XIO and PCI references",
                           t->name, board->id);
                return false;
            }
            host_index = board->pci_host_index;
            if (host_index >= host_count) {
                error_setg(errp, "topology '%s' IO9 board '%s' has "
                           "out-of-range PCI host index %zu", t->name,
                           board->id, host_index);
                return false;
            }
            if (board->pci_head >= 2) {
                error_setg(errp, "topology '%s' IO9 board '%s' has "
                           "out-of-range PCI head %u", t->name,
                           board->id, board->pci_head);
                return false;
            }
            key = host_index * 2 + board->pci_head;
            if (owned_heads[key]) {
                error_setg(errp, "topology '%s' assigns PCI host/head pair "
                           "%zu/%u to multiple IO9 boards", t->name,
                           host_index, board->pci_head);
                return false;
            }
            owned_heads[key] = true;
            if (board->system_timekeeper) {
                SGIModelSystemTimekeeper *policy = board->system_timekeeper;

                if ((board->has_ds1742 && board->ds1742) ||
                    policy->kind !=
                    SGI_MODEL_SYSTEM_TIMEKEEPER_KIND_DS1744 ||
                    policy->initial_ip27_fixture ||
                    (policy->has_year_base && policy->year_base != 0 &&
                     policy->year_base != 1968)) {
                    error_setg(errp, "IO9 board '%s' has an unsupported "
                               "system timekeeper policy", board->id);
                    return false;
                }
            }
            if (board->has_ds1742 && board->ds1742) {
                const char *id;
                const char *cursor;

                for (id = board->id, cursor = id; *cursor; cursor++) {
                    if (!(*cursor >= 'a' && *cursor <= 'z') &&
                        !(*cursor >= '0' && *cursor <= '9') &&
                        *cursor != '-') {
                        error_setg(errp, "IO9 board '%s' has an invalid "
                                   "DS1742 owner ID", board->id);
                        return false;
                    }
                }
                if (board->id[0] < 'a' || board->id[0] > 'z') {
                    error_setg(errp, "IO9 board '%s' has an invalid DS1742 "
                               "owner ID", board->id);
                    return false;
                }
            }
            if (board->populated) {
                const SGIModelPciFunctionList *function_entry;
                bool has_ioc4 = false;
                bool has_isp12160 = false;
                bool has_bcm5701 = false;

                for (function_entry = board->pci_functions; function_entry;
                     function_entry = function_entry->next) {
                    const SGIModelPciFunction *function =
                        function_entry->value;
                    const SGIModelIo9PciKind *kind =
                        sgi_model_io9_pci_kind(function->kind);
                    const SGIModelPciFunctionList *other;
                    unsigned int devfn, route_index;
                    bool duplicate = false;

                    if (!kind) {
                        error_setg(errp, "topology '%s' IO9 board '%s' has "
                                   "an unsupported PCI function",
                                   t->name, board->id);
                        return false;
                    }
                    if (!function->has_pci_device ||
                        !function->has_pci_function ||
                        function->pci_function > 7 ||
                        (kind->bridge ?
                         function->has_intx_pin || function->has_pic_input ||
                         function->has_behind || function->has_head_pin :
                         !function->has_intx_pin || !function->has_pic_input ||
                         function->has_behind != function->has_head_pin) ||
                        (function->has_behind ?
                         function->pci_device > 15 ||
                         !sgi_model_io9_bridge_of(board, function) ||
                         function->head_pin !=
                         sgi_model_io9_head_pin(function) ||
                         (function->head_pin != SGI_MODEL_PCI_INTX_PIN_INTA &&
                          function->head_pin != SGI_MODEL_PCI_INTX_PIN_INTC) :
                         function->pci_device < 1 ||
                         function->pci_device > 4)) {
                        error_setg(errp, "topology '%s' IO9 board '%s' has "
                                   "incomplete PCI position or route",
                                   t->name, board->id);
                        return false;
                    }
                    if (!kind->bridge && !sgi_model_io9_pin_ok(function)) {
                        error_setg(errp, "topology '%s' IO9 board '%s' has a "
                                   "PCI function on a pin its part does not "
                                   "raise", t->name, board->id);
                        return false;
                    }
                    if (function->kind ==
                            SGI_MODEL_PCI_FUNCTION_KIND_NEC_OHCI &&
                        !sgi_model_io9_ehci_of(board, function)) {
                        error_setg(errp, "topology '%s' IO9 board '%s' has "
                                   "an nec-ohci with no nec-ehci at its "
                                   "device", t->name, board->id);
                        return false;
                    }
                    if (!kind->bridge &&
                        function->pic_input !=
                        sgi_model_io9_route_input(function)) {
                        error_setg(errp, "topology '%s' IO9 board '%s' has a "
                                   "PCI function whose interrupt input "
                                   "disagrees with the route rule",
                                   t->name, board->id);
                        return false;
                    }
                    switch (function->kind) {
                    case SGI_MODEL_PCI_FUNCTION_KIND_IOC4:
                        has_ioc4 = true;
                        if (!function->has_clock_hz ||
                            (function->clock_hz != 33333333 &&
                             function->clock_hz != 66666667) ||
                            !function->has_serial_dma_experimental) {
                            error_setg(errp, "topology '%s' IO9 board '%s' "
                                       "has incomplete IOC4 clock or DMA "
                                       "policy", t->name, board->id);
                            return false;
                        }
                        break;
                    case SGI_MODEL_PCI_FUNCTION_KIND_ISP12160:
                        has_isp12160 = true;
                        break;
                    case SGI_MODEL_PCI_FUNCTION_KIND_BCM5701:
                        has_bcm5701 = true;
                        break;
                    default:
                        break;
                    }
                    if (function->revision != kind->revision) {
                        error_setg(errp, "topology '%s' IO9 board '%s' has "
                                   "unsupported PCI function revision",
                                   t->name, board->id);
                        return false;
                    }
                    for (other = board->pci_functions; other;
                         other = other->next) {
                        duplicate |= other->value != function &&
                            other->value->has_behind == function->has_behind &&
                            other->value->behind == function->behind &&
                            other->value->pci_device == function->pci_device &&
                            other->value->pci_function ==
                                function->pci_function;
                    }
                    devfn = function->pci_device * 8 + function->pci_function;
                    route_index = (host_index * 2 + board->pci_head) * 128 +
                                  sgi_model_io9_irq_line(function);
                    if (duplicate ||
                        (!function->has_behind &&
                         owned_devfns[(host_index * 2 + board->pci_head) *
                                      256 + devfn])) {
                        error_setg(errp, "topology '%s' IO9 board '%s' has "
                                   "a duplicate PCI position", t->name,
                                   board->id);
                        return false;
                    }
                    if (!kind->bridge && owned_routes[route_index]) {
                        error_setg(errp, "topology '%s' IO9 board '%s' has "
                                   "a duplicate interrupt route", t->name,
                                   board->id);
                        return false;
                    }
                    if (!function->has_behind) {
                        owned_devfns[(host_index * 2 + board->pci_head) *
                                     256 + devfn] = true;
                    }
                    if (!kind->bridge) {
                        owned_routes[route_index] = true;
                    }
                }
                if (!board->pci_functions) {
                    error_setg(errp, "topology '%s' IO9 board '%s' has no "
                               "PCI functions", t->name, board->id);
                    return false;
                }
                if (!has_ioc4 || !has_isp12160 || !has_bcm5701) {
                    error_setg(errp, "topology '%s' IO9 board '%s' requires "
                               "IOC4, ISP12160 and BCM5701 functions",
                               t->name, board->id);
                    return false;
                }
            }
        } else if (!board->has_attachment || board->has_pci_host_index ||
                   (board->has_pci_head &&
                    !(board->preset == SGI_MODEL_IO_BOARD_PRESET_PIC &&
                      board->pci_functions))) {
            error_setg(errp, "topology '%s' board '%s' has inconsistent "
                       "XIO and PCI references", t->name, board->id);
            return false;
        }
    }

    if (has_ip53 && ((!allow_ip53_fixture && !allow_ip53_runtime) ||
                     !all_ip53 || !host_count || !has_io9)) {
        error_setg(errp, "topology '%s' IP53 construction requires an "
                   "IP53 runtime profile or a qtest fixture", t->name);
        return false;
    }
    if (allow_ip53_runtime &&
        (!has_ip53 || !all_ip53 || node_count != 1 ||
         host_count != expected_host_count || io9_count != 1)) {
        error_setg(errp, "IP53 runtime profile requires one IP53 node, "
                   "%zu PIC host%s and one IO9 board", expected_host_count,
                   expected_host_count == 1 ? "" : "s");
        return false;
    }
    if (host_count || has_io9) {
        if ((!allow_ip53_fixture && !allow_ip53_runtime) ||
            !has_ip53 || !all_ip53 || !host_count || !has_io9) {
            error_setg(errp, "topology '%s' has unsupported PIC/IO9 "
                       "descriptors", t->name);
            return false;
        }
        for (i = 0; i < host_count; i++) {
            if (!hosts[i]->has_compatibility_profile ||
                hosts[i]->compatibility_profile !=
                    sgi_model_ip53_pic_profile(t, allow_ip53_runtime)) {
                error_setg(errp, "topology '%s' PCI host '%s' has no "
                           "compatibility profile", t->name, hosts[i]->id);
                return false;
            }
        }
        if (allow_ip53_runtime &&
            (node_count != 1 || host_count != expected_host_count)) {
            error_setg(errp, "IP53 runtime profile requires one node and "
                       "%zu PIC host%s", expected_host_count,
                       expected_host_count == 1 ? "" : "s");
            return false;
        }
    }
    return true;
}
