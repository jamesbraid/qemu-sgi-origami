# SPDX-License-Identifier: BSD-3-Clause
"""The per-node memory an Origin 3900 node board accepts: DIMM-pair fills."""

import json
import pathlib
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from sgi_model.model_compile import dimm_pair_layouts

CATALOGUE = ROOT / "hw/mips/sgi/sgi-machines.json"

# Bank size of each fitted pair, pair 0 first. tests/qtest/
# sn1-cross-node-test.c checks the same fills against the machine.
FILLS = {
    1024: [512], 2048: [512, 512], 3072: [512, 512, 512],
    4096: [512, 512, 512, 512], 5120: [1024, 512, 512, 512],
    6144: [1024, 1024, 512, 512], 7168: [1024, 1024, 1024, 512],
    8192: [1024, 1024, 1024, 1024],
}
CX_TOPOLOGIES = {"origin3900-ip53", "origin3900-ip59", "origin3900-memory-node"
                 } | {f"origin3900-{n}cx" for n in range(4, 33, 2)}


class CxBrickMemoryTests(unittest.TestCase):
    layouts = dimm_pair_layouts([512, 1024], 4, 2)

    def test_fills_follow_the_pair_rule(self):
        self.assertEqual(self.layouts, FILLS)

    def test_no_256_mib_dimm_and_no_half_gib_node(self):
        self.assertNotIn(512, self.layouts)
        self.assertTrue(all(size in (512, 1024)
                            for banks in self.layouts.values()
                            for size in banks))

    def test_catalogue_offers_every_fill_and_keeps_the_default(self):
        offerings = [item for item in json.loads(CATALOGUE.read_text())[
            "offerings"] if item["topology"] in CX_TOPOLOGIES]
        self.assertEqual({item["topology"] for item in offerings},
                         CX_TOPOLOGIES)
        for item in offerings:
            self.assertEqual(item["memory-per-node-mib"]["accepted"],
                             list(self.layouts), item["topology"])
            self.assertEqual(item["memory-per-node-mib"]["default"], 2048,
                             item["topology"])


if __name__ == "__main__":
    unittest.main()
