# SPDX-License-Identifier: BSD-3-Clause
"""Expand the repeated per-brick text of an Origin 3000 topology from its plan.

A topology's prose stays hand-written. The runs that repeat per brick or per
cable sit between marker comments in the model and layer files; this module
rewrites them from the plan beside the files, and the check mode fails when a
file disagrees with its plan.
"""

import json
import pathlib
import re

from . import cx3900_plan
from .model_io import load_yaml

MARK = re.compile(r"^(?P<indent> *)# @generated (?P<name>[a-z0-9-]+)$")
END = re.compile(r"^ *# @end$")
PROVENANCE = "vendor-document"
ROLES = (12, 14)
# A Cx-brick's external router ports and the connector letters beside them.
CX_LETTER = {1: "a", 6: "f", 7: "g", 8: "h"}
CX_NODES = 4


def _flow(items) -> str:
    return "[" + ", ".join(json.dumps(i, ensure_ascii=False) for i in items) + "]"


def _bare(items) -> str:
    return "[" + ", ".join(items) + "]"


class Plan:
    def __init__(self, data: dict):
        self.data = data
        self.routers = {r["id"]: r for r in data["routers"]}
        self.cbricks = data["cbricks"]
        self.links = data.get("links", [])

    def cbricks_from(self, block: dict) -> list:
        return self.cbricks[block.get("cbricks_from", 0):]

    def label(self, router: str) -> str:
        return self.routers[router]["label"]

    def cx(self, block: dict | None = None) -> list:
        """The Cx-bricks, without the first block.get("cx_from", 0)."""
        found = [r for r in self.routers.values() if r.get("kind") == "cx"]
        return found[(block or {}).get("cx_from", 0):]

    def connector(self, router: str, port: int) -> str:
        """The connector component a cable on @router's @port plugs into."""
        if self.routers[router].get("kind") == "cx":
            return f"{router}-numalink-{CX_LETTER[port]}"
        return f"{router}-port-{port}"

    def check(self, name: str = "plan") -> None:
        """Refuse a plan the PROM or the router could not take."""
        used = set()
        for c in self.cbricks:
            if "router" in c:
                used.add((c["router"], c["port"]))
        for link in self.links:
            pa, pb = link_ports(link)
            for router, port in ((link["a"], pa), (link["b"], pb)):
                if (router, port) in used:
                    raise ValueError(
                        f"{name}: {router} port {port} is on two cables")
                used.add((router, port))
                if (self.routers[router].get("kind") == "cx"
                        and port not in CX_LETTER):
                    raise ValueError(
                        f"{name}: {router} port {port} is not a Cx-brick "
                        "external port (1, 6, 7 or 8)")
        for link in self.links:
            ends = [self.routers[link["a"]], self.routers[link["b"]]]
            cx = [r for r in ends if r.get("kind") == "cx"]
            for r in ends:
                if cx and r not in cx and "role" not in r:
                    raise ValueError(
                        f"{name}: {r['id']} cables a Cx-brick and takes no "
                        "role; the stock PROM accepts that only as a "
                        "MetaRouter")
        for router in self.routers.values():
            role = router.get("role")
            if role is None:
                continue
            if router.get("kind") == "cx":
                raise ValueError(
                    f"{name}: {router['id']} is a Cx-brick; its router "
                    "takes no role")
            if role not in ROLES:
                raise ValueError(
                    f"{name}: {router['id']} role {role} is not 12 or 14")
            if any(c.get("router") == router["id"] for c in self.cbricks):
                raise ValueError(
                    f"{name}: {router['id']} has a role and a C-brick; "
                    "a MetaRouter has no hub on any port")


def link_ports(link: dict) -> tuple[int, int]:
    """The port at each end of a link; one number when the ends match."""
    both = link.get("port")
    return link.get("a_port", both), link.get("b_port", both)


def _sources(block: dict) -> str:
    return _flow(block["sources"])


def _entry(component, occupancy, reason, block, peer=None) -> list[str]:
    lines = [f"- component: {component}", f"  occupancy: {occupancy}"]
    if peer:
        lines.append(f"  peer: {peer}")
    lines += [f"  reason: {reason}", f"  provenance: {PROVENANCE}",
              f"  sources: {_sources(block)}"]
    return lines


def _cbrick_links(plan, block):
    out = []
    for c in plan.cbricks:
        reason = block["reason"].format(
            c=c["label"], r=plan.label(c["router"]), port=c["port"])
        port = f"{c['router']}-port-{c['port']}"
        out += _entry(f"{c['id']}-link-connector", "cabled", reason, block, port)
        out += _entry(port, "cabled", reason, block, f"{c['id']}-link-connector")
    return out


