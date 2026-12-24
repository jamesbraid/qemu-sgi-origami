# SPDX-License-Identifier: BSD-3-Clause

"""Read the generated machine data in hw/mips/sgi/catalogue.

Used by the build's embedding script, the manual and the tests, so it
imports nothing outside the standard library.
"""

from __future__ import annotations

import json
import pathlib

CATALOGUE_DIR = "hw/mips/sgi/catalogue"
SCHEMA = {"major": 5, "minor": 1}
# Short names -M takes besides the machines' own (MachineClass.alias).
ALIASES = {"origin2000": "origin2000-rack", "onyx2": "onyx2-rack",
           "origin3000": "origin3200"}


def load(tree: pathlib.Path) -> dict:
    """The catalogue checked in at @tree."""
    return parse({str(path.relative_to(tree)): path.read_text(encoding="utf-8")
                  for path in (tree / CATALOGUE_DIR).rglob("*.json")})


def parse(files: dict[str, str]) -> dict:
    """`machines` and `properties`, with `builds`, every fixed configuration,
    and `modules`, every module type, each by name, from the text of each
    generated file by its path."""
    def read(name):
        return json.loads(files[f"{CATALOGUE_DIR}/{name}.json"])

    machines = read("machines")
    return {
        "machines": machines, "properties": read("properties"),
        "builds": {name: read(name) for machine in machines
                   for name in machine.get("builds", ())},
        "modules": {name: read(f"modules/{name}") for machine in machines
                    for name in machine.get("modules", ())},
    }


def records(data: dict) -> dict[str, dict]:
    """What is on the boards of every fixed configuration and of every module
    type in @data, as one build record each, by name."""
    return {
        **{name: item["build"] for name, item in data["builds"].items()},
        # A module's names start with "@" where QEMU puts the module's own.
        **{name: json.loads(json.dumps(item["records"][0]).replace(
               "@", item["root"]))
           for name, item in data["modules"].items() if item["records"]}}


_LINE_WIDTH = 120


def dense(value, indent: int = 0, used: int = 0) -> str:
    """JSON with every object or list that fits a line on one line, and
    neighbouring plain values sharing a line where they do not."""
    text = json.dumps(value, ensure_ascii=False)
    if (not isinstance(value, (dict, list)) or not value
            or indent + used + len(text) < _LINE_WIDTH):
        return text
    if isinstance(value, dict):
        items = [(json.dumps(key) + ": ", item) for key, item in value.items()]
    else:
        items = [("", item) for item in value]
    lines: list[str] = []
    joinable = False
    for name, item in items:
        plain = not isinstance(item, (dict, list))
        text = name + dense(item, indent + 1, len(name))
        if (joinable and plain and
                indent + len(lines[-1]) + len(text) + 4 < _LINE_WIDTH):
            lines[-1] += f", {text}"
        else:
            lines.append(text)
        joinable = plain
    pad = "\n" + " " * (indent + 1)
    ends = "{}" if isinstance(value, dict) else "[]"
    return (ends[0] + pad + f",{pad}".join(lines) + "\n" + " " * indent
            + ends[1])
