# SPDX-License-Identifier: BSD-3-Clause
"""The fixed Indigo R4000 product starts the stock PROM through -bios."""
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


class IP20CatalogueTests(unittest.TestCase):
    def model(self):
        return load_checked_system_model(MODELS / "indigo.yaml",
                                         model_schema=schema(MODELS))

    def test_fixed_product(self):
        topology = compile_model(self.model())
        self.assertEqual(topology["generation"], "IP20")
        node = topology["nodes"][0]
        self.assertEqual(node["asic_kind"], "MC")
        self.assertEqual(len(node["cpu_slots"]), 1)
        self.assertEqual(node["cpu_slots"][0]["assembly"]["kind"], "R4000")
        self.assertEqual(node["accepted_memory_mib"], [4, 8, 16, 32, 64, 128])
        self.assertEqual(node["flash"]["size"], 524288)

    def test_offering(self):
        catalogue = json.loads(
            render_qemu_inputs(MODELS)["hw/mips/sgi/sgi-machines.json"])
        offerings = [o for o in catalogue["offerings"]
                     if o["topology"] == "indigo-ip20"]
        self.assertEqual([(o["id"], o["smp"]) for o in offerings],
                         [("indigo-ip20.1", 1)])
        offering = offerings[0]
        self.assertEqual(offering["target"], "mips64")
        self.assertEqual(offering["product"], "indigo")
        self.assertEqual(offering["machine-options"], "indigo")
        self.assertEqual(offering["default-cpu-model"], "R4000")
        self.assertEqual(offering["clock"], {
            "default-icount-shift": 5, "default-icount-sleep": True,
            "icount-shifts": [5], "icount-off": True, "default-rtc": "vm",
            "rtc": ["vm"], "vm-needs-icount": False})
        self.assertEqual(offering["memory-per-node-mib"],
                         {"default": 32, "accepted": [4, 8, 16, 32, 64, 128]})
        self.assertEqual(offering["firmware"], {
            "argument": "-bios", "kind": "ip20-prom", "per-node-flash": False,
            "asset": "assets/firmware/ip20prom-4.0.5d/ip20prom.bin",
            "size": 524288,
            "sha256": "e6e1f1ed90d5979ef5829f823c2a4ff65ea24c3273a2b065a8b71abeba97f82f"})
        # The PROM is EPROM, so the only store is the HPC1's 256-byte EEPROM.
        self.assertEqual(offering["storage"], [
            {"name": "nvram0", "size": 256, "read-only": False,
             "initial": "zero"}])
        self.assertEqual(offering["init-inputs"], [])
        self.assertEqual(offering["serial-lines"], [
            {"name": "serial-1", "chardev": "serial_1", "kind": "console",
             "node": 0, "serial": 0},
            {"name": "serial-2", "chardev": "serial_2",
             "kind": "second-port", "node": 0, "serial": 1}])
        # The PROM boots an install CD only in 512-byte blocks.
        self.assertEqual(offering["scsi-adapters"], [
            {"type": "scsi", "bus": "scsi.0", "targets": [1, 2, 3, 4, 5, 6, 7],
             "boot-target": 1, "cdrom-block-size": 512}])
        # The Seeq 8003 takes the machine's address, which the PROM reads
        # back from the EEPROM.
        [network] = offering["networks"]
        self.assertEqual((network["kind"], network["nic-model"]),
                         ("seeq8003-ethernet", "seeq8003"))
        self.assertEqual(network["mac"]["machine-property"], "mac")
        # Nothing the machine does not model is offered.
        for field in ("resources", "settings", "setting-groups"):
            self.assertEqual(offering[field], [])

    def test_entry_board_has_two_head_slots(self):
        topology = next(
            t for t in json.loads(render_qemu_inputs(MODELS)[
                "hw/mips/sgi/sgi-machines.json"])["topologies"]
            if t["name"] == "indigo-ip20")
        graphics = topology["graphics"]
        self.assertEqual((graphics["max-pipes"], graphics["headless"]),
                         (2, True))
        self.assertEqual(
            [(slot["name"], slot["placement"],
              [(f["family"], f["device"], [p["product"]
                                           for p in f["products"]])
               for f in slot["families"]], "default" in slot)
             for slot in graphics["slots"]],
            [("head-0", [{"name": "slot", "value": "head-0"}],
              [("lg1", "sgi-lg1", ["entry"]),
               ("gr2", "sgi-gr2", ["xs24", "xz", "elan", "xs"])], False),
             ("head-1", [{"name": "slot", "value": "head-1"}],
              [("lg1", "sgi-lg1", ["entry"])], False)])

    def test_express_board_takes_the_first_slot_only(self):
        topology = next(
            t for t in json.loads(render_qemu_inputs(MODELS)[
                "hw/mips/sgi/sgi-machines.json"])["topologies"]
            if t["name"] == "indigo-ip20")
        head0, head1 = topology["graphics"]["slots"]
        self.assertNotIn("refusals", head0)
        self.assertEqual(
            [(r["family"], "product" in r) for r in head1["refusals"]],
            [("gr2", False)])
        self.assertIn("whole graphics window", head1["refusals"][0]["reason"])
        gr2 = next(f for f in head0["families"] if f["family"] == "gr2")
        self.assertEqual({p["fidelity"] for p in gr2["products"]},
                         {"approximated"})

    def test_fixed_inventory_and_population_are_required(self):
        for identifier in ("mc", "hpc1", "int2", "scc", "rtc", "scsi",
                           "cpu0"):
            model = self.model()
            model["components"] = [c for c in model["components"]
                                   if c["id"] != identifier]
            with self.subTest(component=identifier), self.assertRaises(CompileError):
                compile_model(model)
        model = copy.deepcopy(self.model())
        model["composition"]["population"]["cpus_per_node"] = [2]
        with self.assertRaises(CompileError):
            compile_model(model)


if __name__ == "__main__":
    unittest.main()
