# SPDX-License-Identifier: BSD-3-Clause
"""The fixed Indigo R4000 product starts the stock PROM through -bios."""
import copy
import pathlib
import sys
import unittest
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from sgi_model import catalogue
from sgi_model.model_compile import CompileError, compile_model
from sgi_model.model_qemu import render_qemu_inputs
from sgi_model.model_validation import load_checked_system_model, schema
MODELS = pathlib.Path(__file__).resolve().parents[2] / "hw/mips/sgi/models"


def described(machine, build=None):
    """What the catalogue says of @machine, built as @build."""
    data = catalogue.parse(render_qemu_inputs(MODELS))
    [entry] = [m for m in data["machines"] if m["name"] == machine]
    record = data["builds"][build or machine]
    return {**entry, **record["parts"], "build": record["build"]}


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

    def test_description(self):
        topology = described("indigo", "indigo-ip20")
        self.assertEqual(topology["target"], "mips64")
        self.assertEqual(topology["sizes"], [{"smp": 1, "nodes": 1}])
        [processor] = [p for p in topology["processors"]
                       if p["default"]]
        self.assertEqual(processor["cpu-type"], "R4000")
        self.assertEqual(topology["clock"], {
            "icount-shifts": [], "icount-off": True, "default-rtc": "host",
            "rtc": ["host", "vm"], "vm-needs-icount": False})
        self.assertEqual(processor["memory"], {
            "default-mib": 32, "accepted-mib": [4, 8, 16, 32, 64, 128]})
        # The PROM is EPROM, so the only store is the HPC1's 256-byte EEPROM.
        self.assertEqual(topology["firmware"], [
            {"name": "boot-prom", "kind": "ip20-prom", "required": True,
             "size": 524288}])
        self.assertEqual(topology["stores"], [
            {"name": "nvram0", "local-name": "nvram0",
             "size": 256, "read-only": False,
             "initial": "zero"}])
        self.assertEqual(topology["serial-lines"], [
            {"name": "serial-1", "local-name": "serial-1",
             "chardev": "serial_1", "kind": "console",
             "node": 0, "serial": 0},
            {"name": "serial-2", "local-name": "serial-2",
             "chardev": "serial_2",
             "kind": "second-port", "node": 0, "serial": 1}])
        # The PROM boots an install CD only in 512-byte blocks.
        self.assertEqual(topology["scsi-buses"], [
            {"type": "scsi", "bus": "scsi.0", "targets": [1, 2, 3, 4, 5, 6, 7],
             "boot-target": 1, "cdrom-block-size": 512}])
        # The Seeq 8003 takes the machine's address, which the PROM reads
        # back from the EEPROM.
        [network] = topology["networks"]
        self.assertEqual((network["kind"], network["nic-model"]),
                         ("seeq8003-ethernet", "seeq8003"))
        self.assertEqual(network["mac"]["machine-property"], "mac")
        # Nothing the machine does not model is described.
        self.assertEqual(topology["properties"], [])

    def test_entry_board_has_two_head_slots(self):
        graphics = described("indigo", "indigo-ip20")["build"]["graphics"]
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
        head0, head1 = described("indigo", "indigo-ip20")["build"]["graphics"]["slots"]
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
