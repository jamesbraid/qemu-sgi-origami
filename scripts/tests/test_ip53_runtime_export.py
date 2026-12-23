# SPDX-License-Identifier: BSD-3-Clause

#!/usr/bin/env -S uv run --quiet --script
# /// script
# requires-python = ">=3.11"
# dependencies = ["jsonschema>=4", "pyyaml>=6"]
# ///
"""Focused checks for the experimental IP53 catalogue export boundary."""

import pathlib
import sys
import unittest
import copy

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))

from sgi_model.model_composition import validate_initialization_policy
from sgi_model import catalogue
from sgi_model.model_compile import CompileError, compile_model
from sgi_model.model_emit import render_catalogue
from sgi_model.model_validation import check_schema, load_checked_system_model, schema
from sgi_model.exceptions import ResolutionError
from sgi_model.registry import PRODUCT_MODELS


class IP53RuntimeExportTests(unittest.TestCase):
    def experiment_model(self):
        return {
            "composition": {"product": "origin350-ip53"},
            "machine": {
                "emulation": {"machine_name": "origin350",
                              "profile": "ip53-origin350"},
            },
        }

    def test_experimental_pic_profile_is_scoped_to_named_product(self):
        model = self.experiment_model()
        model["components"] = [{"id": "pic", "kind": "pci-host-bridge",
                                "hardware_kind": "pic"}]
        model["machine"]["emulation"]["pic_profiles"] = {
            "pic": "pic-rev3-bedrock-compat"}
        validate_initialization_policy(model)
        for field, value in (("product", "onyx350-base"),
                             ("machine_name", "origin300")):
            changed = self.experiment_model()
            changed["components"] = model["components"]
            changed["machine"]["emulation"].update(
                {"pic_profiles": model["machine"]["emulation"]["pic_profiles"]})
            if field == "product":
                changed["composition"][field] = value
            else:
                changed["machine"]["emulation"][field] = value
            with self.subTest(field=field), self.assertRaises(ResolutionError):
                validate_initialization_policy(changed)

    def test_fixture_profile_remains_valid_and_unknown_owner_is_refused(self):
        model = self.experiment_model()
        model["components"] = [{"id": "pic", "kind": "pci-host-bridge",
                                "hardware_kind": "pic"}]
        model["machine"]["emulation"]["pic_profiles"] = {
            "pic": "pic-rev3-bedrock"}
        validate_initialization_policy(model)
        model["machine"]["emulation"]["pic_profiles"] = {
            "missing": "pic-rev3-bedrock-compat"}
        with self.assertRaisesRegex(ResolutionError, "unknown component"):
            validate_initialization_policy(model)

    def test_qtest_only_profile_is_not_exported(self):
        models = ROOT / "hw/mips/sgi/models"
        model = load_checked_system_model(
            models / "origin350.yaml", model_schema=schema(models))
        topology = compile_model(model)
        topology["pci_host_bridges"][0]["compatibility_profile"] = \
            "pic-rev3-bedrock"
        with self.assertRaisesRegex(CompileError, "qtest-only"):
            render_catalogue([model], compiled=[topology],
                             product_models={"origin350": model})

    def test_r16000_identity_fields_are_limited_to_r16000_cpu(self):
        full_schema = schema(ROOT / "hw/mips/sgi/models")
        component_schema = {"$schema": full_schema["$schema"],
                            "$defs": full_schema["$defs"],
                            "$ref": "#/$defs/component"}
        import jsonschema
        validator = jsonschema.Draft202012Validator(component_schema)
        base = {"id": "cpu", "name": "CPU", "kind": "cpu",
                "provenance": "derived", "hardware_kind": "r16000",
                "identity": {"r16000_reset_mode": 0x009cad85,
                             "r16000_scache_bytes": 0x800000}}
        self.assertTrue(validator.is_valid(base))
        for changed in (
                dict(base, hardware_kind="r10000"),
                dict(base, kind="memory"),
                {**base, "identity": {
                    **base["identity"],
                    "required_properties": ["r16000-reset-mode"]}}):
            with self.subTest(changed=changed["kind"],
                              hw=changed["hardware_kind"]):
                self.assertFalse(validator.is_valid(changed))
        self.assertTrue(validator.is_valid({
            "id": "reference-cpu", "name": "CPU", "kind": "cpu",
            "provenance": "derived", "hardware_kind": "r16000",
        }))

    def test_origin350_and_tezro_reference_graphs_still_resolve(self):
        model_schema = schema(ROOT / "hw/mips/sgi/models")
        for filename, variant, product in (
                ("origin350.yaml", None, "origin350-ip53"),
                ("tezro.yaml", "one-processor", "tezro-one-processor")):
            with self.subTest(filename=filename):
                model = load_checked_system_model(
                    ROOT / "hw/mips/sgi/models" / filename,
                    model_schema=model_schema, variant=variant)
                self.assertEqual(model["composition"]["product"], product)

    @staticmethod
    def rendered(models, product_models):
        return catalogue.parse(render_catalogue(
            models, product_models=product_models))

    def test_tezro_and_rack_compile_as_explicit_ip53_profiles(self):
        model_schema = schema(ROOT / "hw/mips/sgi/models")
        # Each Tezro interface board is a variant of the tezro composition,
        # with a topology name of its own.
        expected = {
            "one-processor": ("tezro", "tezro-one-processor",
                              {"populations": [[1]], "pics": 1}),
            "two-four-processor": (
                "tezro", "tezro-ip53", {"populations": [[4], [2]], "pics": 2}),
            None: ("tezro-rack", "tezro-rack-ip53",
                   {"populations": [[1], [2], [4]], "pics": 1}),
        }
        models = []
        for variant, (stem, name, facts) in expected.items():
            with self.subTest(name=name, variant=variant):
                model = load_checked_system_model(
                    ROOT / "hw/mips/sgi/models" / f"{stem}.yaml",
                    model_schema=model_schema, variant=variant)
                self.assertEqual(model["machine"]["model_role"],
                                 "emulation-target")
                topology = compile_model(model)
                self.assertEqual(topology["name"], name)
                self.assertEqual(topology["generation"], "SN1")
                self.assertEqual(topology["supported_cpu_populations"],
                                 facts["populations"])
                self.assertEqual(len(topology["nodes"]), 1)
                self.assertTrue(all(
                    node["board_kind"] == "ip53" for node in topology["nodes"]
                ))
                self.assertEqual(len(topology["pci_host_bridges"]), facts["pics"])
                self.assertEqual(len(topology["io_boards"]), 1)
                # The one-processor board's one PIC is inferred from its
                # two PCI-X buses, not shown by an inventory.
                self.assertEqual(
                    [row["grade"] for row in topology["node_populations"]],
                    ["INFERRED" if variant == "one-processor"
                     else "ESTABLISHED"])
                if variant in {"one-processor", None}:
                    self.assertEqual(model["composition"]["population"]["cpus_per_node"], [1])
                    # These profiles author cpu0 as fitted. The rack also
                    # advertises two/four-CPU populations; its remaining
                    # compiled slots describe selectable capacity.
                    self.assertEqual(
                        [component["id"] for component in model["components"]
                         if component["kind"] == "cpu"], ["cpu0"])
                if variant == "two-four-processor":
                    self.assertEqual(
                        model["composition"]["population"]["cpus_per_node"],
                        [4],
                    )
                # Both Tezro boards take the optional V12 at widget 12; on
                # the one-processor board the placement is inferred. The
                # rack offers none.
                if variant is None:
                    self.assertNotIn("graphics", topology)
                else:
                    [slot] = topology["graphics"]["slots"]
                    self.assertEqual(slot["name"], "widget-12")
                    [product] = slot["families"][0]["products"]
                    self.assertEqual(product["product"], "v12")
                    self.assertEqual("limitations" in product,
                                     variant == "one-processor")
                    self.assertEqual(product["pairing"],
                                     "inferred" if variant == "one-processor"
                                     else "established")
                if variant == "one-processor":
                    self.assertEqual(sum(
                        slot["assembly"] is not None
                        for slot in topology["nodes"][0]["cpu_slots"]), 1)
                models.append(model)

        product_models = {
            product: load_checked_system_model(
                ROOT / "hw/mips/sgi/models" / f"{filename}.yaml",
                model_schema=model_schema)
            for product, filename in PRODUCT_MODELS.items()
        }
        data = self.rendered(models, product_models)
        # Every population of each board, and the two 800 MHz parts the
        # four-processor boards also take.
        self.assertEqual(
            sorted((item["topology"]["name"], tuple(item["population"]))
                   for item in catalogue.configurations(
                       catalogue.machines(data))),
            sorted([(name, tuple(population))
                    for _stem, name, facts in expected.values()
                    for population in facts["populations"]] +
                   [("tezro-ip53", (4,))] * 2 +
                   [("tezro-rack-ip53", (4,))] * 2),
        )
        tezro = [data["topologies"][name]["build"]
                 for name in ("tezro-one-processor", "tezro-ip53")]
        self.assertEqual([item.get("machine-default", False) for item in tezro],
                         [False, True])

    def test_ip53_board_identity_projects_without_changing_origin300(self):
        model_schema = schema(ROOT / "hw/mips/sgi/models")
        product_models = {
            product: load_checked_system_model(
                ROOT / "hw/mips/sgi/models" / f"{filename}.yaml",
                model_schema=model_schema)
            for product, filename in PRODUCT_MODELS.items()
        }
        for filename, expected, l1_type in (
                ("origin350.yaml", 0x2001, 0x37),
                ("origin300.yaml", 0x8001, 0x34)):
            with self.subTest(filename=filename):
                model = load_checked_system_model(
                    ROOT / "hw/mips/sgi/models" / filename,
                    model_schema=model_schema)
                [record] = self.rendered(
                    [model], product_models)["topologies"].values()
                topology = record["build"]
                word = topology["nodes"][0]["bedrock"]["board-id-word"]
                self.assertEqual(word, expected)
                controllers = topology["controllers"]
                self.assertEqual(len(controllers), 1)
                self.assertEqual(controllers[0]["kind"], "l1")
                self.assertEqual(controllers[0]["l1"]["reported-type"],
                                 l1_type)
                if filename == "origin350.yaml":
                    self.assertEqual((word >> 12) & 0xF, 2)
                    self.assertEqual(word & 0xFFF, 1)
                    self.assertEqual(topology["modules"][0]["nodes"], [0])
                    self.assertEqual(topology["modules"][0]["controller-index"],
                                     0)

    def test_integer_reset_mode_is_experiment_only(self):
        model_schema = schema(ROOT / "hw/mips/sgi/models")
        experiment = load_checked_system_model(
            ROOT / "hw/mips/sgi/models/origin350.yaml",
            model_schema=model_schema)
        self.assertEqual(experiment["machine"]["firmware_config"][
            "processor_reset_mode"], 0x009bad85)
        legacy = load_checked_system_model(
            ROOT / "hw/mips/sgi/models/origin200.yaml",
            model_schema=model_schema)
        invalid = copy.deepcopy(legacy)
        invalid["machine"]["firmware_config"]["processor_reset_mode"] = 0x009cad85
        self.assertTrue(check_schema(invalid, model_schema))
        for selector, mutate in (
                ("missing product", lambda model: model["composition"].pop("product")),
                ("wrong product", lambda model: model["composition"].update(
                    product="onyx350-base")),
                ("missing generation", lambda model: model["machine"].pop("generation")),
                ("wrong generation", lambda model: model["machine"].update(
                    generation="SN0")),
                ("missing class", lambda model: model["machine"]["emulation"].pop(
                    "machine_name")),
                ("wrong class", lambda model: model["machine"]["emulation"].update(
                    machine_name="origin300")),
                ("missing profile", lambda model: model["machine"]["emulation"].pop(
                    "pic_profiles")),
                ("wrong profile", lambda model: model["machine"]["emulation"].update(
                    pic_profiles={"pic": "pic-rev3-bedrock"})),):
            changed = copy.deepcopy(experiment)
            mutate(changed)
            with self.subTest(selector=selector):
                self.assertTrue(check_schema(changed, model_schema))


if __name__ == "__main__":
    unittest.main()
