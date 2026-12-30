# SPDX-License-Identifier: BSD-3-Clause

"""Emit the generated machine data QEMU embeds in hw/mips/sgi/catalogue.

`machines.json` lists the machine types (`SGIMachine` in
qapi/sgi-machines.json) and what each is built from. A fixed configuration
has a file of its own: `build` is the record the machine builders read
(`SGIModelTopology` in qapi/sgi-topologies.json), and `parts` what a launch
may choose where the record does not say. `modules/TYPE.json` is one of the
modules QEMU assembles larger machines from, and `properties.json` says what
each property is.
"""

from __future__ import annotations

import copy

from .catalogue import CATALOGUE_DIR, dense
from .describe import describe_machine, fixed_parts, processor_id
from .model_compile import CompileError
from .modules import module_types
from .properties import PROPERTY_DEFINITIONS
from .registry import EMULATOR_TARGETS, MACHINES


def _strip_none(value):
    """Drop every dict key whose value is `None`, recursively.

    `model_compile.compile_model` marks an unpopulated slot or an unknown
    byte size with `None` (a `SGIModelCpuSlot` with no fitted processor, an
    I/O board with no IOC3 function, an identity resource of undocumented
    size). QAPI represents "not present" by the key being absent, not by an
    explicit JSON `null`, so the catalogue must never emit one.
    """
    if isinstance(value, dict):
        return {key: _strip_none(item) for key, item in value.items()
                 if item is not None}
    if isinstance(value, list):
        return [_strip_none(item) for item in value]
    return value


def _enum(value: str) -> str:
    """A compiled `*_KIND`-style tag as the catalogue's lower-case,
    hyphenated form (`AM29F080` -> `am29f080`, `IP29_IO` -> `ip29-io`).
    Every other `kind` field (a processor's, e.g. `"R10000"`) is a plain
    catalogued string, not an enumeration, and keeps its compiled value
    unchanged.
    """
    return value.lower().replace("_", "-")


def _kebab_keys(value):
    """Recursively rename every dict key from the compiler's snake_case to
    the catalogue's QAPI-convention lower-case-hyphenated form, leaving
    every value untouched. Used only for substructures the ownership rule
    does not trim (a module's membership, a CPU population, a processor
    assembly): every record the rule does trim is rendered by its own
    explicit function below instead, so a field the rule drops cannot leak
    back in by this generic path.
    """
    if isinstance(value, dict):
        return {key.replace("_", "-"): _kebab_keys(item) for key, item in value.items()}
    if isinstance(value, list):
        return [_kebab_keys(item) for item in value]
    return value


# the catalogue ownership rule keeps a node's controller-bus identity (its revisions and
# fitted serial) and drops the addresses a datasheet already fixes for
# every Hub: the I2C controller's own bus offset and the ELSC/NVRAM
# addresses behind it (hw/misc/sgi-hub.c and sn0.c already carry those as
# device constants; nothing in the builder reads them off the descriptor).
def _identity(raw: dict) -> dict:
    identity = {
        "serial": raw["serial"],
        "i2c-controller": raw["i2c_controller"],
        "system-controller": raw["system_controller"],
    }
    for source, target in (("ni_revision", "ni-revision"),
                           ("widget_revision", "widget-revision"),
                           ("clock_hz", "clock-hz")):
        if source in raw:
            identity[target] = raw[source]
    return identity


# Flash kind and size only: which named views (reset/lboot/rboot on SN0;
# reset/local/local-high/remote on SN1) a node's flash controller answers,
# and their addresses, are a per-node-ASIC constant (every view the
# compiler ever emitted was already sized to the flash's own total size),
# so sn1-node.c now names them itself instead of reading them here.
def _flash(raw: dict) -> dict:
    flash = {"kind": _enum(raw["kind"]), "size": raw["size"]}
    for wire in ("select", "strap"):
        if wire in raw:
            flash[wire] = raw[wire]
    return flash


