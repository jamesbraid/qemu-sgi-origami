# SPDX-License-Identifier: BSD-3-Clause

"""Compile a resolved system model into the format-4 catalogue data.

One compile path takes a resolved composition and produces the record shapes
consumed by QEMU's SGI catalogue emitter, over one typed index of the physical
component graph. Most distinctions read facts already in the resolved model
(an ASIC kind, whether a crossbar is present, or an authored physical slot).
R16000 system models are restricted to the reviewed Origin 350 and separately
selected Onyx 350 IP53 compatibility profiles; other products do not gain that
CPU through the shared component vocabulary.

A reference-role configuration (`machine.model_role != "emulation-target"`)
is refused, never compiled: format 2 carries no facts for a system nobody
has committed to emulating. A configuration this compiler cannot yet ground
in the resolved model -- a processor identity register the catalogue does
not carry, a reset-mode encoding no product here authors -- is refused the
same way, naming the missing fact, rather than inventing a value.
"""

from __future__ import annotations

import itertools
import json
from collections.abc import Callable

from .model_composition import (
    validate_initialization_policy, validate_object_links,
)
from .model_io import copy_data

from . import model_graphics, synthetic_serial
from .registry import IP53_RUNTIME_PROFILES
from .model_shared import (
    _compile_r10000_reset_mode, _integer, _required, _validate_integer, num,
)

# The format-2 memory record always names eight banks (SGI_MODEL_MAX_MEMORY_BANKS
# in sn-model.h); a node that ships fewer is zero-padded.
MAX_MEMORY_BANKS = 8


class CompileError(ValueError):
    """A resolved model lacks a fact format 2 needs, or names one this
    compiler does not yet support. Never invents the missing value."""


# ---------------------------------------------------------------------------
# Typed graph index
#
# The physical containment graph (components, their `parent` chain, and the
# buses/connections between them) is read once into a small set of typed
# records -- nodes, routers, crossbars, I/O boards, fabric links, XIO
# attachments and slots -- that every later extraction function reads
# instead of walking `model["components"]` again. This is the "typed graph
# index" the plan's nested-instances and format-2 steps both describe: one
# index shape whether a product authors SGI's numbered physical slots
# (Origin 2000's node and router boards) or ships as a single flat board
# with none (the Origin 200 family), and whether its nodes sit directly
# under one module component or under an implicit one this index supplies
# for a unibody product that authors no module component at all.
# ---------------------------------------------------------------------------

def _components_by_id(model: dict) -> dict[str, dict]:
    return {item["id"]: item for item in model["components"]}


# The implicit single module a flat, unibody product with no authored
# `kind: module` component needs, since format 2 still groups every node
# under exactly one `SGIModelModule`. One shared sentinel: every top-level
# component (each its own "outermost ancestor" once the parent chain runs
# out) must resolve to the *same* implicit module, not one each, or a
# product whose physical components are all authored at the top level
# (Origin 300's Bedrock, L1, XBridge and I/O functions all have no parent
# at all) would compile as one module per component instead of one module
# for the whole product.
_IMPLICIT_MODULE = {"id": "implicit-module"}


def _grouping_module(components: dict[str, dict], component: dict) -> dict:
    """The nearest 'module'-kind ancestor, or `_IMPLICIT_MODULE` when the
    product authors no module component at all.
    """
    node = component
    seen = set()
    while True:
        if node.get("kind") == "module":
            return node
        parent_id = node.get("parent")
        if parent_id is None:
            return _IMPLICIT_MODULE
        if node["id"] in seen:
            raise CompileError(f"cyclic containment at '{node['id']}'")
        seen.add(node["id"])
        node = components[parent_id]


def _board_ancestor(components: dict[str, dict], component: dict) -> dict | None:
    """The nearest 'board'-kind ancestor, or None past the containment root.

    Its authored `physical_slot.number`, when present, is SGI's own
    numbered node, router or XIO position (the Origin 2000 family); a
    flat, unibody product with no such board (the Origin 200 family)
    leaves `_positioned` to fall back to positional order within the
    module.
    """
    node = component
    seen = set()
    while node.get("kind") != "board":
        parent_id = node.get("parent")
        if parent_id is None or node["id"] in seen:
            return None
        seen.add(node["id"])
        node = components[parent_id]
    return node


def _node_scope(components: dict[str, dict], component: dict) -> dict | None:
    """The nearest ancestor scoping one physical node.

    A 'carrier' (SGI's own term for the Origin 200's per-node daughtercard
    set -- the component taxonomy's physical-unit level between module and
    board) if the containment chain reaches one before a module; otherwise
    the nearest 'board' (the Origin 2000 family, whose node board is both
    the carrier and the direct parent of its Hub and CPUs). A Hub and its
    own node's CPU, flash and memory share this ancestor even when SGI put
    them on separate boards within it, as the Origin 200 does with its
    system board and PIMM daughtercard.
    """
    node = component
    seen = set()
    while True:
        kind = node.get("kind")
        if kind == "carrier":
            return node
        if kind == "module" or node.get("parent") is None:
            return _board_ancestor(components, component)
        if node["id"] in seen:
            raise CompileError(f"cyclic containment at '{node['id']}'")
        seen.add(node["id"])
        node = components[node["parent"]]


def _positioned(components: dict[str, dict], predicate: Callable[[dict], bool],
                modules: dict[str, int]) -> list[dict]:
    """Every component matching `predicate`, indexed into its module and
    given a slot.

    `modules` maps a grouping module's component id to its index, shared
    across every kind positioned for one configuration so a node, a router
    and an I/O board that share a module agree on its index; callers seed
    it by positioning nodes first. Ordering is by component id, which is
    deterministic and -- for every configuration this compiler currently
    reaches -- already the SGI-documented order (module_instances prefixes
    "node0-", "node1-", ...; Origin 2000 node board instances prefix
    "node-board-1-".."node-board-4-", so their Hub ids sort the same way).
    """
    found = sorted((item for item in components.values() if predicate(item)),
                   key=lambda item: item["id"])
    per_module_next: dict[str, int] = {}
    entries = []
    for component in found:
        module = _grouping_module(components, component)
        module_index = modules.setdefault(module["id"], len(modules))
        board = _board_ancestor(components, component)
        slot = None
        hub_slot_bits = None
        if board is not None:
            declared = board.get("physical_slot")
            if isinstance(declared, dict) and isinstance(declared.get("number"), int):
                slot = declared["number"]
                hub_slot_bits = declared.get("hub_slot_bits")
        if slot is None:
            slot = per_module_next.get(module["id"], 0)
        per_module_next[module["id"]] = slot + 1
        scope = _node_scope(components, component)
        entries.append({"id": component["id"], "component": component,
                        "board_id": scope["id"] if scope is not None else component["id"],
                        "module_id": module["id"], "module_index": module_index,
                        "slot": slot, "hub_slot_bits": hub_slot_bits})
    return entries


def _fabric_links(model: dict, components: dict[str, dict],
                   node_index: dict[str, int], router_index: dict[str, int],
                   io_peer_index: dict[str, int]) -> list[dict]:
    """Fabric-bus links between two Hub/Router endpoints, port-numbered.

    Mirrors `origin2000_model.compile_physical_graph`'s link extraction,
    which already makes no per-product distinction; a node's port is
    always 0 (one network interface per Hub or Bedrock), a router's port
    comes from its `fabric_port` connection attribute.

    A chassis that authors node-population rows lists the links of every
    row it accepts, and two rows may wire one Hub differently (a
    two-node deskside's Null Router, a four-node one's Router port), so
    its endpoints are checked once per row instead
    (`_compile_node_populations`), not across the whole list here.
    """
    per_row = bool((model["composition"].get("topology") or {}).get("node_populations"))
    vertices = {**{cid: ("NODE", index) for cid, index in node_index.items()},
                **{cid: ("ROUTER", index) for cid, index in router_index.items()},
                **{cid: ("IO_PEER", index) for cid, index in io_peer_index.items()}}
    occupied = set()
    links = []
    for bus in model["buses"]:
        if bus["kind"] != "fabric":
            continue
        attachments = _connections_for_bus(model, bus["id"])
        real = [item for item in attachments if item["component"] in vertices]
        if len(real) < 2:
            # A one-ended fabric bus (an expansion port this configuration
            # leaves unwired, such as the Origin 200's single-node
            # `craylink`, with no second attachment at all) or one cabled
            # to an authored but unpopulated connector (the Origin 300's
            # NUMAlink port, "cabled to nothing on one chassis") names no
            # link at all; that is not a missing fact, it is the absence
            # of a link.
            others = [item for item in attachments if item["component"] not in vertices]
            if any(components.get(item["component"], {}).get("kind") != "connector"
                   for item in others):
                raise CompileError(
                    f"fabric bus '{bus['id']}' has an endpoint that is "
                    "neither a Hub/Router nor an unpopulated connector"
                )
            continue
        if len(real) > 2:
            raise CompileError(
                f"fabric bus '{bus['id']}' has more than two Hub/Router endpoints")
        link = bus.get("link")
        if not isinstance(link, dict) or "kind" not in link:
            raise CompileError(
                f"fabric bus '{bus['id']}' has two endpoints but authors no "
                "link.kind; format 2 needs it to select SGIModelFabricLinkKind"
            )
        kind = link["kind"]
        if kind not in {"midplane", "cable", "xpress-cable", "carrier", "null-router"}:
            raise CompileError(f"fabric bus '{bus['id']}' has an unsupported link kind '{kind}'")
        ends = []
        for attachment in real:
            cid = attachment["component"]
            vertex_kind, index = vertices[cid]
            if vertex_kind in {"NODE", "IO_PEER"}:
                port = 0
            else:
                port = _integer(attachment, "fabric_port", f"router '{cid}' fabric endpoint", 8)
                facts = components[cid]["router_asic"]
                if not 1 <= port <= facts["port_count"]:
                    raise CompileError(
                        f"router '{cid}' fabric port is out of range")
                if port in facts.get("disabled_ports", ()):
                    raise CompileError(
                        f"router '{cid}' fabric port {port} is disabled")
                if (model["machine"]["generation"] == "SN1"
                        and any(vertices[a["component"]][0] == "IO_PEER"
                                for a in real)
                        and not 2 <= port <= 5):
                    raise CompileError(
                        "Origin 300 PCI expansion requires router ports 2-5")
            key = (vertex_kind, index, port)
            if key in occupied and not per_row:
                raise CompileError(f"fabric endpoint {key} is attached twice")
            occupied.add(key)
            ends.append({"kind": vertex_kind, "index": index, "port": port})
        links.append({"name": bus["id"], "ends": ends, "kind": kind})
    return links


def _connections_for_bus(model: dict, bus_id: str) -> list[dict]:
    return [item for item in model["connections"] if item["bus"] == bus_id]


def _split_bridge_parents(model: dict, components: dict[str, dict]) -> set[str]:
    """`pci-host-bridge` components superseded by their own head children.

    The Origin 2000/200 family's Bridge is itself both the identity-holder
    and the one XIO attachment point for its board. The Origin 300
    XBridge instead splits into two independently-widgeted heads, each a
    `subfunction` child that masters its own PCI bus (the option bus and
    the IO-8 bus); the parent XBridge component never itself attaches to
    XIO. A parent whose children already do this is excluded from
    `pci-host-bridge` positioning so it does not appear as an orphaned,
    unattached board; the Bedrock compile path positions its head children
    directly instead (see `_compile_bedrock_io_boards`).
    """
    pci_masters = {bus["master"] for bus in model["buses"]
                   if bus["kind"] == "pci" and "master" in bus}
    parents = set()
    for cid in pci_masters:
        component = components.get(cid)
        if component is None:
            continue
        parent = components.get(component.get("parent"))
        if parent is not None and parent.get("kind") == "pci-host-bridge":
            parents.add(parent["id"])
    return parents


_OCCUPANT_PLACEMENT_FIELDS = ("widget", "controlled_by", "xio")

# XIO widgets that attach to a connector's bus directly, with no
# separate `pci-host-bridge` chip standing in for the board: XG, the
# InfiniteReality pipe's XIO-to-graphics ASIC on its geometry board
# (docs/system/mips/sgi/ip27.rst), and HQ4, the SI graphics
# board's (MGRAS) host interface.
# A board's `hardware_kind` here is what `_XIO_BOARD_KINDS` (this module,
# `_compile_io_board`) later maps to a catalogue preset; the two dicts
# name the same boards from two different components of the same board
# (this one keys the widget attachment, `_XIO_BOARD_KINDS` keys the
# enclosing board). A direct Odyssey widget is a board preset; a V-brick's
# internal Odyssey belongs to the enclosing V-brick preset instead.
_XIO_WIDGET_KINDS = frozenset({"xg", "hq4", "odyssey"})


def _is_xio_occupant(component: dict) -> bool:
    """True for the one component an occupied connector's XIO bus
    attaches to: a `pci-host-bridge` (a PCI Bridge/XBridge chip), or a
    board of a declared XIO widget kind that attaches to XIO
    directly with no separate Bridge (`_XIO_WIDGET_KINDS`). Either is
    identity-bearing: `model_composition.validate_synthetic_identities`
    makes the same distinction for the same structural reason.
    """
    return (component.get("kind") == "pci-host-bridge"
            or component.get("hardware_kind") in _XIO_WIDGET_KINDS)


def _inside_vbrick(components: dict[str, dict], component: dict) -> bool:
    """A V-brick's internal V12 belongs to its enclosing XBridge preset."""
    parent = component.get("parent")
    while parent is not None:
        ancestor = components[parent]
        if ancestor.get("kind") == "module":
            return ancestor.get("hardware_kind") == "vbrick"
        parent = ancestor.get("parent")
    return False


def _slot_label(connector: dict) -> str:
    """The IRIX slot name of an XIO connector position, from its authored
    location: `IO5` is `io5`, the name `/hw/module/1/slot/io5` and a
    `-device ...,slot=io5` both use.
    """
    location = (connector.get("connector") or {}).get("location")
    if not isinstance(location, str) or not location.strip():
        raise CompileError(f"XIO connector '{connector['id']}' has no location")
    return location.strip().lower()


def _occupied_connectors(model: dict, components: dict[str, dict]) -> dict[str, str]:
    """Each occupied connector's id, mapped to the Bridge (or bridge-less
    XIO widget board, `_is_xio_occupant`) of the board in it.

    The composition's `connector_population` names the occupant board; the
    occupant component is that board's one Bridge or widget attached to
    the connector's own XIO bus. The connector keeps the slot's
    placement (widget, controlling node, physical port), so that
    attachment must carry none of its own: two widget claims on one slot
    would be a contradiction, not a refinement.
    """
    occupied = {}
    xio_buses = {bus["id"] for bus in model["buses"] if bus["kind"] == "xio"}
    for selection in model["composition"].get("connector_population", []):
        if selection.get("occupancy") != "occupied":
            continue
        connector = selection["component"]
        occupant = selection["occupant"]
        if not any(item["component"] == connector and item["bus"] in xio_buses
                   for item in model["connections"]):
            continue
        # Everything fitted under the connector, not only the occupant's
        # own subtree: an Onyx2 rack's Xtown occupies the slot, and the
        # pipe whose XG answers on the slot's link hangs beside it.
        within = {connector}
        while True:
            children = {cid for cid, item in components.items()
                        if item.get("parent") in within}
            if children <= within:
                break
            within |= children
        buses = {item["bus"] for item in model["connections"]
                 if item["component"] == connector}
        attachments = [
            item for item in model["connections"]
            if item["bus"] in buses and item["component"] in within
            and _is_xio_occupant(components[item["component"]])]
        if len(attachments) != 1:
            raise CompileError(
                f"occupant '{occupant}' has no Bridge on connector '{connector}'"
                if not attachments else
                f"occupant '{occupant}' has more than one Bridge on connector "
                f"'{connector}'")
        attachment = attachments[0]
        for field in _OCCUPANT_PLACEMENT_FIELDS:
            if field in attachment:
                raise CompileError(
                    f"occupant Bridge '{attachment['component']}' authors its own "
                    f"'{field}'; it takes its placement from connector '{connector}'")
        occupied[connector] = attachment["component"]
    return occupied


def _xio_cable_ends(model: dict, components: dict[str, dict],
                    node_index: dict[str, int]) -> list[dict]:
    """Each authored XIO cable's two ends, as the graph index names them.

    Resolution already checked that an end is either a node's XIO (II)
    connector, on an XIO bus its node ASIC masters, or a connector naming
    a port of the crossbar it sits on. A node end carries the node's
    position, a crossbar end its crossbar and port.
    """
    buses = {item["id"]: item for item in model["buses"]}
    cables = []
    for cable in model.get("xio_cables", []):
        ends = []
        for end in cable["ends"]:
            connector = components[end]
            port = connector["connector"].get("port")
            if port is not None:
                ends.append({"kind": "crossbar", "id": connector["parent"],
                             "port": port})
                continue
            parent = components.get(connector.get("parent"), {})
            if parent.get("kind") == "board":
                ends.append({"kind": "io-board", "id": parent["id"]})
                continue
            masters = {buses[item["bus"]].get("master")
                       for item in model["connections"]
                       if item["component"] == end
                       and buses.get(item["bus"], {}).get("kind") == "xio"}
            nodes = sorted(master for master in masters if master in node_index)
            if len(nodes) != 1:
                raise CompileError(
                    f"XIO cable '{cable['id']}' end '{end}' reaches no one "
                    "node II")
            ends.append({"kind": "node", "id": nodes[0]})
        cables.append({"id": cable["id"], "ends": ends})
    return cables


def _cabled_xbridges(model: dict, components: dict[str, dict]) -> set[str]:
    """The XBridge chips in an I/O brick: a chip with a crossbar section
    in a module that carries no node, so only an XIO cable reaches it.

    Its PCI heads are compiled with the node its cable reaches
    (`_compile_brick_xbridge_heads`), not as XIO boards of their own.
    """
    node_modules = {
        _grouping_module(components, item)["id"]
        for item in components.values() if item.get("kind") == "node-asic"}
    chips = set()
    for crossbar in components.values():
        chip = components.get(crossbar.get("parent"), {})
        if (crossbar.get("kind") == "crossbar"
                and chip.get("kind") == "pci-host-bridge"
                and chip.get("hardware_kind") == "xbridge"
                and _grouping_module(components, chip)["id"]
                not in node_modules):
            chips.add(chip["id"])
    return chips


def _cabled_nodes(cables: list[dict]) -> dict[str, set[str]]:
    """Which node ASICs reach each enclosure crossbar over an XIO cable.

    A crossbar is off-board exactly when a cable ends on one of its ports.
    The compiler never infers a cable from where a crossbar is contained.
    A crossbar reached only through another crossbar maps to no node.
    """
    reached: dict[str, set[str]] = {}
    for cable in cables:
        for end in cable["ends"]:
            if end["kind"] == "crossbar":
                reached.setdefault(end["id"], set())
        crossbars = [end["id"] for end in cable["ends"]
                     if end["kind"] == "crossbar"]
        nodes = {end["id"] for end in cable["ends"] if end["kind"] == "node"}
        for crossbar in crossbars:
            reached[crossbar] |= nodes
    return reached


