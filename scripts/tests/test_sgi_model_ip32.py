# SPDX-License-Identifier: BSD-3-Clause
"""The fixed O2 product carries no Scalable Node wiring."""
import copy
import json
import pathlib
import sys
import unittest
import yaml
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from sgi_model import settings
from sgi_model.model_compile import CompileError, compile_model
from sgi_model.model_qemu import render_qemu_inputs
from sgi_model.model_validation import load_checked_system_model, schema
DATA = pathlib.Path(__file__).resolve().parents[2] / "tests/data/sgi-o2-presets"
MODELS = pathlib.Path(__file__).resolve().parents[2] / "hw/mips/sgi/models"
# Equal banks: 32 MiB banks below one 128 MiB bank, then 128 MiB banks.
ACCEPTED = [32, 64, 96] + [128 * n for n in range(1, 9)]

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

    def test_each_product_offers_its_processors(self):
        catalogue = json.loads(render_qemu_inputs(MODELS)[
            "hw/mips/sgi/sgi-machines.json"])
        r12000 = ["r12000-270mhz-1mb", "r12000-300mhz-1mb",
                  "r12000-400mhz-2mb"]
        for product, processors in (
                ("o2", ["r10000-195mhz-1mb", "r5000-200mhz-1mb"] + r12000),
                ("o2plus", ["r12000-400mhz-2mb", "r10000-195mhz-1mb",
                            "r5000-200mhz-1mb", "r12000-270mhz-1mb",
                            "r12000-300mhz-1mb"])):
            topology = next(t for t in catalogue["topologies"]
                            if t["product"] == product)
            self.assertEqual(
                [o["assembly"]["id"] for o in topology["processor-options"]],
                processors)
            offerings = [o for o in catalogue["offerings"]
                         if o["product"] == product]
            self.assertEqual([o["processor"]["id"] for o in offerings],
                             processors)

    def test_r5000_module_carries_no_strap_settings(self):
        catalogue = json.loads(render_qemu_inputs(MODELS)[
            "hw/mips/sgi/sgi-machines.json"])
        offering = next(o for o in catalogue["offerings"]
                        if o["processor"]["id"] == "r5000-200mhz-1mb")
        self.assertEqual(offering["id"], "o2.1.r5000-200mhz-1mb")
        self.assertEqual(offering["machine-options"],
                         "o2,processor=r5000-200mhz-1mb")
        self.assertEqual(offering["default-cpu-model"], "R5000")
        self.assertEqual(offering["memory-per-node-mib"], {
            "default": 1024, "accepted": ACCEPTED})
        topology = next(t for t in catalogue["topologies"]
                        if t["name"] == "o2")
        assembly = topology["processor-options"][1]["assembly"]
        self.assertEqual(assembly, {
            "id": "r5000-200mhz-1mb", "kind": "R5000", "clock-hz": 200000000,
            "cache-mib": 1, "prid": 0x2321, "fpu-prid": 0x2310})
        # EC and EP are fixed in the module, not settings.
        for other in catalogue["offerings"]:
            names = [e["name"] for e in other["settings"]]
            self.assertNotIn("ec", names)
            self.assertNotIn("ep", names)
        default = next(o for o in catalogue["offerings"]
                       if o["id"] == "o2.1")
        self.assertEqual(default["machine-options"], "o2")

    def test_offering_ids_keep_each_default_bare(self):
        catalogue = json.loads(render_qemu_inputs(MODELS)[
            "hw/mips/sgi/sgi-machines.json"])
        ids = {o["id"]: o["machine-options"] for o in catalogue["offerings"]
               if o["product"] in ("o2", "o2plus")}
        self.assertEqual(ids, {
            "o2.1": "o2",
            "o2.1.r5000-200mhz-1mb": "o2,processor=r5000-200mhz-1mb",
            "o2.1.r12000-270mhz-1mb": "o2,processor=r12000-270mhz-1mb",
            "o2.1.r12000-300mhz-1mb": "o2,processor=r12000-300mhz-1mb",
            "o2.1.r12000-400mhz-2mb": "o2,processor=r12000-400mhz-2mb",
            "o2plus.1": "o2plus",
            "o2plus.1.r10000-195mhz-1mb":
                "o2plus,processor=r10000-195mhz-1mb",
            "o2plus.1.r5000-200mhz-1mb": "o2plus,processor=r5000-200mhz-1mb",
            "o2plus.1.r12000-270mhz-1mb": "o2plus,processor=r12000-270mhz-1mb",
            "o2plus.1.r12000-300mhz-1mb": "o2plus,processor=r12000-300mhz-1mb",
        })

    def test_r12000_offerings_need_no_input(self):
        catalogue = json.loads(render_qemu_inputs(MODELS)[
            "hw/mips/sgi/sgi-machines.json"])
        for offering in catalogue["offerings"]:
            if (offering["product"] not in ("o2", "o2plus") or
                    offering["processor"]["part"] != "R12000"):
                continue
            required = {e["name"] for e in offering["settings"]
                        if e["required"]} - {
                "password-clear-input", "rom-at29c040a-protection",
                "rom-at29c040a-lower-lock", "rom-at29c040a-upper-lock"}
            with self.subTest(offering=offering["id"]):
                self.assertEqual(required, set())

    def test_v3_fields_of_the_old_offerings_are_unchanged(self):
        catalogue = json.loads(render_qemu_inputs(MODELS)[
            "hw/mips/sgi/sgi-machines.json"])
        now = {o["id"]: o for o in catalogue["offerings"]}
        baseline = json.loads((DATA / "v3-baseline-offerings.json").read_text())
        self.assertEqual(catalogue["version"], baseline["version"])
        for old in baseline["offerings"]:
            # The unified branch's own id for the R10000 default is o2.1.
            new_id = baseline["renames"].get(old["id"], old["id"])
            for field, value in old.items():
                if field == "id":
                    continue
                with self.subTest(offering=new_id, field=field):
                    if field == "settings":
                        # An approved setting may gain a default; the
                        # names and order are kept.
                        got = [e for e in now[new_id][field]
                               if e["name"] != "idle-detect"]
                        self.assertEqual([e["name"] for e in got],
                                         [e["name"] for e in value])
                        for e, was in zip(got, value):
                            self.assertEqual(
                                {k: v for k, v in e.items()
                                 if k not in ("required", "default",
                                              "default-provenance")},
                                {k: v for k, v in was.items()
                                 if k != "required"})
                    else:
                        self.assertEqual(now[new_id][field], value)

    def test_no_pre_existing_offering_id_vanishes(self):
        catalogue = json.loads(render_qemu_inputs(MODELS)[
            "hw/mips/sgi/sgi-machines.json"])
        pinned = json.loads((DATA / "v3-offering-ids.json").read_text())
        now = {o["id"] for o in catalogue["offerings"]}
        gone = {i for i in pinned["ids"] if i not in now} - set(
            pinned["superseded"])
        self.assertEqual(gone, set())
        self.assertLessEqual(set(pinned["superseded"].values()), now)

    def test_new_fields_are_optional_and_describe_the_presets(self):
        catalogue = json.loads(render_qemu_inputs(MODELS)[
            "hw/mips/sgi/sgi-machines.json"])
        added = {"product-name", "base-system", "default-parts",
                 "changeable-parts"}
        # Only a preset, an O2 or O2+ default offering, carries them.
        for offering in catalogue["offerings"]:
            preset = offering["id"] in ("o2.1", "o2plus.1")
            self.assertEqual(set(offering) & added, added if preset else set(),
                             offering["id"])
        plus = next(o for o in catalogue["offerings"] if o["id"] == "o2plus.1")
        self.assertEqual((plus["product-name"], plus["base-system"]),
                         ("O2+", "ip32"))
        self.assertEqual(plus["default-parts"]["cpu"]["id"],
                         "r12000-400mhz-2mb")
        self.assertEqual(plus["default-parts"]["system-board"]["id"],
                         "ip32-board")
        self.assertEqual(plus["default-parts"]["graphics"]["id"], "gbe")
        memory = next(p for p in plus["changeable-parts"]
                      if p["slot"] == "memory")
        # One id scheme, so a reader can match the default to the list.
        self.assertIn(plus["default-parts"]["memory"]["id"],
                      [v["id"] for v in memory["values"]])
        self.assertEqual(plus["default-parts"]["memory"]["id"], "1024")
        cpu = next(p for p in plus["changeable-parts"] if p["slot"] == "cpu")
        self.assertEqual(cpu["option"], "--cpu")
        self.assertEqual([v["name"] for v in cpu["values"]],
                         ["r12000-400", "r10000-195", "r5000-200",
                          "r12000-270", "r12000-300"])
        # Each module names the offering that launches with it; the
        # preset's own module names none.
        for value in cpu["values"]:
            if "offering" not in value:
                self.assertEqual(value["id"], plus["processor"]["id"])
                continue
            self.assertEqual(
                next(o["processor"]["id"] for o in catalogue["offerings"]
                     if o["id"] == value["offering"]), value["id"])
        o2 = next(o for o in catalogue["offerings"]
                  if o["id"] == "o2.1")
        self.assertEqual(o2["product-name"], "O2")

    def test_every_offering_of_a_preset_is_named_by_one(self):
        catalogue = json.loads(render_qemu_inputs(MODELS)[
            "hw/mips/sgi/sgi-machines.json"])
        named = {v["offering"] for o in catalogue["offerings"]
                 for p in o.get("changeable-parts", [])
                 if p["slot"] == "cpu" for v in p["values"]
                 if "offering" in v}
        for offering in catalogue["offerings"]:
            if offering["product"] in ("o2", "o2plus"):
                self.assertEqual("default-parts" in offering,
                                 offering["id"] not in named, offering["id"])

    def test_generator_refuses_unreachable_or_unlaunchable(self):
        from sgi_model import model_emit
        offerings = [
            {"id": "p.1", "product": "p", "topology": "p",
             "processor": {"id": "a"}, "default-parts": {}, "settings": [],
             "changeable-parts": [{"slot": "cpu", "values": [{"id": "a"}]}]},
            {"id": "p.1.b", "product": "p", "topology": "p",
             "processor": {"id": "b"}, "settings": []}]
        with self.assertRaisesRegex(ValueError, "p.1.b"):
            model_emit._link_presets(offerings)
        # A preset or part that requires a setting with no default is
        # refused, and one with a default is not.
        offerings[1]["changeable-parts"] = []
        offerings[0]["changeable-parts"][0]["values"].append({"id": "b"})
        offerings[1]["settings"] = [{"name": "x", "required": True}]
        with self.assertRaisesRegex(ValueError, "requires .*x"):
            model_emit._link_presets(offerings)
        offerings[1]["settings"][0]["default"] = "1"
        model_emit._link_presets(offerings)

    def test_r12000_straps_are_in_the_module_words(self):
        catalogue = json.loads(render_qemu_inputs(MODELS)[
            "hw/mips/sgi/sgi-machines.json"])
        for offering in catalogue["offerings"]:
            names = [e["name"] for e in offering["settings"]]
            self.assertNotIn("dsd", names)
            self.assertNotIn("sysclk-div", names)
        # DSD (bit 24) is set and EC is 5, 5 and 7 in the 270, 300 and
        # 400 MHz words, the values a default launch read back before.
        model = load_checked_system_model(MODELS / "o2plus.yaml",
                                          model_schema=schema(MODELS))
        words = {v["clock_mhz"]: int(v["reset_mode_bits"], 16)
                 for p in model["processors"] if p["part"] == "r12000"
                 for v in p["variants"]}
        self.assertEqual(words, {270: 0x01118a03, 300: 0x01118a03,
                                 400: 0x011a8e03})

    def test_big_endian_setting_targets_the_cpu(self):
        catalogue = json.loads(render_qemu_inputs(MODELS)[
            "hw/mips/sgi/sgi-machines.json"])
        definition = next(d for d in catalogue["setting-definitions"]
                          if d["name"] == "big-endian")
        self.assertEqual(definition["kind"], "boolean")
        self.assertEqual(definition["target"], {
            "kind": "global", "device": "mips64-cpu",
            "property": "big-endian", "form": "plain"})
        for offering in catalogue["offerings"]:
            entry = [e for e in offering["settings"]
                     if e["name"] == "big-endian"]
            # An R12000's word and its check stay big-endian.
            if (offering["product"] not in ("o2", "o2plus") or
                    offering["processor"]["part"] == "R12000"):
                self.assertEqual(entry, [], offering["id"])
                continue
            # Optional, and no default: the shipped O2 is big-endian
            # because the CPU property is.
            self.assertEqual(len(entry), 1, offering["id"])
            self.assertFalse(entry[0]["required"])
            self.assertNotIn("default", entry[0])

    def test_r5000_carries_no_reset_mode(self):
        for field, value in (("reset_mode_bits", "0x00198603"),
                             ("reset_mode", {})):
            model = self.model()
            variant = next(v for p in model["processors"]
                           if p["part"] == "r5000" for v in p["variants"])
            variant[field] = value
            with self.subTest(field=field), self.assertRaises(CompileError):
                compile_model(model)

    def test_offering(self):
        catalogue = json.loads(render_qemu_inputs(MODELS)["hw/mips/sgi/sgi-machines.json"])
        topology = next(t for t in catalogue["topologies"] if t["product"] == "o2")
        self.assertNotIn("module-index", topology["nodes"][0])
        self.assertNotIn("slot", topology["nodes"][0])
        offering = next(o for o in catalogue["offerings"] if o["product"] == "o2")
        self.assertEqual(offering["machine-options"], "o2")
        self.assertEqual(offering["launch-recipe"], "ip32")
        self.assertEqual(offering["console"], "mace-serial-a")
        self.assertEqual(
            [(i["name"], i["size"], i["initial"]) for i in offering["storage"]],
            [("node0-flash", 524288, "boot-prom"),
             ("node0-flash-state", 512, "zero"),
             ("nvram0", 512, "zero"), ("nvram0-clock", 24, "zero")])
        self.assertEqual(offering["firmware"]["size"], 524288)
        self.assertNotIn("asset", offering["firmware"])
        self.assertEqual([c["launcher-name"] for c in offering["consoles"]], ["mace-a", "mace-b"])
        self.assertEqual([a["bus"] for a in offering["scsi-adapters"]],
                         ["aic0.0", "aic1.0"])
        self.assertEqual([a["targets"] for a in offering["scsi-adapters"]],
                         [list(range(1, 7)), list(range(1, 16))])
        self.assertEqual(offering["scsi-adapters"][0]["boot-target"], 1)
        self.assertEqual(offering["hostid-source"], "o2")
        self.assertEqual(offering["networks"][0]["nic-model"], "sgi-mace-eth")
        self.assertEqual(offering["networks"][0]["mac"], {
            "derived": True, "machine-property": "mac", "offset": 0,
            "default-address": "08:00:69:e1:00:00"})

    def test_o2plus_is_its_own_product(self):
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
        catalogue = json.loads(render_qemu_inputs(MODELS)[
            "hw/mips/sgi/sgi-machines.json"])
        offering = next(o for o in catalogue["offerings"]
                        if o["topology"] == "o2plus")
        self.assertEqual(offering["product"], "o2plus")
        self.assertEqual(offering["machine-options"], "o2plus")
        self.assertEqual(offering["default-cpu-model"], "R12000")
        self.assertEqual(offering["default-topology"], "o2plus")
        self.assertNotIn("variant", json.dumps(offering))
        self.assertEqual({o["topology"] for o in catalogue["offerings"]
                          if o["product"] == "o2"}, {"o2"})
        self.assertEqual(offering["memory-per-node-mib"], {
            "default": 1024, "accepted": ACCEPTED})
        baseline = next(o for o in catalogue["offerings"]
                        if o["topology"] == "o2")
        for field in ("console", "consoles", "storage", "firmware",
                      "resources", "scsi-adapters", "networks", "launch-recipe"):
            self.assertEqual(offering[field], baseline[field])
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
