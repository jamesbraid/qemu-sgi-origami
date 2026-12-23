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
                rf"\.(\w+) = ((?:{STRING}\s*)+|\([^{{]*{{.*?}}|[\w-]+)",
                entry, re.DOTALL)}
            for entry in re.split(r"^    {", body, flags=re.MULTILINE)[1:]
        ] or c_text(body)
    return found


def c_text(value):
    parts = re.findall(STRING, value)
    if value.lstrip().startswith("("):
        return [ast.literal_eval(part) for part in parts]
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

    def test_every_topology_keeps_both_records(self):
        got = {row["name"]: {"describe": json.loads(row["describe"]),
                             "build": json.loads(row["build"])}
               for row in self.tables["sgi_topology_table"][:-1]}
        self.assertEqual(got, self.catalogue["topologies"])

    def test_machines_and_their_topologies_are_listed(self):
        got = [(row["name"], row["target"],
                None if row["default_topology"] == "NULL"
                else row["default_topology"])
               for row in self.tables["sgi_machine_table"][:-1]]
        self.assertEqual(got, [
            (m["name"], m["target"], m.get("default-topology"))
            for m in self.catalogue["machines"]])
        self.assertEqual(
            [(row["machine"], row["name"])
             for row in self.tables["sgi_topology_table"][:-1]],
            [(m["name"], name) for m in self.catalogue["machines"]
             for name in m["topologies"]])

    def test_class_set_up_facts_match_the_description(self):
        for row in self.tables["sgi_topology_table"][:-1]:
            describe = self.catalogue["topologies"][row["name"]]["describe"]
            cpus = [sum(p) for p in describe["populations"]]
            self.assertEqual(
                (row["min_cpus"], row["max_cpus"], row["stores"]),
                (str(min(cpus)), str(max(cpus)),
                 [s["name"] for s in describe["stores"]]), row["name"])

    def test_the_property_table_is_embedded(self):
        self.assertEqual(json.loads(self.tables["sgi_properties_json"]),
                         self.catalogue["properties"])

    def test_the_depfile_names_every_data_file(self):
        for path in (ROOT / catalogue.CATALOGUE_DIR).glob("*.json"):
            self.assertIn(str(path), self.depfile)


if __name__ == "__main__":
    unittest.main()
