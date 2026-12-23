#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Emit hw/mips/sgi/catalogue as C tables whose JSON parses in pieces.

Every topology keeps its two records as compact JSON strings, so a reader
parses only the ones it needs. What machine class set-up reads from every
topology is spelled as C beside them.
"""

import argparse
import json
import pathlib

from sgi_model import catalogue

# Printable ASCII passes through, apart from the two characters a C string
# literal gives meaning to.
_LITERAL = {b: chr(b) for b in range(0x20, 0x7f)}
_LITERAL[ord('"')] = '\\"'
_LITERAL[ord("\\")] = "\\\\"

# Characters per source line: adjacent literals concatenate, so a record that
# is one line of JSON still reads as source.
_CHUNK = 100


def c_string(text: str) -> str:
    """Spell ASCII text as adjacent C string literals."""
    chunks = [text[i:i + _CHUNK] for i in range(0, len(text), _CHUNK)]
    return "\n".join(
        '    "' + "".join(_LITERAL[ord(c)] for c in chunk) + '"'
        for chunk in chunks).strip()


def c_json(value) -> str:
    return c_string(json.dumps(value, separators=(",", ":")))


def topology_entry(name: str, machine: str, record: dict) -> str:
    describe, build = record["describe"], record["build"]
    cpus = [sum(row) for row in describe["populations"]]
    stores = "".join(f"{c_string(store['name'])}, "
                     for store in describe["stores"])
    return "\n".join([
        "    {",
        f"    .name = {c_string(name)},",
        f"    .machine = {c_string(machine)},",
        f"    .stores = (const char *const []) {{ {stores}NULL }},",
        f"    .min_cpus = {min(cpus)}, .max_cpus = {max(cpus)},",
        "    .describes_machine = "
        f"{'true' if build.get('machine-default') else 'false'},",
        f"    .describe = {c_json(describe)},",
        f"    .build = {c_json(build)},",
        "    },"])


def machine_entry(machine: dict) -> str:
    default = machine.get("default-topology")
    return (f"    {{ .name = {c_string(machine['name'])}, "
            f".target = {c_string(machine['target'])}, .default_topology = "
            f"{c_string(default) if default else 'NULL'} }},")


def render(data: dict) -> str:
    return "\n".join([
        "static const SGIMachineEntry sgi_machine_table[] = {",
        *(machine_entry(machine) for machine in data["machines"]),
        "    { }\n};",
        "static const SGITopologyEntry sgi_topology_table[] = {",
        *(topology_entry(name, machine["name"], data["topologies"][name])
          for machine in data["machines"] for name in machine["topologies"]),
        "    { }\n};",
        "static const SGIMachinesSchema sgi_schema = "
        f"{{ {catalogue.SCHEMA['major']}, {catalogue.SCHEMA['minor']} }};",
        "static const char sgi_properties_json[] =",
        f"    {c_json(data['properties'])};\n"])


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("tree", type=pathlib.Path, help="the source tree")
    parser.add_argument("output", type=pathlib.Path)
    parser.add_argument("--depfile", type=pathlib.Path,
                        help="list the files read, for ninja")
    opts = parser.parse_args()

    opts.output.write_text(render(catalogue.load(opts.tree)),
                           encoding="ascii")
    if opts.depfile:
        read = [*sorted((opts.tree / catalogue.CATALOGUE_DIR).glob("*.json")),
                catalogue.__file__]
        opts.depfile.write_text(
            f"{opts.output}: {' '.join(map(str, read))}\n", encoding="utf-8")


if __name__ == "__main__":
    main()