def index_graph(model: dict) -> dict:
    """Build the typed graph index a configuration's compile reads.

    Returns node/router/crossbar/io_board positions, XIO attachments and
    slots, and fabric links -- every fact the record-level `_compile_*`
    functions below need, gathered once instead of per record.
    """
    for connection in model["connections"]:
        if ("pci_head" in connection
                and connection.get("role") != "bridge-downstream"):
            raise CompileError(
                "pci_head is valid only on bridge-downstream connections")
    components = _components_by_id(model)
    buses_by_id = {item["id"]: item for item in model["buses"]}
    for connection in model["connections"]:
        if "pci_head" not in connection:
            continue
        bus = buses_by_id.get(connection["bus"])
        if bus is None or bus["kind"] != "pci":
            raise CompileError(
                "pci_head requires a bridge-downstream PCI bus")
        host = components.get(connection["component"])
        if (host is None or host.get("kind") != "pci-host-bridge"
                or host.get("hardware_kind") != "pic"):
            raise CompileError(
                "pci_head requires a downstream bus owned by an explicitly "
                "described PIC host")
    modules: dict[str, int] = {}
    nodes = _positioned(components, lambda item: item.get("kind") == "node-asic", modules)
    io_peers = _positioned(
        components,
        lambda item: (item.get("kind") == "bus-controller"
                      and item.get("hardware_kind") == "bedrock"),
        modules,
    )
    routers = _positioned(components, lambda item: item.get("kind") == "router-asic", modules)
    peer_ids = {peer["id"] for peer in io_peers}
    assembly_modules = {
        raw["module"]
        for raw in model["machine"].get("emulation", {}).get("io_assemblies", [])
        if raw.get("kind") == "origin300-pci-expansion"
        and raw.get("peer") in peer_ids and raw.get("module") in components
    }
    pic_host_ids = {cid for cid, item in components.items()
                    if item.get("kind") == "pci-host-bridge"
                    and item.get("hardware_kind") == "pic"}
    io9_ids = {
        cid for cid, item in components.items()
        if item.get("kind") == "board" and item.get("hardware_kind") == "io9"
    }
    io9_buses = {connection["bus"] for connection in model["connections"]
                 if connection.get("role") == "endpoint"
                 and connection["component"] in components
                 and any(
                     _is_within(components,
                                components[connection["component"]], board)
                     for board in io9_ids)}
    io9_host_ids = {
        connection["component"] for connection in model["connections"]
        if connection.get("role") == "bridge-downstream"
        and connection["bus"] in io9_buses
    }
    descriptor_host_ids = pic_host_ids | io9_host_ids
    split_bridges = _split_bridge_parents(model, components)
    brick_xbridges = _cabled_xbridges(model, components)
    io_board_components = {cid: item for cid, item in components.items()
                            if cid not in split_bridges
                            and cid not in descriptor_host_ids
                            and cid not in brick_xbridges
                            and not (item.get("hardware_kind") == "xbridge"
                                     and any(_is_within(components, item, module)
                                             for module in assembly_modules))}
    io_boards = _positioned(
        io_board_components,
        lambda item: _is_xio_occupant(item)
        and not (item.get("hardware_kind") == "odyssey"
                 and _inside_vbrick(components, item)),
        modules,
    )
    for component in sorted(components.values(), key=lambda item: item["id"]):
        if component.get("kind") == "module":
            modules.setdefault(component["id"], len(modules))
    crossbars = sorted(
        (item for item in components.values() if item.get("kind") == "crossbar"),
        key=lambda item: item["id"])
    crossbar_index = {item["id"]: index for index, item in enumerate(crossbars)}
    node_index = {item["id"]: index for index, item in enumerate(nodes)}
    xio_cables = _xio_cable_ends(model, components, node_index)
    enclosure_crossbars = _cabled_nodes(xio_cables)
    io_peer_index = {item["id"]: index for index, item in enumerate(io_peers)}
    # A XIO attachment's `controlled_by` names the controlling
    # node's *board*, not its Hub component, so a lookup by board id
    # reaches the same node index.
    node_index_by_board = {item["board_id"]: index for index, item in enumerate(nodes)}
    router_index = {item["id"]: index for index, item in enumerate(routers)}
    io_index = {item["id"]: index for index, item in enumerate(io_boards)}
    # An occupied connector's attachment places the Bridge of the board
    # fitted in it; that Bridge's own attachment carries no placement and
    # is skipped below.
    occupied = _occupied_connectors(model, components)
    occupant_bridges = set(occupied.values())
    # A board sharing an occupied connector's link with that connector's
    # widget, answering no widget itself: the Onyx2 rack's Xtown, which
    # extends the link over a cable to the pipe.
    link_extenders = {
        item["component"] for connector in occupied
        for bus in {c["bus"] for c in model["connections"] if c["component"] == connector}
        for item in _connections_for_bus(model, bus)
        if item["component"] != connector
        and components.get(item["component"], {}).get("kind") == "board"
        and _is_within(components, components[item["component"]], connector)}
    # A widget whose own board names no slot (the Onyx2 rack's pipe, in
    # its graphics module) sits at the slot of the board occupying its
    # connector (the Xtown).
    occupant_slots = {}
    for selection in model["composition"].get("connector_population", []):
        declared = components.get(selection.get("occupant"), {}).get("physical_slot")
        if selection["component"] in occupied and isinstance(declared, dict):
            occupant_slots[occupied[selection["component"]]] = declared["number"]
    for entry in io_boards:
        board = _board_ancestor(components, entry["component"])
        if (entry["id"] in occupant_slots and
                not isinstance((board or {}).get("physical_slot"), dict)):
            entry["slot"] = occupant_slots[entry["id"]]
    # The IRIX slot name of the XIO position a board sits in (io1, io5):
    # its connector's location when fitted into one, else its own board's
    # numbered io slot. Onboard I/O has neither.
    connector_of = {widget: connector for connector, widget in occupied.items()}
    for entry in io_boards:
        board = _board_ancestor(components, entry["component"])
        declared = (board or {}).get("physical_slot")
        if entry["id"] in connector_of:
            entry["label"] = _slot_label(components[connector_of[entry["id"]]])
        elif isinstance(declared, dict) and declared.get("kind") == "io":
            entry["label"] = f"io{declared['number']}"
        else:
            entry["label"] = None
    board_order: list[str] = []

    # Every SGIModelXioAttachment names which node hosts one occupied
    # widget: an I/O board's Bridge, whether reached through a crossbar
    # (crossbar_index >= 0, node_index from the attachment's own
    # `controlled_by`) or wired directly to the node's own Hub
    # (crossbar_index -1, node_index the attaching node, decode facts from
    # the Bridge's own `XIO` connection detail); or a node's own Hub
    # entering its midplane Crossbow at a widget number (crossbar_index
    # >= 0, node_index the attaching node itself) -- the module's own
    # host port on the crossbar it is wired to, per the reviewed YAML's
    # XIO buses.
    xio_attachments = []
    # Attachments of graphics pipe boards: a V-brick's V12 is compiled on
    # the enclosure crossbar its cable reaches.
    pipe_attachments = []
    xio_slots = []
    pipe_ports: dict[str, tuple[str, int]] = {}
    seen_widgets: set[tuple[int, int]] = set()
    for bus in model["buses"]:
        if bus["kind"] != "xio":
            continue
        master = bus.get("master")
        master_component = components.get(master)
        if (master_component is not None and
                master_component.get("hardware_kind") in {"bedrock", "xbridge"}):
            owning_assembly = next(
                (module for module in assembly_modules
                 if _is_within(components, master_component, module)), None)
            if owning_assembly is not None:
                # The typed assembly owns these internal XIO links and heads.
                for attachment in _connections_for_bus(model, bus["id"]):
                    component = components.get(attachment["component"])
                    if (component is None or not
                            _is_within(components, component, owning_assembly)):
                        raise CompileError(
                            f"I/O assembly XIO bus '{bus['id']}' leaves its module")
                continue
        if master_component is not None and master_component.get("hardware_kind") == "bedrock":
            # The IO-8 heads are handled by the Bedrock compiler. An
            # occupied rear connector still places an external board on
            # the node XBridge, with its widget number on the connector.
            for attachment in _connections_for_bus(model, bus["id"]):
                connector = attachment["component"]
                board = occupied.get(connector)
                if board is None:
                    continue
                widget = _integer(
                    attachment, "widget", f"XIO connector '{connector}'", 8)
                if board not in io_index:
                    raise CompileError(
                        f"XIO connector '{connector}' has no board occupant")
                io_boards[io_index[board]]["crossbar_index"] = -1
                io_boards[io_index[board]]["widget"] = widget
                board_order.append(board)
                xio_attachments.append({
                    "crossbar_index": -1, "widget": widget,
                    "node_index": node_index[master],
                })
            continue
        if (master_component is not None
                and master_component.get("hardware_kind") == "xbridge"
                and _inside_vbrick(components, master_component)):
            # The V-brick preset owns its internal XIO ports and V12.
            continue
        if master_component is not None and master_component.get("kind") == "board":
            # A passive cable adapter's own links (the GIGAchannel's
            # Crosstown boards and the XIO cables between them) are
            # physical cabling: no widget answers on them, and the
            # Crossbow's own link buses carry each widget they reach.
            continue
        crossbar = crossbar_index.get(master)
        master_node = node_index.get(master)
        for attachment in _connections_for_bus(model, bus["id"]):
            cid = attachment["component"]
            if cid == master or cid in occupant_bridges or cid in link_extenders:
                continue
            component = components.get(cid)
            if component is None:
                raise CompileError(f"XIO attachment '{cid}' names no component")
            if cid in descriptor_host_ids:
                # PIC records carry their own typed host reference; their
                # single upstream route is compiled with that record below.
                continue
            if component.get("parent") in brick_xbridges:
                # An I/O brick XBridge's own PCI head, compiled with its
                # cabled node by `_compile_brick_xbridge_heads`.
                continue
            if crossbar is None and component.get("kind") == "board":
                # A Hub cabled to a passive adapter rather than a widget:
                # the Crosstown board that replaces the XTalk jumper.
                continue
            if crossbar is None:
                # Direct attachment: the master is the node's own Hub, and
                # the one endpoint (a Bridge) is the widget this attachment
                # describes, decoded from its own `XIO` detail.
                if master_node is None:
                    raise CompileError(
                        f"XIO bus '{bus['id']}' has neither a Crossbow "
                        "master nor a node master"
                    )
                detail = attachment.get("xio")
                if not isinstance(detail, dict):
                    raise CompileError(
                        f"direct XIO attachment '{cid}' on bus '{bus['id']}' "
                        "has no 'xio' placement detail"
                    )
                widget = _integer(detail, "enumerated_widget", f"component '{cid}'", 8)
                discovery = _integer(detail, "discovery_widget", f"component '{cid}'", 8)
                decoded = detail.get("decoded_widgets")
                if not isinstance(decoded, list) or not decoded:
                    raise CompileError(
                        f"direct XIO attachment '{cid}' has no decoded_widgets"
                    )
                mask = 0
                for value in decoded:
                    _validate_integer(value, 8, f"component '{cid}' decoded widget")
                    mask |= 1 << value
                xio_attachments.append({
                    "crossbar_index": -1, "widget": widget, "node_index": master_node,
                    "decoded_widget_mask": mask, "discovery_widget": discovery,
                })
                if cid in io_index:
                    io_boards[io_index[cid]]["crossbar_index"] = -1
                    io_boards[io_index[cid]]["widget"] = widget
                    board_order.append(cid)
                continue
            if (component.get("hardware_kind") == "xg"
                    and master in enclosure_crossbars
                    and "widget" not in attachment):
                # A G-brick pipe cabled to a free port of an I/O brick's
                # crossbar: it answers at that port, and the one node whose
                # cable reaches the crossbar hosts it.
                ports = [
                    components[item["component"]]["connector"]["port"]
                    for item in _connections_for_bus(model, bus["id"])
                    if components[item["component"]].get("kind") == "connector"
                    and components[item["component"]].get("parent") == master
                    and components[item["component"]]["connector"].get("port")
                    is not None]
                hosts = sorted(enclosure_crossbars[master])
                if len(ports) != 1 or len(hosts) != 1:
                    raise CompileError(
                        f"pipe '{cid}' on crossbar '{master}' needs one "
                        "cabled port and one host node")
                host_board = next(item["board_id"] for item in nodes
                                  if item["id"] == hosts[0])
                attachment = {**attachment, "widget": ports[0],
                              "controlled_by": host_board}
                pipe_ports[cid] = (master, ports[0])
                # The record's label, which the machine requires on a pipe cabled to a
                # crossbar; a `-device sgi-kona,slot=` names the board's id.
                io_boards[io_index[cid]]["label"] = _board_ancestor(
                    components, component)["id"]
            if "widget" not in attachment:
                if cid in occupied:
                    raise CompileError(
                        f"occupied connector '{cid}' has no widget number")
                if component.get("kind") == "connector":
                    # An unpopulated position whose widget number is
                    # itself unresolved (an open question in the
                    # resolved model, not merely an empty slot with a
                    # known number) -- nothing format 2 can name yet.
                    continue
                raise CompileError(
                    f"XIO attachment '{cid}' has no widget number"
                )
            widget = _integer(attachment, "widget", f"XIO attachment '{cid}'", 8)
            key = (crossbar, widget)
            if key in seen_widgets:
                raise CompileError(f"Crossbow widget {widget} is attached twice")
            seen_widgets.add(key)
            board = occupied.get(cid, cid)
            if cid in node_index:
                # The node's own Hub entering this crossbar: a host
                # attachment naming the node itself, not a controlling
                # node.
                xio_attachments.append({
                    "crossbar_index": crossbar, "widget": widget,
                    "node_index": node_index[cid],
                    "decoded_widget_mask": 0, "discovery_widget": 0,
                })
            elif board in io_index:
                controller = attachment.get("controlled_by")
                controller_index = node_index_by_board.get(controller)
                if controller_index is None:
                    raise CompileError(
                        f"I/O board '{board}' names no known controlling node"
                    )
                io_boards[io_index[board]]["crossbar_index"] = crossbar
                io_boards[io_index[board]]["widget"] = widget
                board_order.append(board)
                xio_attachments.append({
                    "crossbar_index": crossbar, "widget": widget,
                    "node_index": controller_index,
                    "decoded_widget_mask": 0, "discovery_widget": 0,
                })
                if (components[board].get("hardware_kind") == "odyssey" or
                        (master in enclosure_crossbars and
                         (_board_ancestor(components, components[board]) or
                          {}).get("hardware_kind") in
                          ("pci-carrier", "pic-outer"))):
                    # A graphics pipe, or a PCI bridge board standing in for a
                    # P-brick's downstream XBridge head, on a crossbar port.
                    pipe_attachments.append(xio_attachments[-1])
            elif component.get("kind") == "connector":
                controller = attachment.get("controlled_by")
                controller_index = node_index_by_board.get(controller)
                if controller_index is None:
                    raise CompileError(
                        f"XIO slot '{cid}' names no known controlling node"
                    )
                xio_slots.append({
                    "crossbar_index": crossbar, "widget": widget,
                    "controlling_node": controller_index,
                    "id": cid, "label": _slot_label(component),
                })
            else:
                raise CompileError(
                    f"XIO attachment '{cid}' is neither an I/O board, "
                    "a node's own host port nor an unpopulated slot"
                )
    pipe_keys = {(crossbar_index[crossbar], port)
                 for crossbar, port in pipe_ports.values()}
    for record in [*xio_attachments, *xio_slots]:
        if record["crossbar_index"] < 0:
            continue
        crossbar = crossbars[record["crossbar_index"]]["id"]
        if crossbar not in enclosure_crossbars:
            continue
        node = nodes[record.get("node_index", record.get("controlling_node"))]
        if node["id"] not in enclosure_crossbars[crossbar]:
            raise CompileError(
                f"XIO attachment on enclosure crossbar '{crossbar}' names "
                f"node '{node['id']}', which no XIO cable joins to it")
        if any(record is item for item in pipe_attachments):
            # A graphics pipe cabled to a V-brick's XBridge: an I/O board
            # on that chip's Crosstalk port, built with the node its
            # cable reaches.
            continue
        if (record["crossbar_index"], record["widget"]) in pipe_keys:
            continue
        raise CompileError(
            f"XIO attachments on enclosure crossbar '{crossbar}' are not "
            "compiled yet")
    for board in io_boards:
        crossbar = next(
            (item["id"] for item in components.values()
             if item.get("kind") == "crossbar"
             and item["id"] in enclosure_crossbars
             and _is_within(components, item, board["id"])), None)
        if crossbar is not None:
            raise CompileError(
                f"I/O board '{board['id']}' carries enclosure crossbar "
                f"'{crossbar}'; PCI heads on an enclosure crossbar are not "
                "compiled yet")
    for board in io_boards:
        if "crossbar_index" not in board:
            raise CompileError(f"I/O board '{board['id']}' has no XIO attachment")
    # QEMU pairs board-owning attachments with io_boards by order
    # (sgi_machine_index_xio_attachments), so the two must agree.
    if board_order != [board["id"] for board in io_boards]:
        raise CompileError(
            f"I/O boards {[board['id'] for board in io_boards]} are not in "
            f"XIO attachment order {board_order}")

    links = _fabric_links(model, components, node_index, router_index, io_peer_index)

    module_order = sorted(modules.items(), key=lambda item: item[1])
    return {
        "components": components,
        "nodes": nodes, "io_peers": io_peers,
        "routers": routers, "crossbars": crossbars,
        "pic_host_ids": pic_host_ids,
        "descriptor_host_ids": descriptor_host_ids,
        "io_boards": io_boards, "xio_attachments": xio_attachments,
        "xio_slots": xio_slots, "links": links, "pipe_ports": pipe_ports,
        "xio_cables": xio_cables, "enclosure_crossbars": enclosure_crossbars,
        "brick_xbridges": brick_xbridges,
        "modules": [{"id": module_id, "index": index} for module_id, index in module_order],
    }


# ---------------------------------------------------------------------------
# Record extraction
# ---------------------------------------------------------------------------

def _synthetic_serial(model: dict, component_id: str, kind: str, node_index: int) -> int:
    """A component's emulator serial, from either serial mechanism in use.

    The Origin 200 family names one base and a per-node stride per kind
    (`machine.emulation.synthetic_serials`); the Origin 2000 family names
    one explicit value per component (`machine.emulation.synthetic_identities`).
    Both are emulator-assigned identities, never hardware evidence -- see
    each field's own `reason`/provenance in the resolved model -- so each
    must carry the synthetic-serial marker (synthetic_serial.py).
    """
    emulation = model["machine"].get("emulation", {})
    explicit = emulation.get("synthetic_identities")
    serial = None
    if isinstance(explicit, list):
        for entry in explicit:
            if entry.get("component") == component_id:
                if serial is not None:
                    raise CompileError(
                        f"component '{component_id}' has more than one "
                        "synthetic identity")
                serial = num(entry["serial"])
    bases = emulation.get("synthetic_serials")
    if serial is None and isinstance(bases, dict) and kind in bases:
        entry = bases[kind]
        serial = num(entry["base"]) + node_index * _integer(
            entry, "per_node_stride", f"synthetic_serials.{kind}")
    if serial is None:
        raise CompileError(f"component '{component_id}' has no synthetic serial")
    if not synthetic_serial.onewire_serial_marked(serial):
        raise CompileError(
            f"component '{component_id}' synthetic serial {serial:#014x} "
            "carries no synthetic-serial marker")
    return serial


_MIDPLANE_FIELDS = {"name": 14, "part": 12, "revision": 4}


def _module_onewire_parts(model: dict, module_id: str,
                          module_index: int) -> dict:
    """A module's two module-level one-wire parts, as the catalogue binds them.

    `machine.emulation.module_onewire_parts` names, per module with a shared
    module controller, the ROM serial of its family-0x09 MODULEID part and,
    when the catalogue knows its midplane's record, that midplane part's ROM
    serial and record. Both parts sit on the module's n1 Hub bus and the
    controller's midplane line. The serials are the module-identity letter Y
    and the midplane letter L at the module's index, so no two modules and
    no other part can share one.
    """
    emulation = model["machine"].get("emulation", {})
    found = None
    for entry in emulation.get("module_onewire_parts") or []:
        if entry.get("component") != module_id:
            continue
        if found is not None:
            raise CompileError(
                f"module '{module_id}' has more than one set of module "
                "one-wire parts")
        found = entry
    if found is None:
        return {}
    parts = {}
    for field, letter in (("identity_serial", "Y"), ("midplane_serial", "L")):
        if field not in found:
            continue
        serial = num(found[field])
        if not synthetic_serial.onewire_serial_marked(serial):
            raise CompileError(
                f"module '{module_id}' {field} {serial:#014x} carries no "
                "synthetic-serial marker")
        expected = synthetic_serial.onewire_serial(letter, module_index)
        if serial != expected:
            raise CompileError(
                f"module '{module_id}' {field} {serial:#014x} is not letter "
                f"{letter} at the module's index, {expected:#014x}")
        parts[field] = serial
    if "identity_serial" not in parts:
        raise CompileError(f"module '{module_id}' has no identity_serial")
    record = found.get("midplane")
    if (record is None) != ("midplane_serial" not in parts):
        raise CompileError(
            f"module '{module_id}' needs both or neither of midplane_serial "
            "and midplane")
    if record is not None:
        for field, width in _MIDPLANE_FIELDS.items():
            value = record.get(field)
            if (not isinstance(value, str) or not value or
                    len(value) > width or
                    any(not 0x20 < ord(ch) < 0x7f or ch in ":;"
                        for ch in value)):
                raise CompileError(
                    f"module '{module_id}' midplane {field} {value!r} does "
                    f"not fit a {width}-character record field")
        if len(record["part"]) != 12:
            raise CompileError(
                f"module '{module_id}' midplane part '{record['part']}' is "
                "not twelve characters")
        parts["midplane_record"] = {
            field: record[field] for field in ("part", "revision", "name")}
    return parts


def _check_module_onewire_parts(model: dict, modules: list[dict]) -> None:
    """Refuse a module with a shared controller and no MODULEID part, a
    binding for a module that has no shared controller or does not exist,
    and two modules sharing a module serial."""
    known = {module["id"]: module for module in modules}
    serials: dict[str, str] = {}
    for module in modules:
        if module["controller_index"] < 0 or not module["serial"]:
            continue
        if module["serial"] in serials:
            raise CompileError(
                f"modules '{serials[module['serial']]}' and '{module['id']}' "
                f"share module serial '{module['serial']}'")
        serials[module["serial"]] = module["id"]
    emulation = model["machine"].get("emulation", {})
    for entry in emulation.get("module_onewire_parts") or []:
        module = known.get(entry.get("component"))
        if module is None:
            raise CompileError(
                f"module one-wire parts name unknown module "
                f"'{entry.get('component')}'")
        if module["controller_index"] < 0:
            raise CompileError(
                f"module '{module['id']}' has no shared module controller to "
                "carry module one-wire parts")
    for module in modules:
        if module["controller_index"] >= 0 and "identity_serial" not in module:
            raise CompileError(
                f"module '{module['id']}' has no module one-wire parts")


_FLASH_KINDS = {"am29f080": "AM29F080"}


def _flash(model: dict, components: dict[str, dict], asic_kind: str, board_id: str) -> dict:
    """A node's boot-flash kind and total chip size. Which named views the
    flash controller answers, and their addresses, are fixed by the node
    ASIC (`SGIModelFlash`'s own QAPI comment) and are not carried here; the
    node device (`sn0.c` for HUB, `sn1-node.c` for BEDROCK) names them
    itself.

    A Hub finds its flash as a `kind: flash` component on its own board and
    sizes the chip from that component's "reset" view. Origin 300 authors
    no such component at all: its PROM is one operator-supplied payload
    (`machine.emulation.firmware_payload`), stated compatibility policy
    rather than a physical decoder claim (the "physical-reset-decoder" open
    question in the model-input directory/layers/modules/origin300-base.yaml). AM29F080
    is the one kind format 2 carries either way; naming it for a Bedrock
    node is the same stated emulator-compatibility choice this project's
    open questions already use for an unidentified physical part elsewhere,
    never a claim about the real IP45 chip. Flagged as an approximation.
    """
    if asic_kind == "bedrock":
        firmware = model["machine"].get("emulation", {}).get("firmware_payload")
        if not isinstance(firmware, dict):
            raise CompileError(
                "machine.emulation.firmware_payload is absent; a Bedrock "
                "node has no other boot flash fact"
            )
        size = num(_required(firmware, "size", "firmware_payload"))
        return {"kind": "AM29F080", "size": size}
    flash_id = _one_flash(components, board_id)
    flash = components[flash_id]
    # SGIModelFlashKind names exactly one part today; a product that leaves
    # its boot flash's `hardware_kind` unauthored (the Origin 200 family
    # does) still gets that one supported kind, since there is no other
    # value the type could mean. A product that authors a different part is
    # refused rather than silently coerced to it.
    hardware_kind = flash.get("hardware_kind", "am29f080")
    if hardware_kind not in _FLASH_KINDS:
        raise CompileError(f"flash '{flash_id}' names unsupported part '{hardware_kind}'")
    views = flash.get("views") or []
    reset_view = next((view for view in views if view.get("id") == "reset"), None)
    if reset_view is None:
        raise CompileError(f"flash '{flash_id}' has no reset view to size the chip")
    size = num(_required(reset_view, "size", f"flash '{flash_id}' view 'reset'"))
    return {"kind": _FLASH_KINDS[hardware_kind], "size": size}


def _processor(model: dict, cpu: dict) -> dict:
    """One catalogued processor assembly, keyed by part and selected SKU.

    prid/fpu_prid are identity registers a product authors directly on its
    populated CPU component today (the plan's vocabulary section moves
    them into the processors catalogue; that move has not landed for
    R10000). A product whose CPU component omits prid is refused by name
    rather than filled from another product's chip of the same part: the
    same part number does not guarantee the same revision's PRID, and this
    compiler does not read across configurations to find out.

    fpu_prid is different for R14000: no held source gives Origin 300's
    FPU identification register (the resolved model carries no
    `fpu_identification` for either r14000 variant). Per the packet's
    instruction, zero is emitted as the default when the register is
    absent; the QEMU header does not yet state this rule, but the
    builder step will adopt one when it lands. R10000 still requires
    the field explicitly authored, since Origin 200 and Origin 2000 both
    carry it.
    """
    part = _required(cpu, "hardware_kind", cpu["id"])
    identity = cpu.get("identity") or {}
    if part == "r16000":
        # The R16000 fits an IP53-family node board (the IP53 and the IP59
        # share its board layer), which supplies the processor's reset-mode
        # word; nothing here is keyed by topology name. A C-brick's IP35
        # board takes one too, as an approximation: no source shows a
        # shipped C-brick PIMM, so its flash block is the only board word
        # there is to hold the processor to.
        board_ip = model.get("machine", {}).get("board_ip")
        if board_ip not in ("IP53", "IP35"):
            raise CompileError(
                f"CPU '{cpu['id']}' is an R16000, which only an IP53-family "
                "node board takes (or, as an approximation, a C-brick's "
                "IP35 board)")
        clock_mhz = _integer(identity, "clock_mhz", f"CPU '{cpu['id']}'", 32)
        cache_mib = _integer(identity, "cache_mib", f"CPU '{cpu['id']}'", 16)
        reset_mode = _integer(
            identity, "r16000_reset_mode", f"CPU '{cpu['id']}'", 32)
        scache_bytes = _integer(
            identity, "r16000_scache_bytes", f"CPU '{cpu['id']}'", 64)
        # The board's firmware block, where the product authors one, and
        # the processor's own SKU are the sources; the copies on the CPU
        # must agree with them.
        board_word = model.get("machine", {}).get(
            "firmware_config", {}).get("processor_reset_mode")
        # The word's SS field (bits 18:16) selects the secondary cache the
        # part sizes itself from: 512 KiB shifted left by SS.
        if (512 << ((reset_mode >> 16) & 7)) * 1024 != cache_mib * 1024 * 1024:
            raise CompileError(
                f"CPU '{cpu['id']}' reset mode {reset_mode:#010x} selects a "
                f"{(512 << ((reset_mode >> 16) & 7)) // 1024} MiB secondary "
                f"cache, not its {cache_mib} MiB")
        if (scache_bytes != cache_mib * 1024 * 1024 or
                (board_word is not None and reset_mode != board_word)):
            raise CompileError(
                f"CPU '{cpu['id']}' does not match its board's "
                f"{clock_mhz} MHz, {cache_mib} MiB R16000: secondary cache "
                f"{scache_bytes:#x} bytes, reset mode {reset_mode:#010x}"
                + ("" if board_word is None else
                   f" against the firmware block's {board_word:#010x}"))
        if board_ip == "IP35":
            flash = model.get("machine", {}).get("emulation", {}).get(
                "ip35_firmware")
            if (not isinstance(flash, dict) or
                    (flash.get("cpu_mode_word", 0) ^ reset_mode) & 0x01ffffff):
                raise CompileError(
                    f"CPU '{cpu['id']}' reset mode {reset_mode:#010x} "
                    "disagrees with the C-brick's flash word "
                    + ("(none authored)" if not isinstance(flash, dict) else
                       f"{flash.get('cpu_mode_word', 0):#010x}"))
        record = {
            # As for the other parts, the cache is part of the name: the
            # Origin 350 and the Tezro both run 700 MHz, with 8 and 4 MiB.
            "id": f"r16000-{clock_mhz}mhz-{cache_mib}mb",
            "kind": "R16000",
            "clock_hz": clock_mhz * 1_000_000,
            "cache_mib": cache_mib,
            "mode_bits": reset_mode,
        }
        if "cache_clock_mhz" in identity:
            record["cache_clock_hz"] = 1_000_000 * _integer(
                identity, "cache_clock_mhz", f"CPU '{cpu['id']}'", 32)
        # A board that authors a PRId fits that revision of the part; one
        # that does not keeps the CPU model's own (the 1.0 GHz part).
        if "processor_identification" in identity:
            record["prid"] = num(identity["processor_identification"])
        return record
    return _processor_record(part, identity, f"CPU '{cpu['id']}'")