def _node(raw: dict) -> dict:
    if raw["asic_kind"] in ("CRIME", "SHUB", "SHUB2", "RC4030", "MC", "PIC1",
                            "COBALT"):
        return {
            "id": raw["id"], "asic-kind": _enum(raw["asic_kind"]),
            # A SHub in a multi-node machine sits in a module.
            **({"module-index": raw["module_index"], "slot": raw["slot"]}
               if "module_index" in raw else {}),
            "cpu-slots": _kebab_keys(raw["cpu_slots"]),
            "bank-mib": raw["bank_mib"],
            "accepted-memory-mib": raw["accepted_memory_mib"],
            "flash": _flash(raw["flash"]), "slave-role": False,
        }
    if raw["asic_kind"] == "HEART":
        return {
            "id": raw["id"], "module-index": raw["module_index"],
            "slot": raw["slot"], "asic-kind": "heart",
            "heart": _kebab_keys(raw["heart"]),
            "cpu-slots": _kebab_keys(raw["cpu_slots"]),
            "bank-mib": raw["bank_mib"],
            "accepted-memory-mib": raw["accepted_memory_mib"],
            "accepted-bank-mib": raw["accepted_bank_mib"],
            "banks-descending": raw["banks_descending"],
            "flash": _flash(raw["flash"]), "slave-role": False,
        }
    node = {
        "id": raw["id"],
        "module-index": raw["module_index"],
        "slot": raw["slot"],
        "hub-slot-bits": raw["hub_slot_bits"],
        "asic-kind": _enum(raw["asic_kind"]),
        "identity": _identity(raw["identity"]),
        "cpu-slots": _kebab_keys(raw["cpu_slots"]),
        "bank-mib": raw["bank_mib"],
        "accepted-memory-mib": raw["accepted_memory_mib"],
        "flash": _flash(raw["flash"]),
        "slave-role": raw["slave_role"],
    }
    if "option_intx_map" in raw:
        node["option-intx-map"] = raw["option_intx_map"].copy()
    if "bedrock" in raw:
        node["bedrock"] = _kebab_keys(raw["bedrock"])
    if raw.get("board_kind") in ("ip53", "ip35", "ip53-cx"):
        node["board-kind"] = raw["board_kind"]
    return node


def _io_peer(raw: dict) -> dict:
    return {
        "id": raw["id"], "module-index": raw["module_index"], "slot": raw["slot"],
        "asic-kind": _enum(raw["asic_kind"]), "identity": _identity(raw["identity"]),
    }



# The compiler checks port count against the selected router family.
def _router(raw: dict) -> dict:
    return {
        "id": raw["id"],
        "module-index": raw["module_index"],
        "slot": raw["slot"],
        "part": raw["part"],
        "revision": raw["revision"],
        "chip-inputs": raw["chip_inputs"],
        "serial": raw["serial"],
        **({"synthetic-diagnostics": True}
           if raw.get("synthetic_diagnostics") else {}),
        **({"node-ports": raw["node_ports"]} if "node_ports" in raw else {}),
        **({"disabled-ports": raw["disabled_ports"]}
           if "disabled_ports" in raw else {}),
    }


def _link_end(raw: dict) -> dict:
    return {"kind": _enum(raw["kind"]), "index": raw["index"], "port": raw["port"]}


def _cable(raw: dict) -> dict:
    return {
        "name": raw["name"],
        "kind": _enum(raw["kind"]),
        "ends": [_link_end(end) for end in raw["ends"]],
    }


# A Crossbow's or an XBridge crossbar's own manufacturer id, part number
# and initially-populated-links mask are fixed by which chip it is
# (sn-machine.c already hardcodes the wired-link-position mask rather than
# reading one, and computes which links start alive by walking
# xio-attachments, never by reading initially_operational_links); the
# builder keys a part-number table on `kind` instead of reading one here.
def _crossbar(raw: dict) -> dict:
    return {
        "id": raw["id"],
        "module-index": raw["module_index"],
        "kind": _enum(raw["kind"]),
        "widget-revision": raw["widget_revision"],
    }


# The decode mask and discovery widget an attachment names are fixed by
# which chip answers a direct XIO link (IP29's Bridge decodes the
# same widget mask on every Origin 200 built), so a direct attachment
# (crossbar-index -1) carries them as a node-device constant instead.
def _xio_attachment(raw: dict) -> dict:
    return {
        "crossbar-index": raw["crossbar_index"],
        "widget": raw["widget"],
        "node-index": raw["node_index"],
    }


