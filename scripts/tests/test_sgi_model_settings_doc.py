# SPDX-License-Identifier: BSD-3-Clause

#!/usr/bin/env python3
"""Keep the generated SGI settings page in step with the catalogue."""

import json
import pathlib
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from sgi_model import settings_doc
from sgi_model.model_qemu import render_qemu_inputs


class SettingsPageTests(unittest.TestCase):
    def test_checked_in_page_matches_the_catalogue(self):
        self.assertEqual(
            settings_doc.OUTPUT.read_text(),
            settings_doc.render(json.loads(
                settings_doc.CATALOGUE.read_text())),
            "run scripts/sgi_model/settings_doc.py to regenerate the page")

    def test_checked_in_catalogue_is_the_generated_one(self):
        generated = render_qemu_inputs(ROOT / "hw/mips/sgi/models")
        self.assertEqual(settings_doc.CATALOGUE.read_text(),
                         generated["hw/mips/sgi/sgi-machines.json"])

    def test_every_product_has_a_table(self):
        catalogue = json.loads(settings_doc.CATALOGUE.read_text())
        page = settings_doc.OUTPUT.read_text()
        for product in {o["product"] for o in catalogue["offerings"]}:
            with self.subTest(product=product):
                self.assertIn(f"``{product}``\n", page)

    def test_an_offering_may_narrow_the_values_of_a_slotted_plain_setting(self):
        definition = {"name": "l1-type-code", "kind": "integer",
                      "target": {"kind": "machine", "property": "l1-type-code",
                                 "form": "plain"}}
        entry = {"name": "l1-type-code", "required": True,
                 "values": ["94", "98", "108"],
                 "slots": {"scope": "board", "keys": ["1"], "labels": ["x"]}}
        page = settings_doc.render({
            "setting-definitions": [definition], "references": [],
            "offerings": [{"product": "demo", "settings": [entry],
                           "setting-groups": [], "serial-lines": []}]})
        self.assertIn("     - integer (94, 98, 108)\n     - board: 1\n", page)

    def test_indigo_boards_get_their_own_tables(self):
        catalogue = json.loads(settings_doc.CATALOGUE.read_text())
        page = settings_doc.render(catalogue)
        section = page.split("``indigo``\n")[1].split("\n``magnum``")[0]
        self.assertIn("With ``-cpu R4000`` (topology ``indigo-ip20``), "
                      "``indigo`` takes no settings.", section)
        self.assertIn("With ``-cpu R3000A`` (topology ``indigo-ip12``):",
                      section)
        self.assertIn("``aud1``", section.split("R3000A")[1])
        self.assertNotIn("``aud1``", section.split("R3000A")[0])

    def test_boards_with_different_settings_get_their_own_tables(self):
        definition = {"name": "fancy", "kind": "bool",
                      "target": {"kind": "machine", "property": "fancy",
                                 "form": "plain"}}
        entry = {"name": "fancy", "required": False}

        def offering(topology, part, settings):
            return {"product": "demo", "topology": topology,
                    "processor": {"part": part}, "settings": settings,
                    "setting-groups": [], "serial-lines": []}

        page = settings_doc.render({
            "setting-definitions": [definition], "references": [],
            "topologies": [{"name": "demo-a", "generation": "A"},
                           {"name": "demo-b", "generation": "B"}],
            "offerings": [offering("demo-a", "P1", []),
                          offering("demo-b", "P2", [entry])]})
        self.assertIn("With ``-cpu P1`` (topology ``demo-a``), ``demo`` "
                      "takes no settings.", page)
        self.assertIn("With ``-cpu P2`` (topology ``demo-b``):", page)
        self.assertIn("``fancy``", page.split("P2")[1])
        self.assertNotIn("``fancy``", page.split("P2")[0])

    def test_definitions_name_real_kinds_and_forms(self):
        catalogue = json.loads(settings_doc.CATALOGUE.read_text())
        names = [d["name"] for d in catalogue["setting-definitions"]]
        self.assertEqual(len(names), len(set(names)))
        for d in catalogue["setting-definitions"]:
            with self.subTest(setting=d["name"]):
                self.assertRegex(d["name"], r"^[a-z][a-z0-9-]*$")
                if d["kind"] == "enum":
                    self.assertTrue(d["values"])
                if d["target"]["kind"] == "global":
                    self.assertIn("device", d["target"])


if __name__ == "__main__":
    unittest.main()
