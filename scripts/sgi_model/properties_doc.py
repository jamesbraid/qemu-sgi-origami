# SPDX-License-Identifier: BSD-3-Clause

"""Render the catalogue's properties as the manual's properties page.

The catalogue (hw/mips/sgi/catalogue) lists, for every topology and
processor, the properties a launch may give as NAME[.KEY]=VALUE. This
renders them as docs/system/mips/sgi/properties.rst, one table per machine
type, so a reader of the manual can find what a machine takes without the
catalogue. The page is checked in;
scripts/tests/test_sgi_model_properties_doc.py fails when it is stale.

    python3 scripts/sgi_model/properties_doc.py [--check]
"""

from __future__ import annotations

import argparse
import pathlib
import sys

try:
    from . import catalogue
    from .properties import DEFAULT_BASIS
except ImportError:         # run as a script
    sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
    from sgi_model import catalogue
    from sgi_model.properties import DEFAULT_BASIS

ROOT = pathlib.Path(__file__).resolve().parents[2]
OUTPUT = ROOT / "docs/system/mips/sgi/properties.rst"


def _target(definition: dict) -> str:
    target = definition["target"]
    if target["kind"] == "serial-lines":
        return "the serial lines that name it"
    text = {"machine": "-M", "global": "-global", "cpu": "-cpu"}[
        target["kind"]]
    prop = target["property"]
    if target.get("device"):
        prop = f"{target['device']}.{prop}"
    return f"{text} ``{prop}``"


def _slots(item: dict) -> str:
    slots = item.get("slots")
    if not slots:
        return "none"
    keys = slots["keys"]
    shown = ", ".join(keys) if len(keys) <= 6 else (
        ", ".join(keys[:3]) + f", ... {keys[-1]}")
    return f"{slots['scope']}: {shown}"


def _default(item: dict) -> str:
    if "default" not in item:
        return "required" if item["required"] else "none"
    text = f"``{item['default']}``"
    if item.get("default-provenance"):
        text += f" ({item['default-provenance']})"
    return text


def _uses(cat: dict, topology: dict) -> list[dict]:
    """What @topology takes with its default processor, in the order the
    properties are defined."""
    order = [d["name"] for d in cat["properties"]]
    processor = next(p for p in topology["processors"] if p["default"])
    return sorted(topology["properties"] + processor.get("properties", []),
                  key=lambda use: order.index(use["name"]))


def render(cat: dict) -> str:
    definitions = {d["name"]: d for d in cat["properties"]}
    out = [
        ".. SPDX-License-Identifier: BSD-3-Clause",
        "",
        ".. This page is generated from hw/mips/sgi/catalogue by",
        "   scripts/sgi_model/properties_doc.py. Edit the generator, not this",
        "   page.",
        "",
        ".. _sgi-properties:",
        "",
        "Machine properties",
        "==================",
        "",
        "A launch gives a machine input as ``NAME[.KEY]=VALUE``. Each",
        "machine type's tables list the properties it takes: the kind of",
        "value, the keys of a property given once per slot, the QEMU option",
        "the value sets, and the default, with the mark of how well the",
        "default is known (see `Where the defaults come from`_). A property",
        "with no default and no mark is optional; one marked required must",
        "be given. Where topologies of a machine type take a property under",
        "other keys (the Origin 300's chassis count, say), the keys shown",
        "are those of its first topology, with its default processor.",
        "",
    ]
    for machine in sorted(cat["machines"], key=lambda m: m["name"]):
        name = machine["name"]
        out += [f"``{name}``", "-" * (len(name) + 4), ""]
        boards = _boards(cat, machine)
        if len(boards) > 1:
            out += [f"The boards of ``{name}`` take different properties, "
                    "and ``-cpu`` picks the board. A property another board "
                    "lists is refused on this one, with a message that "
                    "names the board.", ""]
            for board in boards:
                part = board["processors"][0]["cpu-type"]
                lead = f"With ``-cpu {part}`` (topology ``{board['name']}``)"
                uses = _uses(cat, board)
                if not uses:
                    out += [f"{lead}, ``{name}`` takes no properties.", ""]
                    continue
                out += [lead + ":", ""] + _table(uses, definitions)
                out += _groups(board) + [""]
            continue
        uses = _uses(cat, boards[0])
        if not uses:
            out += [f"``{name}`` takes no properties.", ""]
            continue
        out += _table(uses, definitions)
        out += _serial_line_properties(cat, machine, definitions)
        out += _groups(boards[0]) + [""]
    out += _basis_section(cat)
    return "\n".join(out).rstrip("\n") + "\n"


