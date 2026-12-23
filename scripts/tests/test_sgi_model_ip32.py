# SPDX-License-Identifier: BSD-3-Clause
"""The fixed O2 product carries no Scalable Node wiring."""
import copy
import functools
import pathlib
import sys
import unittest
import yaml
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from sgi_model import catalogue
from sgi_model.model_compile import CompileError, compile_model
from sgi_model.model_qemu import render_qemu_inputs
from sgi_model.model_validation import load_checked_system_model, schema
MODELS = pathlib.Path(__file__).resolve().parents[2] / "hw/mips/sgi/models"
# Equal banks: 32 MiB banks below one 128 MiB bank, then 128 MiB banks.
ACCEPTED = [32, 64, 96] + [128 * n for n in range(1, 9)]


@functools.cache
def _catalogue():
    return catalogue.parse(render_qemu_inputs(MODELS))


class IP32CatalogueTests(unittest.TestCase):
    def model(self):
        return load_checked_system_model(MODELS / "o2.yaml", model_schema=schema(MODELS))

    def test_fixed_product(self):
        topology = compile_model(self.model())
        self.assertEqual(topology["generation"], "IP32")
        self.assertEqual(topology["node_populations"][0]["grade"], "INFERRED")
        node = topology["nodes"][0]
        self.assertEqual(node["asic_kind"], "CRIME")
        self.assertEqual(node["bank_mib"], [128] * 8)
        self.assertEqual(node["accepted_memory_mib"], ACCEPTED)
        self.assertEqual(node["cpu_slots"][0]["assembly"], {
            "id": "r10000-195mhz-1mb", "kind": "R10000",
            "clock_hz": 195000000,
            "cache_mib": 1, "mode_bits": 0x00198603})
        for field in ("routers", "links", "crossbars", "xio_attachments", "xio_slots"):
            self.assertEqual(topology[field], [])

    def test_each_machine_takes_its_processors(self):
        r12000 = ["r12000-270mhz-1mb", "r12000-300mhz-1mb",
                  "r12000-400mhz-2mb"]
        for name, processors in (
                ("o2", ["r10000-195mhz-1mb", "r5000-200mhz-1mb"] + r12000),
                ("o2plus", ["r12000-400mhz-2mb", "r10000-195mhz-1mb",
                            "r5000-200mhz-1mb", "r12000-270mhz-1mb",
                            "r12000-300mhz-1mb"])):
            record = _catalogue()["topologies"][name]
            described = record["describe"]["processors"]
            with self.subTest(machine=name):
                self.assertEqual([o["assembly"]["id"] for o in
                                  record["build"]["processor-options"]],
                                 processors)
                self.assertEqual([p["id"] for p in described], processors)
                self.assertEqual([p["default"] for p in described],
                                 [True] + [False] * 4)
                for processor in described:
                    self.assertEqual(processor["memory"], {
                        "default-mib": 1024, "accepted-mib": ACCEPTED})

    def test_r5000_module_carries_no_strap_properties(self):
        record = _catalogue()["topologies"]["o2"]
        assembly = record["build"]["processor-options"][1]["assembly"]
        self.assertEqual(assembly, {
            "id": "r5000-200mhz-1mb", "kind": "R5000", "clock-hz": 200000000,
            "cache-mib": 1, "prid": 0x2321, "fpu-prid": 0x2310})
        # EC and EP are fixed in the module, not properties.
        names = {d["name"] for d in _catalogue()["properties"]}
        self.assertFalse({"ec", "ep"} & names)

    def test_no_property_is_required(self):
        for name in ("o2", "o2plus"):
            described = _catalogue()["topologies"][name]["describe"]
            uses = described["properties"] + [
                use for p in described["processors"]
                for use in p.get("properties", [])]
            self.assertTrue(uses)
            self.assertFalse([u["name"] for u in uses if u["required"]])

    def test_r12000_straps_are_in_the_module_words(self):
        names = {d["name"] for d in _catalogue()["properties"]}
        self.assertFalse({"dsd", "sysclk-div"} & names)
        # DSD (bit 24) is set and EC is 5, 5 and 7 in the 270, 300 and
        # 400 MHz words, the values a default launch read back before.
        model = load_checked_system_model(MODELS / "o2plus.yaml",
                                          model_schema=schema(MODELS))
        words = {v["clock_mhz"]: int(v["reset_mode_bits"], 16)
                 for p in model["processors"] if p["part"] == "r12000"
                 for v in p["variants"]}
        self.assertEqual(words, {270: 0x01118a03, 300: 0x01118a03,
                                 400: 0x011a8e03})

    def test_big_endian_property_targets_the_cpu(self):
        definition = next(d for d in _catalogue()["properties"]
                          if d["name"] == "big-endian")
        self.assertEqual(definition["kind"], "boolean")
        self.assertEqual(definition["target"], {
            "kind": "global", "device": "mips64-cpu",
            "property": "big-endian", "form": "plain"})
        for name, record in _catalogue()["topologies"].items():
            for processor in record["describe"]["processors"]:
                entry = [e for e in processor.get("properties", [])
                         if e["name"] == "big-endian"]
                # An R12000's word and its check stay big-endian. Elsewhere it
                # is optional with no default: the shipped O2 is big-endian
                # because the CPU property is.
                want = [{"name": "big-endian", "required": False}] if (
                    name in ("o2", "o2plus") and
                    processor["cpu-type"] != "R12000") else []
                self.assertEqual(entry, want, (name, processor["id"]))

    def test_r5000_carries_no_reset_mode(self):
        for field, value in (("reset_mode_bits", "0x00198603"),
                             ("reset_mode", {})):
            model = self.model()
            variant = next(v for p in model["processors"]
                           if p["part"] == "r5000" for v in p["variants"])
            variant[field] = value
            with self.subTest(field=field), self.assertRaises(CompileError):
                compile_model(model)

    def test_description(self):
        record = _catalogue()["topologies"]["o2"]
        self.assertNotIn("module-index", record["build"]["nodes"][0])
        self.assertNotIn("slot", record["build"]["nodes"][0])
        described = record["describe"]
        self.assertEqual(
            [(i["name"], i["size"], i["initial"]) for i in described["stores"]],
            [("node0-flash", 524288, "boot-prom"),
             ("node0-flash-state", 512, "zero"),
             ("nvram0", 512, "zero"), ("nvram0-clock", 24, "zero")])
        self.assertEqual(described["firmware"], [{
            "name": "boot-prom", "kind": "ip32-prom", "required": True,
            "size": 524288, "property": "rom-image"}])
        self.assertEqual(
            [(line["name"], line["kind"])
             for line in described["serial-lines"]],
            [("mace-a", "console"), ("mace-b", "second-port")])
        self.assertEqual([a["bus"] for a in described["scsi-buses"]],
                         ["aic0.0", "aic1.0"])
        self.assertEqual([a["targets"] for a in described["scsi-buses"]],
                         [list(range(1, 7)), list(range(1, 16))])
        self.assertEqual(described["scsi-buses"][0]["boot-target"], 1)
        self.assertEqual(described["hostid-source"], "o2")
        self.assertEqual(described["networks"][0]["nic-model"], "sgi-mace-eth")
        self.assertEqual(described["networks"][0]["mac"], {
            "derived": True, "machine-property": "mac", "offset": 0,
            "default-address": "08:00:69:e1:00:00"})

    def test_o2plus_is_its_own_machine(self):
        model = load_checked_system_model(MODELS / "o2plus.yaml",
                                          model_schema=schema(MODELS))
        topology = compile_model(model)
        cpu = topology["nodes"][0]["cpu_slots"][0]["assembly"]
        self.assertEqual(cpu["kind"], "R12000")
        self.assertEqual(cpu["clock_hz"], 400000000)
        self.assertEqual(cpu["cache_mib"], 2)
        self.assertEqual(cpu["prid"], 0x0e35)
        self.assertEqual(cpu["fpu_prid"], 0x0900)
        self.assertEqual(cpu["mode_bits"], 0x011a8e03)
        # The board fits the module's part; the launcher passes nothing.
        self.assertNotIn("required_properties", cpu)
        self.assertEqual(
            {m["name"]: m["topologies"] for m in _catalogue()["machines"]
             if m["name"].startswith("o2")},
            {"o2": ["o2"], "o2plus": ["o2plus"]})
        # Only the names and the processor fitted by default differ.
        o2, plus = ({k: v for k, v in
                     _catalogue()["topologies"][name]["describe"].items()
                     if k not in ("name", "description", "processors")}
                    for name in ("o2", "o2plus"))
        self.assertEqual(plus, o2)
        cpu_model = next(c for c in model["components"] if c["id"] == "cpu0")
        cpu_model["identity"]["clock_mhz"] = 195
        with self.assertRaises(CompileError):
            compile_model(model)

    def test_o2plus_is_a_thin_layer_over_the_o2_product(self):
        layers = MODELS / "layers"
        thin = yaml.safe_load((layers / "products/o2plus.yaml").read_text())
        self.assertEqual(set(thin["layer"]), {
            "kind", "id", "extends", "cpu_selection", "data"})
        self.assertFalse((layers / "modules/o2plus.yaml").exists())
        plus = load_checked_system_model(MODELS / "o2plus.yaml",
                                         model_schema=schema(MODELS))
        # Only the processor module differs from the O2's parts.
        others = lambda m: [c for c in m["components"] if c["id"] != "cpu0"]
        self.assertEqual(others(plus), others(self.model()))
        self.assertEqual(plus["composition"]["product"], "o2plus")

    def test_reset_words_come_from_the_architecture_layer(self):
        for name, part, clock, word in (
                ("o2", "r10000", 195, 0x00198603),
                ("o2plus", "r12000", 400, 0x011a8e03)):
            model = load_checked_system_model(MODELS / f"{name}.yaml",
                                              model_schema=schema(MODELS))
            variant = next(v for p in model["processors"]
                           if p["part"] == part for v in p["variants"]
                           if v["clock_mhz"] == clock)
            self.assertEqual(int(variant["reset_mode_bits"], 16), word)
            variant["reset_mode_bits"] = "0x00198604"
            with self.subTest(part=part):
                cpu = compile_model(model)["nodes"][0]["cpu_slots"][0]["assembly"]
                self.assertEqual(cpu["mode_bits"], 0x00198604)
                del variant["reset_mode_bits"]
                with self.assertRaises(CompileError):
                    compile_model(model)

    def test_memory_follows_the_declared_bank_sizes(self):
        model = self.model()
        model["machine"]["emulation"]["emulator_constraints"][
            "accepted_bank_sizes_mib"] = [128]
        self.assertEqual(compile_model(model)["nodes"][0][
            "accepted_memory_mib"], [128 * n for n in range(1, 9)])
        for sizes in ([], [32], [32, 256]):
            model = self.model()
            model["machine"]["emulation"]["emulator_constraints"][
                "accepted_bank_sizes_mib"] = sizes
            with self.subTest(sizes=sizes), self.assertRaises(CompileError):
                compile_model(model)

    def test_fixed_inventory_is_required(self):
        for identifier in ("mace", "gbe", "aic0", "aic1", "flash", "phy"):
            model = self.model()
            model["components"] = [c for c in model["components"]
                                   if c["id"] != identifier]
            with self.subTest(component=identifier), self.assertRaises(CompileError):
                compile_model(model)

    def test_unqualified_populations_are_rejected(self):
        for field, value in (("cpus_per_node", [2]), ("memory_mib_per_node", [512]),
                             ("memory_bank_mib_per_node", [[128] * 4])):
            model = copy.deepcopy(self.model())
            model["composition"]["population"][field] = value
            with self.assertRaises(CompileError):
                compile_model(model)
        model = self.model()
        next(c for c in model["components"] if c["id"] == "cpu0")["hardware_kind"] = "r12000"
        with self.assertRaises(CompileError):
            compile_model(model)

if __name__ == "__main__":
    unittest.main()
