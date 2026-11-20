# SPDX-License-Identifier: BSD-3-Clause
"""Write the topology plan of an Origin 3900 from its neutral cabling record.

The record is JSON beside the plan, plans/origin3900-<n>cx.json: the Cx-bricks
(index, partner, rack, unit), the R-bricks (id, role, rack, unit) and one link
per cable (brick, port, peer, peer_port). It names no file or block of this
tree. This module turns it into plans/origin3900-<n>cx.yaml, which
topology_plan.py then expands into the model and layer files.
"""

import json
import pathlib

# Cx-brick counts whose graph the partitioning guide draws; the rest are inferred.
DRAWN_SIZES = (4, 6, 8, 12, 16, 32)

ROLE_REASON = (
    "{r} is a metarouter (the Origin 3900 guide's name for every R-brick), "
    "and the stock PROM accepts a Cx-brick graph only with the MetaRouter "
    "flag on every R-brick, level 3 included. Inferred.")


def _flow(items: dict) -> str:
    parts = []
    for key, value in items.items():
        if isinstance(value, list):
            value = "[" + ", ".join(str(x) for x in value) + "]"
        elif key == "rack":
            value = f'"{value}"'
        parts.append(f"{key}: {value}")
    return "{" + ", ".join(parts) + "}"


def _link(link: dict) -> tuple[str, dict]:
    a, pa, b, pb = (link["brick"], link["port"], link["peer"],
                    link["peer_port"])
    if a.startswith("cx") and b.startswith("cx"):
        ports = {"port": pa} if pa == pb else {"a_port": pa, "b_port": pb}
        return f"cx-link-{a[2:]}-{b[2:]}-{pa}", ports
    if a.startswith("cx"):
        return f"cx-link-{a[2:]}-r{b[6:]}-{pa}", {"a_port": pa, "b_port": pb}
    return (f"router-link-{a[6:]}-{b[6:]}-{pa}-{pb}",
            {"a_port": pa, "b_port": pb})


def _placed(brick: dict) -> dict:
    rack = brick["rack"]
    placed = {"parent": f"rack-{rack}" if rack else "rack"}
    if rack:
        placed["rack"] = rack
    return placed


def plan_text(record: dict) -> str:
    cxs, rbs, links = record["cx_bricks"], record["r_bricks"], record["links"]
    n = len(cxs)
    used: dict[str, list[int]] = {}
    for link in links:
        used.setdefault(link["brick"], []).append(link["port"])
        used.setdefault(link["peer"], []).append(link["peer_port"])
    out = ["# SPDX-License-Identifier: BSD-3-Clause",
           f"# Plan for the repeated per-brick text of origin3900-{n}cx.yaml "
           "and its layer.", "routers:"]
    for cx in cxs:
        # Unracked units are ordinals; a Cx-brick's boards take four bays.
        unit = cx["unit"] if cx["rack"] else 4 * cx["unit"] - 3
        out.append("  - " + _flow({
            "id": f"cx{cx['index']}", "kind": "cx",
            "label": f"Cx-brick {cx['index']}", **_placed(cx),
            "unit": unit}))
    ids = []
    for rb in rbs:
        name = f"rbrick{rb['id']}"
        ids.append(name)
        out.append("  - " + _flow({
            "id": name, "label": f"R-brick {rb['id']}", **_placed(rb),
            "unit": rb["unit"], "role": rb["role"],
            "omit_buses": [f"port-{p}-cable" for p in sorted(used[name])]}))
    out += ["cbricks: []", "links:"]
    for link in links:
        lid, ports = _link(link)
        out.append("  - " + _flow({"id": lid, "a": link["brick"],
                                   "b": link["peer"], **ports}))
    return "\n".join(out + _blocks(n, ids, used)) + "\n"


