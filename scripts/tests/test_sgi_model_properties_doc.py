# SPDX-License-Identifier: BSD-3-Clause

#!/usr/bin/env python3
"""Keep the generated SGI properties page in step with the catalogue."""

import pathlib
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from sgi_model import catalogue, properties_doc

CATALOGUE = catalogue.load(ROOT)


def demo(properties, *topologies):
    """A catalogue of one machine, ``demo``, whose topologies each have one
    processor: (name, CPU type, properties)."""
    return {
        "properties": properties,
        "machines": [{"name": "demo",
                      "topologies": [name for name, _, _ in topologies]}],
        "topologies": {name: {
            "describe": {"name": name, "properties": uses,
                         "processors": [{"cpu-type": cpu, "default": True}]},
            "build": {"generation": name},
        } for name, cpu, uses in topologies}}


class PropertiesPageTests(unittest.TestCase):
    def test_checked_in_page_matches_the_catalogue(self):
        self.assertEqual(
            properties_doc.OUTPUT.read_text(),
            properties_doc.render(CATALOGUE),
            "run scripts/sgi_model/properties_doc.py to regenerate the page")

    def test_every_machine_has_a_table(self):
        page = properties_doc.OUTPUT.read_text()
        for machine in CATALOGUE["machines"]:
            with self.subTest(machine=machine["name"]):
                self.assertIn(f"``{machine['name']}``\n", page)

    def test_a_topology_may_narrow_the_values_of_a_slotted_property(self):
        definition = {"name": "l1-type-code", "kind": "integer",
                      "target": {"kind": "machine", "property": "l1-type-code",
                                 "form": "plain"}}
        entry = {"name": "l1-type-code", "required": True,
                 "values": ["94", "98", "108"],
                 "slots": {"scope": "board", "keys": ["1"], "labels": ["x"]}}
        page = properties_doc.render(demo([definition], ("t", "P", [entry])))
        self.assertIn("     - integer (94, 98, 108)\n     - board: 1\n", page)

    def test_indigo_boards_get_their_own_tables(self):
        page = properties_doc.render(CATALOGUE)
        section = page.split("``indigo``\n")[1].split("\n``magnum``")[0]
        self.assertIn("With ``-cpu R4000`` (topology ``indigo-ip20``), "
                      "``indigo`` takes no properties.", section)
        self.assertIn("With ``-cpu R3000A`` (topology ``indigo-ip12``):",
                      section)
        self.assertIn("``aud1``", section.split("R3000A")[1])
        self.assertNotIn("``aud1``", section.split("R3000A")[0])

    def test_boards_with_different_properties_get_their_own_tables(self):
        definition = {"name": "fancy", "kind": "boolean",
                      "target": {"kind": "machine", "property": "fancy",
                                 "form": "plain"}}
        page = properties_doc.render(demo(
            [definition], ("demo-a", "P1", []),
            ("demo-b", "P2", [{"name": "fancy", "required": False}])))
        self.assertIn("With ``-cpu P1`` (topology ``demo-a``), ``demo`` "
                      "takes no properties.", page)
        self.assertIn("With ``-cpu P2`` (topology ``demo-b``):", page)
        self.assertIn("``fancy``", page.split("P2")[1])
        self.assertNotIn("``fancy``", page.split("P2")[0])

    def test_definitions_name_real_kinds_and_forms(self):
        names = [d["name"] for d in CATALOGUE["properties"]]
        self.assertEqual(len(names), len(set(names)))
        for d in CATALOGUE["properties"]:
            with self.subTest(property=d["name"]):
                self.assertRegex(d["name"], r"^[a-z][a-z0-9-]*$")
                if d["kind"] == "enum":
                    self.assertTrue(d["values"])
                if d["target"]["kind"] == "global":
                    self.assertIn("device", d["target"])


if __name__ == "__main__":
    unittest.main()