def _xio_cable(raw: dict) -> dict:
    return {
        "name": raw["name"],
        "ends": [{"kind": _enum(end["kind"]), "index": end["index"],
                  **({"port": end["port"]} if "port" in end else {})}
                 for end in raw["ends"]],
    }


def _xio_slot(raw: dict) -> dict:
    return {
        "id": raw["id"],
        "crossbar-index": raw["crossbar_index"],
        "widget": raw["widget"],
        "controlling-node": raw["controlling_node"],
        "label": raw["label"],
    }


# the catalogue ownership rule's own worked example: "a board record carries preset,
# carrier, module, attachment, part, revision and serial". `carrier` is
# derived from `board_kind` alone, the one fact a launcher or the public
# `sgi` command needs to describe where the board sits: fixed to a node
# board, a removable XIO card, or a PCI board the machine places outright.
# `attachment` is the physical slot/head label (`slot_index`); a PCI
# function's own position, interrupt input and IOC3 population flags are
# device facts sgi-baseio's preset table already carries and the compiler
# no longer computes, but the IOC3 function's own one-wire identity is a
# genuine fitted-part fact with no other home, so it survives as
# `ioc3-serial`, absent where this preset's IOC3 head carries no
# population (Origin 300's second XBridge head).
_IO_BOARD_CARRIER = {
    "IP30": "onboard",
    "IP29_IO": "onboard",
    "IP29_IO_CROSSTOWN": "onboard",
    "BASEIO": "xio-slot",
    "BASEIO_G": "xio-slot",
    "IO8": "machine-placed",
    "IO7": "machine-placed",
    "FUEL": "onboard",
    "IO9": "machine-placed",
    "PCI_SHOEHORN": "xio-slot",
    "PCI_CARRIER": "xio-slot",
    "PIC": "machine-placed",
    "PCI_CARD": "machine-placed",
    "GIGACHANNEL": "machine-placed",
    "KONA": "xio-slot",
    "MENET": "xio-slot",
    "MSCSI": "xio-slot",
    "MGRAS": "xio-slot",
    "ODYSSEY": "machine-placed",
    "VBRICK": "machine-placed",
}

# The catalogue's own preset names, distinct from the compiler's internal
# `board_kind` tags: the Origin 2000 family's plain and MediaIO-carrying
# BaseIO boards catalog as `io6` and `io6g`, the names sgi-baseio's own
# preset table (and QEMU's launch-selectable `-M ...,io-board=`) use, not
# the `_enum()`-derived `baseio`/`baseio-g`. Every other board kind's
# preset still matches its `_enum()`-derived form.
_IO_BOARD_PRESET = {
    "IP30": "ip30",
    "IP29_IO": "ip29-io",
    "IP29_IO_CROSSTOWN": "ip29-io-crosstown",
    "BASEIO": "io6",
    "BASEIO_G": "io6g",
    "IO8": "io8",
    "IO7": "io7",
    "FUEL": "fuel",
    "IO9": "io9",
    "PCI_SHOEHORN": "pci-shoehorn",
    "PCI_CARRIER": "pci-carrier",
    "PIC": "pic",
    "PCI_CARD": "pci-card",
    "GIGACHANNEL": "gigachannel",
    "KONA": "kona",
    "MENET": "menet",
    "MSCSI": "mscsi",
    "MGRAS": "mgras",
    "ODYSSEY": "odyssey",
    "VBRICK": "vbrick",
}