def _processor_record(part: str, identity: dict, label: str) -> dict:
    """The catalogue record for one fitted part with @identity's clock,
    cache and identity registers; mode_bits is the caller's."""
    if part not in ("r10000", "r12000", "r14000"):
        raise CompileError(
            f"{label} names unsupported part '{part}' "
            "(no reset-mode projection is available)"
        )
    clock_mhz = _integer(identity, "clock_mhz", label, 32)
    cache_mib = _integer(identity, "cache_mib", label, 16)
    cache_clock_mhz = _integer(identity, "cache_clock_mhz", label, 32)
    required = ("processor_identification",) + (
        () if part == "r14000" else ("fpu_identification",))
    for field in required:
        if field not in identity:
            raise CompileError(
                f"{label} authors no {field}; format 2 needs an identity "
                "register this catalogue does not yet carry for this product"
            )
    return {
        # The cache is part of the name: one clock can come with more than
        # one cache size (the Origin 200's 180 MHz modules).
        "id": f"{part}-{clock_mhz}mhz-{cache_mib}mb",
        "kind": part.upper(),
        "prid": num(identity["processor_identification"]),
        # No held source gives Origin 300's R14000 FPU identification, so
        # an absent one is zero.
        "fpu_prid": num(identity.get("fpu_identification", 0)),
        "clock_hz": clock_mhz * 1_000_000,
        "cache_clock_hz": cache_clock_mhz * 1_000_000,
        "cache_mib": cache_mib,
        # mode_bits is filled in by the caller, once per configuration:
        # the reset-mode word is a property of the machine's firmware
        # configuration, not of one processor's identity.
    }


# The processor clocks at which the stock IP27 PROM disables a 256 MB DIMM
# bank, read from the flash configuration block (PROM 6.156 disassembly,
# recorded in the Hub memory datasheet). QEMU's sn0.c applies the same rule.
_IP27_PROM_NO_256MB_BANK_MHZ = (180, 195)


def _processor_options(model: dict, hub: dict, default: dict) -> list[dict]:
    """Every processor module a launch may select, the default first.

    Each is compiled from its catalogued variant: identity registers, cache
    clock and reset mode all come from the processors catalogue, and the
    memory totals the node accepts depend on whether the PROM keeps 256 MB
    banks at its clock.
    """
    firmware = model["machine"].get("firmware_config") or {}
    hub_clock_hz = firmware.get("hub_clock_hz",
                                (hub.get("identity") or {}).get("clock_hz"))
    constraints = (model["machine"].get("emulation") or {}).get(
        "emulator_constraints") or {}
    options = []
    for option in model["machine"]["processor_options"]:
        label = (f"offered {option['part']} {option['clock_mhz']} MHz/"
                 f"{option['cache_mib']} MiB")
        variant = next(
            (item for entry in model.get("processors", [])
             if entry.get("part") == option["part"]
             for item in entry.get("variants", [])
             if item.get("clock_mhz") == option["clock_mhz"]
             and item.get("cache_mib") == option["cache_mib"]), None)
        if variant is None or "reset_mode" not in variant:
            raise CompileError(f"{label} has no catalogued reset mode")
        assembly = _processor_record(option["part"], variant, label)
        divisor = variant["reset_mode"].get("secondary_cache_clock_divisor")
        if (not isinstance(divisor, (int, float)) or
                assembly["cache_clock_hz"] * divisor != assembly["clock_hz"]):
            raise CompileError(
                f"{label} names a {assembly['cache_clock_hz'] // 1_000_000} "
                "MHz cache clock its reset mode's cache clock divisor does "
                "not give")
        assembly["mode_bits"] = _compile_r10000_reset_mode(
            {"processor_reset_mode": variant["reset_mode"]},
            assembly["clock_hz"], hub_clock_hz, option["part"])
        if option["clock_mhz"] in _IP27_PROM_NO_256MB_BANK_MHZ:
            accepted = _accepted_memory_mib(model)
        else:
            sizes = constraints.get("accepted_bank_sizes_mib_with_256mb_banks")
            if not sizes:
                raise CompileError(
                    f"{label} keeps 256 MB banks, but emulator_constraints "
                    "names no accepted_bank_sizes_mib_with_256mb_banks")
            accepted = list(sizes)
        options.append({
            "assembly": assembly,
            "accepted_memory_mib": accepted,
            "cpus_per_node": list(option["processors_per_node"]),
        })
    if options[0]["assembly"] != default:
        raise CompileError(
            "the first offered processor is not the node's default assembly")
    return options


# The Config0 SCClkDiv code's divisor, in the R10000 family's encoding.
_SECONDARY_CACHE_CLOCK_DIVISORS = {1: 1, 2: 1.5, 3: 2, 4: 2.5, 5: 3}


def _ip35_processor_options(model: dict, default: dict,
                            ip35_firmware: dict) -> list[dict]:
    """Every processor a C-brick may be offered with, the default first.

    A C-brick's PIMM brings the reset word, cache clock and identity
    registers of its clock and cache from the processors catalogue, and
    the Bedrock board identity and flash word the product authors for it.
    The checks tie the flash word to the reset word and the reset word's
    cache size to the part, as for the fitted default, so a mistyped word
    is refused here, not found in a guest. The default is the processor
    the topology's nodes already fit.
    """
    accepted = _accepted_memory_mib(model)
    options = []
    for index, option in enumerate(model["machine"]["processor_options"]):
        label = (f"offered {option['part']} {option['clock_mhz']} MHz/"
                 f"{option['cache_mib']} MiB")
        variant = next(
            (item for entry in model.get("processors", [])
             if entry.get("part") == option["part"]
             for item in entry.get("variants", [])
             if item.get("clock_mhz") == option["clock_mhz"]
             and item.get("cache_mib") == option["cache_mib"]), None)
        missing = [name for name in ("cache_clock_mhz", "reset_mode_bits")
                   if variant is None or name not in variant]
        if missing:
            raise CompileError(f"{label} has no catalogued {missing[0]}")
        reset_mode = num(variant["reset_mode_bits"])
        if (512 << ((reset_mode >> 16) & 7)) != option["cache_mib"] * 1024:
            raise CompileError(
                f"{label} reset mode {reset_mode:#010x} selects a "
                f"{(512 << ((reset_mode >> 16) & 7)) // 1024} MiB secondary "
                "cache")
        assembly = {
            "id": f"{option['part']}-{option['clock_mhz']}mhz-"
                  f"{option['cache_mib']}mb",
            "kind": option["part"].upper(),
            "clock_hz": option["clock_mhz"] * 1_000_000,
            "cache_clock_hz": variant["cache_clock_mhz"] * 1_000_000,
            "cache_mib": option["cache_mib"],
            "mode_bits": reset_mode,
        }
        if "processor_identification" in variant:
            assembly["prid"] = num(variant["processor_identification"])
            assembly["fpu_prid"] = num(variant.get("fpu_identification", 0))
        record = {
            "assembly": assembly,
            "accepted_memory_mib": accepted,
            "cpus_per_node": list(option["processors_per_node"]),
        }
        if index == 0:
            if assembly != default:
                raise CompileError(
                    "the first offered processor is not the node's default "
                    "assembly")
            record["assembly"] = default
        else:
            word = num(option["cpu_mode_word"])
            if (word ^ reset_mode) & 0x01ffffff:
                raise CompileError(
                    f"{label} flash word {word:#010x} low 25 bits disagree "
                    f"with reset mode {reset_mode:#010x}")
            record["firmware_word"] = word
            record["board_id_word"] = num(option["board_id_word"])
        options.append(record)
    return options


def _r16000_processor_options(model: dict, hub: dict, default: dict,
                              ip35_firmware: dict) -> list[dict]:
    """Every R16000 module an IP53 board may be offered with, the default
    first.

    An IP53 board's processors are soldered on, so each offered part
    brings the reset word, cache clock and flash word of its clock and
    cache from the processors catalogue, and the revision and node board
    of the assembly the product authors. The checks tie the words to each
    other and to the clocks: a mistyped word is refused here, not found in
    a guest. The default is the processor the topology's nodes already
    fit, so it adds nothing but its place in the list.
    """
    hub_hz = _integer(hub.get("identity", {}), "clock_mhz",
                      f"Bedrock '{hub['id']}'", 32) * 1_000_000
    accepted = _accepted_memory_mib(model)
    options = []
    for index, option in enumerate(model["machine"]["processor_options"]):
        label = (f"offered {option['part']} {option['clock_mhz']} MHz/"
                 f"{option['cache_mib']} MiB")
        if option["part"] != "r16000":
            raise CompileError(f"{label} is not an R16000, the only part an "
                               "IP53 board takes")
        variant = next(
            (item for entry in model.get("processors", [])
             if entry.get("part") == "r16000"
             for item in entry.get("variants", [])
             if item.get("clock_mhz") == option["clock_mhz"]
             and item.get("cache_mib") == option["cache_mib"]), None)
        missing = [name for name in ("cache_clock_mhz", "reset_mode_bits",
                                     "cache_tap", "firmware_word")
                   if variant is None or name not in variant]
        if missing:
            raise CompileError(f"{label} has no catalogued {missing[0]}")
        reset_mode = num(variant["reset_mode_bits"])
        word = num(variant["firmware_word"])
        clock_hz = option["clock_mhz"] * 1_000_000
        cache_mib = option["cache_mib"]
        # SS selects 512 KiB shifted left by it, as for the fitted default.
        if (512 << ((reset_mode >> 16) & 7)) * 1024 != cache_mib * 1024 * 1024:
            raise CompileError(
                f"{label} reset mode {reset_mode:#010x} selects a "
                f"{(512 << ((reset_mode >> 16) & 7)) // 1024} MiB secondary "
                "cache")
        # SysClkDiv: the processor runs at (code + 1) halves of the Hub.
        if clock_hz * 2 != hub_hz * (((reset_mode >> 9) & 0xf) + 1):
            raise CompileError(
                f"{label} reset mode {reset_mode:#010x} system clock divisor "
                "does not match the CPU and Hub clocks")
        # SCClkDiv: the cache runs at the CPU clock over the divisor.
        divisor = _SECONDARY_CACHE_CLOCK_DIVISORS.get((reset_mode >> 19) & 7)
        if (divisor is None or
                variant["cache_clock_mhz"] * 1_000_000 * divisor != clock_hz):
            raise CompileError(
                f"{label} reset mode {reset_mode:#010x} cache clock divisor "
                f"does not give the {variant['cache_clock_mhz']} MHz cache "
                "clock")
        if (word & 0x01ffffff) != reset_mode:
            raise CompileError(
                f"{label} flash word {word:#010x} low 25 bits disagree with "
                f"reset mode {reset_mode:#010x}")
        if variant["cache_tap"] > 0xf or (word >> 25) & 0xf != variant[
                "cache_tap"]:
            raise CompileError(
                f"{label} flash word {word:#010x} does not carry tap "
                f"{variant['cache_tap']:#x} in bits 28:25")
        # An id names one processor: the revision 2.2 parts share a clock
        # and cache with the Onyx 350's revision 3.0 one, so theirs says so.
        suffix = ""
        if index and "processor_identification" in option:
            prid = num(option["processor_identification"])
            suffix = f"-rev{((prid >> 4) & 0xf) - 2}{prid & 0xf}"
        assembly = {
            "id": f"r16000-{option['clock_mhz']}mhz-{cache_mib}mb{suffix}",
            "kind": "R16000",
            "clock_hz": clock_hz,
            "cache_clock_hz": variant["cache_clock_mhz"] * 1_000_000,
            "cache_mib": cache_mib,
            "mode_bits": reset_mode,
        }
        if "processor_identification" in option:
            assembly["prid"] = num(option["processor_identification"])
        if index == 0:
            # The default is the processor the nodes already fit, with the
            # revision their boards author, and its flash word is the
            # topology's own.
            same = ("id", "clock_hz", "cache_clock_hz", "cache_mib",
                    "mode_bits")
            if ({key: default.get(key) for key in same} !=
                    {key: assembly[key] for key in same} or
                    word != ip35_firmware["cpu_mode_word"]):
                raise CompileError(
                    "the first offered processor is not the node's default "
                    "assembly and flash word")
            assembly = default
        record = {
            "assembly": assembly,
            "accepted_memory_mib": accepted,
            "cpus_per_node": list(option["processors_per_node"]),
        }
        if index:
            record["firmware_word"] = word
            if "node_board" in option:
                record["node_board"] = dict(option["node_board"])
        options.append(record)
    return options


