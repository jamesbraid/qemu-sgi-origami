# SPDX-License-Identifier: BSD-3-Clause
"""The fixed Magnum product runs on qemu-system-mips64el, not
qemu-system-mips64."""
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


class JazzCatalogueTests(unittest.TestCase):
    def model(self):
        return load_checked_system_model(MODELS / "magnum.yaml",
                                         model_schema=schema(MODELS))

    def catalogue(self):
        rendered = render_qemu_inputs(MODELS)
        return json.loads(rendered["hw/mips/sgi/sgi-machines.json"])

    def test_fixed_product(self):
        topology = compile_model(self.model())
        self.assertEqual(topology["generation"], "JAZZ")
        node = topology["nodes"][0]
        self.assertEqual(node["asic_kind"], "RC4030")
        self.assertEqual(len(node["cpu_slots"]), 1)
        self.assertEqual(node["cpu_slots"][0]["assembly"]["kind"], "R4000")
        self.assertEqual(node["accepted_memory_mib"], [64, 128, 192])
        self.assertEqual(node["flash"]["size"], 262144)

    def test_offering(self):
        offerings = [o for o in self.catalogue()["offerings"]
                     if o["product"] == "magnum"]
        self.assertEqual([(o["id"], o["smp"]) for o in offerings],
                         [("magnum.1", 1)])
        offering = offerings[0]
        self.assertEqual(offering["target"], "mips64el")
        self.assertEqual(offering["machine-options"], "magnum")
        self.assertEqual(offering["launch-recipe"], "jazz")
        self.assertEqual(offering["prom-dialogue"], "arc-menu")
        self.assertEqual(offering["console"], "display")
        self.assertEqual(offering["default-cpu-model"], "R4000")
        self.assertEqual(offering["supported-guests"], ["windows-nt"])
        self.assertEqual(offering["memory-per-node-mib"],
                         {"default": 128, "accepted": [64, 128, 192]})
        self.assertEqual(offering["firmware"], {
            "kind": "arc-prom", "argument": "-bios",
            "asset": "assets/firmware/mips-jazz/NTPROM.RAW",
            "size": 262144, "per-node-flash": False,
            "sha256": "93e41c72f77dcb7271e60c124d793e70800b6536cd8e1adf6d4"
                      "1372ed60e0e30"})
        # The PROM is read from its file as given; the NVRAM is the only store.
        self.assertEqual(offering["init-inputs"], [])
        self.assertEqual(offering["storage"], [{
            "name": "nvram0", "size": 8192, "read-only": False,
            "initial": "zero",
            "bind": {"kind": "global", "device": "ds1225y",
                     "property": "filename", "form": "plain"}}])
        # No start date and no counting: the host's clock, or the virtual one.
        self.assertEqual(offering["clock"], {
            "icount-shifts": [], "icount-off": True, "rtc": ["host", "vm"],
            "default-rtc": "host", "vm-needs-icount": False})
        # Targets 0 to 6, as the adapter's own id is 7; the PROM boots id 0.
        self.assertEqual(offering["scsi-adapters"], [{
            "type": "scsi", "bus": "scsi.0", "targets": list(range(7)),
            "boot-target": 0}])
        self.assertEqual(offering["serial-lines"], [
            {"name": "jazz-a", "chardev": "jazz_a", "kind": "console",
             "node": 0, "serial": 0},
            {"name": "jazz-b", "chardev": "jazz_b", "kind": "second-port",
             "node": 0, "serial": 1}])
        # No identity chip, property or interface name: the launcher derives the
        # address from an emu-id.
        self.assertEqual(offering["hostid-source"], "none")
        self.assertEqual(offering["networks"], [{
            "kind": "dp83932-ethernet", "argument": "-netdev ...,id=net0",
            "nic-model": "dp83932", "nic-mac-option": "macaddr", "index": 0,
            "default": True, "required": False,
            "mac": {"derived": True, "emu-id-prefix": "52:54:00"}}])
        for field in ("resources", "settings", "setting-groups"):
            self.assertEqual(offering[field], [])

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