def _io_board(raw: dict) -> dict:
    board = {
        "id": raw["id"],
        "module-index": raw["module_index"],
        "preset": _IO_BOARD_PRESET[raw["board_kind"]],
        "carrier": _IO_BOARD_CARRIER[raw["board_kind"]],
        "populated": raw.get("populated", True),
        "other-identity-parts": raw["other_identities"],
    }
    if "slot_index" in raw:
        board["attachment"] = raw["slot_index"]
    if "pci_host_index" in raw:
        board["pci-host-index"] = raw["pci_host_index"]
        board["pci-head"] = raw["pci_head"]
    elif "pci_head" in raw:
        board["pci-head"] = raw["pci_head"]
    if raw.get("label") is not None:
        board["label"] = raw["label"]
    for name, key in (("part", "part"), ("revision", "revision"),
                      ("serial", "serial"), ("ioc3-serial", "ioc3_serial")):
        if raw[key] is not None:
            board[name] = raw[key]
    if "system_timekeeper" in raw:
        board["system-timekeeper"] = _kebab_keys(raw["system_timekeeper"])
    if raw.get("ds1742") is True:
        board["ds1742"] = True
    if raw.get("fibre_channel") is True:
        board["fibre-channel"] = True
    if "ds1742_fresh_year_base" in raw:
        board["ds1742-fresh-year-base"] = raw["ds1742_fresh_year_base"]

    for key in ("ioc3_subsystem_id", "mac_source"):
        if key in raw:
            board[key.replace("_", "-")] = _kebab_keys(raw[key])
    pci_functions = raw.get("pci_functions", [])
    emit_pci_functions = "pci_functions" in raw
    if raw.get("board_kind") == "IO9" or (
            raw.get("board_kind") == "PIC" and raw.get("pci")):
        pci_functions = raw.get("pci", [])
        emit_pci_functions = "pci" in raw
    if emit_pci_functions:
        functions = []
        for entry in pci_functions:
            function = {"kind": _enum(entry["kind"]),
                        "revision": entry["revision"]}
            for key in ("pci_device", "pci_function", "intx_pin",
                        "behind", "head_pin", "pic_input", "clock_hz",
                        "serial_dma_experimental"):
                if key in entry:
                    function[key.replace("_", "-")] = entry[key]
            functions.append(function)
        board["pci-functions"] = functions
    return board


# A shared controller's MicroLAN/NVRAM addresses are fixed by the MSC
# chip and unread by the builder (module-management identity is built
# from the module's own serial and slot, not from these); dropped.
def _controller(raw: dict) -> dict:
    controller = {
        "id": raw["id"],
        "module-index": raw["module_index"],
        "kind": _enum(raw["kind"]),
    }
    if "l1" in raw:
        controller["l1"] = _kebab_keys(raw["l1"])
    if "owner" in raw:
        controller["owner"] = raw["owner"]
    if "profile" in raw:
        controller["profile"] = raw["profile"]
    return controller


def _name_processors(topology: dict) -> None:
    """Give every processor the id `processor=` takes."""
    slots = [slot for node in topology["nodes"] for slot in node["cpu_slots"]]
    for item in slots + topology.get("processor_options", []):
        if item["assembly"]:
            item["assembly"] = {**item["assembly"],
                                "id": processor_id(item["assembly"])}


