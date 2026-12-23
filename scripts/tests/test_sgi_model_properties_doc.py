# SPDX-License-Identifier: BSD-3-Clause

#!/usr/bin/env python3
"""Keep the generated SGI properties page in step with the definitions."""

import pathlib
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from sgi_model import catalogue, properties_doc

CATALOGUE = catalogue.load(ROOT)


class PropertiesPageTests(unittest.TestCase):
    def test_checked_in_page_is_current(self):
        self.assertEqual(
            properties_doc.OUTPUT.read_text(),
            properties_doc.render(CATALOGUE),
            "run scripts/sgi_model/properties_doc.py to regenerate the page")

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
