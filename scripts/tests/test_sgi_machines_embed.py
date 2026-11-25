# SPDX-License-Identifier: BSD-3-Clause
"""The embedded catalogue pieces hold exactly the catalogue they split."""
import codecs
import json
import pathlib
import re
import subprocess
import sys
import unittest

KINDS = (("topology", "topologies"), ("offering", "offerings"))
ROOT = pathlib.Path(__file__).resolve().parents[2]
CATALOGUE = ROOT / "hw/mips/sgi/sgi-machines.json"


def embedded_strings(source):
    """Each declaration's JSON strings, by name: one per record of an array."""
    found = {}
    for decl in source.split("\nstatic ")[1:]:
        name = re.search(r"(\w+)\[\]", decl).group(1)
        records, parts = [], []
        for line in decl.splitlines()[1:]:
            literal = re.fullmatch(r'\s*"(.*)"([,;]?)', line)
            if not literal:
                continue
            parts.append(codecs.decode(literal[1], "unicode_escape"))
            if literal[2]:
                records.append("".join(parts))
                parts = []
        if parts:
            records.append("".join(parts))
        found[name] = records
    return found


class EmbedTests(unittest.TestCase):
    def setUp(self):
        out = subprocess.run(
            [sys.executable, str(ROOT / "scripts/sgi-machines-embed.py"),
             str(CATALOGUE)], check=True, capture_output=True, text=True)
        # The first declaration follows no newline.
        self.strings = embedded_strings("\n" + out.stdout)
        self.catalogue = json.loads(CATALOGUE.read_bytes())

    def test_pieces_rebuild_the_catalogue(self):
        got = json.loads(self.strings["sgi_machines_head"][0])
        for kind, key in KINDS:
            got[key] = [json.loads(r) for r in self.strings[f"sgi_{kind}_json"]]
        self.assertEqual(got, self.catalogue)

    def test_summaries_match_their_records(self):
        for kind, key in KINDS:
            summaries = json.loads(
                self.strings[f"sgi_{kind}_summaries_json"][0])
            records = self.catalogue[key]
            self.assertEqual(len(summaries), len(records))
            for summary, record in zip(summaries, records):
                self.assertTrue(summary.items() <= record.items())
                self.assertIn("product", summary)


if __name__ == "__main__":
    unittest.main()
