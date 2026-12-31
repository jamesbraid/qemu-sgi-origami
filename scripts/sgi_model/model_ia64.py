# SPDX-License-Identifier: BSD-3-Clause
"""Compile the Altix products without Scalable Node topology: SHub 1 modules,
their rings and routed layouts, the Altix 3300 brick and the SHub 2 IRUs."""
import copy
from collections import Counter

from . import synthetic_serial
from .model_compile import _IO9_PCI_KINDS, CompileError
from .model_shared import num

_PRODUCTS = {"altix330", "altix350-single-plane", "altix3300",
             "altix3700bx2", "altix4700-iru", "altix450-iru", "prism-power"}
# What each fixed board carries below it, by the board's hardware kind.
_BOARDS = {
    "ip57": Counter({"ip57": 1, "madison": 2, "shub": 1, "pic": 1, "ioc4": 1,
                     "isp12160": 1, "bcm5701": 1}),
    "ip67": Counter({"ip67": 1, "madison": 2, "shub": 1, "pic": 1,
                     "mptsas1064": 1, "sii680": 1, "bcm5701": 1}),
    "ip41": Counter({"ip41": 1, "madison": 2, "shub": 1}),
    "ip65": Counter({"ip65": 1, "madison": 2, "shub2": 1}),
    # The XG2N's node board: its own name is unknown, so the model fits the
    # base module's node: two processors and one SHub.
    "xg2n": Counter({"xg2n": 1, "madison": 2, "shub": 1}),
    "io9": Counter({"io9": 1, "pic": 1, "ioc4": 1, "isp12160": 1,
                    "bcm5701": 1}),
}
# A CR-brick's node card is an IP57 with no riser; only a module that also
# holds the routers may fit one, so a 350 module missing its riser is refused.
_CR_NODE_CARD = Counter({"ip57": 1, "madison": 2, "shub": 1})
_NODE_BOARDS = ("ip57", "ip67", "ip41", "ip65", "xg2n")
_ASIC_KINDS = {"shub": "SHUB", "shub2": "SHUB2"}
_ROUTER_PART = 0x239
_GRADES = {"established": "ESTABLISHED", "inferred": "INFERRED",
           "unknown": "UNKNOWN"}


def _above(components: dict, component: dict, kind: str) -> dict | None:
    """The nearest ancestor of @kind, or the component itself if it is."""
    while component is not None and component["kind"] != kind:
        component = components.get(component.get("parent"))
    return component


def _inventory(components: dict, board: dict) -> Counter:
    below = {board["id"]}
    while True:
        more = {c["id"] for c in components.values()
                if c.get("parent") in below} - below
        if not more:
            break
        below |= more
    return Counter(components[i].get("hardware_kind") for i in below
                   if components[i]["kind"] != "connector")


def _riserless_card(components: dict, board: dict) -> bool:
    """Whether @board is a CR-brick's node card: a bare IP57 in a module
    with routers."""
    module = _above(components, board, "module")
    return (board.get("hardware_kind") == "ip57" and
            _inventory(components, board) == _CR_NODE_CARD and
            any(c["kind"] == "router-asic" and
                _above(components, c, "module") is module
                for c in components.values()))


def _check_boards(components: dict) -> None:
    """Refuse a board that is not the fixed population the model builds."""
    for board in components.values():
        kind = board.get("hardware_kind")
        if board["kind"] == "board" and kind in _BOARDS and (
                _inventory(components, board) != _BOARDS[kind] and
                not _riserless_card(components, board)):
            raise CompileError(
                f"board '{board['id']}' is not the fixed {kind} population")
    for node in components.values():
        board = _above(components, node, "board")
        if node["kind"] == "node-asic" and (
                board or {}).get("hardware_kind") not in _NODE_BOARDS:
            raise CompileError(f"node '{node['id']}' is on no node board")


def _links(model: dict, vertices: dict) -> list[dict]:
    """The cables: fabric buses with two nodes or routers on them. A node's
    port is the SHub network interface it names, a router's its connector."""
    links = []
    for bus in model["buses"]:
        if bus["kind"] != "fabric":
            continue
        ends = [c for c in model["connections"] if c["bus"] == bus["id"]
                and c["component"] in vertices]
        if len(ends) < 2:
            continue
        if len(ends) > 2:
            raise CompileError(f"fabric bus '{bus['id']}' joins more than two")
        kind = (bus.get("link") or {}).get("kind")
        if kind not in ("midplane", "cable"):
            raise CompileError(f"fabric bus '{bus['id']}' has no cable kind")
        links.append({"name": bus["id"], "kind": kind, "ends": [
            {"kind": vertices[e["component"]][0],
             "index": vertices[e["component"]][1],
             "port": e["fabric_port"]} for e in ends]})
    return links


