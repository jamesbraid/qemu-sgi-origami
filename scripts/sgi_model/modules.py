# SPDX-License-Identifier: BSD-3-Clause

"""Cut the modules QEMU assembles large machines from out of compiled ones.

Each module type is taken from one compiled configuration that holds it. Its
record is that configuration's build record reduced to the module's own
parts, every index counting from the module's first part and every id
starting with `@`, which QEMU replaces with the module's name when it fits
one (hw/mips/sgi/sgi-compose.c).
"""

from __future__ import annotations

import json
import re

from .describe import processors
from .model_compile import CompileError
from .registry import MACHINES

_ROUTER_PORTS = [str(port) for port in range(1, 9)]
_XIO_BRICK_PORTS = ["a", "b"]
_RACK_ROUTER_PORTS = [f"r{router}-link{link}" for router in (1, 2)
                      for link in (1, 2, 3)]

_ONLY_PORTS = {"origin2000": _RACK_ROUTER_PORTS, "onyx2": _RACK_ROUTER_PORTS,
               "origin350": ["link"], "onyx350": ["link"]}

# The whole chassis that a fixed build record is one of.
ONLY_MODULES = {
    "origin2000": "an Origin 2000 module: up to four node boards",
    "onyx2": "an Onyx2 module: up to four node boards, two in a deskside",
    "origin350": "an Origin 350 module",
    "onyx350": "an Onyx 350 module",
    "onyx4": "an Onyx4 host module",
    "tezro": "a Tezro",
}

# Each is cut "from" the modules of a fixed configuration. A type with no
# "letter" is located by a number alone.
MODULE_TYPES = [
    {"name": "c-brick", "from": [("origin3200", ["c0-chassis"])],
     "cpus": [4, 2, 0], "root": "c", "letter": "c", "ports": ["link", "xio"],
     "description": "an Origin 3000 C-brick: one node board"},
    {"name": "cx-brick", "from": [("origin3900-ip53", ["cx0-chassis"]),
                                  ("origin3900-ip59", ["cx0-chassis"])],
     "cpus": [4, 0], "root": "cx", "letter": "c",
     "ports": ["1", "6", "7", "8", "xio0", "xio1", "xio2", "xio3"],
     "description": "an Origin 3900 Cx-brick: four node boards and a router"},
    {"name": "i-brick", "from": [("origin3200", ["ibrick-brick"])],
     "root": "ibrick", "letter": "i", "ports": _XIO_BRICK_PORTS,
     "description": "the base I/O brick"},
    {"name": "ix-brick",
     "from": [("origin3200-with-ixbrick", ["ixbrick-brick"])],
     "root": "ixbrick", "letter": "i", "ports": _XIO_BRICK_PORTS,
     "description": "the PCI-X base I/O brick"},
    {"name": "p-brick", "from": [("origin3200-with-pbrick",
                                  ["pbrick-brick"])],
     "root": "pbrick", "letter": "p", "ports": _XIO_BRICK_PORTS,
     "description": "a PCI expansion brick"},
    {"name": "px-brick",
     "from": [("origin3200-with-pxbrick", ["pxbrick-brick"])],
     "root": "pxbrick", "letter": "p", "ports": _XIO_BRICK_PORTS,
     "description": "a PCI-X expansion brick"},
    {"name": "x-brick", "from": [("origin3200-xbrick", ["xbrick-brick"])],
     "root": "xbrick", "letter": "x", "ports": _XIO_BRICK_PORTS,
     "description": "an XIO expansion brick, its slots empty"},
    {"name": "v-brick", "from": [("onyx3000", ["vbrick-brick"])],
     "root": "vbrick", "letter": "x", "ports": _XIO_BRICK_PORTS,
     "description": "a graphics brick with one V12 pipe"},
    {"name": "n-brick", "from": [("onyx3400-ir", ["nbrick-brick"])],
     "root": "nbrick", "letter": "n",
     "ports": ["a0", "b0", "a1", "b1", "a2", "b2"],
     "description": "a brick of three crossbars that host G-brick pipes"},
    {"name": "g-brick", "from": [("onyx3400-ir", ["gbrick0-chassis"])],
     "root": "gbrick", "letter": "g", "ports": ["pipe0", "pipe1"],
     "description": "a graphics brick with two InfiniteReality3 pipes"},
    {"name": "r-brick", "from": [("origin3400", ["rbrick-brick"])],
     "root": "rbrick", "letter": "r", "ports": _ROUTER_PORTS,
     "description": "a router brick with eight ports"},
    {"name": "r-brick-six-port",
     "from": [("origin3400-two-routers", ["rbrick0-brick"])],
     "root": "rbrick", "letter": "r", "ports": _ROUTER_PORTS[:6],
     "description": "a router brick with ports 7 and 8 disabled"},
    {"name": "metarouter", "from": [("origin3400", ["rbrick-brick"])],
     "role": 0xe, "root": "rbrick", "letter": "r", "ports": _ROUTER_PORTS,
     "description": "a router brick set to join routers"},
    {"name": "repeat-router", "from": [("origin3400", ["rbrick-brick"])],
     "role": 0xc, "root": "rbrick", "letter": "r", "ports": _ROUTER_PORTS,
     "description": "a router brick set to join metarouters"},
    {"name": "origin300-module",
     "from": [("origin300-two-chassis", ["master-module"])],
     "cpus": [4, 2], "root": "module", "ports": ["link"],
     "description": "an Origin 300 compute module"},
    {"name": "pci-expansion-module",
     "from": [("origin300-numalink-pci-expansion", ["expansion-enclosure"])],
     "root": "expansion", "ports": ["link"],
     "description": "an Origin 300 PCI expansion module"},
    {"name": "numalink-module",
     "from": [("origin300-numalink-pci-expansion", ["router-enclosure"])],
     "root": "router", "ports": _ROUTER_PORTS,
     "description": "an Origin 300 router module"},
    {"name": "origin200-module",
     "from": [("origin200-dual", ["node0-cpu-module"])],
     "cpus": [2, 1], "root": "node", "ports": ["link"],
     "description": "an Origin 200 module"},
    {"name": "origin200-gigachannel-module",
     "from": [("origin200-gigachannel",
               ["base-cpu-module", "implicit-module"])],
     "cpus": [2, 1], "root": "base", "ports": [],
     "description": "an Origin 200 module cabled to a GIGAchannel cabinet"},
    {"name": "origin200-gigachannel-loopback-module",
     "from": [("origin200-gigachannel-loopback", ["base-cpu-module"])],
     "cpus": [2, 1], "root": "base", "ports": [],
     "description": "an Origin 200 module converted for a GIGAchannel "
                    "cabinet, with none cabled"},
    {"name": "altix350-module",
     "from": [("altix350-single-plane", ["m01-compute-module"])],
     "cpus": [2, 1], "root": "m", "ports": ["link0", "link1"],
     "description": "an Altix 350 compute module"},
    {"name": "altix350-router",
     "from": [("altix350-single-plane", ["r1-brick"])],
     "root": "r", "ports": _ROUTER_PORTS,
     "description": "an Altix 350 router"},
]