def _boards(cat: dict, machine: dict) -> list[dict]:
    """The first topology of each board generation @machine is built on."""
    first: dict[str, dict] = {}
    for name in machine["topologies"]:
        record = cat["topologies"][name]
        first.setdefault(record["build"]["generation"], record["describe"])
    return list(first.values())


def _table(uses: list[dict], definitions: dict) -> list[str]:
    out = [".. list-table::", "   :header-rows: 1", "",
           "   * - Property", "     - Kind", "     - Slots",
           "     - Applied as", "     - Default"]
    for item in uses:
        definition = definitions[item["name"]]
        kind = definition["kind"]
        if "values" in item or kind == "enum":
            kind += " (" + ", ".join(
                item.get("values", definition.get("values"))) + ")"
        out += [f"   * - ``{item['name']}``", f"     - {kind}",
                f"     - {_slots(item)}",
                f"     - {_target(definition)}",
                f"     - {_default(item)}"]
    return out


def _groups(topology: dict) -> list[str]:
    """The sentences naming @topology's property groups, if it has any."""
    out = []
    for group in topology.get("property-groups", []):
        members = ", ".join(f"``{m}``" for m in group["members"])
        out += [f"Group ``{group['name']}``: {group['rule']} of {members}."]
    return [""] + out if out else out


def _serial_line_properties(cat: dict, machine: dict,
                            definitions: dict) -> list[str]:
    """Which topologies of @machine take a property that turns on serial
    lines, with the default each has. The table above shows the first
    topology only, and these defaults differ by topology."""
    found: dict[str, dict[str, set[str]]] = {}
    for topology in machine["topologies"]:
        for item in cat["topologies"][topology]["describe"]["properties"]:
            if definitions[item["name"]]["target"]["kind"] == "serial-lines":
                found.setdefault(item["name"], {}).setdefault(
                    _default(item), set()).add(topology)
    out = []
    for name, by_default in sorted(found.items()):
        parts = [f"{', '.join(f'``{t}``' for t in sorted(topologies))} "
                 f"default {default}"
                 for default, topologies in sorted(by_default.items())]
        out += ["", f"The topologies that take ``{name}`` are "
                + "; ".join(parts) + "."]
    return out


def _basis_section(cat: dict) -> list[str]:
    """Each defaulted property's marks and where its value is read from."""
    marks: dict[str, set[str]] = {}
    for record in cat["topologies"].values():
        topology = record["describe"]
        for item in topology["properties"] + [
                use for p in topology["processors"]
                for use in p.get("properties", [])]:
            if "default" in item:
                marks.setdefault(item["name"], set()).add(
                    item["default-provenance"])
    out = ["Where the defaults come from", "-" * 28, "",
           "Every default carries the mark the manual gives the fact:",
           "``established``, ``inferred`` or ``approximated``. The generator",
           "refuses a default whose basis is not written down, so a launch",
           "tool never shows a value with nothing behind it.", "",
           ".. list-table::", "   :header-rows: 1", "",
           "   * - Property", "     - Marks",
           "     - Where the value is read from"]
    for name in sorted(marks):
        out += [f"   * - ``{name}``",
                f"     - {', '.join(sorted(marks[name]))}",
                f"     - {DEFAULT_BASIS[name]}"]
    return out + [""]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true",
                        help="fail if the checked-in page is stale")
    args = parser.parse_args()
    text = render(catalogue.load(ROOT))
    if args.check:
        if not OUTPUT.exists() or OUTPUT.read_text() != text:
            print(f"{OUTPUT.relative_to(ROOT)} is stale; run {__file__}",
                  file=sys.stderr)
            return 1
        return 0
    OUTPUT.write_text(text)
    print(OUTPUT.relative_to(ROOT))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