def _populations(model: dict, router_ids: list, links: list, count: int,
                 supported: list) -> list[dict]:
    """The authored node-population rows as positions into the topology's
    own lists, or one row fitting everything."""
    authored = model["composition"]["topology"].get("node_populations")
    if not authored:
        return [{"nodes": list(range(count)), "routers": [], "cables": [],
                 "xio_slots": [], "supported_cpu_populations": supported,
                 "grade": "INFERRED"}]
    link_at = {link["name"]: i for i, link in enumerate(links)}
    rows, previous, listed = [], [], set()
    for position, row in enumerate(authored):
        label = f"node-population row {position}"
        fitted = [slot - 1 for slot in row["node_slots"]]
        if (not all(0 <= index < count for index in fitted) or
                len(set(fitted)) != len(fitted)):
            raise CompileError(f"{label} names a node slot the product lacks")
        if len(fitted) <= len(previous) or fitted[:len(previous)] != previous:
            raise CompileError(
                f"{label} must add nodes to the previous row's, in fill order")
        previous = fitted
        fitted_routers = [router_ids.index(name)
                          for name in row.get("routers", [])]
        cables, used = [], set()
        for name in row.get("fabric_links", []):
            if name not in link_at:
                raise CompileError(f"{label} names unknown fabric link '{name}'")
            for end in links[link_at[name]]["ends"]:
                present = (end["index"] in fitted if end["kind"] == "node"
                           else end["index"] in fitted_routers)
                key = (end["kind"], end["index"], end["port"])
                if not present or key in used:
                    raise CompileError(
                        f"{label} fits link '{name}' without an end or "
                        f"attaches {key} twice")
                used.add(key)
            cables.append(link_at[name])
        for counts in row["supported_cpu_populations"]:
            if len(counts) != len(fitted):
                raise CompileError(
                    f"{label} population {counts} does not cover its nodes")
        listed.update(cables)
        rows.append({"nodes": fitted, "routers": fitted_routers,
                     "cables": cables, "xio_slots": [],
                     "supported_cpu_populations": [
                         list(c) for c in row["supported_cpu_populations"]],
                     "grade": _GRADES[row["grade"]]})
    orphans = [link["name"] for i, link in enumerate(links) if i not in listed]
    if orphans:
        raise CompileError(f"fabric link '{orphans[0]}' is in no row")
    # The first row is what the machine fits by default: every node board.
    rows.sort(key=lambda row: len(row["nodes"]) != count)
    return rows


def _xio_node(model: dict, components: dict, connector: str) -> str | None:
    """The node whose XIO bus @connector sits on, if any."""
    buses = {b["id"]: b for b in model["buses"]}
    for attachment in model["connections"]:
        bus = buses[attachment["bus"]]
        master = components.get(bus.get("master"), {})
        if (attachment["component"] == connector and bus["kind"] == "xio"
                and master.get("kind") == "node-asic"):
            return master["id"]
    return None


def _pci_cards(model: dict, components: dict) -> list[dict]:
    """The catalogue's records for the Prism base module's two PCI buses,
    the IO9's and the USB card's."""
    heads = {c["bus"]: c["pci_head"] for c in model["connections"]
             if c["role"] == "bridge-downstream"}
    cards = []
    for bus, head in sorted(heads.items(), key=lambda item: item[1]):
        functions = []
        for link in model["connections"]:
            if link["bus"] != bus or link["role"] != "endpoint":
                continue
            part = components[link["component"]]
            kind = part["hardware_kind"]
            functions.append({
                "kind": kind,
                "revision": part.get("identity", {}).get(
                    "pci_revision", _IO9_PCI_KINDS[kind]["revision"]),
                **{key: link[key] for key in (
                    "pci_device", "pci_function", "intx_pin", "pic_input")}})
        kind = "IO9" if head == 0 else "PCI_CARD"
        cards.append({
            "id": bus.removesuffix("-pci"), "module_index": 0,
            "board_kind": kind, "pci_head": head, "other_identities": [],
            "part": None, "revision": None, "serial": None,
            "ioc3_serial": None,
            "pci" if kind == "IO9" else "pci_functions": functions})
    return cards


