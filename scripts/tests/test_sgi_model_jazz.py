# SPDX-License-Identifier: BSD-3-Clause
"""The fixed Magnum product runs on qemu-system-mips64el, not
qemu-system-mips64."""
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


class JazzCatalogueTests(unittest.TestCase):
    def model(self):
        return load_checked_system_model(MODELS / "magnum.yaml",
                                         model_schema=schema(MODELS))

    def test_fixed_product(self):
        topology = compile_model(self.model())
        self.assertEqual(topology["generation"], "JAZZ")
        node = topology["nodes"][0]
        self.assertEqual(node["asic_kind"], "RC4030")
        self.assertEqual(len(node["cpu_slots"]), 1)
        self.assertEqual(node["cpu_slots"][0]["assembly"]["kind"], "R4000")
        self.assertEqual(node["accepted_memory_mib"], [64, 128, 192])
        self.assertEqual(node["flash"]["size"], 262144)

    def test_description(self):
        topology = described("magnum")
        self.assertEqual(topology["target"], "mips64el")
        self.assertEqual(topology["sizes"], [{"smp": 1, "nodes": 1}])
        [processor] = topology["processors"]
        self.assertEqual(processor["cpu-type"], "R4000")
        self.assertEqual(processor["memory"], {
            "default-mib": 128, "accepted-mib": [64, 128, 192]})
        # The PROM is read from its file as given; the NVRAM is the only store.
        self.assertEqual(topology["firmware"], [
            {"name": "boot-prom", "kind": "arc-prom", "required": True,
             "size": 262144}])
        self.assertEqual(topology["stores"], [{
            "name": "nvram0", "local-name": "nvram0",
            "size": 8192, "read-only": False,
            "initial": "zero",
            "bind": {"kind": "global", "device": "ds1225y",
                     "property": "filename", "form": "plain"}}])
        # No start date and no counting: the host's clock, or the virtual one.
        self.assertEqual(topology["clock"], {
            "icount-shifts": [], "icount-off": True, "rtc": ["host", "vm"],
            "default-rtc": "host", "vm-needs-icount": False})
        # Targets 0 to 6, as the adapter's own id is 7; the PROM boots id 0.
        self.assertEqual(topology["scsi-buses"], [{
            "type": "scsi", "bus": "scsi.0", "targets": list(range(7)),
            "boot-target": 0}])
        self.assertEqual(topology["serial-lines"], [
            {"name": "jazz-a", "local-name": "jazz-a",
             "chardev": "jazz_a", "kind": "console",
             "node": 0, "serial": 0},
            {"name": "jazz-b", "local-name": "jazz-b",
             "chardev": "jazz_b", "kind": "second-port",
             "node": 0, "serial": 1}])
        # No identity chip, property or interface name: the launcher derives the
        # address from an emu-id.
        self.assertEqual(topology["hostid-source"], "none")
        self.assertEqual(topology["networks"], [{
            "kind": "dp83932-ethernet",
            "nic-model": "dp83932", "nic-mac-option": "macaddr", "index": 0,
            "default": True, "required": False,
            "mac": {"derived": True, "emu-id-prefix": "52:54:00"}}])
        self.assertEqual(topology["properties"], [])

    def test_fixed_inventory_and_population_are_required(self):
        for identifier in ("rc4030", "esp", "nvram", "ethernet", "serial-b"):
            model = self.model()
            model["components"] = [c for c in model["components"]
                                   if c["id"] != identifier]
            with self.subTest(component=identifier):
                with self.assertRaises(CompileError):
                    compile_model(model)
        model = copy.deepcopy(self.model())
        model["composition"]["population"]["memory_mib_per_node"] = [256]
        with self.assertRaises(CompileError):
            compile_model(model)
        model = copy.deepcopy(self.model())
        model["machine"]["emulation"]["emulator_constraints"][
            "accepted_bank_sizes_mib"] = [64, 192]
        with self.assertRaises(CompileError):
            compile_model(model)


if __name__ == "__main__":
    unittest.main()
