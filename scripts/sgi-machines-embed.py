#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Emit hw/mips/sgi/catalogue as C tables whose JSON parses in pieces.

Every record stays a compact JSON string, so a reader parses only the ones
it needs. The names a reader looks records up by are spelled as C.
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
    chunks = [text[i:i + _CHUNK] for i in range(0, max(len(text), 1), _CHUNK)]
    return "\n".join(
        '    "' + "".join(_LITERAL[ord(c)] for c in chunk) + '"'
        for chunk in chunks).strip()


def c_json(value) -> str:
    return c_string(json.dumps(value, separators=(",", ":")))


def c_names(names) -> str:
    """A NULL-terminated array of @names, or NULL for no such array."""
    if names is None:
        return "NULL"
    return "(const char *const []) { " + "".join(
        f"{c_string(name)}, " for name in names) + "NULL }"


def c_table(kind: str, name: str, entries: list[dict[str, str]]) -> str:
    """An array of @kind ending with an empty entry."""
    lines = [f"static const {kind} {name}[] = {{"]
    for entry in entries:
        lines += ["    {", *(f"    .{key} = {value},"
                             for key, value in entry.items()), "    },"]
    return "\n".join([*lines, "    { }", "};"])


def machine_entry(machine: dict) -> dict[str, str]:
    describe = {key: value for key, value in machine.items()
                if key not in ("target", "builds")}
    return {"name": c_string(machine["name"]),
            "target": c_string(machine["target"]),
            "builds": c_names(machine.get("builds")),
            "modules": c_names(machine.get("modules")),
            "describe": c_json(describe)}


def build_entry(name: str, record: dict) -> dict[str, str]:
    return {"name": c_string(name), "build": c_json(record["build"]),
            "parts": c_json(record["parts"]) if "parts" in record else "NULL"}


def module_entry(name: str, module: dict) -> dict[str, str]:
    records = "".join(f"{c_json(record)},\n    "
                      for record in module["records"])
    return {"name": c_string(name), "root": c_string(module["root"]),
            "type": c_json(module["type"]),
            "records": f"(const char *const []) {{ {records}NULL }}"}


def render(data: dict) -> str:
    return "\n".join([
        c_table("SGIMachineEntry", "sgi_machine_table",
                [machine_entry(machine) for machine in data["machines"]]),
        c_table("SGIBuildEntry", "sgi_build_table",
                [build_entry(*item) for item in data["builds"].items()]),
        c_table("SGIModuleEntry", "sgi_module_table",
                [module_entry(*item) for item in data["modules"].items()]),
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
        read = [*sorted((opts.tree / catalogue.CATALOGUE_DIR).rglob("*.json")),
                catalogue.__file__]
        opts.depfile.write_text(
            f"{opts.output}: {' '.join(map(str, read))}\n", encoding="utf-8")


if __name__ == "__main__":
    main()