def _renumber(record: dict, key: str, old: list[int]) -> None:
    if record.get(key, -1) >= 0:
        record[key] = old.index(record[key])


def cut_module(build: dict, module_ids: list[str]) -> dict:
    """The parts of @build in the modules @module_ids, as a build record of
    their own. A crossbar's host node, which the module does not hold, is
    left as node 0; a part placed by a cable from another module has no
    attachment."""
    build = json.loads(json.dumps(build))
    modules = [i for i, m in enumerate(build["modules"])
               if m["id"] in module_ids]
    if len(modules) != len(module_ids):
        raise CompileError(f"'{build['name']}' has no modules {module_ids}")

    def held(key):
        return [i for i, item in enumerate(build.get(key, []))
                if item["module-index"] in modules]

    kept = {key: held(key) for key in
            ("nodes", "routers", "crossbars", "io-boards", "controllers",
             "io-peers", "io-assemblies")}
    kept["xio-attachments"] = [
        i for i, item in enumerate(build["xio-attachments"])
        if (item["crossbar-index"] in kept["crossbars"]
            if item["crossbar-index"] >= 0 else
            item["node-index"] in kept["nodes"])]
    # The pipe a cable places on another brick's crossbar.
    cabled = {end["index"] for cable in build.get("xio-cables", [])
              for end in cable["ends"] if end["kind"] == "io-board"}
    kept["xio-attachments"] = [
        i for i in kept["xio-attachments"]
        if all(board.get("attachment") != i or b in kept["io-boards"]
               for b, board in enumerate(build["io-boards"]) if b in cabled)]
    kept["pci-host-bridges"] = [
        i for i, item in enumerate(build.get("pci-host-bridges", []))
        if item["xio-attachment-index"] in kept["xio-attachments"]]
    kept["xio-slots"] = [i for i, item in enumerate(build["xio-slots"])
                         if item["crossbar-index"] in kept["crossbars"]]
    of_kind = {"node": "nodes", "router": "routers", "crossbar": "crossbars",
               "io-board": "io-boards", "io-peer": "io-peers"}

    def internal(cables):
        found = []
        for cable in cables:
            if all(end["index"] in kept[of_kind[end["kind"]]]
                   for end in cable["ends"]):
                for end in cable["ends"]:
                    _renumber(end, "index", kept[of_kind[end["kind"]]])
                found.append(cable)
        return found

    result = {key: build[key] for key in
              ("name", "product", "generation", "description", "console",
               "junk-uart", "ip27-firmware", "ip35-firmware",
               "processor-options", "board") if key in build}
    if not kept["nodes"]:
        for key in ("ip27-firmware", "ip35-firmware", "processor-options",
                    "board"):
            result.pop(key, None)
    result["node-populations"] = []
    result["modules"] = [build["modules"][i] for i in modules]
    for key, indices in kept.items():
        if indices or key in ("nodes", "routers", "crossbars", "io-boards",
                              "controllers", "xio-attachments", "xio-slots"):
            result[key] = [build[key][i] for i in indices]
    result["cables"] = internal(build["cables"])
    if cables := internal(build.get("xio-cables", [])):
        result["xio-cables"] = cables
    for key in kept:
        for item in result.get(key, []):
            _renumber(item, "module-index", modules)
            _renumber(item, "controller-index", kept["controllers"])
            _renumber(item, "crossbar-index", kept["crossbars"])
            _renumber(item, "xio-attachment-index", kept["xio-attachments"])
            _renumber(item, "pci-host-index", kept["pci-host-bridges"])
            _renumber(item, "peer-index", kept["io-peers"])
            for name in ("node-index", "controlling-node"):
                if name in item:
                    item[name] = (kept["nodes"].index(item[name])
                                  if item[name] in kept["nodes"] else 0)
            if "attachment" in item:
                if item["attachment"] in kept["xio-attachments"]:
                    _renumber(item, "attachment", kept["xio-attachments"])
                else:
                    del item["attachment"]
    for module in result["modules"]:
        _renumber(module, "controller-index", kept["controllers"])
        module["nodes"] = [kept["nodes"].index(n) for n in module["nodes"]]
        if "io-peers" in module:
            module["io-peers"] = [kept["io-peers"].index(p)
                                  for p in module["io-peers"]]
    return result