def render_build(topology: dict, family: str) -> dict:
    """One `compile_model` entry as the catalogue's `topologies` JSON shape,
    trimmed to what the catalogue output rule keeps: member names
    kebab-cased, enumerations lower-cased, every device-internal fact
    (a PCI function's position, an I2C address, a controller-bus address,
    NVRAM geometry, a crossbar's manufacturer or part id, a Router's port
    count, a flash's named views, an XIO attachment's decode mask and
    discovery widget) left for the device model that already owns it.
    `product` is @family, which names the code that builds it.
    """
    if any(host.get("compatibility_profile") == "pic-rev3-bedrock"
           for host in topology.get("pci_host_bridges", [])):
        raise CompileError(
            f"'{topology['name']}' has the qtest-only PIC profile")
    topology = copy.deepcopy(topology)
    _name_processors(topology)
    result = {
        "name": topology["name"],
        "product": family,
        "generation": _enum(topology["generation"]),
        "description": topology["description"],
        "nodes": [_node(node) for node in topology["nodes"]],
        "modules": _kebab_keys(topology["modules"]),
        "routers": [_router(router) for router in topology["routers"]],
        "cables": [_cable(link) for link in topology["links"]],
        "crossbars": [_crossbar(crossbar) for crossbar in topology["crossbars"]],
        **({"pci-host-bridges": [
            {"id": host["id"], "kind": _enum(host["kind"]),
             "xio-attachment-index": host["xio_attachment_index"],
             **({"compatibility-profile": host["compatibility_profile"]}
                if "compatibility_profile" in host else {})}
            for host in topology["pci_host_bridges"]
        ]} if topology.get("pci_host_bridges") else {}),
        "xio-attachments": [
            _xio_attachment(attachment) for attachment in topology["xio_attachments"]],
        "xio-slots": [_xio_slot(slot) for slot in topology["xio_slots"]],
        "io-boards": [_io_board(board) for board in topology["io_boards"]],
        "controllers": [_controller(controller) for controller in topology["controllers"]],
        "console": topology["console"],
        "junk-uart": topology["junk_uart"],
        "node-populations": [_node_population(row)
                             for row in topology["node_populations"]],
    }

    if topology.get("l1_peer_links"):
        result["l1-peer-links"] = _kebab_keys(topology["l1_peer_links"])
    if topology.get("xio_cables"):
        result["xio-cables"] = [_xio_cable(cable)
                                for cable in topology["xio_cables"]]
    if topology.get("io_peers"):
        result["io-peers"] = [_io_peer(peer) for peer in topology["io_peers"]]
    if topology.get("io_assemblies"):
        result["io-assemblies"] = [
            {**_kebab_keys(record), "kind": _enum(record["kind"])}
            for record in topology["io_assemblies"]]
    if "l1_management" in topology:
        result["l1-management"] = _kebab_keys(topology["l1_management"])
    if "ip27_firmware" in topology:
        result["ip27-firmware"] = _kebab_keys(topology["ip27_firmware"])
    if "ip35_firmware" in topology:
        result["ip35-firmware"] = _kebab_keys(topology["ip35_firmware"])
    if "processor_options" in topology:
        result["processor-options"] = _kebab_keys(
            topology["processor_options"])
    if "graphics" in topology:
        result["graphics"] = _kebab_keys(topology["graphics"])
        for slot in result["graphics"]["slots"]:
            slot["local-name"] = slot["name"]
    if "ip53_runtime" in topology:
        result["ip53-runtime"] = _kebab_keys(topology["ip53_runtime"])
    if "board" in topology:
        result["board"] = topology["board"]
    return _strip_none(result)


def _node_population(raw: dict) -> dict:
    """One node-population row. compile_model represents each accepted
    processor population as a bare list of per-node counts;
    SGIModelCpuPopulation wraps it in a record with one member (QAPI has
    no bare-list-of-lists member type), so this wraps here rather than
    passing the compiler's own shape through unchanged the way
    _kebab_keys does for a plain record.
    """
    return {
        "nodes": list(raw["nodes"]),
        "routers": list(raw["routers"]),
        "cables": list(raw["cables"]),
        "xio-slots": [{"slot": item["slot"],
                         "controlling-node": item["controlling_node"]}
                        for item in raw["xio_slots"]],
        "supported-cpu-populations": [
            {"cpus-per-node": list(population)}
            for population in raw["supported_cpu_populations"]],
        "grade": _enum(raw["grade"]),
    }


def render_catalogue(compiled: dict[str, dict]) -> dict[str, str]:
    """Every generated file by its path in the tree, from every compiled
    configuration by name."""
    files = {}
    machines = []
    builds = {}
    for name, spec in MACHINES.items():
        sources = [compiled[source]
                   for source in spec.get("builds", spec.get("nodes-from"))]
        machines.append({
            **_strip_none(describe_machine(name, spec, sources)),
            "target": EMULATOR_TARGETS.get(sources[0]["generation"],
                                           "mips64"),
            **({"builds": spec["builds"]} if "builds" in spec else {})})
        builds.update({source: spec["family"]
                       for source in spec.get("builds", ())})
    for name, family in builds.items():
        parts = fixed_parts(compiled[name])
        build = render_build(compiled[name], family)
        files[name] = {
            "build": build,
            **({"parts": parts} if parts else {})}
    for module in module_types(compiled, render_build):
        files[f"modules/{module['type']['name']}"] = module
    files["machines"] = machines
    files["properties"] = PROPERTY_DEFINITIONS
    return {f"{CATALOGUE_DIR}/{name}.json": dense(content) + "\n"
            for name, content in files.items()}