def _mode_bits(model: dict, node: dict, processor: dict) -> int:
    """The reset-mode word every populated CPU in this configuration shares.

    Dispatches on the *processor's* catalogued family, not the node ASIC:
    an R10000 word is assembled field by field, since Config0's write mask
    is established for it; the R14000 write mask is not established, so the
    processor catalogue carries a literal reset word for the selected SKU.
    """
    if processor["kind"] == "R14000" or (
            processor["kind"] == "R12000"
            and node.get("hardware_kind") == "bedrock"):
        word = _catalogued_mode_bits(
            model, processor["kind"].lower(),
            processor["clock_hz"] // 1_000_000, processor["cache_mib"])
        _check_ip35_board(model, processor, word)
        return word
    if processor["kind"] == "R10000":
        return _r10000_mode_bits(model, node, processor["clock_hz"])
    if processor["kind"] == "R16000":
        return processor["mode_bits"]
    raise CompileError(
        f"processor kind '{processor['kind']}' has no reset-mode encoding"
    )


def _check_ip35_board(model: dict, processor: dict, word: int) -> None:
    """Hold a C-brick's R12000 or R14000 to its board: the reset word's SS
    field (bits 18:16) selects 512 KiB shifted left by SS of secondary
    cache, which must be the part's, and the low 25 bits of the board's
    flash configuration word must be that reset word, so the PROM and the
    processor agree on the clock and cache. Other boards author no such
    word beside the processor."""
    machine = model.get("machine", {})
    if machine.get("board_ip") != "IP35":
        return
    selected = (f"{processor['kind']} "
                f"{processor['clock_hz'] // 1_000_000} MHz")
    cache_kib = 512 << ((word >> 16) & 7)
    if cache_kib != processor["cache_mib"] * 1024:
        raise CompileError(
            f"{selected} reset mode {word:#010x} selects a "
            f"{cache_kib // 1024} MiB secondary cache, not its "
            f"{processor['cache_mib']} MiB")
    flash = machine.get("emulation", {}).get("ip35_firmware")
    if not isinstance(flash, dict) or (
            (flash.get("cpu_mode_word", 0) ^ word) & 0x01ffffff):
        raise CompileError(
            f"{selected} reset mode {word:#010x} disagrees with the "
            "C-brick's flash word "
            + ("(none authored)" if not isinstance(flash, dict) else
               f"{flash.get('cpu_mode_word', 0):#010x}"))


def _r10000_mode_bits(model: dict, hub: dict, cpu_clock_hz: int) -> int:
    """The R10000 reset-mode word, assembled field by field.

    `firmware_config.cpu_clock_hz`/`hub_clock_hz` author both clocks
    directly on a routed (Origin 2000 family) composition; a flat (Origin
    200 family) one instead carries the CPU clock on the catalogued
    processor and the Hub clock on the Hub's own identity, so this falls
    back to the Hub's `identity.clock_hz` when firmware configuration
    omits it.
    """
    firmware = model["machine"].get("firmware_config")
    if not isinstance(firmware, dict):
        raise CompileError(
            "machine.firmware_config is absent; this compiler has no "
            "field-by-field reset-mode encoding for an R10000 "
            "configuration without one"
        )
    hub_clock_hz = firmware.get("hub_clock_hz")
    if hub_clock_hz is None:
        hub_clock_hz = (hub.get("identity") or {}).get("clock_hz")
    if not isinstance(hub_clock_hz, int):
        raise CompileError(
            f"neither firmware_config.hub_clock_hz nor node '{hub['id']}' "
            "identity.clock_hz names the Hub clock"
        )
    return _compile_r10000_reset_mode(firmware, cpu_clock_hz, hub_clock_hz)


def _catalogued_mode_bits(model: dict, part: str, clock_mhz: int,
                          cache_mib: int) -> int:
    """The reset-mode word for the selected clock/cache SKU of a Bedrock
    node's @part, read as the one literal the processors catalogue carries
    (`layers/architectures/sn1.yaml`, `reset_mode_bits`). Neither the
    R14000's nor the R12000's Config0 write mask is established for these
    boards, so no word is assembled field by field. A SKU the catalogue
    does not carry a word for (the 600 MHz R14000 today) is refused by name
    rather than derived from another's word.
    """
    for entry in model.get("processors", []):
        if entry.get("part") != part:
            continue
        for variant in entry.get("variants", []):
            if (variant.get("clock_mhz") == clock_mhz
                    and variant.get("cache_mib") == cache_mib):
                if "reset_mode_bits" not in variant:
                    raise CompileError(
                        f"the {part} {clock_mhz} MHz/{cache_mib} MiB variant "
                        "carries no reset_mode_bits in the processors catalogue"
                    )
                return num(variant["reset_mode_bits"])
    raise CompileError(
        f"no catalogued {part} variant matches {clock_mhz} MHz/{cache_mib} MiB"
    )


def _cpu_slots(cpus: list[dict], node_component: dict,
               node_asic: dict, processor: dict, max_population: int) -> list[dict]:
    """Every processor-interface slot the node's Hub exposes.

    Sized from `node_asic` (the ASIC's own interface and per-interface
    capacity, a hardware constant unaffected by how many CPUs this
    particular configuration ships), and filled with the same catalogued
    processor object up to the largest population this configuration's
    topology accepts for the node -- the wiring accepts any count up to
    that maximum of the one catalogued part, and `-smp` selects how many
    are actually realized. A slot beyond the accepted maximum is left
    empty (`assembly=None`), matching the header's "NULL assembly is
    empty". `cpus` is this node's own fitted processors (`_node_cpus`),
    whose authored slices place them.
    """
    interfaces = _integer(node_asic, "processor_interfaces", "node_asic", 8)
    per_interface = _integer(node_asic, "cpus_per_interface", "node_asic", 8)
    total = interfaces * per_interface
    if max_population > total:
        raise CompileError(
            f"node '{node_component['id']}' accepts {max_population} CPUs but "
            f"its node_asic exposes only {total} interface slots"
        )
    authored_slices = [cpu.get("processor_slice") for cpu in cpus]
    fitted_positions = None
    if any(value is not None for value in authored_slices):
        if any(not isinstance(value, str) or value not in "ABCD"
               for value in authored_slices):
            raise CompileError("every fitted processor needs a physical slice A through D")
        fitted_positions = {"ABCD".index(value) for value in authored_slices}
        if len(fitted_positions) != len(authored_slices):
            raise CompileError("fitted processors must occupy distinct physical slices")
        if len(fitted_positions) != max_population:
            raise CompileError(
                f"node '{node_component['id']}' authors {len(fitted_positions)} "
                f"fitted processor slices but accepts {max_population} CPUs"
            )

    slots = []
    filled = 0
    for interface in range(interfaces):
        for slot in range(per_interface):
            position = interface * per_interface + slot
            filled += 1
            slots.append({
                "interface": interface, "slot": slot,
                "assembly": processor if (
                    position in fitted_positions if fitted_positions is not None
                    else filled <= max_population
                ) else None,
            })
    return slots


def dimm_pair_layouts(bank_sizes: list[int], pairs: int,
                      banks_per_pair: int) -> dict[int, list[int]]:
    """The pair sizes (largest first) each node total can be fitted with,
    from at most @pairs DIMM pairs of @banks_per_pair banks of @bank_sizes.

    Larger DIMMs are premium parts, so a total uses as few of the largest
    pair as it can, then as many of the middle one (the fitted 512 MiB DIMM).
    The preference is inferred; the manuals give only the pair rule.
    """
    sizes = sorted(bank_sizes, reverse=True)
    layouts: dict[int, tuple] = {}
    for counts in itertools.product(range(pairs + 1), repeat=len(sizes)):
        if not 0 < sum(counts) <= pairs:
            continue
        total = sum(banks_per_pair * size * count for size, count in zip(sizes, counts))
        if total not in layouts or (counts[0], -counts[1]) < (
                layouts[total][0], -layouts[total][1]):
            layouts[total] = counts
    return {total: [size for size, count in zip(sizes, counts)
                    for _ in range(count)]
            for total, counts in sorted(layouts.items())}


def _accepted_memory_mib(model: dict) -> list[int]:
    constraints = model["machine"].get("emulation", {}).get("emulator_constraints")
    if isinstance(constraints, dict) and constraints.get(
            "memory_fill") == "dimm-pairs":
        limits = model["composition"]["limits"]
        return list(dimm_pair_layouts(
            limits["supported_bank_sizes_mib"],
            limits["memory_banks_per_node"] // limits["banks_per_dimm_pair"],
            limits["banks_per_dimm_pair"]))
    if not isinstance(constraints, dict) or "accepted_bank_sizes_mib" not in constraints:
        return []
    sizes = constraints["accepted_bank_sizes_mib"]
    for value in sizes:
        _validate_integer(value, 64, "accepted_bank_sizes_mib entry")
    return list(sizes)


def _node_max_population(model: dict, node_position: int, node_count: int) -> int:
    """The largest CPU count any accepted population fits at this node.

    Every accepted population in `composition.topology.supported_cpu_populations`
    (or, for a routed composition, `machine.emulation`'s equivalent) names a
    per-node CPU count list; format 2 wires each node for the largest one
    names for it, since a smaller `-smp` selection only leaves slots idle.
    """
    populations = (model["composition"].get("topology") or {}).get(
        "supported_cpu_populations")
    if not populations:
        # No accepted-population menu: the shipped population is the only
        # one, so the wiring matches exactly what is installed.
        shipped = model["composition"]["population"]["cpus_per_node"]
        if node_position >= len(shipped):
            raise CompileError("population.cpus_per_node does not cover every node")
        return shipped[node_position]
    best = 0
    for population in populations:
        if len(population) != node_count:
            raise CompileError(
                "a supported_cpu_populations entry does not cover every node"
            )
        best = max(best, population[node_position])
    return best


def _supported_cpu_populations(model: dict, node_count: int) -> list[list[int]]:
    populations = (model["composition"].get("topology") or {}).get(
        "supported_cpu_populations")
    if not populations:
        return [list(model["composition"]["population"]["cpus_per_node"])]
    result = []
    for population in populations:
        if len(population) != node_count:
            raise CompileError(
                "a supported_cpu_populations entry does not cover every node"
            )
        result.append(list(population))
    return result


def _node_i2c_adapter(model: dict, components: dict[str, dict], hub: dict) -> tuple[str, dict] | None:
    """The i2c bus this node's own I2C adapter masters, found by register
    placement rather than by name or `hardware_kind`: the adapter's own
    data-register region names the Hub it is wired into (`relative_to`),
    which both a private per-node adapter (the Origin 200's own PCF8584)
    and one of several adapters sharing a module-wide bus (the Origin
    2000's per-Hub adapters on `module-management-i2c`) author alike.
    """
    for bus in model["buses"]:
        if bus["kind"] != "i2c":
            continue
        for master_id in ([bus["master"]] if "master" in bus else bus.get("masters", [])):
            adapter = components.get(master_id)
            if adapter is None:
                continue
            data = _region(adapter, "data-register")
            if data is not None and data.get("relative_to") == hub["id"]:
                return bus["id"], adapter
    return None


# Which identity block field a node ASIC's two XIO widget revision
# registers come from. Hub components author the two revision fields
# independently. Origin 300 has no established equivalent for the first
# field, so a Bedrock node reuses `identity.hardware_revision` for both
# rather than inventing a second value. That is an approximation, not a
# hardware claim.
_ASIC_IDENTITY_REVISION_FIELDS = {
    "hub": ("ni_revision", "widget_revision"),
    "bedrock": ("hardware_revision", "hardware_revision"),
}


def _board_identity_part(model: dict, board_ancestor: dict) -> str | None:
    """A board's one-wire `identity.part`, the board component's own
    authored value unless this product's `machine.emulation.
    board_identity_overrides` names this board explicitly.

    A product that fits a reusable module's own board component (whose
    `identity.part` it cannot edit in place) states the fitted board's real
    part here instead, the way `the model-input directory/layers/products/
    onyx2-rack.yaml` does for the BaseIO-G it fits under the shared
    `origin2000-rack.yaml` layer's own `baseio` component.
    """
    default = (board_ancestor.get("identity") or {}).get("part")
    emulation = model["machine"].get("emulation", {})
    override = next(
        (item for item in emulation.get("board_identity_overrides", [])
         if item.get("component") == board_ancestor["id"]), None)
    return default if override is None else override["part"]


def _hub_ni_revision(model: dict, node: dict, identity: dict) -> int:
    """A Hub's `NI_STATUS_REV_ID`, the reusable node-board module's own
    authored value unless this product's `machine.emulation.
    hub_ni_revision_overrides` names this Hub explicitly.

    `the model-input directory/layers/modules/ip27-node-board.yaml` authors the general
    baseline (Hub 2.1, code 3, the earliest revision IRIX 6.5.30's generic
    inventory routine accepts) once, for every product that reuses it. A
    product whose fielded configuration needs a different revision --
    Origin 2000's graphics-capable four-node module, where the master node
    requires at least code 4 -- states that
    explicitly here instead of forking the reusable module file. This does
    not touch the separate `widget_revision` field.
    """
    default = _integer(identity, "ni_revision", f"node '{node['id']}'", 8)
    emulation = model["machine"].get("emulation", {})
    override = next(
        (item for item in emulation.get("hub_ni_revision_overrides", [])
         if item.get("component") == node["id"]), None)
    return default if override is None else override["ni_revision"]


def _node_identity(model: dict, components: dict[str, dict], node: dict,
                    asic_kind: str, node_index: int,
                    board_kind: str | None = None) -> dict:
    """A node ASIC's `SGIModelAsicIdentity`: its own fitted-part revisions
    and serial, and whether it carries an embedded I2C controller that also
    answers as the node's system controller (the Origin 200 family's own
    embedded ELSC). A Bedrock node's controller role belongs to its
    module's or brick's L1 instead (`SGIModelController`), never to the
    node itself, so both fields come back false: `_node_i2c_adapter` finds
    no i2c bus wired to a Bedrock's own data-register offset, since Origin
    300 authors none.
    """
    identity = node.get("identity") or {}
    ni_field, widget_field = _ASIC_IDENTITY_REVISION_FIELDS[asic_kind]
    revisions = {}
    clock_hz = None
    if asic_kind == "bedrock" and board_kind in ("ip53", "ip53-cx"):
        clock_mhz = identity.get("clock_mhz")
        if type(clock_mhz) is not int or clock_mhz <= 0:
            raise CompileError(
                f"IP53 Bedrock node '{node['id']}' requires "
                "identity.clock_mhz as a positive integer")
        if clock_mhz > 0xffffffffffffffff // 1_000_000:
            raise CompileError(
                f"IP53 Bedrock node '{node['id']}' identity.clock_mhz "
                "overflows uint64 clock-hz")
        clock_hz = clock_mhz * 1_000_000
        if ("clock_hz" in identity and
                (type(identity["clock_hz"]) is not int or
                 identity["clock_hz"] != clock_hz)):
            raise CompileError(
                f"IP53 Bedrock node '{node['id']}' has contradictory "
                "identity.clock_hz")
    if asic_kind == "bedrock" and board_kind == "ip53":
        revisions["ni_revision"] = _integer(
            identity, "ni_revision", f"IP53 Bedrock node '{node['id']}'", 4)
        revisions["widget_revision"] = _integer(
            identity, "widget_revision", f"IP53 Bedrock node '{node['id']}'", 4)
    elif asic_kind == "hub" or "hardware_revision" in identity:
        revisions["ni_revision"] = (
            _hub_ni_revision(model, node, identity) if asic_kind == "hub"
            else _integer(identity, ni_field, f"node '{node['id']}'", 8)
        )
        revisions["widget_revision"] = _integer(
            identity, widget_field, f"node '{node['id']}'", 8)
    serial = _synthetic_serial(model, node["id"], asic_kind, node_index)

    found = _node_i2c_adapter(model, components, node)
    system_controller = False
    if found is not None:
        bus_id, _adapter = found
        # Only an endpoint the adapter itself addresses as a slave is this
        # node's own system controller; a shared module controller that is
        # a co-master of the same bus (the Origin 2000's MSC) belongs to
        # `controllers[]` instead, not to any one node's identity.
        for connection in _connections_for_bus(model, bus_id):
            if connection.get("role") != "endpoint":
                continue
            component = components.get(connection["component"])
            if component is not None and component.get("kind") == "system-controller":
                system_controller = True
                break
    result = {
        **revisions, "serial": serial,
        "i2c_controller": found is not None, "system_controller": system_controller,
    }
    if clock_hz is not None:
        result["clock_hz"] = clock_hz
    return result


def _region(component: dict, region_id: str) -> dict | None:
    for region in component.get("regions") or component.get("views") or []:
        if region.get("id") == region_id:
            return region
    return None


# ---------------------------------------------------------------------------
# Configuration assembly
# ---------------------------------------------------------------------------

def _node_bank_mib(model: dict, position: int, node_count: int) -> list[int]:
    population = model["composition"]["population"]
    banks = population.get("memory_bank_mib_per_node")
    if not isinstance(banks, list) or len(banks) != node_count:
        raise CompileError("population.memory_bank_mib_per_node does not cover every node")
    row = list(banks[position])
    if len(row) > MAX_MEMORY_BANKS:
        raise CompileError(f"node {position} names more than {MAX_MEMORY_BANKS} memory banks")
    return row + [0] * (MAX_MEMORY_BANKS - len(row))


def _junk_uart_node(components: dict[str, dict], nodes: list[dict]) -> int:
    """The node index offering the manufacturing junk-bus UART, or -1.

    Found structurally: a `subfunction` marked `optional` directly under a
    node's own Hub, the same shape `machine_model._compile_junk_uart`
    already reads. Every configuration this compiler currently reaches
    ships at most one.
    """
    for index, node in enumerate(nodes):
        for component in components.values():
            if (component.get("kind") == "subfunction"
                    and component.get("parent") == node["id"]
                    and isinstance(component.get("optional"), dict)
                    and "junk" in component["id"]):
                return index
    return -1


def _is_within(components: dict[str, dict], component: dict, scope_id: str) -> bool:
    node = component
    seen = set()
    while True:
        if node["id"] == scope_id:
            return True
        parent_id = node.get("parent")
        if parent_id is None or node["id"] in seen:
            return False
        seen.add(node["id"])
        node = components[parent_id]


def _one_flash(components: dict[str, dict], scope_id: str) -> str:
    candidates = [item for item in components.values()
                  if item.get("kind") == "flash" and _is_within(components, item, scope_id)
                  and any(view.get("id") == "reset"
                          for view in (item.get("views") or item.get("regions") or []))]
    if len(candidates) != 1:
        raise CompileError(f"node scope '{scope_id}' does not name exactly one boot flash")
    return candidates[0]["id"]


_ASIC_RECORD_KIND = {"hub": "HUB", "bedrock": "BEDROCK"}


def _node_cpus(model: dict, components: dict[str, dict], node: dict,
               asic_kind: str, board_id: str) -> list[dict]:
    """The populated `cpu` components this node's Hub or Bedrock carries.

    A Hub-family board parents its CPUs under the node's own board or
    carrier, so the usual `_is_within` scope walk finds them. Origin 300
    ships no such component to parent them under: its CPUs sit beside the
    Bedrock, at the top level of a one-chassis model or directly under
    each chassis's module component on a two-chassis one. A Bedrock's
    processors are instead the CPUs that master one of the SysAD buses it
    terminates, which is the processor-interface wiring itself.
    """
    if asic_kind == "bedrock":
        sysad = {item["bus"] for item in model["connections"]
                 if item["component"] == node["id"] and item.get("role") == "endpoint"
                 and any(bus["id"] == item["bus"] and bus["kind"] == "sysad"
                         for bus in model["buses"])}
        cpu_ids = {item["component"] for item in model["connections"]
                   if item["bus"] in sysad and item.get("role") == "master"}
        return [item for item in components.values()
                if item.get("kind") == "cpu" and item["id"] in cpu_ids]
    return [item for item in components.values()
            if item.get("kind") == "cpu" and _is_within(components, item, board_id)]


def _initialization(model: dict, section: str, cid: str) -> dict:
    selected = model["machine"].get("emulation", {}).get(section, {}).get(cid)
    if selected is None:
        raise CompileError(f"component '{cid}' has no {section} initialization")
    return {key: value for key, value in selected.items()
            if key not in {"provenance", "sources", "notes"}}


def _bedrock_configuration(model: dict, node: dict, banks: list[int]) -> dict:
    configured = _initialization(model, "bedrock_nodes", node["id"])
    mask = configured["installed_bank_mask"]
    configured["installed_bank_mask"] = (
        mask["value"] if mask["mode"] == "fixed"
        else sum(1 << bank for bank, size in enumerate(banks) if size))
    return configured


def _bedrock_io_configuration(model: dict, board: dict) -> dict:
    configured = {"populated": bool(board["pci"])}
    if configured["populated"]:
        if "system_timekeeper" not in board:
            raise CompileError(
                f"I/O assembly '{board['id']}' requires a Timekeeper policy")
        kinds = [entry["kind"] for entry in board["pci"]]
        if len(kinds) != 3 or set(kinds) != set(_BEDROCK_PCI_KINDS.values()):
            raise CompileError(
                f"I/O assembly '{board['id']}' requires its three "
                "supported PCI parts")
        configured.update(_initialization(model, "io_boards", board["id"]))
        configured["pci_functions"] = [
            {"kind": entry["kind"], "revision": entry["revision"]}
            for entry in board["pci"]]
    return configured


_OPTION_SLOT_PRODUCTS = frozenset({
    "origin300", "origin300-two-chassis", "origin300-pci-expansion",
    "origin300-numalink-pci-expansion", "fuel"})

_BEDROCK_BOARD_KINDS = {"ip45", "ip34", "ip53", "ip53-cx"}

# Boards whose Bedrock has no XBridge of its own and reaches I/O over an
# XIO cable: the C-brick's and the Cx-brick's.
_CABLED_BOARD_KINDS = {"ip35", "ip53-cx"}


def _bedrock_board_kind(components: dict[str, dict], node: dict,
                        board_ip: str | None = None) -> str | None:
    """Return the authored board identity enclosing this Bedrock node.

    A C-brick authors no board component around its Bedrock, so with no
    board ancestor an IP35 assembly (`board_ip`) names the board instead.
    """
    board = _board_ancestor(components, node)
    if board is None:
        return "ip35" if board_ip == "IP35" else None
    hardware_kind = board.get("hardware_kind")
    if hardware_kind is None:
        raise CompileError(
            f"Bedrock node '{node['id']}' has board ancestor '{board['id']}' "
            "with no hardware_kind")
    if hardware_kind not in _BEDROCK_BOARD_KINDS:
        raise CompileError(
            f"Bedrock node '{node['id']}' has board ancestor '{board['id']}' "
            f"with unsupported hardware_kind '{hardware_kind}'")
    return hardware_kind


def _product_fits_no_processors(model: dict) -> bool:
    """Whether the product's node board is sold with no processors, as the
    Cx-brick's board is (none or four), which it lists in node_cpu_counts."""
    counts = (model["composition"].get("topology") or {}).get(
        "node_cpu_counts")
    return isinstance(counts, list) and 0 in counts


def _compile_memory_node(model: dict, components: dict[str, dict],
                         entry: dict, position: int, node_count: int,
                         node: dict, node_asic: dict, asic_kind: str,
                         board_kind: str | None, role: str) -> dict:
    """A node board with a Bedrock and memory and no processor.

    The console node runs the PROM, so it needs processors. The board layer
    must be one the product sells with none; the Cx-brick's IP53 board is
    the first.
    """
    if position == 0:
        raise CompileError(
            f"memory node '{node['id']}' cannot be the console node")
    if not _product_fits_no_processors(model):
        raise CompileError(
            f"memory node '{node['id']}': board layer "
            f"'{model['composition'].get('assembly')}' does not allow a node "
            "with no processors")
    if asic_kind != "bedrock":
        raise CompileError(
            f"memory node '{node['id']}' is not a Bedrock node")
    if model["composition"]["population"]["cpus_per_node"][position]:
        raise CompileError(
            f"memory node '{node['id']}' is given processors by the "
            "population")
    banks = _node_bank_mib(model, position, node_count)
    if not any(banks):
        raise CompileError(
            f"memory node '{node['id']}' has no populated memory bank")
    # The node's processor slots stay empty: the wiring is the board's, and
    # no processor is fitted.
    compiled = {
        "id": node["id"],
        "module_index": entry["module_index"],
        "slot": entry["slot"],
        "hub_slot_bits": entry["hub_slot_bits"],
        "asic_kind": _ASIC_RECORD_KIND[asic_kind],
        "identity": _node_identity(model, components, node, asic_kind,
                                   position, board_kind),
        "bedrock": _bedrock_configuration(model, node, banks),
        "cpu_slots": [
            {"interface": interface, "slot": slot, "assembly": None}
            for interface in range(_integer(node_asic, "processor_interfaces",
                                            "node_asic", 8))
            for slot in range(_integer(node_asic, "cpus_per_interface",
                                       "node_asic", 8))],
        "bank_mib": banks,
        "accepted_memory_mib": _accepted_memory_mib(model),
        "flash": _flash(model, components, asic_kind, entry["board_id"]),
        "slave_role": position != 0,
        "role": "memory",
    }
    if board_kind is not None:
        compiled["board_kind"] = board_kind
    return compiled


def _compile_node(model: dict, components: dict[str, dict], entry: dict,
                   position: int, node_count: int) -> dict:
    node = entry["component"]
    if node.get("hardware_kind") == "heart":
        from .model_ip30 import compile_heart_node
        return compile_heart_node(model, components, entry)
    node_asic = node.get("node_asic")
    if not isinstance(node_asic, dict):
        raise CompileError(f"node '{node['id']}' has no node_asic block")
    # Only a Bedrock node authors hardware_kind at all; a Hub-family
    # product leaves it unauthored, so "not bedrock" is "hub", the same
    # dispatch the pre-unification pair used.
    asic_kind = "bedrock" if node.get("hardware_kind") == "bedrock" else "hub"
    board_kind = (_bedrock_board_kind(components, node,
                                      model["machine"].get("board_ip"))
                  if asic_kind == "bedrock" else None)
    role = node_asic.get("role", "compute")
    selected = model["composition"]["population"]["cpus_per_node"]
    if position >= len(selected):
        raise CompileError("population.cpus_per_node does not cover every node")
    if role == "memory" or (selected[position] == 0 and
                            _product_fits_no_processors(model)):
        return _compile_memory_node(model, components, entry, position,
                                    node_count, node, node_asic, asic_kind,
                                    board_kind, role)

    cpus = _node_cpus(model, components, node, asic_kind, entry["board_id"])
    if not cpus:
        raise CompileError(f"node '{node['id']}' has no populated CPU component")
    processor = _processor(model, cpus[0])
    for other in cpus[1:]:
        if _processor(model, other)["id"] != processor["id"]:
            raise CompileError(
                f"node '{node['id']}' mixes CPU assemblies; format 2 needs "
                "one catalogued part per node"
            )
    if "mode_bits" in processor or processor["kind"] != "R16000":
        processor["mode_bits"] = _mode_bits(model, node, processor)
    max_population = _node_max_population(model, position, node_count)
    identity = _node_identity(model, components, node, asic_kind, position,
                              board_kind)
    banks = _node_bank_mib(model, position, node_count)
    if not any(banks):
        raise CompileError(
            f"node '{node['id']}' has processors and no memory")
    configuration = ({"bedrock": _bedrock_configuration(model, node, banks)}
                     if asic_kind == "bedrock" else {})
    compiled = {
        "id": node["id"],
        "module_index": entry["module_index"],
        "slot": entry["slot"],
        # What the node slot's midplane drives on the Hub's slot-identity
        # pins, where that differs from the eight-processor module's own
        # wiring (the Onyx2 deskside); None elsewhere, which QEMU reads as
        # that default wiring.
        "hub_slot_bits": entry["hub_slot_bits"],
        "asic_kind": _ASIC_RECORD_KIND[asic_kind],
        "identity": identity,
        **configuration,
        "cpu_slots": _cpu_slots(cpus, node, node_asic, processor, max_population),
        "bank_mib": banks,
        "accepted_memory_mib": _accepted_memory_mib(model),
        "flash": _flash(model, components, asic_kind, entry["board_id"]),
        "slave_role": position != 0,
    }
    if board_kind is not None:
        compiled["board_kind"] = board_kind
    return compiled


def _compile_io_peer(model: dict, components: dict[str, dict], entry: dict,
                     position: int) -> dict:
    peer = entry["component"]
    scope = _board_ancestor(components, peer) or _grouping_module(components, peer)
    for item in components.values():
        if (item.get("kind") in {"cpu", "memory", "flash"}
                and _is_within(components, item, scope["id"])):
            raise CompileError(
                f"I/O peer '{peer['id']}' cannot own {item['kind']} "
                f"component '{item['id']}'")
    if not isinstance(peer.get("identity"), dict):
        raise CompileError(f"I/O peer '{peer['id']}' has no identity block")
    if not peer.get("datasheet_contracts"):
        raise CompileError(f"I/O peer '{peer['id']}' has no datasheet contracts")
    explicit = model["machine"].get("emulation", {}).get("synthetic_identities", [])
    if not any(item.get("component") == peer["id"] for item in explicit):
        raise CompileError(f"I/O peer '{peer['id']}' requires an explicit synthetic identity")
    identity = _node_identity(model, components, peer, "bedrock", position)
    if identity["i2c_controller"] or identity["system_controller"]:
        raise CompileError(f"I/O peer '{peer['id']}' cannot host an embedded controller")
    return {
        "id": peer["id"], "module_index": entry["module_index"],
        "slot": entry["slot"], "asic_kind": "BEDROCK", "identity": identity,
    }


def _compile_l1_peer_links(model: dict, controllers: list[dict]) -> list[dict]:
    indices = {controller["id"]: i for i, controller in enumerate(controllers)}
    result = []
    links = [link for link in model.get("links", [])
             if link["kind"] == "l1-peer"]
    for link in sorted(links,
                       key=lambda item: (item["source"], item["target"])):
        endpoints = [indices.get(link[key]) for key in ("source", "target")]
        if any(index is None or controllers[index]["kind"] != "L1"
               for index in endpoints):
            raise CompileError(
                "L1 peer endpoints require module-owned L1 controllers")
        result.append({"source_controller_index": endpoints[0],
                       "target_controller_index": endpoints[1]})
    return result


def _compile_l1_management(model: dict, controllers: list[dict]) -> dict | None:
    raw = model["machine"].get("emulation", {}).get("l1_management")
    if raw is None:
        return None
    indices = {controller["id"]: i for i, controller in enumerate(controllers)}
    owners = []
    used_controllers, identities = set(), set()
    for owner in raw.get("owners", []):
        index = indices.get(owner.get("controller"))
        identity = owner.get("identity")
        if (index is None or controllers[index]["kind"] != "L1"
                or index in used_controllers or type(identity) is not int
                or not 0 < identity <= 0xffffffffffffffff or identity in identities):
            raise CompileError("invalid or duplicate L1 management owner")
        owners.append({"controller_index": index, "identity": identity})
        used_controllers.add(index)
        identities.add(identity)
    if used_controllers != set(range(len(controllers))):
        raise CompileError("L1 management needs one owner for every controller")
    associations, endpoints = [], set()
    for edge in raw.get("associations", []):
        source, target = edge.get("from"), edge.get("to")
        if (type(source) is not int or type(target) is not int
                or not 0 <= source < len(owners) or not 0 <= target < len(owners)
                or source == target or (source, target) in endpoints
                or type(edge.get("reachable")) is not bool):
            raise CompileError("invalid or duplicate L1 management association")
        associations.append(dict(edge))
        endpoints.add((source, target))
    attachments, issuers = [], set()
    for attachment in raw.get("attachments", []):
        issuer, owner = attachment.get("issuer"), attachment.get("owner")
        if (type(issuer) is not int or type(owner) is not int
                or (issuer, owner) not in endpoints or issuer in issuers):
            raise CompileError("invalid or unassociated L1 management attachment")
        attachments.append(dict(attachment))
        issuers.add(issuer)
    return {"owners": owners, "associations": associations, "attachments": attachments}


def _compile_io_assemblies(model: dict, components: dict, peers: list[dict],
                           modules: list[dict], controllers: list[dict]) -> list[dict]:
    records = []
    peer_indices = {peer["id"]: i for i, peer in enumerate(peers)}
    module_indices = {module["id"]: i for i, module in enumerate(modules)}
    controller_indices = {controller["id"]: i for i, controller in enumerate(controllers)}
    placements = set(range(len(index_graph(model)["nodes"])))
    used_peers = set()
    used_modules = set()
    used_power_issuers = set()
    for raw in model["machine"].get("emulation", {}).get("io_assemblies", []):
        def number(name, maximum):
            value = raw.get(name)
            if type(value) is not int or not 0 <= value <= maximum:
                raise CompileError(f"I/O assembly has invalid {name}")
            return value

        if raw.get("version") != 1 or raw.get("kind") != "origin300-pci-expansion":
            raise CompileError("unsupported I/O assembly version or kind")
        peer_index = peer_indices.get(raw.get("peer"))
        module_index = module_indices.get(raw.get("module"))
        controller_index = controller_indices.get(raw.get("controller"))
        if peer_index is None or module_index is None or controller_index is None:
            raise CompileError("I/O assembly names an unknown peer, module or controller")
        module = modules[module_index]
        controller = controllers[controller_index]
        if (peers[peer_index]["module_index"] != module_index
                or controller["module_index"] != module_index
                or module["controller_index"] != controller_index
                or controller["kind"] != "L1" or module["nodes"]
                or module.get("io_peers") != [peer_index]):
            raise CompileError("I/O assembly has inconsistent module/controller ownership")
        if peer_index in used_peers or module_index in used_modules:
            raise CompileError("duplicate I/O assembly peer or module")
        for component in components.values():
            if (component.get("kind") in {"cpu", "memory", "flash"}
                    and _is_within(components, component, module["id"])):
                raise CompileError(f"expansion module cannot own {component['kind']}")
        placement = number("placement", 127)
        if placement in placements:
            raise CompileError("I/O assembly placement aliases another endpoint")
        ports = raw.get("head_ports")
        if (not isinstance(ports, list) or len(ports) != 4
                or any(type(port) is not int or port not in (8, 9, 12, 13) for port in ports)
                or len(set(ports)) != 4):
            raise CompileError("I/O assembly requires four distinct external head ports")
        if (raw.get("bedrock_revision") != 2 or raw.get("xbridge_revision") != 2
                or raw.get("controller_profile") != "pci-expansion"):
            raise CompileError("unsupported I/O assembly revision or controller profile")
        identity = number("bic_identity", 0xffffffffffffffff)
        if identity & 0xf000 != 0xc000:
            raise CompileError("I/O assembly requires synthetic expansion BIC identity")
        record = {
            "version": 1, "kind": "ORIGIN300_PCI_EXPANSION",
            "peer_index": peer_index, "module_index": module_index,
            "controller_index": controller_index, "placement": placement,
            "initial_node_number": number("initial_node_number", 127),
            "bedrock_revision": 2, "xbridge_revision": 2,
            "head_ports": ports.copy(), "controller_profile": "pci-expansion",
            "bic_identity": identity,
        }
        if ("main_power" in raw) != ("initial_main_power" in raw):
            raise CompileError(
                    "I/O assembly main power requires selection "
                    "and initial state")
        if "main_power" in raw:
            if (raw["main_power"] != "functional-experiment"
                    or type(raw["initial_main_power"]) is not bool):
                raise CompileError(
                    "unsupported I/O assembly main power selection or state")
            record["main_power"] = raw["main_power"]
            record["initial_main_power"] = raw["initial_main_power"]
        if "configuration_storage" in raw:
            if (raw["configuration_storage"] != "bedrock-flash-experiment"
                    or "main_power" not in raw):
                raise CompileError(
                    "configuration storage requires its supported selection "
                    "and explicit main power")
            record["configuration_storage"] = raw["configuration_storage"]
        if "unconnected_uart" in raw:
            if (raw["unconnected_uart"] is not True
                    or "configuration_storage" not in raw):
                raise CompileError(
                    "synthetic UART requires selected configuration storage")
            record["unconnected_uart"] = True
        if "pending_register_experiment" in raw:
            if (raw["pending_register_experiment"] is not True
                    or raw.get("unconnected_uart") is not True):
                raise CompileError(
                    "pending-register experiment requires selected "
                    "synthetic UART")
            record["pending_register_experiment"] = True
        if "power_command_issuer" in raw:
            issuer = controller_indices.get(raw["power_command_issuer"])
            if ("main_power" not in raw or issuer is None
                    or issuer in used_power_issuers
                    or controllers[issuer]["kind"] != "L1"):
                raise CompileError("invalid I/O assembly power command issuer")
            issuer_module = modules[controllers[issuer]["module_index"]]
            if (not issuer_module["nodes"]
                    or issuer_module["controller_index"] != issuer):
                raise CompileError(
                    "I/O assembly power command issuer is not compute-owned")
            record["power_command_issuer"] = issuer
            used_power_issuers.add(issuer)
        if "controller_startup" in raw:
            if raw["controller_startup"] != "bic-functional-experiment":
                raise CompileError(
                    "unsupported I/O controller startup selection")
            record["controller_startup"] = raw["controller_startup"]
        if "initial_latch" in raw:
            record["initial_latch"] = number("initial_latch", 65535)
        if "intx_map" in raw:
            pins = raw["intx_map"]
            if (not isinstance(pins, list) or len(pins) != 48
                    or any(type(pin) is not int or not 0 <= pin < 8
                       for pin in pins)):
                raise CompileError("I/O assembly requires 48 explicit PCI INTx inputs")
            record["intx_map"] = pins.copy()
        records.append(record)
        used_peers.add(peer_index)
        used_modules.add(module_index)
        placements.add(placement)
    return records


def _one_wire_identities(model: dict, components: dict[str, dict],
                          master_id: str) -> list[str]:
    """Every `identity.part` an `identity`-kind component answers with on the
    one-wire bus `master_id` masters, in the bus's own connection order.

    A one-wire chain can enumerate more than one board's record: the
    InfiniteReality pipe's chain answers for its geometry board and, on
    the Onyx2 rack, for the Ktown board in the graphics module the pipe
    is cabled through. Neither board carries an `identity` of its own on
    its board component, so the endpoint record is the only place either
    part number is established, and both belong to the widget's record.
    A record whose own board instead already declares its own
    `identity.part` directly (the GIGAchannel's Crosstown board) names
    that separately identified board, not a fact about the widget's; its
    own declared identity is what excludes it, not its bus topology.
    """
    bus = next((item["id"] for item in model["buses"]
                if item["kind"] == "one-wire" and item.get("master") == master_id), None)
    if bus is None:
        return []
    parts = []
    for connection in _connections_for_bus(model, bus):
        if connection.get("role") != "endpoint":
            continue
        component = components.get(connection["component"])
        if component is None or component.get("kind") != "identity":
            continue
        ancestor = _board_ancestor(components, component)
        if ancestor is not None and (ancestor.get("identity") or {}).get("part") is not None:
            # A fitted daughter board's own record on the same line
            # (the GIGAchannel's Crosstown board beside the IP29's)
            # names that board, not this one's.
            continue
        part = (component.get("identity") or {}).get("part")
        if part is not None:
            parts.append(part)
    return parts


_HUB_PCI_KINDS = {"isp1040": "ISP1040", "ioc3": "IOC3"}
_BEDROCK_IO_BOARD_KINDS = {"ip34": "FUEL", "io8": "IO8"}
_BEDROCK_PCI_KINDS = {"isp12160": "ISP12160", "ioc3": "IOC3", "lucent-ohci": "LUCENT_OHCI"}
# The IO9's PCI parts: the reported revision, and whether the part is a
# PCI-to-PCI bridge, the fact `behind` placement reads.
_IO9_PCI_KINDS = {
    "isp12160": {"revision": 0x06},
    "ioc4": {"revision": 0x53},
    "bcm5701": {"revision": 0x00},
    "ti-pci2050": {"revision": 0x01, "bridge": True},
    "ice1724": {"revision": 0x01},
    "nec-ohci": {"revision": 0x43},
    "nec-ehci": {"revision": 0x04},
}
_IO9_INTX_PINS = ("inta", "intb", "intc", "intd")


def _swizzled_pin(pin: str, device: int) -> str:
    """The pin a device's @pin shows on its bridge's primary bus: the
    PCI-to-PCI bridge swizzle, (pin + device) mod 4."""
    return _IO9_INTX_PINS[(_IO9_INTX_PINS.index(pin) + device) % 4]


def _io9_fixed_pin(kind: str, function: int) -> str | None:
    """The pin a part raises: INTA for the IO9's own parts, INT(n + 1) for
    OHCI function n of the uPD720101 and INTC for its EHCI."""
    if kind == "nec-ohci":
        return _IO9_INTX_PINS[function] if function <= 1 else None
    return "intc" if kind == "nec-ehci" else "inta"


def _io9_pic_input(device: int, pin: str) -> int:
    """The PIC input of @pin at @device (1 to 4): device - 1, plus 4 mod 8
    for INTB and INTD, an approximation for those two (pic.rst)."""
    if pin not in _IO9_INTX_PINS:
        raise CompileError(f"no PIC input rule for {pin.upper()}")
    slot = device - 1
    return slot if pin in ("inta", "intc") else (slot + 4) & 7


def _ioc3_has_ethernet(components: dict[str, dict], ioc3_id: str) -> bool:
    """True when this IOC3 fits an Ethernet MAC, read from the contract as
    a directly-parented ethernet subfunction. Two contract dialects name
    it: the SN family types the subfunction with `hardware_kind:
    ioc3-ethernet` (Origin 2000's `baseio-ethernet`, Origin 300's
    `ioc3-ethernet`), while the Origin 200 family types PCI parts by
    component id and names the MAC subfunction `ioc3-eth` (a module
    instance prefixes that id on origin200-dual, so the part token is read
    as any hyphen-delimited segment, matching `_board_pci_population`). A
    BaseIO-G MediaIO daughtercard's second IOC3 carries serial, keyboard,
    mouse and parallel but no Ethernet, so it authors neither form and
    contributes no network offering.
    """
    for component in components.values():
        if component.get("parent") != ioc3_id:
            continue
        if component.get("hardware_kind") == "ioc3-ethernet":
            return True
        if (component.get("hardware_kind") is None
                and "eth" in component["id"].split("-")):
            return True
    return False


def _ioc3_has_keyboard_mouse(components: dict[str, dict], ioc3_id: str) -> bool:
    """True when this IOC3 fits a PS/2 keyboard and mouse, read from the
    contract as a directly-parented keyboard-mouse subfunction. Only the
    BaseIO-G MediaIO daughtercard's own second IOC3 carries it; the plain
    BaseIO board's first IOC3 does not. Its presence selects the BaseIO-G
    board kind, whose `sgi-baseio` preset builds that second IOC3
    (the catalogue ownership rule), so the keyboard and mouse reach a guest.
    """
    return any(component.get("parent") == ioc3_id
               and component.get("hardware_kind") == "ioc3-keyboard-mouse"
               for component in components.values())


def _board_pci_population(model: dict, components: dict[str, dict], kinds: dict[str, str],
                           master_ids: set[str]) -> tuple[list[dict], int | None]:
    """This board's PCI function kinds, in device/function slot order, and
    the one-wire serial of its fitted IOC3 if it carries one.

    A function's own device number, revision, interrupt input, subsystem
    id and most IOC3 population booleans are `sgi-baseio`'s own preset
    facts (the catalogue ownership rule) and are not carried past this sort. The kind
    order survives, and for an IOC3 so does whether it fits an Ethernet
    MAC, since the catalogue's launcher-facing `offerings` need both to
    name this configuration's storage and network adapters
    (`model_emit._storage_for`/`_networks_for`): a board with two IOC3s
    where only one is wired for Ethernet must offer one network, not two.
    The IOC3's own fitted-part identity has no other home and survives as
    `ioc3-serial` on the board record itself.
    """
    pci_buses = {item["id"] for item in model["buses"]
                 if item["kind"] == "pci" and item.get("master") in master_ids}
    entries = []
    for connection in model["connections"]:
        if connection["bus"] not in pci_buses or connection["component"] in master_ids:
            continue
        component = components.get(connection["component"])
        if component is None or component.get("kind") == "connector":
            continue
        # hardware_kind is unauthored on the Origin 200 family's own PCI
        # parts (they are typed by component id there instead), and a
        # multi-node product (origin200-dual) prefixes that id with its
        # module instance ("node0-isp1040"), so the part name is read as
        # any hyphen-delimited segment of the id, not only its first.
        kind = component.get("hardware_kind") or next(
            (segment for segment in component["id"].split("-") if segment in kinds), None)
        if kind not in kinds:
            raise CompileError(f"PCI component '{component['id']}' is unsupported")
        device = _integer(connection, "pci_device", component["id"], 8)
        function = connection.get("pci_function", 0)
        entries.append((device, function, kinds[kind], component["id"]))
    entries.sort(key=lambda item: (item[0], item[1]))
    seen = set()
    for device, function, _kind, cid in entries:
        if (device, function) in seen:
            raise CompileError(f"PCI devfn repeated on component '{cid}'")
        seen.add((device, function))
    pci = []
    for _device, _function, kind, cid in entries:
        entry = {"kind": kind}
        if kinds is _BEDROCK_PCI_KINDS:
            component = components[cid]
            selected = model["machine"]["emulation"].get(
                "pci_function_revisions", {}).get(cid)
            revision = (selected["revision"] if selected is not None
                        else _integer(component.get("identity", {}),
                                      "pci_revision", cid, 8))
            supported = {"ISP12160": 6, "IOC3": 1, "LUCENT_OHCI": 16}
            if revision != supported[kind]:
                raise CompileError(
                    f"PCI part '{cid}' has unsupported {kind} "
                    f"revision {revision}")
            entry["revision"] = revision
        if kind == "IOC3":
            entry["ethernet"] = _ioc3_has_ethernet(components, cid)
        pci.append(entry)
    ioc3_serial = next(
        (_synthetic_serial(model, cid, "ioc3", 0)
         for _device, _function, kind, cid in entries if kind == "IOC3"),
        None)
    return pci, ioc3_serial


def _compile_fitted_bedrock_io_board(model: dict, components: dict[str, dict],
                                    bedrock_id: str, heads: list,
                                    node_index: int, module_index: int,
                                    first_attachment: int
                                    ) -> tuple[list[dict], list[dict]]:
    """Compile IP34 without attributing XBridge identity to the board."""
    head_ids = {head["id"] for head, _, _ in heads}
    pci_buses = {item["id"] for item in model["buses"]
                 if item["kind"] == "pci"
                 and item.get("master") in head_ids}
    fitted_parts = [components[item["component"]]
                    for item in model["connections"]
                    if item["bus"] in pci_buses
                    and item["component"] in components
                    and components[item["component"]].get("hardware_kind")
                    in _BEDROCK_PCI_KINDS]
    if not any(part.get("hardware_kind") == "ioc3" for part in fitted_parts):
        raise CompileError(
            f"Bedrock '{bedrock_id}' has no fitted base I/O IOC3")
    ancestors = [_board_ancestor(components, part) for part in fitted_parts]
    boards = {board["id"]: board for board in ancestors if board is not None}
    if None in ancestors or len(boards) != 1:
        raise CompileError(
            f"Bedrock '{bedrock_id}' base I/O parts need one physical board")
    board = next(iter(boards.values()))
    board_kind = _BEDROCK_IO_BOARD_KINDS.get(board.get("hardware_kind"))
    if board_kind is None:
        raise CompileError(
            f"Bedrock '{bedrock_id}' base I/O board '{board['id']}' has "
            "no supported design")

    xio_attachments = []
    populated = []
    for slot, (head, parent, attachment) in enumerate(heads):
        widget = _integer(
            attachment, "widget", f"XIO attachment '{head['id']}'", 8)
        pci, ioc3_serial = _board_pci_population(
            model, components, _BEDROCK_PCI_KINDS, {head["id"]})
        if pci:
            populated.append((first_attachment + slot, pci, ioc3_serial))
        xio_attachments.append({
            "crossbar_index": -1, "widget": widget, "node_index": node_index,
        })
    if len(populated) != 1:
        raise CompileError(
            f"Bedrock '{bedrock_id}' base I/O parts need "
            "one populated XBridge head")
    slot_index, pci, ioc3_serial = populated[0]
    identity = board.get("identity") or {}
    if "revision" in identity or "serial" in identity:
        raise CompileError(
            f"Bedrock I/O board '{board['id']}' has no established XBridge "
            "route for its revision or serial")
    io_board = {
        "id": board["id"],
        "module_index": module_index,
        "board_kind": board_kind,
        "slot_index": slot_index,
        "revision": identity.get("revision"),
        "serial": identity.get("serial"),
        "part": identity.get("part"),
        "other_identities": [],
        "pci": pci,
        "ioc3_serial": ioc3_serial,
    }
    selected = model["machine"]["emulation"].get(
        "system_timekeepers", {}).get(board["id"])
    if selected is not None:
        io_board["system_timekeeper"] = {
            "kind": selected["kind"], "year_base": selected["year_base"],
            "initial_ip27_fixture": selected["initial_ip27_fixture"],
        }
    io_board.update(_bedrock_io_configuration(model, io_board))
    return [io_board], xio_attachments


def _compile_bedrock_io_boards(model: dict, components: dict[str, dict], bedrock_id: str,
                                node_index: int, module_index: int,
                                first_attachment: int = 0) -> tuple[list[dict], list[dict]]:
    """The Origin 300 IO-8 board's two `SGIModelIoBoard` entries (the
    XBridge's two independently PCI-hosting heads) and their
    `SGIModelXioAttachment` records -- found structurally from the
    Bedrock's own XIO bus rather than by authored id, so this reads
    any product whose Bedrock hosts one XBridge in XBridge mode, not only
    today's one origin300 configuration. A two-chassis product calls this
    once per Bedrock, each chassis carrying its own IO-8. A head's
    `slot_index` is its XIO attachment's position in the whole
    topology's list, which QEMU's builder indexes by, so the second
    chassis's heads start at `first_attachment`.

    Origin 300 has no separate Crossbow chip: the XBridge's crossbar
    section and both PCI bridge heads are numbered widgets directly on
    the Bedrock's own XIO bus (`index_graph` skips this bus for a
    Bedrock master; see its own comment). A head is a `subfunction` child
    of the `pci-host-bridge`-kind XBridge component, carrying its own
    widget and PCI bus but no identity of its own -- revision, serial and
    part all come from the parent, the one physical chip both heads share.
    The XBridge's own crossbar section is part of the IP45 node board, as
    the L1 and the boot flash are (the catalogue ownership rule's own corner case): the
    node device creates it directly, so it never gets a catalogue record
    of its own, and its two heads attach directly to the node rather than
    through a crossbar index.
    """
    xio_buses = [
        bus for bus in model["buses"] if bus["kind"] == "xio"
        and bus.get("master") == bedrock_id
    ]
    if len(xio_buses) != 1:
        raise CompileError(
            f"Bedrock '{bedrock_id}' needs exactly one XIO bus it masters")
    bus = xio_buses[0]
    attachments = _connections_for_bus(model, bus["id"])

    crossbar_present = False
    heads = []
    for attachment in attachments:
        component = components.get(attachment["component"])
        if component is None or attachment["component"] == bus.get("master"):
            continue
        if component.get("kind") == "crossbar":
            if crossbar_present:
                raise CompileError(f"XIO bus '{bus['id']}' hosts more than one crossbar")
            crossbar_present = True
        elif "widget" in attachment:
            parent = components.get(component.get("parent"))
            if parent is not None and parent.get("kind") == "pci-host-bridge":
                heads.append((component, parent, attachment))
    if not crossbar_present:
        raise CompileError(f"XIO bus '{bus['id']}' hosts no crossbar")
    if not heads:
        raise CompileError(f"XIO bus '{bus['id']}' hosts no PCI bridge head")
    heads.sort(key=lambda item: item[0]["id"])

    owner = _board_ancestor(components, components[bedrock_id])
    if (owner is not None
            and owner.get("hardware_kind") in _BEDROCK_IO_BOARD_KINDS):
        return _compile_fitted_bedrock_io_board(
            model, components, bedrock_id, heads, node_index, module_index,
            first_attachment)

    io_boards = []
    xio_attachments = []
    for slot, (head, parent, attachment) in enumerate(heads):
        widget = _integer(
            attachment, "widget", f"XIO attachment '{head['id']}'", 8)
        pci, ioc3_serial = _board_pci_population(
            model, components, _BEDROCK_PCI_KINDS, {head["id"]})
        parent_identity = parent.get("identity") or {}
        io_boards.append({
            "id": head["id"],
            "module_index": module_index,
            "board_kind": "IO8",
            "slot_index": first_attachment + slot,
            "revision": _integer(parent_identity, "widget_revision", parent["id"], 8),
            "serial": _synthetic_serial(model, parent["id"], "xbridge", 0),
            "part": _required(parent_identity, "part", parent["id"]),
            "other_identities": [],
            "pci": pci,
            "ioc3_serial": ioc3_serial,
        })
        selected = model["machine"]["emulation"].get(
            "system_timekeepers", {}).get(head["id"])
        if selected is not None:
            io_boards[-1]["system_timekeeper"] = {
                "kind": selected["kind"], "year_base": selected["year_base"],
                "initial_ip27_fixture": selected["initial_ip27_fixture"],
            }
        io_boards[-1].update(_bedrock_io_configuration(model, io_boards[-1]))
        xio_attachments.append({
            "crossbar_index": -1, "widget": widget, "node_index": node_index,
        })
    return io_boards, xio_attachments


# The I-brick's IO7, by the parts on its head and their device numbers
# (108-0240-002 printed page 2-28; owners' inventories print the same
# three): what the `io7` preset builds.
_IO7_FUNCTIONS = [(4, "IOC3"), (5, "LUCENT_OHCI"), (6, "TI_TSB12LV22")]
# The I-brick's Fibre Channel card shares head F with the IO7, at the PCI
# slot both retained inventories print (docs/system/mips/sgi/sn.rst).
_IBRICK_FC_DEVICE = 1
_BRICK_HEAD_PCI_KINDS = {"ioc3": "IOC3", "lucent-ohci": "LUCENT_OHCI",
                         "ti-tsb12lv22": "TI_TSB12LV22",
                         "qlogic-isp2200": "QLOGIC_ISP2200"}


def _compile_brick_xbridge_heads(model: dict, components: dict[str, dict],
                                 graph: dict, crossbars: list[dict],
                                 first_attachment: int
                                 ) -> tuple[list[dict], list[dict]]:
    """The PCI heads of each XBridge in an I/O brick, for the one node
    its XIO cable reaches.

    Each head is an `SGIModelXioAttachment` on the brick's crossbar,
    hosted by that node. A head carrying the IO7's parts becomes the
    `io7` board the machine places on it. The Fibre Channel card beside
    the IO7 on head F is fitted with it, at device 1 only. Any other
    population on a head has no preset and is refused.
    """
    node_index = {entry["id"]: index
                  for index, entry in enumerate(graph["nodes"])}
    crossbar_index = {item["id"]: index for index, item in enumerate(crossbars)}
    io_boards: list[dict] = []
    xio_attachments: list[dict] = []
    for chip in sorted(graph["brick_xbridges"]):
        crossbar = next(item["id"] for item in components.values()
                        if item.get("kind") == "crossbar"
                        and item.get("parent") == chip)
        owners = sorted(graph["enclosure_crossbars"].get(crossbar, ()))
        if not owners:
            # An uncabled chip, such as an N-brick's spare pair: no node
            # reaches it, so the machine builds neither it nor its heads.
            # One with a card on a head would lose that I/O unseen.
            populated = [
                head["id"]
                for head in components.values()
                if head.get("parent") == chip
                and head.get("kind") == "subfunction"
                and _brick_head_functions(model, components, head["id"])]
            if populated:
                raise CompileError(
                    f"I/O brick crossbar '{crossbar}' is cabled to no node, "
                    f"but its head '{populated[0]}' carries a card")
            continue
        if len(owners) != 1:
            raise CompileError(
                f"I/O brick crossbar '{crossbar}' is cabled to "
                f"{len(owners)} nodes; its heads take one host node")
        heads = []
        for bus in model["buses"]:
            if bus["kind"] != "xio" or bus.get("master") != crossbar:
                continue
            for attachment in _connections_for_bus(model, bus["id"]):
                head = components.get(attachment["component"], {})
                if (head.get("parent") == chip
                        and attachment.get("role") == "bridge-upstream"):
                    heads.append((_integer(attachment, "widget",
                                           f"XIO attachment '{head['id']}'",
                                           8), head))
        module_index = graph["modules_by_id"][
            _grouping_module(components, components[chip])["id"]]
        for widget, head in sorted(heads, key=lambda item: item[0]):
            slot = first_attachment + len(xio_attachments)
            xio_attachments.append({
                "crossbar_index": crossbar_index[crossbar], "widget": widget,
                "node_index": node_index[owners[0]],
                "decoded_widget_mask": 0, "discovery_widget": 0,
            })
            functions = _brick_head_functions(model, components, head["id"])
            fibre_channel = [device for device, kind, _cid in functions
                             if kind == "QLOGIC_ISP2200"]
            if fibre_channel not in ([], [_IBRICK_FC_DEVICE]):
                raise CompileError(
                    f"I/O brick head '{head['id']}' carries a Fibre Channel "
                    f"card at device {fibre_channel}; the I-brick's is at "
                    f"device {_IBRICK_FC_DEVICE}")
            fitted = [(device, kind) for device, kind, _cid in functions
                      if kind != "QLOGIC_ISP2200"]
            if not fitted:
                if fibre_channel:
                    raise CompileError(
                        f"I/O brick head '{head['id']}' carries a Fibre "
                        "Channel card without the IO7 it shares a head with")
                continue
            if fitted != _IO7_FUNCTIONS or widget != 15:
                raise CompileError(
                    f"I/O brick head '{head['id']}' carries "
                    f"{[kind for _device, kind in fitted]}, which no "
                    "catalogue preset builds")
            configured = _initialization(model, "io_boards", head["id"])
            if configured.get("mac_source", "none") != "none":
                raise CompileError(
                    f"I/O board '{head['id']}' names a MAC source; no source "
                    "gives the IO7's")
            board = {
                "id": head["id"],
                "module_index": module_index,
                "board_kind": "IO7",
                "slot_index": slot,
                "label": None,
                "revision": None,
                "serial": None,
                "part": None,
                "other_identities": [],
                "pci": [{"kind": kind, **({"ethernet": _ioc3_has_ethernet(
                            components, cid)} if kind == "IOC3" else {})}
                        for _device, kind, cid in functions],
                # Whether the IO7's IOC3 has a one-wire part of its own is
                # unknown, so the record names none.
                "ioc3_serial": None,
                "ioc3_subsystem_id": _integer(
                    configured, "ioc3_subsystem_id", head["id"], 16),
                "mac_source": "none",
            }
            if fibre_channel:
                board["fibre_channel"] = True
            selected = model["machine"]["emulation"].get(
                "system_timekeepers", {}).get(head["id"])
            if selected is not None:
                board["system_timekeeper"] = {
                    key: selected[key] for key in
                    ("kind", "year_base", "initial_ip27_fixture")}
            io_boards.append(board)
    return io_boards, xio_attachments


def _brick_head_functions(model: dict, components: dict[str, dict],
                          head_id: str) -> list[tuple[int, str, str]]:
    """The PCI parts on the bus @head_id drives, in device order."""
    buses = {item["id"] for item in model["buses"]
             if item["kind"] == "pci" and item.get("master") == head_id}
    functions = []
    for connection in model["connections"]:
        if connection["bus"] not in buses or connection["component"] == head_id:
            continue
        component = components[connection["component"]]
        if component.get("kind") == "connector":
            continue
        kind = _BRICK_HEAD_PCI_KINDS.get(component.get("hardware_kind"))
        if kind is None:
            raise CompileError(
                f"PCI component '{component['id']}' is unsupported")
        device = _integer(connection, "pci_device", component["id"], 8)
        functions.append((device, kind, component["id"]))
    return sorted(functions)


# Crossbow-attached add-in boards that name their own design by the board
# component's `hardware_kind`, rather than being recognised as a BaseIO by
# the parts fitted to them.
_XIO_BOARD_KINDS = {
    "pci-shoehorn": "PCI_SHOEHORN",
    "pci-carrier": "PCI_CARRIER",
    "pic-outer": "PIC",
    "gigachannel-midplane": "GIGACHANNEL",
    "kona": "KONA",
    "menet": "MENET",
    "mgras": "MGRAS",
    "mscsi": "MSCSI",
    "odyssey": "ODYSSEY",
}


def _compile_io_board(model: dict, components: dict[str, dict], entry: dict) -> dict:
    bridge = entry["component"]
    board_ancestor = _board_ancestor(components, bridge)
    identity = bridge.get("identity") or {}
    widget_revision = _integer(identity, "widget_revision", f"I/O board '{bridge['id']}'", 8)
    # A distinct board component's own identity.part names this board's
    # catalog part; a bridge with no separate board (the Origin 200's
    # system board carries it directly) instead answers it on the
    # Bridge's own one-wire master, which is where a real Origin 200's
    # base I/O identity NIC lives.
    part = None
    other_identities = []
    if board_ancestor is not None:
        part = _board_identity_part(model, board_ancestor)
    if part is None:
        one_wire_parts = _one_wire_identities(model, components, bridge["id"])
        if one_wire_parts:
            part, *other_identities = one_wire_parts
    # A board component of its own, distinct from the node's own board (the
    # Origin 2000 family's plug-in I/O board), keeps its authored id; a
    # Bridge with no such board -- the Origin 200 family wires it directly
    # into the shared system board its own node's Hub also sits on -- gets
    # the descriptive name the plan's board-device work already uses for
    # this one board kind, since no authored id names it.
    shares_board_with_a_node = board_ancestor is not None and any(
        component.get("kind") == "node-asic"
        and _is_within(components, component, board_ancestor["id"])
        for component in components.values()
    )
    # The same structural signal picks the board kind: a Bridge sharing
    # its node's own board is IP29's own onboard I/O (the Origin 200
    # family), never SGI_MODEL_IO_BASEIO -- that enumerator names the
    # Origin 2000 family's own standalone BaseIO/IO6 board, the
    # `board_ancestor["id"]` case below.
    if board_ancestor is not None and board_ancestor.get("hardware_kind") == "ip30":
        board_id = board_ancestor["id"]
        board_kind = "IP30"
    elif (bridge.get("hardware_kind") == "xbridge"
            and _inside_vbrick(components, bridge)):
        board_id = _grouping_module(components, bridge)["id"]
        board_kind = "VBRICK"
    elif board_ancestor is not None and not shares_board_with_a_node:
        board_id = board_ancestor["id"]
        # The BaseIO-G variant carries a MediaIO daughtercard whose own
        # second IOC3 fits a PS/2 keyboard and mouse. That second IOC3 is
        # the structural signal: the catalogue ownership rule gives BaseIO-G its own
        # `sgi-baseio` preset (`io6g`), which builds both IOC3s, where
        # the plain BASEIO preset (`io6`) builds only the board's own
        # first one.
        # An add-in card names its own kind; only a board naming none is
        # read as a BaseIO by its fitted parts.
        declared = board_ancestor.get("hardware_kind")
        if declared is not None:
            board_kind = _XIO_BOARD_KINDS.get(declared)
            if board_kind is None:
                raise CompileError(
                    f"I/O board '{board_id}' has board kind '{declared}', "
                    "which has no catalogue preset")
        else:
            carries_media_io = any(
                component.get("hardware_kind") == "ioc3"
                and _is_within(components, component, board_id)
                and _ioc3_has_keyboard_mouse(components, component["id"])
                for component in components.values())
            board_kind = "BASEIO_G" if carries_media_io else "BASEIO"
    else:
        board_id = "baseio"
        # The GIGAchannel's Crosstown board, fitted in place of the XTalk
        # jumper, adds its own board record beside the IP29's; that is
        # the one difference between the two presets, whether the Bridge
        # is then cabled to a Crossbow or looped back to its own Hub.
        fitted_crosstown = board_ancestor is not None and any(
            component.get("hardware_kind") == "crosstown"
            and _is_within(components, component, board_ancestor["id"])
            for component in components.values())
        board_kind = "IP29_IO_CROSSTOWN" if fitted_crosstown else "IP29_IO"
    pci_kinds = {**_HUB_PCI_KINDS, "rad1": "RAD1"} if board_kind == "IP30" else _HUB_PCI_KINDS
    if board_kind == "PIC":
        # An enclosure PIC's PCI parts are the IO9's, on its first head.
        pci = _enclosure_pic_functions(model, components, board_ancestor)
        ioc3_serial = None
    else:
        pci, ioc3_serial = _board_pci_population(
            model, components, pci_kinds, {bridge["id"]})
    io_board = {
        "id": board_id,
        "module_index": entry["module_index"],
        "board_kind": board_kind,
        "slot_index": entry["slot"],
        "label": entry.get("label"),
        "revision": widget_revision,
        "serial": _synthetic_serial(model, bridge["id"], "bridge", 0),
        "part": part or "",
        "other_identities": other_identities,
        "pci": pci,
        "ioc3_serial": ioc3_serial,
        **({"pci_head": 0} if board_kind == "PIC" and pci else {}),
    }
    selected = model["machine"]["emulation"].get(
        "system_timekeepers", {}).get(board_id)
    if selected is not None:
        io_board["system_timekeeper"] = {
            key: selected[key] for key in
            ("kind", "year_base", "initial_ip27_fixture") if key in selected}
    return io_board


def _refuse_behind_outside_io9(model: dict,
                               components: dict[str, dict]) -> None:
    """Only the IO9 compile path reads `behind`; elsewhere it would be
    silently ignored."""
    for connection in model["connections"]:
        if "behind" not in connection:
            continue
        board = _board_ancestor(components, components[connection["component"]])
        if board is None or board.get("hardware_kind") != "io9":
            raise CompileError(
                f"'{connection['component']}' sets behind outside an IO9 "
                "board, which is the only board that reads it")


def _enclosure_pic_functions(model: dict, components: dict[str, dict],
                             board: dict) -> list[dict]:
    """The IO9-style PCI functions on the parts an enclosure PIC board
    carries, in device order, each device and interrupt input used once."""
    buses = {item["id"]: item for item in model["buses"]}
    found = []
    for connection in model["connections"]:
        bus = buses.get(connection["bus"])
        component = components.get(connection["component"])
        if (connection.get("role") == "endpoint" and bus is not None
                and bus["kind"] == "pci" and component is not None
                and component["id"] != board["id"]
                and _is_within(components, component, board["id"])):
            found.append(_io9_function(model, component, connection))
    for _device, _function, entry in found:
        if "behind" in entry or _IO9_PCI_KINDS[entry["kind"]].get("bridge"):
            raise CompileError(
                f"PIC board '{board['id']}' takes no PCI bridge")
        if entry["kind"] in ("nec-ohci", "nec-ehci"):
            raise CompileError(
                f"PIC board '{board['id']}' takes no NEC USB function")
    found.sort(key=lambda item: (item[0], item[1]))
    for field in ("pci_device", "pic_input"):
        values = [entry[field] for _d, _f, entry in found]
        if len(set(values)) != len(values):
            raise CompileError(
                f"PIC board '{board['id']}' routes two functions to one "
                f"{field.replace('_', ' ')}")
    return [entry for _d, _f, entry in found]


def _io9_function(model: dict, component: dict,
                  connection: dict) -> tuple[int, int, dict]:
    """One IO9-style PCI function: its device, function number and
    catalogue entry, checked against the parts and routes the IO9 and the
    IX-brick's board carry."""
    kind = component.get("hardware_kind")
    if kind not in _IO9_PCI_KINDS:
        raise CompileError(
            f"IO9 PCI component '{component['id']}' has "
            f"unsupported hardware kind '{kind}'")
    bridge = _IO9_PCI_KINDS[kind].get("bridge", False)
    behind = connection.get("behind")
    device = _integer(
        connection, "pci_device", component["id"], 5)
    # Behind a bridge, the device is a slot on its secondary bus.
    if behind is None and not 1 <= device <= 4:
        raise CompileError(
            f"IO9 PCI device for '{component['id']}' must be "
            "between 1 and 4")
    if behind is not None and not 0 <= device <= 15:
        raise CompileError(
            f"IO9 PCI device for '{component['id']}' behind a "
            "bridge must be between 0 and 15")
    function = connection.get("pci_function", 0)
    if (type(function) is not int or not 0 <= function <= 7):
        raise CompileError(
            f"IO9 PCI function for '{component['id']}' must be "
            "between 0 and 7")
    if bridge and ({"behind", "intx_pin", "pic_input"}
                   & connection.keys()):
        raise CompileError(
            f"IO9 PCI bridge '{component['id']}' takes no "
            "behind, INTx pin or PIC input")
    if behind is not None:
        if type(behind) is not int or not 1 <= behind <= 4:
            raise CompileError(
                f"IO9 PCI component '{component['id']}' "
                "is behind a device outside 1 to 4")
        if "pic_input" in connection:
            raise CompileError(
                f"IO9 PCI component '{component['id']}' is "
                "behind a bridge, so its PIC input is "
                "computed, not authored")
    pin = connection.get("intx_pin")
    if not bridge and pin not in _IO9_INTX_PINS:
        raise CompileError(
            f"IO9 PCI component '{component['id']}' has "
            "missing or unsupported INTx pin")
    if not bridge:
        fixed = _io9_fixed_pin(kind, function)
        if pin != fixed:
            raise CompileError(
                f"IO9 PCI component '{component['id']}' is a {kind} at "
                f"function {function}, which raises "
                f"{fixed.upper() if fixed else 'no pin'}, not {pin.upper()}")
        if behind is not None and kind.startswith("nec-"):
            raise CompileError(
                f"IO9 PCI component '{component['id']}' is a {kind}, "
                "which sits on the head, not behind a bridge")
    pic_input = connection.get("pic_input")
    if (not bridge and behind is None
            and (type(pic_input) is not int
                 or not 0 <= pic_input <= 7)):
        raise CompileError(
            f"IO9 PCI component '{component['id']}' has "
            "missing or out-of-range PIC input")
    selected = model.get("machine", {}).get("emulation", {}).get(
        "pci_function_revisions", {}).get(component["id"])
    revision = (selected["revision"] if selected is not None
                else _integer(component.get("identity", {}),
                              "pci_revision", component["id"], 8))
    if revision != _IO9_PCI_KINDS[kind]["revision"]:
        raise CompileError(
            f"IO9 PCI part '{component['id']}' has unsupported "
            f"{kind} revision {revision}")
    entry = {
        "kind": kind, "revision": revision,
        "pci_device": device, "pci_function": function,
    }
    if not bridge:
        entry["intx_pin"] = pin
    if behind is not None:
        entry["behind"] = behind
    elif not bridge:
        entry["pic_input"] = pic_input
    if kind == "ioc4":
        facts = component.get("ioc4")
        clock_hz = (facts.get("clock_hz")
                    if isinstance(facts, dict) else None)
        if type(clock_hz) is not int or clock_hz not in (
                33333333, 66666667):
            raise CompileError(
                f"IO9 IOC4 '{component['id']}' has missing or "
                "unsupported clock_hz")
        entry["clock_hz"] = clock_hz
        experimental = facts.get("serial_dma_experimental", None)
        if experimental is not None:
            if type(experimental) is not bool:
                raise CompileError(
                    f"IO9 IOC4 '{component['id']}' "
                    "serial_dma_experimental must be boolean")
            entry["serial_dma_experimental"] = experimental
    elif "ioc4" in component:
        raise CompileError(
            f"IO9 non-IOC4 PCI part '{component['id']}' has "
            "IOC4-only clock input")
    return device, function, entry


def _compile_pic_io_records(model: dict, graph: dict,
                            modules_by_id: dict[str, int],
                            first_attachment: int,
                            linked_clock_boards: set[str],
                            ) -> tuple[list[dict], list[dict], list[dict]]:
    """Compile authored PIC hosts and IO9 boards without choosing
    hardware facts."""
    components = graph["components"]
    pic_ids = sorted(graph["pic_host_ids"])
    host_index = {cid: index for index, cid in enumerate(pic_ids)}
    nodes = graph["nodes"]
    node_index = {entry["id"]: index for index, entry in enumerate(nodes)}
    node_index_by_board = {entry["board_id"]: index
                           for index, entry in enumerate(nodes)}
    crossbar_index = {item["id"]: index
                      for index, item in enumerate(graph["crossbars"])}
    buses = {item["id"]: item for item in model["buses"]}
    downstream: dict[str, list[dict]] = {}

    for connection in model["connections"]:
        if connection.get("role") != "bridge-downstream":
            continue
        bus = buses.get(connection["bus"])
        if bus is not None and bus["kind"] == "pci":
            downstream.setdefault(bus["id"], []).append(connection)

    fresh_year_bases = {}
    ds1744_timekeepers = {}
    for link in model.get("links", []):
        if link.get("kind") != "ioc4-clock":
            continue
        rtc = components[link["source"]]
        board = _board_ancestor(components, rtc)
        if rtc.get("hardware_kind") == "ds1744":
            if board is None or board.get("hardware_kind") != "io9":
                raise CompileError(
                    f"DS1744 clock '{rtc['id']}' has no owning IO9 board")
            ds1744_timekeepers[board["id"]] = {
                "kind": "ds1744",
                "year_base": rtc.get("fresh_year_base", 0),
                "initial_ip27_fixture": False,
            }
            continue
        if "ds1742_fresh_year_base" not in rtc:
            continue
        if board is None or board.get("hardware_kind") != "io9":
            raise CompileError(
                f"DS1742 clock '{rtc['id']}' has no owning IO9 board")
        fresh_year_bases[board["id"]] = rtc["ds1742_fresh_year_base"]

    host_records = []
    host_attachments = []
    for cid in pic_ids:
        host = components[cid]
        facts = host.get("pci_host_bridge")
        if (not isinstance(facts, dict)
                or not isinstance(facts.get("heads"), int)):
            raise CompileError(
                f"PIC host '{cid}' has no declared head capacity")
        head_capacity = facts["heads"]
        if head_capacity <= 0:
            raise CompileError(f"PIC host '{cid}' has invalid head capacity")
        if head_capacity != 2:
            raise CompileError(
                f"PIC host '{cid}' must declare its reviewed two-head capacity")

        upstream = [connection for connection in model["connections"]
                    if connection.get("component") == cid
                    and connection.get("role") == "bridge-upstream"
                    and buses.get(connection["bus"], {}).get("kind") == "xio"]
        if len(upstream) != 1:
            raise CompileError(
                f"PIC host '{cid}' needs exactly one authored upstream "
                "XIO connection")
        connection = upstream[0]
        bus = buses[connection["bus"]]
        master = components.get(bus.get("master"))
        if master is None:
            raise CompileError(f"PIC host '{cid}' has no XIO bus master")
        if master.get("kind") == "node-asic":
            node = node_index.get(master["id"])
            detail = connection.get("xio")
            if node is None or not isinstance(detail, dict):
                raise CompileError(
                    f"PIC host '{cid}' direct XIO connection needs a node "
                    "and XIO detail")
            widget = _integer(detail, "enumerated_widget", cid, 8)
            discovery = _integer(detail, "discovery_widget", cid, 8)
            decoded = detail.get("decoded_widgets")
            if not isinstance(decoded, list) or not decoded:
                raise CompileError(
                    f"PIC host '{cid}' XIO detail has no decoded_widgets")
            mask = 0
            for value in decoded:
                _validate_integer(value, 8, f"PIC host '{cid}' decoded widget")
                mask |= 1 << value
            attachment = {
                "crossbar_index": -1, "widget": widget, "node_index": node,
                "decoded_widget_mask": mask, "discovery_widget": discovery,
            }
        elif master.get("kind") == "crossbar":
            crossbar = crossbar_index.get(master["id"])
            controller = connection.get("controlled_by")
            node = node_index.get(
                controller, node_index_by_board.get(controller))
            if crossbar is None or node is None:
                raise CompileError(
                    f"PIC host '{cid}' crossbar XIO connection needs a "
                    "known controller")
            attachment = {
                "crossbar_index": crossbar,
                "widget": _integer(connection, "widget", cid, 8),
                "node_index": node, "decoded_widget_mask": 0,
                "discovery_widget": 0,
            }
        else:
            raise CompileError(
                f"PIC host '{cid}' XIO connection has an unsupported "
                "upstream master")

        attachment_index = first_attachment + len(host_attachments)
        host_attachments.append(attachment)
        host_records.append({
            "id": cid, "kind": "pic",
            "xio_attachment_index": attachment_index,
            **({"compatibility_profile": profile}
               if (profile := model["machine"].get("emulation", {}).get(
                   "pic_profiles", {}).get(
                       cid, model["machine"].get(
                           "construction_pic_profiles", {}).get(cid)))
               is not None else {}),
        })

        seen_heads: dict[int, str] = {}
        for bus_id, connections in downstream.items():
            owned = [item for item in connections if item["component"] == cid]
            if not owned:
                continue
            if len(owned) != 1:
                raise CompileError(
                    f"PIC host '{cid}' has more than one downstream "
                    f"connection for bus '{bus_id}'")
            item = owned[0]
            if "pci_head" not in item:
                raise CompileError(
                    f"PIC host '{cid}' downstream bus '{bus_id}' has no "
                    "pci_head")
            head = _integer(item, "pci_head", f"PIC host '{cid}'", 32)
            if head >= head_capacity:
                raise CompileError(
                    f"PIC host '{cid}' pci_head {head} exceeds its declared "
                    f"capacity {head_capacity}")
            if head in seen_heads:
                raise CompileError(
                    f"PIC host '{cid}' downstream head {head} is assigned "
                    "more than once")
            seen_heads[head] = bus_id

    io9_boards = []
    seen_board_heads = set()
    for board in sorted((item for item in components.values()
                         if item.get("kind") == "board"
                         and item.get("hardware_kind") == "io9"),
                        key=lambda item: item["id"]):
        functions = []
        for connection in model["connections"]:
            bus = buses.get(connection["bus"])
            component = components.get(connection["component"])
            if (connection.get("role") == "endpoint" and bus is not None
                    and bus["kind"] == "pci" and component is not None
                    and component["id"] != board["id"]
                    and _is_within(components, component, board["id"])):
                functions.append(
                    (*_io9_function(model, component, connection),
                     connection))
        # A function behind a bridge reaches the head through the bridge, a
        # function of the head: the bridge's swizzle gives the pin the head
        # sees and the PIC's rule its input.
        for _device, _function, entry, _connection in functions:
            if "behind" not in entry:
                continue
            host = [other for _d, _f, other, _c in functions
                    if "behind" not in other
                    and other["pci_device"] == entry["behind"]
                    and _IO9_PCI_KINDS[other["kind"]].get("bridge")]
            if not host:
                raise CompileError(
                    f"IO9 board '{board['id']}': a function is behind "
                    f"device {entry['behind']}, which is not a PCI-to-PCI "
                    "bridge on that head")
            entry["head_pin"] = _swizzled_pin(entry["intx_pin"],
                                              entry["pci_device"])
            if entry["head_pin"] not in ("inta", "intc"):
                raise CompileError(
                    f"IO9 board '{board['id']}': no PIC input rule for "
                    f"{entry['head_pin'].upper()} behind device "
                    f"{entry['behind']}")
            try:
                entry["pic_input"] = _io9_pic_input(entry["behind"],
                                                    entry["head_pin"])
            except CompileError as error:
                raise CompileError(
                    f"IO9 board '{board['id']}': {error}") from None
        for device, _function, entry, _connection in functions:
            if entry["kind"] == "nec-ohci" and not any(
                    other["kind"] == "nec-ehci" and "behind" not in other
                    and other["pci_device"] == device
                    for _d, _f, other, _c in functions):
                raise CompileError(
                    f"IO9 board '{board['id']}': the nec-ohci at device "
                    f"{device} has no nec-ehci there to be its companion")
        functions.sort(key=lambda item: (
            item[2].get("behind", item[0]), "behind" in item[2],
            item[0], item[1]))
        seen_devfns = set()
        seen_routes = set()
        for device, function, entry, _connection in functions:
            devfn = (entry.get("behind"), device, function)
            if devfn in seen_devfns:
                raise CompileError(
                    f"IO9 board '{board['id']}' has duplicate PCI devfn "
                    f"{devfn}")
            seen_devfns.add(devfn)
            if "pic_input" not in entry:
                continue
            # A route is a head device and pin; distinct routes may share
            # an input when the rule sends them there, a wired-OR.
            head_device, pin = ((entry["behind"], entry["head_pin"])
                                if "behind" in entry
                                else (device, entry["intx_pin"]))
            expected = _io9_pic_input(head_device, pin)
            if entry["pic_input"] != expected:
                raise CompileError(
                    f"IO9 board '{board['id']}': PIC input "
                    f"{entry['pic_input']} for {pin.upper()} at device "
                    f"{head_device} disagrees with the rule's input "
                    f"{expected}")
            if (head_device, pin) in seen_routes:
                raise CompileError(
                    f"IO9 board '{board['id']}': multiple PCI functions "
                    f"route {pin.upper()} of device {head_device} to PIC "
                    f"input {entry['pic_input']}")
            seen_routes.add((head_device, pin))
        pci_functions = [
            entry for _device, _function, entry, _connection in functions
        ]
        function_buses = {
            connection["bus"]
            for _device, _function, _entry, connection in functions
        }
        if not functions:
            board_bus_connections = [
                connection
                for connection in model["connections"]
                if connection.get("component") == board["id"]
                and connection.get("role") == "endpoint"
                and buses.get(connection["bus"], {}).get("kind") == "pci"
            ]
            board_buses = {connection["bus"]
                           for connection in board_bus_connections}
            if len(board_bus_connections) != 1 or len(board_buses) != 1:
                raise CompileError(
                    f"IO9 board '{board['id']}' has no authored PCI functions "
                    "or one explicit PCI bus connection")
            function_buses = board_buses
        if len(function_buses) != 1:
            raise CompileError(
                f"IO9 board '{board['id']}' functions must resolve through "
                "one downstream bus")
        bus_id = next(iter(function_buses))
        host_connections = downstream.get(bus_id, [])
        if len(host_connections) != 1:
            raise CompileError(
                f"IO9 board '{board['id']}' bus '{bus_id}' needs one PCI host")
        connection = host_connections[0]
        host_id = connection["component"]
        host = components.get(host_id)
        if (host is None or host.get("kind") != "pci-host-bridge"
                or host.get("hardware_kind") != "pic"):
            raise CompileError(
                f"IO9 board '{board['id']}' references unsupported PCI "
                "host kind")
        if host_id not in host_index:
            raise CompileError(
                f"IO9 board '{board['id']}' PCI host has no descriptor")
        if "pci_head" not in connection:
            raise CompileError(
                f"IO9 board '{board['id']}' PCI host has no pci_head")
        head = _integer(
            connection, "pci_head", f"IO9 board '{board['id']}'", 32)
        pair = (host_index[host_id], head)
        if pair in seen_board_heads:
            raise CompileError(
                f"PIC host/head pair {pair} is assigned to multiple "
                "IO9 board records")
        seen_board_heads.add(pair)
        module = _grouping_module(components, board)
        if module["id"] not in modules_by_id:
            raise CompileError(
                f"IO9 board '{board['id']}' has no module record")
        identity = board.get("identity")
        if (not isinstance(identity, dict)
                or not isinstance(identity.get("part"), str)
                or not identity["part"]):
            raise CompileError(
                f"IO9 board '{board['id']}' has no identity.part")
        record = {
            "id": board["id"], "module_index": modules_by_id[module["id"]],
            "board_kind": "IO9", "populated": True,
            "other_identities": [], "part": identity["part"],
            "revision": None, "serial": None, "ioc3_serial": None,
            "pci": pci_functions,
            "pci_host_index": host_index[host_id], "pci_head": head,
        }
        if board["id"] in linked_clock_boards:
            if board["id"] in ds1744_timekeepers:
                record["system_timekeeper"] = ds1744_timekeepers[board["id"]]
            else:
                record["ds1742"] = True
        if board["id"] in fresh_year_bases:
            record["ds1742_fresh_year_base"] = (
                fresh_year_bases[board["id"]])
        io9_boards.append(record)

    return host_records, io9_boards, host_attachments


def _module_rack(model: dict, module_id: str) -> int | None:
    """The rack number of the nearest numbered chassis above a module.

    None when the model numbers no racks, so an unnumbered topology
    compiles to the record it always did. validate_rack_numbers has already
    required every module of a numbered topology to sit in a numbered rack.
    """
    numbers = {item["component"]: item["number"] for item in
               model["machine"].get("emulation", {}).get("rack_numbers", [])
               or []}
    if not numbers:
        return None
    components = _components_by_id(model)
    seen: set[str] = set()
    parent = components.get(module_id, {}).get("parent")
    while parent in components and parent not in seen:
        if parent in numbers:
            return numbers[parent]
        seen.add(parent)
        parent = components[parent].get("parent")
    raise CompileError(f"module '{module_id}' is not in a numbered rack")


def _compile_module(model: dict, module_id: str, module_index: int,
                     node_entries: list[dict], controllers: list[dict],
                     io_peer_entries: list[dict]) -> dict:
    emulation = model["machine"].get("emulation", {})
    serial = ""
    for item in emulation.get("module_semantic_serials", []) or []:
        if item.get("component") == module_id:
            serial = item["serial"]
            if not synthetic_serial.module_serial_marked(serial):
                raise CompileError(
                    f"module '{module_id}' serial '{serial}' carries no "
                    "synthetic-serial marker")
    initial_number = 0
    for item in emulation.get("initial_module_numbers", []) or []:
        if item.get("component") == module_id:
            initial_number = item["number"]
    nodes = [index for index, entry in enumerate(node_entries)
             if entry["module_index"] == module_index]
    owned = [index for index, controller in enumerate(controllers)
             if controller["module_index"] == module_index]
    if len(owned) > 1:
        raise CompileError(f"module '{module_id}' has more than one controller")
    record = {
        "id": module_id, "serial": serial, "initial_module_number": initial_number,
        "controller_index": owned[0] if owned else -1, "nodes": nodes,
        **_module_onewire_parts(model, module_id, module_index),
    }
    peers = [index for index, entry in enumerate(io_peer_entries)
             if entry["module_index"] == module_index]
    if peers:
        record["io_peers"] = peers
    root = _components_by_id(model).get(module_id, {})
    rack = _module_rack(model, module_id)
    if rack is not None:
        record["rack"] = rack
    if "brick_type" in root:
        record["brick_type"] = root["brick_type"]
    if root.get("controller") == "absent":
        if nodes or peers:
            raise CompileError(
                f"module '{module_id}' has controller: absent but carries a "
                "node or I/O peer")
        if owned:
            raise CompileError(
                f"module '{module_id}' has controller: absent but controller "
                f"index {owned[0]}")
        record["controller"] = "absent"
    return record


def _compile_router(model: dict, entry: dict, router_index: int,
                    roles: dict[str, int]) -> dict:
    router = entry["component"]
    router_asic = router.get("router_asic")
    if not isinstance(router_asic, dict):
        raise CompileError(f"router '{router['id']}' has no router_asic block")
    identity = router.get("identity") or {}
    ports = _integer(router_asic, "port_count", f"router '{router['id']}'", 8)
    part = num(_required(identity, "part", f"router '{router['id']}'"))
    if model["machine"]["generation"] == "SN1":
        if ports != 8 or part != 0x3017:
            raise CompileError(
                "SN1 routers require eight ports and part 0x3017")
    elif ports != 6:
        raise CompileError("SN0 routers require six ports")
    return {
        "id": router["id"],
        "module_index": entry["module_index"],
        "slot": entry["slot"],
        "port_count": ports,
        "part": part,
        "revision": _integer(
            identity, "hardware_revision", f"router '{router['id']}'", 8),
        "chip_inputs": _integer(
            identity, "chip_inputs", f"router '{router['id']}'", 8),
        # A router's serial is an emulator-assigned synthetic identity,
        # the same mechanism a node's Hub uses (`_synthetic_serial`); the
        # router's own `identity` block never carries one.
        "serial": _synthetic_serial(model, router["id"], "router", router_index),
        # The enclosure's node-port rule, which validation already holds
        # the authored cables to; the builder holds the records it is
        # handed to it again.
        **({"node_ports": sorted(router_asic["node_ports"])}
           if "node_ports" in router_asic else {}),
        **({"disabled_ports": sorted(router_asic["disabled_ports"])}
           if "disabled_ports" in router_asic else {}),
        **({"role": roles[router["id"]]} if router["id"] in roles else {}),
    }


def _router_roles(model: dict, routers: list[dict]) -> dict[str, int]:
    """The authored router roles by component, each naming a router."""
    entries = model["machine"].get("emulation", {}).get("router_roles", [])
    roles: dict[str, int] = {}
    for entry in entries:
        if entry["component"] in roles:
            raise CompileError(
                f"router role repeats component '{entry['component']}'")
        roles[entry["component"]] = entry["role"]
    if roles and model["machine"]["generation"] != "SN1":
        raise CompileError("router roles require SN1 Routers")
    unknown = set(roles) - {entry["component"]["id"] for entry in routers}
    if unknown:
        raise CompileError(f"router role names no router: {min(unknown)}")
    return roles


def _crossbar_module_index(components: dict[str, dict], modules: dict[str, int],
                            crossbar: dict) -> int:
    module = _grouping_module(components, crossbar)
    if module["id"] not in modules:
        raise CompileError(
            f"crossbar '{crossbar['id']}' is not grouped under a positioned module")
    return modules[module["id"]]


def _compile_crossbars(model: dict, components: dict[str, dict], modules: dict[str, int],
                        crossbars: list[dict],
                        enclosure: set[str] = frozenset()) -> list[dict]:
    """SGIModelCrossbar records: id, containing module, kind and fitted
    silicon revision. A crossbar's manufacturer id, part number and
    initially-populated-links mask are fixed by which chip it is
    (the catalogue ownership rule) and are not carried here: sn-machine.c already
    hardcodes the wired-link-position mask rather than reading one, and
    computes which links start alive by walking xio-attachments, never
    by reading a startup-health policy.

    The XBridge's own crossbar section is part of the IP45 node board, as
    the L1 and the boot flash are a board-integrated part: the node
    device creates it directly, so it never gets a catalogue record of its
    own, unlike a standalone Crossbow chip. `crossbars` is `index_graph`'s
    generic scan over every `kind: crossbar` component, Origin 300's
    XBridge crossbar included; this is the one place that distinction is
    made, so the same call serves every generation.

    An XBridge crossbar an XIO cable reaches (`enclosure`) is the other
    case: it sits in an I/O brick, not on the node board, so the machine
    builds it in that brick's module and it needs its own record, with its
    fitted revision authored like a Crossbow's.
    """
    kinds = {"xbow": "XBOW", "xbridge": "XBRIDGE", "pic": "PIC"}
    result = []
    for crossbar in crossbars:
        kind = (crossbar.get("crossbar") or {}).get("kind")
        if kind not in kinds:
            raise CompileError(f"crossbar '{crossbar['id']}' names unsupported kind '{kind}'")
        if kind in ("xbridge", "pic") and crossbar["id"] not in enclosure:
            continue
        identity = crossbar.get("identity") or {}
        result.append({
            "id": crossbar["id"],
            "module_index": _crossbar_module_index(components, modules, crossbar),
            "kind": kinds[kind],
            "widget_revision": _integer(identity, "widget_revision", crossbar["id"], 4),
        })
    return result


def _compile_xio_cables(model: dict, graph: dict, nodes: list[dict],
                        crossbars: list[dict]) -> list[dict]:
    """SGIModelXioCable records, after checking which nodes may take one.

    Only an IP35 node, whose board has no XBridge, has an II free for a
    cable. An IP35 node with a crossbar on its II that no cable joins to
    it would be carrying an onboard XBridge the board does not have.
    """
    components = graph["components"]
    node_index = {entry["id"]: index
                  for index, entry in enumerate(graph["nodes"])}
    crossbar_index = {item["id"]: index for index, item in enumerate(crossbars)}
    cabled = graph["enclosure_crossbars"]
    for entry, node in zip(graph["nodes"], nodes, strict=True):
        ip35 = node.get("board_kind") in _CABLED_BOARD_KINDS
        reached = {crossbar for crossbar, owners in cabled.items()
                   if entry["id"] in owners}
        if reached and not ip35:
            raise CompileError(
                f"node '{entry['id']}' is not an IP35 node; only an IP35 "
                "node's II, with no XBridge on its board, takes an XIO "
                "cable")
        if not ip35:
            continue
        for bus in model["buses"]:
            if bus["kind"] != "xio" or bus.get("master") != entry["id"]:
                continue
            for attachment in _connections_for_bus(model, bus["id"]):
                component = components.get(attachment["component"], {})
                if (component.get("kind") == "crossbar"
                        and component["id"] not in reached):
                    raise CompileError(
                        f"IP35 node '{entry['id']}' has crossbar "
                        f"'{component['id']}' on its II with no XIO cable; "
                        "an IP35 board has no XBridge of its own")
    records = []
    for cable in graph["xio_cables"]:
        ends = []
        for end in cable["ends"]:
            if end["kind"] == "node":
                ends.append({"kind": "NODE", "index": node_index[end["id"]]})
            elif end["kind"] == "io-board":
                # Resolved to the board's catalogue position once the
                # I/O boards are compiled.
                ends.append({"kind": "IO_BOARD", "board": end["id"]})
            else:
                ends.append({"kind": "CROSSBAR",
                             "index": crossbar_index[end["id"]],
                             "port": end["port"]})
        records.append({"name": cable["id"], "ends": ends})
    return records


def _compile_controllers(model: dict, components: dict[str, dict],
                          modules: dict[str, int]) -> list[dict]:
    """SGIModelController records: one per module-scoped system-controller
    component (Origin 2000's module MSC, Origin 300's chassis L1).

    A `system-controller` component that only ever answers as an
    endpoint (the Origin 200 family's own per-node ELSC, subordinate to
    that node's own i2c adapter) is not one of these records: its
    identity is already the node's own `system_controller` field from
    `_node_identity` (the ELSC's own bus address is a chip constant, not
    carried). Everything else is a controller distinct
    from any one node: a component that masters a bus itself (a
    module-wide co-master other nodes' adapters share, as Origin 2000's
    MSC does), and a component modeled with no bus relationship at all
    (Origin 300's L1, "a packet protocol over the Bedrock's UART, not a
    register file" -- it neither masters nor answers on any bus the
    resolved model authors).
    """
    kinds = {"msc": "MSC", "l1": "L1"}
    # I2C addressing and management NVRAM layout per kind (from reviewed datasheets).
    controller_addresses = {
        "msc": {
            "msc_address": 0x08,
            "nvram_address": 0x50,
            "nvram_address_count": 8,
            "nvram_bytes": 2048,
        },
        "l1": {
            "msc_address": 0,
            "nvram_address": 0,
            "nvram_address_count": 0,
            "nvram_bytes": 0,
        },
    }
    result = []
    for component in sorted(components.values(), key=lambda item: item["id"]):
        if component.get("kind") != "system-controller":
            continue
        connections = [item for item in model["connections"]
                       if item.get("component") == component["id"]]
        masters_bus = any(item.get("role") == "master" for item in connections)
        answers_as_endpoint = any(item.get("role") == "endpoint" for item in connections)
        if not masters_bus and answers_as_endpoint:
            # Subordinate to whichever node's own i2c adapter masters that
            # bus (the Origin 200 family's ELSC); recorded on that node's
            # own identity instead, by `_node_identity`.
            continue
        system_controller = component.get("system_controller")
        if not isinstance(system_controller, dict):
            raise CompileError(f"controller '{component['id']}' has no system_controller block")
        kind = system_controller.get("kind")
        if kind not in kinds:
            raise CompileError(f"controller '{component['id']}' names unsupported kind '{kind}'")
        module = _grouping_module(components, component)
        if module["id"] not in modules:
            raise CompileError(
                f"controller '{component['id']}' is not grouped under a positioned module")
        configuration = {}
        if (kind == "l1" and component["id"] in model["machine"][
                "emulation"].get("l1_controllers", {})):
            configuration["l1"] = _initialization(
                model, "l1_controllers", component["id"])
        addresses = controller_addresses.get(kind, {})
        if system_controller.get("owner") == "module":
            configuration["owner"] = "module"
        if "profile" in system_controller:
            if system_controller["profile"] != "cx-brick":
                raise CompileError(
                    f"controller '{component['id']}' names unsupported "
                    f"profile '{system_controller['profile']}'")
            if system_controller.get("owner") != "module":
                raise CompileError(
                    f"controller '{component['id']}' has a module profile "
                    "but is not owned by its module")
            configuration["profile"] = system_controller["profile"]
        result.append({
            "id": component["id"],
            "kind": kinds[kind],
            **configuration,
            "module_index": modules[module["id"]],
            "msc_address": addresses.get("msc_address", 0),
            "nvram_address": addresses.get("nvram_address", 0),
            "nvram_address_count": addresses.get("nvram_address_count", 0),
            "nvram_bytes": addresses.get("nvram_bytes", 0),
        })
    return result


_EVIDENCE_GRADES = {"established": "ESTABLISHED", "inferred": "INFERRED",
                    "unknown": "UNKNOWN"}


def _compile_node_populations(model: dict, graph: dict, nodes: list[dict],
                              io_boards: list[dict], xio_attachments: list[dict],
                              xio_slots: list[dict],
                              supported: list[list[int]]) -> list[dict]:
    """The chassis's node-population rows, as positions into its own lists.

    A product whose topology authors `node_populations` accepts each row's
    count of node boards, fitted in the listed node slots; the compiled
    chassis carries every node slot, Router and link any row fits, and a
    row names its own part of them. A product that authors none accepts
    exactly its composition: one row fitting everything, graded
    established like the rest of its strictly checked model unless its
    topology names a weaker grade.
    """
    product_topology = model["composition"].get("topology") or {}
    authored = product_topology.get("node_populations")
    links = graph["links"]
    if authored and "grade" in product_topology:
        raise CompileError(
            "authored node-population rows carry their own grades")
    if authored and graph.get("io_peers"):
        raise CompileError("authored node-population rows with I/O peers are unsupported")
    if not authored:
        return [{
            "nodes": list(range(len(nodes))),
            "routers": list(range(len(graph["routers"]))),
            "cables": list(range(len(links))),
            "xio_slots": [{"slot": index, "controlling_node": slot["controlling_node"]}
                            for index, slot in enumerate(xio_slots)],
            "supported_cpu_populations": [list(item) for item in supported],
            "grade": _EVIDENCE_GRADES[
                product_topology.get("grade", "established")],
        }]

    node_by_slot: dict[int, int] = {}
    for index, entry in enumerate(graph["nodes"]):
        if entry["slot"] in node_by_slot:
            raise CompileError(
                f"node slot {entry['slot']} holds more than one node board; "
                "node-population rows name node boards by slot")
        node_by_slot[entry["slot"]] = index
    router_by_id = {entry["id"]: index for index, entry in enumerate(graph["routers"])}
    link_by_name = {link["name"]: index for index, link in enumerate(links)}
    slot_by_id = {slot["id"]: index for index, slot in enumerate(xio_slots)}
    # Which Crossbow each node's own Hub enters: a node controls only
    # positions on that Crossbow.
    host_crossbar: dict[int, int] = {}
    board_nodes = set()
    # Past each node's own first Crossbow entry, the entries place the
    # boards in order. A KONA pipe record is a graphics slot, not a board
    # the machine always builds: a row without its node leaves the slot
    # out, and the graphics record says how many nodes the slot needs.
    board = 0
    for attachment in xio_attachments:
        node = attachment["node_index"]
        if attachment["crossbar_index"] >= 0 and node not in host_crossbar:
            host_crossbar[node] = attachment["crossbar_index"]
            continue
        kind = (io_boards[board].get("board_kind")
                if board < len(io_boards) else None)
        board += 1
        if kind != "KONA":
            board_nodes.add(node)
    per_node_max = [max(population[index] for population in supported)
                    for index in range(len(nodes))]

    rows = []
    previous: list[int] = []
    for position, row in enumerate(authored):
        label = f"node-population row {position}"
        slots = row["node_slots"]
        missing = [slot for slot in slots if slot not in node_by_slot]
        if missing:
            raise CompileError(f"{label} names node slot {missing[0]}, which has no node board")
        fitted = [node_by_slot[slot] for slot in slots]
        if len(set(fitted)) != len(fitted):
            raise CompileError(f"{label} names a node slot twice")
        if len(fitted) <= len(previous) or fitted[:len(previous)] != previous:
            raise CompileError(
                f"{label} must add node boards to the previous row's, in fill order")
        previous = fitted
        if 0 not in fitted:
            raise CompileError(f"{label} leaves out the console node, node slot "
                               f"{graph['nodes'][0]['slot']}")
        missing_boards = sorted(node for node in board_nodes if node not in fitted)
        if missing_boards:
            raise CompileError(
                f"{label} leaves out node slot {graph['nodes'][missing_boards[0]]['slot']}, "
                "which controls one of the chassis's own I/O boards")

        routers = []
        for router in row.get("routers", []):
            if router not in router_by_id:
                raise CompileError(f"{label} names unknown Router '{router}'")
            routers.append(router_by_id[router])
        cables = []
        occupied: set[tuple[str, int, int]] = set()
        for name in row.get("fabric_links", []):
            if name not in link_by_name:
                raise CompileError(f"{label} names unknown fabric link '{name}'")
            link = links[link_by_name[name]]
            for end in link["ends"]:
                present = (end["index"] in fitted if end["kind"] == "NODE"
                           else end["index"] in routers)
                if not present:
                    raise CompileError(
                        f"{label} fits fabric link '{name}' without the "
                        f"{end['kind'].lower()} at one of its ends")
                key = (end["kind"], end["index"], end["port"])
                if key in occupied:
                    raise CompileError(f"{label} attaches fabric endpoint {key} twice")
                occupied.add(key)
            cables.append(link_by_name[name])

        usable = []
        for connector, controller_slot in row.get("xio_slots", {}).items():
            if connector not in slot_by_id:
                raise CompileError(f"{label} names unknown empty XIO slot '{connector}'")
            if controller_slot not in slots:
                raise CompileError(
                    f"{label} gives XIO slot '{connector}' to node slot "
                    f"{controller_slot}, which the row does not fit")
            controller = node_by_slot[controller_slot]
            slot_index = slot_by_id[connector]
            if host_crossbar.get(controller) != xio_slots[slot_index]["crossbar_index"]:
                raise CompileError(
                    f"{label} gives XIO slot '{connector}' to node slot "
                    f"{controller_slot}, whose Hub is on another Crossbow")
            usable.append({"slot": slot_index, "controlling_node": controller})

        populations = row.get("supported_cpu_populations")
        if not populations:
            raise CompileError(f"{label} accepts no processor population")
        for counts in populations:
            if len(counts) != len(fitted):
                raise CompileError(
                    f"{label} population {counts} does not cover its {len(fitted)} nodes")
            for node, count in zip(fitted, counts):
                if not 1 <= count <= per_node_max[node]:
                    raise CompileError(
                        f"{label} population {counts} fits {count} processors on "
                        f"node slot {graph['nodes'][node]['slot']}, which is wired "
                        f"for 1 to {per_node_max[node]}")
        grade = _EVIDENCE_GRADES.get(row.get("grade"))
        if grade is None:
            raise CompileError(f"{label} has no evidence grade")
        rows.append({
            "nodes": fitted, "routers": routers, "cables": cables,
            "xio_slots": sorted(usable, key=lambda item: item["slot"]),
            "supported_cpu_populations": [list(counts) for counts in populations],
            "grade": grade,
        })
    if len(previous) != len(nodes):
        raise CompileError(
            "the largest node-population row must fit every node board the chassis names")
    return rows


def compile_model(model: dict) -> dict:
    """Compile one resolved system model into a format-2 topology dictionary.

    Refuses a reference-role configuration, and any configuration this
    compiler cannot yet ground in the resolved model, by raising
    `CompileError` naming the missing fact -- never by inventing one.
    """
    machine = model.get("machine", {})
    if machine.get("model_role") != "emulation-target":
        raise CompileError(
            f"'{machine.get('name', model.get('composition', {}).get('product'))}' "
            f"is model_role '{machine.get('model_role')}', not an emulation "
            "target; format 2 carries no facts for a configuration nobody "
            "has committed to emulating"
        )
    generation = machine.get("generation")
    if generation == "IP32":
        from .model_ip32 import compile_ip32
        return compile_ip32(model)
    if generation == "IA64":
        from .model_ia64 import compile_ia64
        return compile_ia64(model)
    if generation == "JAZZ":
        from .model_jazz import compile_jazz
        return compile_jazz(model)
    if generation == "IP20":
        from .model_ip20 import compile_ip20
        return compile_ip20(model)
    if generation == "IP12":
        from .model_ip12 import compile_ip12
        return compile_ip12(model)
    if generation not in ("SN0", "SN1", "IP30"):
        raise CompileError(
            f"generation '{generation}' is not supported by this compiler yet "
            "(only SN0/Hub and SN1/Bedrock nodes have a grounded reset-mode "
            "encoding today)"
        )

    graph = index_graph(model)
    components = graph["components"]
    node_count = len(graph["nodes"])
    if node_count == 0:
        raise CompileError("configuration has no node-asic component")
    modules_by_id = {module["id"]: module["index"] for module in graph["modules"]}
    ip53_graph_nodes = [
        index for index, node in enumerate(graph["nodes"])
        if node["component"].get("hardware_kind") == "bedrock"
        and _bedrock_board_kind(components, node["component"]) == "ip53"
    ]
    if ip53_graph_nodes and len(ip53_graph_nodes) != node_count:
        raise CompileError(
            "mixed IP53 and non-IP53 SN1 nodes are unsupported")
    option_maps = machine.get("emulation", {}).get("option_intx_maps", {})
    if not isinstance(option_maps, dict):
        raise CompileError("compute option INTx maps must be a node map")
    if (option_maps and model["composition"]["product"] not in
            _OPTION_SLOT_PRODUCTS):
        raise CompileError("compute option INTx map requires selection of "
                           "an Origin 300 or Fuel product")
    known_nodes = {entry["component"]["id"] for entry in graph["nodes"]}
    if set(option_maps) - known_nodes:
        raise CompileError("compute option INTx map has no node owner")
    for pins in option_maps.values():
        if (not isinstance(pins, list) or len(pins) != 8
                or any(type(pin) is not int or not 0 <= pin < 8
                       for pin in pins)):
            raise CompileError("compute option INTx map requires "
                               "eight head inputs")


    try:
        linked_clock_boards = validate_object_links(model)
        validate_initialization_policy(model)
        nodes = [_compile_node(model, components, entry, position, node_count)
                 for position, entry in enumerate(graph["nodes"])]
        for node in nodes:
            if node["id"] in option_maps:
                if node["asic_kind"] != "BEDROCK":
                    raise CompileError("compute option INTx map requires "
                                       "a Bedrock board")
                node["option_intx_map"] = option_maps[node["id"]].copy()
        if graph["io_peers"] and generation != "SN1":
            raise CompileError("I/O-only Bedrock peers require generation SN1")
        io_peers = [_compile_io_peer(model, components, entry, node_count + position)
                    for position, entry in enumerate(graph["io_peers"])]
        roles = _router_roles(model, graph["routers"])
        routers = [_compile_router(model, entry, index, roles)
                   for index, entry in enumerate(graph["routers"])]
        if machine.get("emulation", {}).get("synthetic_router_diagnostics"):
            if generation != "SN1" or not routers:
                raise CompileError("synthetic Router diagnostics require "
                                   "SN1 Routers")
            for router in routers:
                router["synthetic_diagnostics"] = True
        controllers = _compile_controllers(model, components, modules_by_id)
        modules = [_compile_module(model, module["id"], module["index"],
                                    graph["nodes"], controllers, graph["io_peers"])
                   for module in graph["modules"]]
        _attach_ip53_l1_cpu_context(model, nodes, modules, controllers)
        if generation == "SN0":
            _check_module_onewire_parts(model, modules)
        used_l1 = set()
        for node in nodes:
            if node["asic_kind"] != "BEDROCK":
                continue
            controller = modules[node["module_index"]]["controller_index"]
            if controller < 0 or "l1" not in controllers[controller]:
                raise CompileError(
                    f"Bedrock '{node['id']}' has no configured L1 controller")
            used_l1.add(controllers[controller]["id"])
        # An I-brick's, V-brick's or G2's L1 belongs to a module with no node;
        # a C-brick's L1 reaches it over the XIO cable or the query registry.
        configured_l1 = {
            cid for cid, entry in machine.get("emulation", {}).get(
                "l1_controllers", {}).items()
            if entry.get("profile") not in {"ibrick", "nbrick", "vbrick",
                                            "g2brick", "pbrick", "pxbrick",
                                            "ixbrick"}}
        unused_l1 = configured_l1 - used_l1
        if unused_l1:
            raise CompileError(
                f"configured L1 '{min(unused_l1)}' has no Bedrock owner")
        supported_cpu_populations = _supported_cpu_populations(model, node_count)
        description = _required(
            machine.get("emulation", {}), "display_description", "emulation")
        # `_compile_crossbars` reads `graph["crossbars"]` either way: its
        # own xbridge-kind check is what excludes Origin 300's XBridge from
        # getting a record, so this one call serves every generation.
        crossbars = _compile_crossbars(model, components, modules_by_id,
                                       graph["crossbars"],
                                       set(graph["enclosure_crossbars"]))
        xio_cables = _compile_xio_cables(model, graph, nodes, crossbars)
        ip53_node_indices = [
            index for index, node in enumerate(nodes)
            if node.get("board_kind") == "ip53"
        ]
        if generation == "SN1":
            if ip53_node_indices:
                if not graph["pic_host_ids"]:
                    raise CompileError(
                        "IP53 Bedrock nodes require an authored PIC host")
                io_boards = [_compile_io_board(model, components, entry)
                             for entry in graph["io_boards"]]
                xio_attachments = graph["xio_attachments"]
                xio_slots = graph["xio_slots"]
            else:
                # Origin 300 has no separate Crossbow: the XBridge's two
                # PCI-hosting heads are found together, off each Bedrock's
                # own XIO bus (see `_compile_bedrock_io_boards`'s own
                # comment), not through the Hub/Crossbow-oriented graph the
                # shared io-board/xio-attachment compilers below read.
                io_boards, xio_attachments = [], []
                for index, entry in enumerate(graph["nodes"]):
                    if nodes[index].get("board_kind") in _CABLED_BOARD_KINDS:
                        # Its I/O is in the brick its XIO cable reaches.
                        continue
                    boards, attachments = _compile_bedrock_io_boards(
                        model, components, entry["id"], node_index=index,
                        module_index=entry["module_index"],
                        first_attachment=len(xio_attachments))
                    io_boards.extend(boards)
                    xio_attachments.extend(attachments)
                boards, attachments = _compile_brick_xbridge_heads(
                    model, components,
                    {**graph, "modules_by_id": modules_by_id},
                    crossbars, len(xio_attachments))
                io_boards.extend(boards)
                xio_attachments.extend(attachments)
                # An enclosure PIC's own PCI heads answer at widget 15 of its
                # crossbar, hosted by the node whose cable reaches it.
                node_at = {item["id"]: index
                           for index, item in enumerate(graph["nodes"])}
                for index, chip in enumerate(crossbars):
                    if chip["kind"] != "PIC":
                        continue
                    hosts = sorted(graph["enclosure_crossbars"][chip["id"]])
                    if len(hosts) != 1:
                        raise CompileError(
                            f"PIC crossbar '{chip['id']}' needs exactly one "
                            "host node")
                    xio_attachments.append({
                        "crossbar_index": index, "widget": 15,
                        "node_index": node_at[hosts[0]],
                    })
                for entry, attachment in zip(graph["io_boards"],
                                             graph["xio_attachments"], strict=True):
                    board = _compile_io_board(model, components, entry)
                    board["slot_index"] = len(xio_attachments)
                    io_boards.append(board)
                    xio_attachments.append(attachment)
                xio_slots = []
        else:
            io_boards = [_compile_io_board(model, components, entry)
                         for entry in graph["io_boards"]]
            xio_attachments = graph["xio_attachments"]
            xio_slots = graph["xio_slots"]
        _refuse_behind_outside_io9(model, components)
        pci_host_bridges = []
        has_io9 = any(item.get("kind") == "board"
                      and item.get("hardware_kind") == "io9"
                      for item in components.values())
        if graph["pic_host_ids"] or has_io9:
            if generation != "SN1":
                raise CompileError(
                    "PIC host descriptors are supported only for SN1")
            pci_host_bridges, io9_boards, pic_attachments = (
                _compile_pic_io_records(
                    model, graph, modules_by_id, len(xio_attachments),
                    linked_clock_boards))
            io_boards.extend(io9_boards)
            xio_attachments.extend(pic_attachments)
        if ip53_node_indices:
            pic_node_indices = {
                xio_attachments[host["xio_attachment_index"]]["node_index"]
                for host in pci_host_bridges
            }
            missing_pic_nodes = sorted(set(ip53_node_indices) - pic_node_indices)
            if missing_pic_nodes:
                raise CompileError(
                    f"IP53 Bedrock node {missing_pic_nodes[0]} has no authored "
                    "PIC attachment")
        profile_owners = set(model.get("machine", {}).get(
            "emulation", {}).get("pic_profiles", {})) | set(
                model.get("machine", {}).get("construction_pic_profiles", {}))
        emitted_hosts = {host["id"] for host in pci_host_bridges}
        missing_hosts = sorted(profile_owners - emitted_hosts)
        if missing_hosts:
            raise CompileError(
                f"PIC profile owner '{missing_hosts[0]}' has no emitted "
                "PIC host descriptor")
    except CompileError:
        raise
    except ValueError as exc:
        # A shared helper (machine_model._integer/_required and similar)
        # raises plain ValueError; re-typed here so every way this
        # function can fail is a CompileError, never a bare one a caller
        # has to guess the meaning of.
        raise CompileError(str(exc)) from exc

    console = 0 if node_count else -1
    junk_uart = _junk_uart_node(components, graph["nodes"])
    node_populations = _compile_node_populations(
        model, graph, nodes, io_boards, xio_attachments, xio_slots,
        supported_cpu_populations)

    board_ids = [board["id"] for board in io_boards]
    for cable in xio_cables:
        for end in cable["ends"]:
            if "board" in end:
                if end["board"] not in board_ids:
                    raise CompileError(
                        f"XIO cable '{cable['name']}' ends on '{end['board']}', "
                        "which is not an I/O board")
                end["index"] = board_ids.index(end.pop("board"))

    topology = {
        "name": model["composition"]["product"],
        "generation": generation,
        "description": description,
        "nodes": nodes,
        "modules": modules,
        "routers": routers,
        "links": graph["links"],
        "crossbars": crossbars,
        "xio_attachments": xio_attachments,
        "xio_slots": xio_slots,
        "io_boards": io_boards,
        "controllers": controllers,
        "console": console,
        "junk_uart": junk_uart,
        "supported_cpu_populations": supported_cpu_populations,
        "node_populations": node_populations,
    }
    if io_peers:
        topology["io_peers"] = io_peers
    # A G-brick pipe's cable ends on its board, whose place in the emitted
    # list is known only now that the brick heads' boards precede it.
    emitted = {item["id"]: index for index, item in enumerate(io_boards)}
    for xg_id, (crossbar_id, port) in sorted(graph["pipe_ports"].items()):
        board = _board_ancestor(components, components[xg_id])
        xio_cables.append({"name": f"{xg_id}-cable", "ends": [
            {"kind": "CROSSBAR",
             "index": next(i for i, item in enumerate(crossbars)
                           if item["id"] == crossbar_id),
             "port": port},
            {"kind": "IO_BOARD", "index": emitted[board["id"]]}]})
    if xio_cables:
        topology["xio_cables"] = xio_cables
    assemblies = _compile_io_assemblies(model, components, io_peers, modules, controllers)
    if assemblies:
        topology["io_assemblies"] = assemblies
    peer_links = _compile_l1_peer_links(model, controllers)
    if peer_links:
        topology["l1_peer_links"] = peer_links
    management = _compile_l1_management(model, controllers)
    if management is not None:
        topology["l1_management"] = management
    if generation == "SN0":
        topology["ip27_firmware"] = _compile_ip27_firmware(model)
        if machine.get("processor_options"):
            topology["processor_options"] = _processor_options(
                model, graph["nodes"][0]["component"],
                nodes[0]["cpu_slots"][0]["assembly"])
    if generation == "SN1":
        topology["ip35_firmware"] = _compile_ip35_firmware(model)
        if machine.get("processor_options"):
            topology["processor_options"] = (
                _ip35_processor_options(
                    model, nodes[0]["cpu_slots"][0]["assembly"],
                    topology["ip35_firmware"])
                if machine.get("board_ip") == "IP35" else
                _r16000_processor_options(
                    model, graph["nodes"][0]["component"],
                    nodes[0]["cpu_slots"][0]["assembly"],
                    topology["ip35_firmware"]))
    if machine.get("graphics"):
        topology["graphics"] = copy_data(machine["graphics"])
        model_graphics.attach_slot_requirements(topology)
        try:
            model_graphics.check_pipe_serials(topology)
        except ValueError as exc:
            raise CompileError(str(exc)) from exc
    if pci_host_bridges:
        topology["pci_host_bridges"] = pci_host_bridges
    ip53_runtime = machine.get("emulation", {}).get("ip53_runtime")
    if ip53_runtime is not None:
        topology["ip53_runtime"] = _compile_ip53_runtime(
            ip53_runtime, ip53_graph_nodes, pci_host_bridges, xio_attachments)
    # One board per record: every R16000 of an IP53-family record is the
    # one processor its board fits, so a composition cannot mix an IP53
    # node with an IP59 one, nor a Cx-brick's four nodes across boards.
    fitted = {json.dumps(slot["assembly"], sort_keys=True)
              for node in topology["nodes"] for slot in node["cpu_slots"]
              if (slot["assembly"] or {}).get("kind") == "R16000"}
    if len(fitted) > 1:
        raise CompileError(
            f"topology '{topology['name']}' fits R16000s of more than one "
            "board; a record builds one board on every node")
    # Every SN record names its board: the one its composition names, or
    # else the one its board layer describes.
    if machine.get("generation") in ("SN0", "SN1"):
        topology["board"] = model["composition"].get(
            "board", machine["board_ip"].lower())
    return topology


def _compile_ip53_runtime(raw: dict, ip53_nodes: list,
                          pci_host_bridges: list,
                          xio_attachments: list) -> dict:
    """The authored IP53 runtime profile, checked against the topology it
    describes: it needs IP53 node boards, every PIC host must select
    the profile's own PIC compatibility profile, which the emulator
    otherwise refuses at launch, and no PIC may sit on the host's own port.
    """
    if not ip53_nodes:
        raise CompileError("an IP53 runtime profile requires IP53 node boards")
    for host in pci_host_bridges:
        if host.get("compatibility_profile") != raw["pic_profile"]:
            raise CompileError(
                f"PIC host '{host['id']}' does not select the IP53 runtime "
                f"profile's {raw['pic_profile']}")
        if (xio_attachments[host["xio_attachment_index"]]["widget"]
                == raw.get("host_widget", 10)):
            raise CompileError(
                f"PIC host '{host['id']}' sits on the IP53 runtime "
                "profile's host widget")
    counts = [board["processors"] for board in raw.get("node_boards", [])]
    if len(set(counts)) != len(counts):
        raise CompileError(
            "an IP53 runtime profile names two node boards for one "
            "processor count")
    return copy_data(raw)


def _compile_ip35_firmware(model: dict) -> dict:
    """The product values an IP35 PROM's flash configuration block
    carries. IP53 products may source the full word from their firmware
    configuration; other products keep their existing explicit values.
    Origin 300 and Fuel differ in machine type, so neither may default to
    the other's. An explicit disable_empty_cpu_slots value also selects
    the new-flash Disable record policy; omit it for unchanged products.
    """
    machine = model["machine"]
    firmware = machine.get("emulation", {}).get("ip35_firmware")
    ip53_products = set(IP53_RUNTIME_PROFILES)
    if (firmware is None and
            model.get("composition", {}).get("product") in ip53_products):
        firmware = machine.get("firmware_config")
        if not isinstance(firmware, dict):
            raise CompileError(
                "machine.firmware_config is absent; the IP53 runtime "
                "profile needs its firmware values")
        mode_word = ("processor_firmware_word"
                     if "processor_firmware_word" in firmware else
                     "processor_reset_mode")
        return {
            "machine_type": _integer(
                firmware, "machine_type", "machine.firmware_config", 32),
            "cpu_mode_word": _integer(
                firmware, mode_word, "machine.firmware_config", 32),
        }
    if not isinstance(firmware, dict):
        raise CompileError(
            "machine.emulation.ip35_firmware is absent; an SN1 configuration "
            "needs its IP35 flash configuration values")
    result = {"machine_type": firmware["machine_type"],
              "cpu_mode_word": firmware["cpu_mode_word"]}
    if "disable_empty_cpu_slots" in firmware:
        result["disable_empty_cpu_slots"] = firmware["disable_empty_cpu_slots"]
    return result


def _attach_ip53_l1_cpu_context(model: dict, nodes: list[dict],
                                modules: list[dict],
                                controllers: list[dict]) -> None:
    """Attach the selected full firmware word and resolved node clocks to
    each L1 that owns an opted-in IP53 node.
    """
    firmware = model.get("machine", {}).get("firmware_config", {})
    if (not isinstance(firmware, dict) or
            "processor_firmware_word" not in firmware):
        # A Cx-brick has no firmware_config; its flash word is its
        # product's own ip35_firmware, which its L1's record must match.
        flash = model.get("machine", {}).get("emulation", {}).get(
            "ip35_firmware")
        if (not nodes or not isinstance(flash, dict) or
                any(node.get("board_kind") != "ip53-cx" for node in nodes)):
            return
        firmware = {"processor_firmware_word": flash["cpu_mode_word"]}

    word = _integer(firmware, "processor_firmware_word",
                    "machine.firmware_config", 32)
    for node in nodes:
        if node.get("board_kind") not in ("ip53", "ip53-cx"):
            raise CompileError(
                "processor_firmware_word requires an IP53 Bedrock node")
        if node.get("role") == "memory":
            # No processor, so no context; the brick's compute boards
            # supply the L1's.
            continue
        assembly = next((slot["assembly"] for slot in node["cpu_slots"]
                         if slot.get("assembly") is not None), None)
        if not assembly:
            raise CompileError(f"IP53 node '{node['id']}' has no fitted CPU")
        reset_mode = _integer(assembly, "mode_bits",
                              f"IP53 node '{node['id']}' processor", 32)
        if (word & 0x01ffffff) != (reset_mode & 0x01ffffff):
            raise CompileError(
                f"processor_firmware_word low 25 bits disagree with the "
                f"fitted reset mode on IP53 node '{node['id']}'")
        cpu_hz = _integer(assembly, "clock_hz",
                          f"IP53 node '{node['id']}' processor", 64)
        for cpu_slot in node["cpu_slots"]:
            fitted = cpu_slot.get("assembly")
            if fitted is None:
                continue
            slot_mode = _integer(fitted, "mode_bits",
                                 f"IP53 node '{node['id']}' processor", 32)
            slot_hz = _integer(fitted, "clock_hz",
                               f"IP53 node '{node['id']}' processor", 64)
            if ((word & 0x01ffffff) != (slot_mode & 0x01ffffff) or
                    cpu_hz != slot_hz):
                raise CompileError(
                    f"IP53 node '{node['id']}' CPUs do not share the "
                    "context reset mode and clock")
        hub_hz = _integer(node.get("identity", {}), "clock_hz",
                          f"IP53 node '{node['id']}' Hub", 64)
        for label, frequency in (("CPU", cpu_hz), ("Hub", hub_hz)):
            if frequency == 0 or frequency % 1_000_000:
                raise CompileError(
                    f"IP53 node '{node['id']}' {label} clock must be a "
                    "positive integral number of MHz")
            if frequency // 1_000_000 > 0xffffffff:
                raise CompileError(
                    f"IP53 node '{node['id']}' {label} clock does not fit "
                    "the L1 CPU context")
        module = modules[node["module_index"]]
        controller_index = module["controller_index"]
        if (controller_index < 0 or controller_index >= len(controllers) or
                "l1" not in controllers[controller_index]):
            raise CompileError(
                f"IP53 node '{node['id']}' has no configured L1 controller")
        controllers[controller_index]["l1"]["cpu_context"] = {
            "cpu_mode_word": word,
            "cpu_clock_hz": cpu_hz,
            "hub_clock_hz": hub_hz,
        }


def _compile_ip27_firmware(model: dict) -> dict:
    """The three product values an IP27 PROM's flash configuration block
    carries, from the product's own `machine.firmware_config`. Every SN0
    product authors them, so a missing one is refused rather than left for
    the machine to default.
    """
    firmware = model["machine"].get("firmware_config")
    if not isinstance(firmware, dict):
        raise CompileError(
            "machine.firmware_config is absent; an SN0 configuration needs "
            "its IP27 flash configuration values")
    values = {}
    for field in ("machine_type", "flash_read_cycles", "flash_write_cycles"):
        value = firmware.get(field)
        if not isinstance(value, int) or not 0 <= value <= 0xffffffff:
            raise CompileError(
                f"machine.firmware_config.{field} must be a 32-bit "
                "unsigned integer")
        values[field] = value
    return values