def _rename(value, prefix: str):
    """@value with @prefix, the module's own name, replaced by `@`."""
    if isinstance(value, dict):
        return {key: "@" + item[len(prefix):]
                if key in ("id", "name", "label") and isinstance(item, str)
                and item.startswith(prefix)
                else _rename(item, prefix) for key, item in value.items()}
    if isinstance(value, list):
        return [_rename(item, prefix) for item in value]
    return value


def _module_record(kind: dict, ids: list[str], build: dict) -> dict:
    graphics = build.get("graphics")
    record = cut_module(build, ids)
    prefix = ids[0].partition("-")[0]
    record = _rename(record, prefix)
    record["name"] = kind["name"]
    record["description"] = kind["description"]
    if "role" in kind:
        for router in record["routers"]:
            router["role"] = kind["role"]
    # A brick has the slots of its own boards, a numbered module all of them.
    labels = {f"@{board['id'].removeprefix('@')}"
              for board in record["io-boards"]}
    slots = [slot for slot in (_rename(graphics or {}, prefix)
                               ).get("slots", [])
             if "letter" not in kind or slot["name"] in labels]
    if slots:
        record["graphics"] = {**graphics, "slots": slots,
                              "max-pipes": min(graphics["max-pipes"],
                                               len(slots))}
        for slot in slots:
            slot["local-name"] = slot["name"].removeprefix("@-")
            # Which brick, and what it is cabled to, is the machine's.
            slot["description"] = re.sub(r" \d+ (pipe \d).*", r" \1",
                                         slot["description"])
            for item in slot["placement"]:
                if item["name"] == "slot":
                    item["value"] = slot["name"]
    return record


def module_types(compiled: dict[str, dict], render_build) -> list[dict]:
    """Every module type as `type`, its public record, `root`, the name its
    parts take, and `records`, one per node board design, from the @compiled
    configurations by name."""
    result = []
    for kind in MODULE_TYPES:
        family = next(spec["family"] for spec in MACHINES.values()
                      if kind["name"] in spec.get("modules", ()))
        records = [_module_record(kind, ids,
                                  render_build(compiled[source], family))
                   for source, ids in kind["from"]]
        nodes = len(records[0]["nodes"])
        result.append({
            "type": {"name": kind["name"],
                     "description": kind["description"],
                     **({"letter": kind["letter"]}
                        if "letter" in kind else {}),
                     "nodes": nodes, "ports": kind["ports"],
                     "processors": processors(
                         [compiled[source] for source, _ids in kind["from"]],
                         kind["cpus"]) if nodes else []},
            "root": kind["root"], "records": records})
    for name, description in ONLY_MODULES.items():
        sources = [compiled[source] for spec in MACHINES.values()
                   if name in spec.get("modules", ())
                   for source in spec["builds"]]
        result.append({
            "type": {"name": name, "description": description,
                     "nodes": max(len(t["nodes"]) for t in sources),
                     "ports": _ONLY_PORTS.get(name, []),
                     "processors": processors(sources)},
            "root": "module", "records": []})
    return result
