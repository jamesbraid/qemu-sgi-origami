# SPDX-License-Identifier: BSD-3-Clause
"""The fixed Indigo R3000 product starts the stock PROM through -bios."""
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

    def test_description(self):
        topology = described("indigo", "indigo-ip12")
        self.assertEqual(topology["target"], "mips64")
        self.assertEqual(topology["sizes"], [{"smp": 1, "nodes": 1}])
        [processor] = [p for p in topology["processors"]
                       if p["cpu-type"] == "R3000A"]
        self.assertEqual(processor["cpu-type"], "R3000A")
        self.assertEqual(topology["clock"], {
            "icount-shifts": [], "icount-off": True, "default-rtc": "host",
            "rtc": ["host", "vm"], "vm-needs-icount": False})
        self.assertEqual(processor["memory"]["default-mib"], 32)
        self.assertEqual(topology["firmware"], [
            {"name": "boot-prom", "kind": "ip12-prom", "required": True,
             "size": 262144}])
        self.assertEqual(topology["stores"], [
            {"name": "nvram0", "local-name": "nvram0",
             "size": 256, "read-only": False,
             "initial": "zero"}])
        self.assertEqual([line["name"] for line in topology["serial-lines"]],
                         ["serial-1", "serial-2"])
        # The PROM reads an install CD only in 512-byte blocks.
        self.assertEqual(topology["scsi-buses"], [
            {"type": "scsi", "bus": "scsi.0", "targets": [1, 2, 3, 4, 5, 6, 7],
             "boot-target": 1, "cdrom-block-size": 512}])
        [network] = topology["networks"]
        self.assertEqual((network["kind"], network["nic-model"]),
                         ("seeq8003-ethernet", "seeq8003"))
        self.assertEqual(topology["properties"], [])

    def test_graphics_has_two_head_slots(self):
        graphics = described("indigo", "indigo-ip12")["build"]["graphics"]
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

    def test_one_machine_two_boards(self):
        # The IP20 board is the default; the R3000A selects the IP12.
        self.assertEqual(
            [p["id"] for p in described("indigo", "indigo-ip12")["processors"]],
            ["r4000-100-1m", "r3000a-33-0m"])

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
