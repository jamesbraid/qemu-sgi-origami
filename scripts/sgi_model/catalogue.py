# SPDX-License-Identifier: BSD-3-Clause

"""Read the generated machine data in hw/mips/sgi/catalogue.

Used by the build's embedding script, the manual and the tests, so it
imports nothing outside the standard library.
"""

from __future__ import annotations

import json
import pathlib

CATALOGUE_DIR = "hw/mips/sgi/catalogue"
SCHEMA = {"major": 4, "minor": 0}
# Kept once, in `describe`; the C builder reads them from its own record.
SHARED = ("name", "description", "graphics")


def load(tree: pathlib.Path) -> dict:
    """The catalogue checked in at @tree."""
    return parse({str(path.relative_to(tree)): path.read_text(encoding="utf-8")
                  for path in (tree / CATALOGUE_DIR).glob("*.json")})


def parse(files: dict[str, str]) -> dict:
    """`machines`, `properties` and `topologies`, each topology by name as
    its `describe` and complete `build` records, from the text of each
    generated file by its path."""
    def read(name):
        return json.loads(files[f"{CATALOGUE_DIR}/{name}.json"])

    machines = read("machines")
    topologies = {}
    for machine in machines:
        for name in machine["topologies"]:
            record = read(name)
            describe = record["describe"]
            record["build"].update(
                {key: describe[key] for key in SHARED if key in describe})
            topologies[name] = record
    return {"machines": machines, "properties": read("properties"),
            "topologies": topologies}


def machines(catalogue: dict) -> list[dict]:
    """The machine types of every target, each with its topology records."""
    return [{**machine,
             "topologies": [catalogue["topologies"][name]["describe"]
                            for name in machine["topologies"]]}
            for machine in catalogue["machines"]]


def reply(catalogue: dict, target: str) -> dict:
    """What query-sgi-machines answers on qemu-system-@target."""
    return {
        "schema": SCHEMA, "target": target,
        "machines": [
            {key: value for key, value in machine.items() if key != "target"}
            for machine in machines(catalogue) if machine["target"] == target],
        "properties": catalogue["properties"],
    }


def fitted(entries: list[dict], nodes: int) -> list[dict]:
    """The stores, buses, networks or serial lines @nodes boards bring."""
    return [e for e in entries if e.get("min-nodes", 1) <= nodes]


def configurations(machines: list[dict]) -> list[dict]:
    """Every machine QEMU builds of @machines, as `machines` or a
    query-sgi-machines reply lists them: each topology with each of its
    processors in each population, as a launch selects it."""
    return [_configuration(machine["name"], topology, processor, population)
            for machine in machines
            for topology in machine["topologies"]
            for processor in topology["processors"]
            for population in processor.get("populations",
                                            topology["populations"])]


def _configuration(machine: str, topology: dict, processor: dict,
                   population: list[int]) -> dict:
    nodes = len(population)
    split = [str(cpus) for cpus in population]
    ident = f"{topology['name']}.{'-'.join(split)}"
    if len(topology["processors"]) > 1:
        ident += f".{processor['id']}"
    return {
        "id": ident, "machine": machine,
        "options": f"{machine},topology={topology['name']},nodes={nodes},"
                   f"population={':'.join(split)},processor={processor['id']}",
        "topology": topology, "processor": processor,
        "population": population, "nodes": nodes, "smp": sum(population),
        **{key: fitted(topology[key], nodes)
           for key in ("stores", "scsi-buses", "networks", "serial-lines")},
    }
