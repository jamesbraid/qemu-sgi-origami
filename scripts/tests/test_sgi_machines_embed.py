# SPDX-License-Identifier: BSD-3-Clause
"""The embedded tables hold exactly the catalogue they are made from."""
import ast
import json
import pathlib
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from sgi_model import catalogue

STRING = r'"(?:[^"\\]|\\.)*"'


def tables(source):
    """Each table's fields: C strings joined, everything else as spelled."""
    found = {}
    for name, body in re.findall(
            r"^static const \w+ (\w+)(?:\[\])? =(.*?);$", source,
            re.MULTILINE | re.DOTALL):
        found[name] = [
            {field: c_text(value) for field, value in re.findall(
                rf"\.(\w+) = ((?:{STRING}\s*)+|\([^{{]*{{(?:{STRING}|[^}}])*}}|[\w-]+)",
                entry, re.DOTALL)}
            for entry in re.split(r"^    {", body, flags=re.MULTILINE)[1:]
        ] or c_text(body)
    return found


def c_text(value):
    if value.lstrip().startswith("("):
        return [c_text(part)
                for part in re.findall(rf"(?:{STRING}\s*)+", value)]
    parts = re.findall(STRING, value)
    return "".join(map(ast.literal_eval, parts)) if parts else value.strip()


class EmbedTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with tempfile.TemporaryDirectory() as tmp:
            out = pathlib.Path(tmp, "machines.c.inc")
            dep = pathlib.Path(tmp, "machines.d")
            subprocess.run(
                [sys.executable, str(ROOT / "scripts/sgi-machines-embed.py"),
                 str(ROOT), str(out), "--depfile", str(dep)], check=True)
            cls.tables = tables(out.read_text(encoding="ascii"))
            cls.depfile = dep.read_text(encoding="utf-8")
        cls.catalogue = catalogue.load(ROOT)

    def test_every_fixed_configuration_is_embedded(self):
        self.assertEqual(
            {row["name"]: {key: json.loads(row[key])
                           for key in ("build", "parts") if row[key] != "NULL"}
             for row in self.tables["sgi_build_table"][:-1]},
            self.catalogue["builds"])

    def test_every_module_type_is_embedded(self):
        self.assertEqual(
            {row["name"]: {"root": row["root"],
                           "type": json.loads(row["type"]),
                           "records": [json.loads(record)
                                       for record in row["records"]]}
             for row in self.tables["sgi_module_table"][:-1]},
            self.catalogue["modules"])

    def test_machines_name_what_they_are_made_of(self):
        def names(row, key):
            return {} if row[key] == "NULL" else {key: row[key]}

        self.assertEqual(
            [{**json.loads(row["describe"]), "target": row["target"],
              **names(row, "builds")}
             for row in self.tables["sgi_machine_table"][:-1]],
            self.catalogue["machines"])
        self.assertEqual(
            [names(row, "modules")
             for row in self.tables["sgi_machine_table"][:-1]],
            [{key: machine[key] for key in ("modules",) if key in machine}
             for machine in self.catalogue["machines"]])

    def test_the_property_table_is_embedded(self):
        self.assertEqual(json.loads(self.tables["sgi_properties_json"]),
                         self.catalogue["properties"])

    def test_the_depfile_names_every_data_file(self):
        for path in (ROOT / catalogue.CATALOGUE_DIR).rglob("*.json"):
            self.assertIn(str(path), self.depfile)


if __name__ == "__main__":
    unittest.main()