# The CPU type of each part the model offers beyond the Madison, by the
# clock and cache its variant names.
_CPU_TYPES = {("montecito", 1600, 12): "montecito-9050",
              ("montvale", 1600, 9): "montvale-9140n"}


def _processor(part: str, variant: dict) -> dict:
    """The assembly of @variant of @part, as `-cpu` names it."""
    clock, cache = variant["clock_mhz"], variant["cache_mib"]
    cpu_type = (f"madison-{clock}-{cache}m" if part == "madison" else
                _CPU_TYPES.get((part, clock, cache)))
    if cpu_type is None:
        raise CompileError(f"no CPU type for {part} at {clock} MHz with "
                           f"{cache} MiB of cache")
    return {"id": cpu_type, "kind": part.upper(),
            "clock_hz": clock * 1000000, "cache_mib": cache}


def compile_ia64(model: dict) -> dict:
    product = model["composition"]["product"]
    if product not in _PRODUCTS:
        raise CompileError("unsupported IA64 product selection")
    components = {c["id"]: c for c in model["components"]}
    _check_boards(components)
    emulation = model["machine"]["emulation"]
    population = model["composition"]["population"]
    supported = [list(c) for c in
                 model["composition"]["topology"]["supported_cpu_populations"]]
    node_ids = sorted(i for i, c in components.items()
                      if c["kind"] == "node-asic")
    if any(components[i].get("hardware_kind") not in _ASIC_KINDS
           for i in node_ids):
        raise CompileError("Altix nodes are SHub 1 or SHub 2")
    count = len(node_ids)
    # The 330 is fitted with the one processor its run observed.
    fitted = [1] if product == "altix330" else [2] * count
    if (not count or population.get("nodes") != count or
            population.get("cpus_per_node") != fitted or
            population.get("memory_mib_per_node") != [2048] * count or
            population.get("memory_bank_mib_per_node") != [[2048]] * count or
            emulation["emulator_constraints"]["accepted_bank_sizes_mib"]
            != [2048]
            or (product == "altix330" and supported != [[1], [2]])):
        raise CompileError("Altix products require two processors (one or two "
                           "on a 330) and exactly 2048 MiB per node")
    variant = next(v for part in model["processors"]
                   if part["part"] == "madison" for v in part["variants"])
    payload = emulation["firmware_payload"]
    processor = _processor("madison", variant)
    result = {
        "name": product, "generation": "IA64",
        "description": emulation["display_description"],
        "nodes": [{
            "id": cid,
            "asic_kind": _ASIC_KINDS[components[cid]["hardware_kind"]],
            "cpu_slots": [{"interface": 0, "slot": slot, "assembly": processor}
                          for slot in (0, 1)],
            "bank_mib": list(population["memory_bank_mib_per_node"][index]),
            "accepted_memory_mib": [2048],
            "flash": {"kind": "OPERATOR_PROM", "size": num(payload["size"])},
            "slave_role": False,
        } for index, cid in enumerate(node_ids)],
        "modules": [], "routers": [], "links": [],
        "crossbars": [], "xio_attachments": [], "xio_slots": [],
        "io_boards": [], "controllers": [], "console": 0, "junk_uart": -1,
        "scsi_hbas": [c["hardware_kind"] for c in components.values()
                      if c["kind"] == "storage-hba"],
        "supported_cpu_populations": supported,
    }
    options = model["machine"].get("processor_options")
    if options:
        known = {(part["part"], v["clock_mhz"], v["cache_mib"])
                 for part in model["processors"] for v in part["variants"]}
        result["processor_options"] = []
        for option in options:
            key = (option["part"], option["clock_mhz"], option["cache_mib"])
            assert key in known  # the resolver has checked it
            result["processor_options"].append({
                "assembly": _processor(option["part"], {
                    "clock_mhz": key[1], "cache_mib": key[2]}),
                "accepted_memory_mib": [2048],
                "cpus_per_node": list(option["processors_per_node"])})
        if result["processor_options"][0]["assembly"] != processor:
            raise CompileError("the first offered processor is not the "
                               "default")
    if product == "altix330":
        result["node_populations"] = _populations(
            model, [], [], 1, supported)
        result["nic_nodes"] = [0] * sum(
            c.get("hardware_kind") == "bcm5701" for c in components.values())
        return result

    modules = sorted(i for i, c in components.items() if c["kind"] == "module")
    module_at = {m: i for i, m in enumerate(modules)}
    router_ids = sorted(i for i, c in components.items()
                        if c["kind"] == "router-asic")
    module_of = {cid: (_above(components, c, "module") or {}).get("id")
                 for cid, c in components.items()}
    routers = []
    for cid in router_ids:
        identity = components[cid].get("identity") or {}
        if (components[cid]["router_asic"]["port_count"] != 8 or
                num(identity["part"]) != _ROUTER_PART):
            raise CompileError(
                f"router '{cid}' is not an eight-port NUMAlink 4 router")
        serial = next((num(e["serial"]) for e in
                       emulation.get("synthetic_identities", [])
                       if e["component"] == cid), None)
        if serial is None or not synthetic_serial.onewire_serial_marked(serial):
            raise CompileError(f"router '{cid}' has no marked synthetic serial")
        routers.append({
            "id": cid, "module_index": module_at[module_of[cid]],
            "slot": sum(module_of[r] == module_of[cid]
                        for r in router_ids[:len(routers)]),
            "port_count": 8, "part": _ROUTER_PART,
            "revision": identity["hardware_revision"],
            "chip_inputs": identity["chip_inputs"], "serial": serial})
    for index, node in enumerate(result["nodes"]):
        module = module_of[node["id"]]
        node["module_index"] = module_at[module]
        node["slot"] = sum(module_of[n] == module for n in node_ids[:index])
    numbers = {e["component"]: e["number"]
               for e in emulation.get("initial_module_numbers", [])}
    result["modules"] = [{
        "id": m, "serial": "", "initial_module_number": numbers.get(m, 0),
        "controller_index": -1,
        "nodes": [i for i, n in enumerate(node_ids) if module_of[n] == m],
    } for m in modules]
    result["routers"] = routers
    vertices = {**{cid: ("node", i) for i, cid in enumerate(node_ids)},
                **{cid: ("router", i) for i, cid in enumerate(router_ids)}}
    result["links"] = _links(model, vertices)
    result["node_populations"] = _populations(
        model, router_ids, result["links"], count, supported)

    crossbars = sorted(i for i, c in components.items()
                       if c["kind"] == "crossbar")
    result["crossbars"] = [{
        "id": i, "module_index": module_at[module_of[i]], "kind": "PIC",
        "widget_revision": components[i]["identity"]["widget_revision"],
    } for i in crossbars]
    xio_cables, io_owner = [], {}
    for cable in model.get("xio_cables", []):
        ends = []
        for end in cable["ends"]:
            port = components[end]["connector"].get("port")
            if port is None:
                node = _xio_node(model, components, end)
                ends.append({"kind": "NODE", "index": node_ids.index(node)})
            else:
                parent = components[end]["parent"]
                ends.append({"kind": "CROSSBAR", "port": port,
                             "index": crossbars.index(parent)})
        node = next(e for e in ends if e["kind"] == "NODE")
        crossbar = next(e for e in ends if e["kind"] == "CROSSBAR")
        io_owner.setdefault(module_of[crossbars[crossbar["index"]]],
                            node["index"])
        xio_cables.append({"name": cable["id"], "ends": ends})
    if xio_cables:
        result["xio_cables"] = xio_cables

    def host(cid: str) -> int:
        """The node an I/O board answers to: the one on the far end of its
        brick's XIO cable, else the node of its own module."""
        module = module_of[cid]
        if module in io_owner:
            return io_owner[module]
        return next(i for i, n in enumerate(node_ids) if module_of[n] == module)

    result["l1_modules"] = [module_at[m] for m in modules if any(
        c["kind"] == "system-controller" and module_of[c["id"]] == m
        for c in components.values())]
    result["scsi_hba_nodes"] = [host(i) for i, c in components.items()
                                if c["kind"] == "storage-hba"]
    result["nic_nodes"] = [host(i) for i, c in components.items()
                           if c.get("hardware_kind") == "bcm5701"]
    if product == "prism-power":
        result["io_boards"] = _pci_cards(model, components)
    if model["machine"].get("graphics"):
        result["graphics"] = copy.deepcopy(model["machine"]["graphics"])
    return result
