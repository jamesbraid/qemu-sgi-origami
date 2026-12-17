# SPDX-License-Identifier: BSD-3-Clause
"""The fixed Indigo R3000 product starts the stock PROM through -bios."""
import copy
import json
import pathlib
import sys
import unittest
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from sgi_model.model_compile import CompileError, compile_model
from sgi_model.model_qemu import render_qemu_inputs
from sgi_model.model_validation import load_checked_system_model, schema
MODELS = pathlib.Path(__file__).resolve().parents[2] / "hw/mips/sgi/models"
CATALOGUE = "hw/mips/sgi/sgi-machines.json"


class IP12CatalogueTests(unittest.TestCase):
    def model(self):
        return load_checked_system_model(MODELS / "indigo.yaml",
                                         model_schema=schema(MODELS),
                                         variant="ip12")

    def test_fixed_product(self):
        topology = compile_model(self.model())
        self.assertEqual(topology["generation"], "IP12")
        node = topology["nodes"][0]
        self.assertEqual(node["asic_kind"], "PIC1")
        self.assertEqual(node["cpu_slots"][0]["assembly"]["kind"], "R3000A")
        self.assertEqual(node["cpu_slots"][0]["assembly"]["cache_mib"], 0)
        self.assertEqual(node["flash"]["size"], 262144)

    def test_accepted_memory_is_at_most_three_banks(self):
        accepted = compile_model(self.model())["nodes"][0][
            "accepted_memory_mib"]
        self.assertEqual(accepted[:6], [4, 8, 12, 16, 20, 24])
        self.assertEqual(accepted[-1], 96)
        self.assertIn(80, accepted)
        # 60 MiB is 32 + 16 + 8 + 4: four banks.
        self.assertNotIn(60, accepted)
        self.assertNotIn(100, accepted)

    def test_offering(self):
        catalogue = json.loads(render_qemu_inputs(MODELS)[CATALOGUE])
        offerings = [o for o in catalogue["offerings"]
                     if o["topology"] == "indigo-ip12"]
        self.assertEqual([(o["id"], o["smp"]) for o in offerings],
                         [("indigo-ip12.1", 1)])
        offering = offerings[0]
        self.assertEqual(offering["target"], "mips64")
        self.assertEqual(offering["product"], "indigo")
        self.assertEqual(offering["machine-options"],
                         "indigo,topology=indigo-ip12")
        self.assertEqual(offering["default-cpu-model"], "R3000A")
        self.assertEqual(offering["launch-recipe"], "ip12")
        # The PROM's speed test needs counted time, as the R4000 board's.
        self.assertEqual(offering["clock"], {
            "default-icount-shift": 5, "default-icount-sleep": True,
            "icount-shifts": [5], "icount-off": True, "default-rtc": "vm",
            "rtc": ["vm"], "vm-needs-icount": False})
        self.assertEqual(offering["memory-per-node-mib"]["default"], 32)
        self.assertEqual(offering["firmware"], {
            "argument": "-bios", "kind": "ip12-prom", "per-node-flash": False,
            "asset": "assets/firmware/ip12prom-4.0.1c/ip12prom.bin",
            "size": 262144,
            "sha256": "00b9565112db09e5d5d8a9592152bdf5"
                      "bd9207dcc1986dc807e0d3b802754c01"})
        self.assertEqual(offering["storage"], [
            {"name": "nvram0", "size": 256, "read-only": False,
             "initial": "zero"}])
        self.assertEqual(offering["init-inputs"], [])
        self.assertEqual([line["name"] for line in offering["serial-lines"]],
                         ["serial-1", "serial-2"])
        # The PROM reads an install CD only in 512-byte blocks.
        self.assertEqual(offering["scsi-adapters"], [
            {"type": "scsi", "bus": "scsi.0", "targets": [1, 2, 3, 4, 5, 6, 7],
             "boot-target": 1, "cdrom-block-size": 512}])
        [network] = offering["networks"]
        self.assertEqual((network["kind"], network["nic-model"]),
                         ("seeq8003-ethernet", "seeq8003"))
        for field in ("resources", "setting-groups"):
            self.assertEqual(offering[field], [])
        self.assertEqual(offering["settings"], [
            {"name": "aud1", "default": "off",
             "default-provenance": "approximated", "required": False}])

    def test_graphics_has_two_head_slots(self):
        topology = next(
            t for t in json.loads(render_qemu_inputs(MODELS)[CATALOGUE])[
                "topologies"] if t["name"] == "indigo-ip12")
        graphics = topology["graphics"]
        self.assertEqual((graphics["max-pipes"], graphics["headless"]),
                         (2, True))
        self.assertEqual(
            [(slot["name"], slot["placement"],
              [(f["family"], [p["product"] for p in f["products"]])
               for f in slot["families"]], "default" in slot)
             for slot in graphics["slots"]],
            [("head-0", [{"name": "slot", "value": "head-0"}],
              [("lg1", ["entry"]),
               ("gr2", ["xs24", "xz", "elan", "xs"])], False),
             ("head-1", [{"name": "slot", "value": "head-1"}],
              [("lg1", ["entry"])], False)])

    def test_one_product_two_boards(self):
        catalogue = json.loads(render_qemu_inputs(MODELS)[CATALOGUE])
        rows = [(o["product"], o["topology"], o["default-topology"],
                 o["machine-options"], o["default-cpu-model"],
                 o["launch-recipe"])
                for o in catalogue["offerings"] if o["product"] == "indigo"]
        # The IP20 board is the default; the IP12 board names its topology.
        self.assertEqual(rows, [
            ("indigo", "indigo-ip20", "indigo-ip20", "indigo", "R4000",
             "ip20"),
            ("indigo", "indigo-ip12", "indigo-ip20",
             "indigo,topology=indigo-ip12", "R3000A", "ip12")])
        self.assertFalse([o for o in catalogue["offerings"]
                          if o["product"].startswith("indigo-")])

    def test_fixed_inventory_and_population_are_required(self):
        for identifier in ("pic1", "hpc1", "int2", "scc", "rtc", "scsi",
                           "cpu0"):
            model = self.model()
            model["components"] = [c for c in model["components"]
                                   if c["id"] != identifier]
            with self.subTest(component=identifier), \
                    self.assertRaises(CompileError):
                compile_model(model)
        model = copy.deepcopy(self.model())
        model["composition"]["population"]["cpus_per_node"] = [2]
        with self.assertRaises(CompileError):
            compile_model(model)


if __name__ == "__main__":
    unittest.main()