def _link_ports(plan, block):
    out = []
    for link in plan.links:
        a, b = link["a"], link["b"]
        pa, pb = link_ports(link)
        for own, other, mine, theirs in ((a, b, pa, pb), (b, a, pb, pa)):
            reason = block["reason"].format(
                a=plan.label(a), b=plan.label(b), own=plan.label(own),
                other=plan.label(other), port=mine, other_port=theirs)
            out += _entry(plan.connector(own, mine), "cabled", reason, block,
                          plan.connector(other, theirs))
    return out


def _empty_ports(block):
    out = []

    def named(g, r):
        return r in g.get("routers", block["routers"])

    pairs = [(r, p, g) for g in block["groups"] for p in g["ports"]
             for r in block["routers"] if named(g, r)]
    if block.get("order") != "port":
        pairs = [(r, p, g) for r in block["routers"] for g in block["groups"]
                 for p in g["ports"] if named(g, r)]
    for router, port, group in pairs:
        out += _entry(f"{router}-port-{port}", "empty",
                      group["reason"].format(port=port), group)
    return out


def _empty_components(plan, block):
    out = []
    for c in plan.cbricks_from(block):
        out += _entry(c["id"] + block["suffix"], "empty", block["reason"], block)
    return out


def _routers(plan, block):
    """The routers a block covers: all, or only the Cx-bricks or the R-bricks."""
    only = block.get("only")
    return [r for r in plan.routers.values()
            if only is None or (r.get("kind") == "cx") == (only == "cx")]


def _cx_xio_empty(plan, block):
    out = []
    for r in plan.cx():
        for n in range(CX_NODES):
            name = f"{r['id']}-xio-{n}-connector"
            if name not in block["keep"]:
                out += _entry(name, "empty", block["reason"], block)
    return out


def _entity(plan, prefix):
    return plan.routers.get(prefix) or next(
        c for c in plan.cbricks if c["id"] == prefix)


def _instances(plan, block):
    out = []
    prefixes = block.get("prefixes") or [c["id"] for c in plan.cbricks_from(block)]
    for prefix in prefixes:
        out += [f"- model: {block['model']}", f"  prefix: {prefix}-",
                f"  parent: {_entity(plan, prefix).get('parent', block['parent'])}"]
        if block.get("comment"):
            out.append(f"  # {block['comment']}")
        omit = _entity(plan, prefix).get("omit_buses", block.get("omit_buses"))
        if omit:
            out.append(f"  omit_buses: {_bare(omit)}")
        if block.get("alias"):
            out.append(f"  observed_hardware: *{block['alias']}")
    return out


def _aliases(plan, block):
    if block.get("of") == "cx-nodes":
        return [f"{r['id']}-node{n}{block['suffix']}: *{block['anchor']}"
                for r in plan.cx(block) for n in range(CX_NODES)]
    if block.get("of") == "cx":
        return [f"{r['id']}{block['suffix']}: *{block['anchor']}"
                for r in plan.cx(block)]
    return [f"{c['id']}{block['suffix']}: *{block['anchor']}"
            for c in plan.cbricks_from(block)]


def _chassis_numbers(plan, block):
    items = (_routers(plan, block) if block.get("of") == "routers"
             else plan.cbricks)
    suffix = block.get("suffix", "-chassis")
    return [f"- {{component: {c['id']}{suffix}, number: {c['unit']}, reason: "
            + json.dumps(block["reason"].format(unit=c["unit"], rack=c.get("rack", "")),
                         ensure_ascii=False) + "}"
            for c in items]


def _router_roles(plan, block):
    return [f"- {{component: {r['id']}-router, role: {r['role']}, reason: "
            + json.dumps(block["reasons"][r["role"]].format(
                r=r["label"], unit=r.get("unit", ""), rack=r.get("rack", "")),
                ensure_ascii=False) + "}"
            for r in plan.routers.values() if "role" in r]


def _identities(plan, block):
    out = []
    if block["of"] == "cx-nodes":
        items = [{"id": f"{r['id']}-node{n}"}
                 for r in plan.cx() for n in range(CX_NODES)]
    elif block["of"] == "cbricks":
        items = plan.cbricks
    else:
        items = _routers(plan, block)
    for i, item in enumerate(items):
        out += [f"- component: {item['id']}{block['suffix']}",
                f"  serial: \"0x{block['serial_base'] + i:012x}\"",
                f"  reason: {block['reason'].format(i=i)}"]
    return out


def _link_buses(plan, block):
    out = []
    for link in plan.links:
        a, b = link["a"], link["b"]
        pa, pb = link_ports(link)
        la, lb = plan.label(a), plan.label(b)
        out += [f"- id: {link['id']}",
                f"  name: NUMAlink 3 cable, {la} port {pa} to {lb} port {pb}",
                "  kind: fabric", f"  master: {a}-router",
                "  link: {kind: cable}", f"  provenance: {PROVENANCE}",
                f"  sources: {_bare(block['sources'])}",
                f"  notes: {block['notes']}"]
    return out