def _blocks(n: int, ids: list[str], used: dict) -> list[str]:
    q = lambda s: '"' + s + '"'
    srcs = ["007-4572-001 printed pages 4, 11 and 14: ports A and F both join "
            "one other Cx-brick",
            "007-4653-001 printed page 100: the R-brick's rear ports are "
            "lettered A to H against 1 to 8",
            "007-4653-001 printed pages 46 and 60: R-brick counts, and with "
            "four Cx-bricks all four ports go to Cx-bricks"]
    if n >= 6:
        srcs.append("007-4426-001 Figures 2-11 to 2-37: which R-brick each "
                    "Cx-brick cable reaches")
    srcs.append("firmware:ip35-prom-6.210 router numbering: a replay of the "
                "stock PROM's number walk, run outside this tree, numbers "
                "every router of this graph (software expectation)")
    pairs = ("drawn in the partitioning guide" if n in DRAWN_SIZES else
             "inferred from the neighbouring drawn sizes")
    b = ["blocks:", "  model-link-ports:", "    kind: link-ports",
         '    reason: "{own} port {port} cabled to {other} port {other_port}; '
         f'the brick pairs are {pairs}, the R-brick '
         'port numbers are a model choice."',
         "    sources: [" + ", ".join(q(s) for s in srcs) + "]"]
    empty: dict[tuple, list[str]] = {}
    for r in ids:
        free = tuple(p for p in range(1, 9) if p not in used[r])
        if free:
            empty.setdefault(free, []).append(r)
    if empty:
        b += ["  model-empty-ports:", "    kind: empty-ports",
              "    order: port", "    routers: [" + ", ".join(ids) + "]",
              "    groups:"]
        for free, routers in empty.items():
            b.append("      - ports: [" + ", ".join(map(str, free)) + "]")
            if routers != ids:
                b.append("        routers: [" + ", ".join(routers) + "]")
            b += ["        reason: No Cx-brick or R-brick cable is drawn on "
                  "these ports.",
                  '        sources: ["007-4426-001 Figures 2-21 and 2-37: no '
                  'further R-brick cable is drawn", "007-4653-001 printed '
                  'page 46, Table 2-1: R-brick counts"]']
    b += ["  model-cx-xio-empty:", "    kind: cx-xio-empty",
          "    keep: [cx0-xio-0-connector]",
          "    reason: This composition fits one I/O brick, on node board 0 "
          "of the first Cx-brick.",
          '    sources: ["007-4572-001 printed pages 2 and 14: a Cx-brick '
          'attaches up to four I/O bricks"]',
          "  model-cx-instances:", "    kind: instances",
          "    model: layers/modules/cx-brick.yaml",
          "    prefixes: [" + ", ".join(f"cx{i}" for i in range(1, n)) + "]",
          "    parent: rack",
          "    comment: The Cx-brick router-to-router cables are product "
          "buses.",
          "    omit_buses: [numalink-a-link, numalink-f-link, "
          "numalink-g-link, numalink-h-link]",
          "    alias: cx-basis"]
    if ids:
        b += ["  model-router-instances:", "    kind: instances",
              "    model: layers/modules/r-brick.yaml",
              "    prefixes: [" + ", ".join(ids) + "]", "    parent: rack",
              "    comment: The router-to-router cables are product buses."]
    b += ["  layer-bedrock-aliases:", "    kind: aliases",
          "    of: cx-nodes", "    suffix: -bedrock",
          "    anchor: cx-bedrock", "    cx_from: 1",
          "  layer-l1-aliases:", "    kind: aliases", "    of: cx",
          "    suffix: -l1", "    anchor: cx-l1", "    cx_from: 1",
          "  layer-cx-numbers:", "    kind: chassis-numbers",
          "    of: routers", "    only: cx", "    suffix: -chassis",
          '    reason: "Model choice: module number {unit}. Only '
          'distinctness is needed, and a Cx-brick\'s other three boards '
          'take the three numbers above its own."']
    if ids:
        b += ["  layer-router-numbers:", "    kind: chassis-numbers",
              "    of: routers", "    only: r", "    suffix: -brick",
              '    reason: "Model choice: module number {unit}; only '
              'distinctness is needed."',
              "  layer-router-roles:", "    kind: router-roles",
              "    reasons:", "      14: " + q(ROLE_REASON)]
    b += ["  layer-node-identities:", "    kind: identities",
          "    of: cx-nodes", "    suffix: -bedrock",
          "    serial_base: 0x51454d554e00",
          "    reason: Synthetic node identity N{i}; not hardware evidence.",
          "  layer-cx-router-identities:", "    kind: identities",
          "    of: routers", "    only: cx", "    suffix: -router",
          "    serial_base: 0x51454d555200",
          "    reason: Synthetic router descriptor identity; no physical "
          "barcode is claimed."]
    if ids:
        b += ["  layer-r-router-identities:", "    kind: identities",
              "    of: routers", "    only: r", "    suffix: -router",
              "    serial_base: 0x51454d555240",
              "    reason: Synthetic router descriptor identity; no physical "
              "barcode is claimed."]
    b += ["  layer-link-buses:", "    kind: link-buses",
          "    sources: [007-4572-001-ports, 007-4653-001-rbrick-ports, "
          "007-4653-001-sizes]",
          f"    notes: The brick pairs are {pairs}; "
          "the R-brick port numbers are a model choice.",
          "  layer-link-connections:", "    kind: link-connections",
          "    sources: [007-4572-001-ports, 007-4653-001-rbrick-ports, "
          "007-4653-001-sizes]"]
    return b


def records(models: pathlib.Path) -> list[pathlib.Path]:
    return sorted((models / "plans").glob("origin3900-*cx.json"))


def main(models: pathlib.Path, write: bool) -> int:
    """Check, or with write rewrite, each plan against its record."""
    bad = 0
    for path in records(models):
        text = plan_text(json.loads(path.read_text()))
        target = path.with_suffix(".yaml")
        if not target.exists() or target.read_text() != text:
            bad += 1
            if write:
                target.write_text(text)
            else:
                print(f"{target}: differs from {path.name}")
    return 1 if bad and not write else 0
