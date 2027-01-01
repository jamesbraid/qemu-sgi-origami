# SPDX-License-Identifier: BSD-3-Clause
"""The Visual Workstations run on qemu-system-i386, and their flash image
comes in by -bios."""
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

# Name, processor part, processors and RAM it takes.
PRODUCTS = [("visws320", "pentium2", 2, 1024),
            ("visws540", "pentium3", 4, 2048)]


def described(machine):
    """What the catalogue says of @machine."""
    data = catalogue.parse(render_qemu_inputs(MODELS))
    [entry] = [m for m in data["machines"] if m["name"] == machine]
    record = data["builds"][machine]
    return {**entry, **record["parts"], "build": record["build"]}


class ViswsCatalogueTests(unittest.TestCase):
    def model(self, name):
        return load_checked_system_model(MODELS / f"{name}.yaml",
                                         model_schema=schema(MODELS))

    def test_fixed_products(self):
        for name, part, cpus, ram in PRODUCTS:
            with self.subTest(product=name):
                topology = compile_model(self.model(name))
                self.assertEqual(topology["generation"], "VISWS")
                node = topology["nodes"][0]
                self.assertEqual(node["asic_kind"], "COBALT")
                self.assertEqual(node["cpu_slots"][0]["assembly"]["kind"],
                                 part)
                self.assertEqual(node["accepted_memory_mib"],
                                 list(range(128, ram + 1, 128)))
                self.assertEqual(node["flash"]["size"], 524288)
                self.assertEqual(topology["supported_cpu_populations"],
                                 [[n] for n in range(1, cpus + 1)])

    def test_description(self):
        for name, part, cpus, ram in PRODUCTS:
            with self.subTest(product=name):
                machine = described(name)
                self.assertEqual(machine["target"], "i386")
                self.assertEqual(
                    [size["smp"] for size in machine["sizes"]],
                    list(range(1, cpus + 1)))
                [processor] = machine["processors"]
                self.assertEqual(processor["cpu-type"], part)
                self.assertEqual(processor["memory"]["default-mib"], 128)
                self.assertEqual(processor["memory"]["accepted-mib"][-1], ram)
                # The flash image is the PROM: required, and bound by -bios.
                self.assertEqual(machine["firmware"], [
                    {"name": "boot-prom", "kind": "visws-prom",
                     "required": True, "size": 524288}])
                self.assertEqual(machine["stores"], [])
                self.assertTrue(machine["usb-input"])
                self.assertEqual(machine["hostid-source"], "none")
                self.assertEqual(machine["properties"], [])
                self.assertEqual(machine["networks"][0]["nic-model"],
                                 "i82557b")
                self.assertEqual(machine["networks"][0]["mac"],
                                 {"derived": True,
                                  "emu-id-prefix": "08:00:69"})

    def test_ide_channels(self):
        # The 320 has two UltraDMA channels, the 540 one.
        for name, channels in (("visws320", 2), ("visws540", 1)):
            with self.subTest(product=name):
                self.assertEqual(
                    [bus["bus"] for bus in described(name)["scsi-buses"]],
                    [f"ide.{n}" for n in range(channels)])

    def test_fixed_inventory_and_population_are_required(self):
        for identifier in ("cobalt", "lithium", "piix4", "flash"):
            model = self.model("visws320")
            model["components"] = [c for c in model["components"]
                                   if c["id"] != identifier]
            with self.subTest(component=identifier):
                with self.assertRaises(CompileError):
                    compile_model(model)
        model = copy.deepcopy(self.model("visws540"))
        model["composition"]["population"]["memory_mib_per_node"] = [256]
        with self.assertRaises(CompileError):
            compile_model(model)
        model = copy.deepcopy(self.model("visws320"))
        model["machine"]["emulation"]["emulator_constraints"][
            "accepted_bank_sizes_mib"] = [128, 256]
        with self.assertRaises(CompileError):
            compile_model(model)


if __name__ == "__main__":
    unittest.main()