def _row(component, bus, role, block, port=None):
    fabric = f" fabric_port: {port}," if port else ""
    return (f"- {{component: {component}, bus: {bus}, role: {role},{fabric} "
            f"provenance: {PROVENANCE}, sources: {_bare(block['sources'])}}}")


def _cbrick_cables(plan, block):
    out = []
    for c in plan.cbricks:
        bus = f"{c['router']}-port-{c['port']}-cable"
        out += [_row(f"{c['id']}-bedrock", bus, "endpoint", block),
                _row(f"{c['id']}-link-connector", bus, "endpoint", block)]
    return out


def _link_connections(plan, block):
    out = []
    for link in plan.links:
        a, b, bus = link["a"], link["b"], link["id"]
        pa, pb = link_ports(link)
        out += [_row(f"{a}-router", bus, "master", block, pa),
                _row(f"{b}-router", bus, "endpoint", block, pb),
                _row(plan.connector(a, pa), bus, "endpoint", block, pa),
                _row(plan.connector(b, pb), bus, "endpoint", block, pb)]
    return out


KINDS = {
    "cbrick-links": _cbrick_links, "link-ports": _link_ports,
    "empty-ports": lambda plan, block: _empty_ports(block), "empty-components": _empty_components,
    "instances": _instances, "aliases": _aliases,
    "chassis-numbers": _chassis_numbers, "router-roles": _router_roles,
    "identities": _identities,
    "link-buses": _link_buses, "cbrick-cables": _cbrick_cables,
    "link-connections": _link_connections, "cx-xio-empty": _cx_xio_empty,
}


def render_block(plan: Plan, name: str) -> list[str]:
    block = plan.data["blocks"][name]
    if block.get("provenance", PROVENANCE) != PROVENANCE:
        raise ValueError(f"block {name}: only {PROVENANCE} is generated")
    return KINDS[block["kind"]](plan, block)


def expand(text: str, plan: Plan, path) -> tuple[str, set]:
    """Return text with every marked run rewritten from the plan."""
    out, seen, skipping = [], set(), False
    for line in text.split("\n"):
        if skipping:
            if END.match(line):
                skipping = False
                out.append(line)
            continue
        out.append(line)
        match = MARK.match(line)
        if match:
            name = match["name"]
            if name not in plan.data["blocks"]:
                raise ValueError(f"{path}: marker {name} has no block in the plan")
            seen.add(name)
            indent = match["indent"]
            out += [indent + s for s in render_block(plan, name)]
            skipping = True
    if skipping:
        raise ValueError(f"{path}: marker without @end")
    return "\n".join(out), seen


def load_plan(path: pathlib.Path) -> Plan:
    plan = Plan(load_yaml(path.read_text()))
    plan.check(path.name)
    return plan


def plan_files(models: pathlib.Path, plan_path: pathlib.Path):
    """The model and layer file a plan generates into, by the plan's name."""
    name = plan_path.stem
    return [models / f"{name}.yaml", models / "layers/products" / f"{name}.yaml"]


def expand_plan(models: pathlib.Path, plan_path: pathlib.Path) -> dict:
    """Map each generated-into file to its expanded text."""
    plan = load_plan(plan_path)
    results, seen = {}, set()
    for path in plan_files(models, plan_path):
        text, found = expand(path.read_text(), plan, path)
        results[path] = text
        seen |= found
    missing = set(plan.data["blocks"]) - seen
    if missing:
        raise ValueError(f"{plan_path}: no marker for {sorted(missing)}")
    return results


def plans(models: pathlib.Path) -> list[pathlib.Path]:
    return sorted((models / "plans").glob("*.yaml"))


def unplanned_markers(models: pathlib.Path) -> list[pathlib.Path]:
    """Files that carry a generated run but have no plan."""
    planned = {p.stem for p in plans(models)}
    files = [*models.glob("*.yaml"), *(models / "layers/products").glob("*.yaml")]
    return [f for f in files if f.stem not in planned
            and any(MARK.match(line) for line in f.read_text().split("\n"))]


def main(models: pathlib.Path, write: bool) -> int:
    bad = cx3900_plan.main(models, write)
    for path in unplanned_markers(models):
        bad += 1
        print(f"{path}: generated run with no plan")
    for plan_path in plans(models):
        for path, text in expand_plan(models, plan_path).items():
            if path.read_text() != text:
                bad += 1
                if write:
                    path.write_text(text)
                else:
                    print(f"{path}: differs from {plan_path.name}")
    return 1 if bad and not write else 0
