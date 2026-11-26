# SPDX-License-Identifier: BSD-3-Clause
"""What a C-brick accepts: whole DIMM-pair fills and one or two PIMMs."""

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
    512: [256], 1024: [512], 1536: [512, 256], 2048: [512, 512],
    4096: [512, 512, 512, 512], 5120: [1024, 512, 512, 512],
    8192: [1024, 1024, 1024, 1024],
}


class CBrickMemoryTests(unittest.TestCase):
    layouts = dimm_pair_layouts([256, 512, 1024], 4, 2)

    def test_fills_follow_the_pair_rule(self):
        for total, pairs in FILLS.items():
            self.assertEqual(self.layouts[total], pairs, total)

    def test_one_and_a_half_gib_pair_does_not_exist(self):
        self.assertNotIn(7680, self.layouts)
        self.assertEqual(len(self.layouts), 15)

    def test_catalogue_offers_every_fill_on_the_origin_3200(self):
        offerings = [item for item in json.loads(CATALOGUE.read_text())[
            "offerings"] if item["topology"] == "origin3200"]
        self.assertTrue(offerings)
        for item in offerings:
            self.assertEqual(item["memory-per-node-mib"]["accepted"],
                             list(self.layouts))
            self.assertEqual(item["memory-per-node-mib"]["default"], 4096)


class CBrickProcessorTests(unittest.TestCase):
    def test_origin_3200_offers_two_and_four_processor_c_bricks(self):
        offerings = [item for item in json.loads(CATALOGUE.read_text())[
            "offerings"] if item["topology"] == "origin3200"]
        self.assertEqual(sorted({tuple(item["cpus-per-node"])
                                 for item in offerings}),
                         [(2, 2), (4, 2), (4, 4)])
        for item in offerings:
            self.assertEqual(item["memory-per-node-mib"]["default"], 4096)


if __name__ == "__main__":
    unittest.main()
