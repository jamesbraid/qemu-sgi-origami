#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Emit hw/mips/sgi/sgi-machines.json as C strings that parse in pieces.

Every topology and offering becomes its own compact JSON string, so a
reader parses only the records it needs. A summary array beside each list
holds the few members machine class set-up reads from every record. The
result goes to standard output.
"""

import argparse
import json
import sys

# The members machine class set-up reads from every record, before it knows
# which one the machine builds: sgi-machines.c's summary loaders read them.
TOPOLOGY_SUMMARY = ("name", "product", "machine-default", "node-populations")
OFFERING_SUMMARY = ("product", "topology", "nodes", "default-topology", "smp",
                    "storage", "launch-recipe")

# Printable ASCII passes through, apart from the two characters a C string
# literal gives meaning to.
_LITERAL = {b: chr(b) for b in range(0x20, 0x7f)}
_LITERAL[ord('"')] = '\\"'
_LITERAL[ord("\\")] = "\\\\"

# Characters per source line: adjacent literals concatenate, so a record that
# is one line of JSON still reads as source.
_CHUNK = 100


def compact(value) -> str:
    return json.dumps(value, separators=(",", ":"))


def c_literal(text: str) -> str:
    """Spell ASCII JSON text as adjacent C string literals."""
    chunks = [text[i:i + _CHUNK] for i in range(0, len(text), _CHUNK)]
    return "\n".join(
        '    "' + "".join(_LITERAL[ord(c)] for c in chunk) + '"'
        for chunk in chunks)


def render(catalogue: dict) -> str:
    topologies = catalogue.pop("topologies")
    offerings = catalogue.pop("offerings")
    out = ["static const char sgi_machines_head[] =\n"
           f"{c_literal(compact(catalogue))};\n"]
    for kind, records, members in (("topology", topologies, TOPOLOGY_SUMMARY),
                                   ("offering", offerings, OFFERING_SUMMARY)):
        summaries = [{k: r[k] for k in members if k in r} for r in records]
        body = ",\n".join(c_literal(compact(r)) for r in records)
        out.append(f"static const char sgi_{kind}_summaries_json[] =\n"
                   f"{c_literal(compact(summaries))};\n"
                   f"static const char *const sgi_{kind}_json[] = {{\n"
                   f"{body}\n}};\n")
    return "\n".join(out)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("json", help="the catalogue file to embed")
    opts = parser.parse_args()

    with open(opts.json, "rb") as src:
        text = render(json.load(src))
    sys.stdout.buffer.write(text.encode("ascii"))


if __name__ == "__main__":
    main()
