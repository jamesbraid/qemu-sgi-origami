# SPDX-License-Identifier: BSD-3-Clause

"""Tests for the standalone SGI machine-model generator."""

import copy
import functools
import hashlib
import json
import os
import pathlib
import re
import subprocess
import tempfile
import unittest
from unittest import mock
import sys


ROOT = pathlib.Path(__file__).resolve().parents[2]
INPUTS = ROOT / "hw/mips/sgi/models"
# The topologies whose offerings start the L2 by default: authored in the
# model, because a shipped L2 daemon has booted each of them.
L2_DEFAULT_ON = {"origin3400", "origin3400-two-partitions", "onyx3400-ir",
                 "origin3400-two-routers", "origin3800"}
# The router topologies not booted with it: off, authored in the model.
L2_DEFAULT_OFF = {"origin3800-high-bandwidth", "origin3800-64p",
                  "origin3800-128p", "origin3800-256p",
                  "origin3800-288p",
                  "origin3800-320p",
                  "origin3800-352p",
                  "origin3800-384p",
                  "origin3800-416p",
                  "origin3800-448p",
                  "origin3800-480p",
                  "origin3800-512p"}
EXPECTED_CATALOGUE_SHA256 = (
    "455be28de45ed8735bd43f6a3f92badc5b0707a00887c6f533488f7fa21b1c8b"
)

sys.path.insert(0, str(ROOT / "scripts"))

from sgi_model import model_composition
from sgi_model import model_graphics
from sgi_model.exceptions import ResolutionError
from sgi_model.model_validation import load_checked_system_model, schema
from sgi_model.model_qemu import generate_qemu_inputs, render_qemu_inputs
from sgi_model.model_validation import discover_model_paths, load_checked_system_models
from sgi_model.system_model import _layer
from sgi_model.registry import (
    IMPLEMENTED_COMPOSITIONS, IMPLEMENTED_TOPOLOGIES, PLANNED_PRODUCTS,
    PRODUCT_NAMES, REFERENCE_TOPOLOGIES, check_clock_record, clock_record,
)


@functools.cache
def _rendered():
    """The catalogue export, rendered once: a render parses every model
    file, and the tests only read it."""
    return render_qemu_inputs(INPUTS)


def _is_ip35_offering(offering):
    """Whether @offering runs on an IP35 C-brick node board, which the
    Origin 3900's IP53 and IP59 Cx-bricks are not."""
    return (offering["product"] == "origin3000"
            and not offering["topology"].startswith("origin3900"))


class GeneratorTests(unittest.TestCase):
    def test_onyx4_builds_only_the_ip59(self):
        catalogue = json.loads(
            _rendered()["hw/mips/sgi/sgi-machines.json"])
        [topology] = [item for item in catalogue["topologies"]
                      if item["name"] == "onyx4"]

        self.assertEqual(topology["product"], "onyx4")
        self.assertEqual(topology["board"], "ip59")
        self.assertEqual(len(topology["nodes"]), 1)
        node = topology["nodes"][0]
        self.assertEqual(node["board-kind"], "ip53")
        self.assertEqual(sum(node["bank-mib"]), 8192)
        self.assertEqual(len(node["cpu-slots"]), 4)
        cpu = node["cpu-slots"][0]["assembly"]
        self.assertEqual(cpu["kind"], "R16000")
        self.assertEqual(cpu["clock-hz"], 1000000000)
        self.assertEqual(cpu["cache-mib"], 16)
        self.assertEqual(len(topology["io-boards"]), 1)
        self.assertEqual(topology["io-boards"][0]["id"], "io9")
        self.assertEqual(topology["cables"], [])
        self.assertEqual(topology["routers"], [])
        self.assertEqual(topology["crossbars"], [])

    def test_reference_models_are_public_without_runtime_offerings(self):
        catalogue = json.loads(
            _rendered()["hw/mips/sgi/sgi-machines.json"])
        references = catalogue["references"]
        self.assertEqual(
            {item["name"] for item in references}, set(REFERENCE_TOPOLOGIES))
        self.assertTrue(all(item["product"] and item["display-name"]
                            and item["description"] for item in references))
        runtime_names = {item["name"] for item in catalogue["topologies"]}
        runtime_offerings = {item["topology"]
                             for item in catalogue["offerings"]}
        self.assertFalse(set(REFERENCE_TOPOLOGIES) & runtime_names)
        self.assertFalse(set(REFERENCE_TOPOLOGIES) & runtime_offerings)

    def test_ip27_chassis_default_to_the_shipped_256_mib_node_board(self):
        # SGI sold no Origin 2000 or Onyx2 node board under 256 MB
        # (remanufactured Origin 2000 guide 1068 printed page 7, Onyx2
        # guide 1073 printed page 3), so every offering defaults to 256 MiB
        # per node while the 64 MiB DIMM pair stays selectable
        # (007-3439-002 printed page 35).
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        offerings = [item for item in catalogue["offerings"]
                     if item["product"] in ("origin2000", "onyx2")]
        self.assertTrue(offerings)
        for item in offerings:
            memory = item["memory-per-node-mib"]
            with self.subTest(topology=item["topology"], nodes=item["nodes"]):
                self.assertEqual(memory["default"], 256)
                self.assertIn(64, memory["accepted"])
                self.assertIn(256, memory["accepted"])

    def test_default_export_is_complete_and_compatible(self):
        outputs = _rendered()
        catalogue_text = outputs["hw/mips/sgi/sgi-machines.json"]
        catalogue = json.loads(catalogue_text)
        manifest = json.loads(outputs["hw/mips/sgi/sn-model.json"])
        self.assertEqual(
            {item["name"] for item in catalogue["topologies"]},
            set(IMPLEMENTED_TOPOLOGIES))
        self.assertEqual(
            {item["product"] for item in catalogue["offerings"]},
            set(PRODUCT_NAMES) - set(PLANNED_PRODUCTS))
        self.assertEqual(
            {item["topology"] for item in catalogue["offerings"]},
            set(IMPLEMENTED_TOPOLOGIES))
        expected_offerings = []
        for topology in catalogue["topologies"]:
            # One offering per processor option and accepted population
            # its modules make, or per population where there is no choice.
            options = [(option["assembly"]["id"], option["cpus-per-node"])
                       for option in topology.get("processor-options", [])]
            if not options:
                options = [(topology["nodes"][0]["cpu-slots"][0]["assembly"]
                            ["id"], None)]
            for row in topology["node-populations"]:
                if row["grade"] == "unknown":
                    continue
                for population in row["supported-cpu-populations"]:
                    counts = population["cpus-per-node"]
                    for processor, fits in options:
                        if fits is not None and not set(counts) <= set(fits):
                            continue
                        expected_offerings.append((
                            topology["product"], topology["name"],
                            len(row["nodes"]), tuple(counts), processor))
        actual_offerings = [(
            item["product"], item["topology"], item["nodes"],
            tuple(item["cpus-per-node"]), item["processor"]["id"])
            for item in catalogue["offerings"]]
        self.assertEqual(sorted(actual_offerings), sorted(expected_offerings))
        self.assertEqual(manifest["format"], 4)
        self.assertEqual(manifest["format_key"], "sgi-sn")
        self.assertEqual(
            hashlib.sha256(catalogue_text.encode()).hexdigest(),
            EXPECTED_CATALOGUE_SHA256)
        self.assertEqual(
            manifest["outputs"]["hw/mips/sgi/sgi-machines.json"],
            EXPECTED_CATALOGUE_SHA256)
        checked = load_checked_system_models(
            discover_model_paths(INPUTS), model_root=INPUTS)
        # The manifest names a board variant after its composition.
        resolved = {
            path.stem + (f"/{model['composition']['variant']['id']}"
                         if "variant" in model["composition"] else ""): model
            for path, model in checked
            if path.stem in IMPLEMENTED_COMPOSITIONS
            and model["machine"]["model_role"] == "emulation-target"
            and model["machine"]["emulation"]["lifecycle"] == "implemented"
            and model["machine"]["emulation"]["machine_name"] in PRODUCT_NAMES
        }
        resolved.update({
            path.stem: model for path, model in checked
            if path.stem in REFERENCE_TOPOLOGIES
            and model["machine"]["model_role"] == "reference"
        })
        expected_source_digest = hashlib.sha256(json.dumps(
            resolved, sort_keys=True, separators=(",", ":")).encode()).hexdigest()
        self.assertEqual(manifest["source_sha256"], expected_source_digest)
        self.assertEqual(_rendered(), outputs)
        self.assertEqual(set(manifest["outputs"]),
                         {"hw/mips/sgi/sgi-machines.json"})

    def test_cli_rejects_an_incompatible_tree_before_writing(self):
        with tempfile.TemporaryDirectory() as temp:
            tree = pathlib.Path(temp)
            result = subprocess.run(
                [sys.executable, str(ROOT / "scripts/sgi-model.py"),
                 "--inputs", str(INPUTS), "--tree", str(tree)],
                cwd=ROOT, text=True, capture_output=True, check=False)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("cannot read QEMU model format declarations", result.stderr)
            self.assertFalse((tree / "hw/mips/sgi/sgi-machines.json").exists())
            self.assertFalse((tree / "hw/mips/sgi/sn-model.json").exists())

    def test_cli_rejects_a_wrong_format_before_writing(self):
        with tempfile.TemporaryDirectory() as temp:
            tree = pathlib.Path(temp)
            contract = tree / "hw/mips/origami-model-formats.json"
            contract.parent.mkdir(parents=True)
            contract.write_text('{"sgi-sn": 3}\n')
            result = subprocess.run(
                [sys.executable, str(ROOT / "scripts/sgi-model.py"),
                 "--inputs", str(INPUTS), "--tree", str(tree)],
                cwd=ROOT, text=True, capture_output=True, check=False,
                env={**os.environ, "PYTHONDONTWRITEBYTECODE": "1"})
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("does not accept the sgi-sn model at format 4",
                          result.stderr)
            self.assertFalse((tree / "hw/mips/sgi/sgi-machines.json").exists())
            self.assertFalse((tree / "hw/mips/sgi/sn-model.json").exists())

    def test_cli_installs_into_a_format_four_tree(self):
        with tempfile.TemporaryDirectory() as temp:
            tree = pathlib.Path(temp)
            contract = tree / "hw/mips/origami-model-formats.json"
            contract.parent.mkdir(parents=True)
            contract.write_text('{"sgi-sn": 4}\n')
            result = subprocess.run(
                [sys.executable, str(ROOT / "scripts/sgi-model.py"),
                 "--inputs", str(INPUTS), "--tree", str(tree)],
                cwd=ROOT, text=True, capture_output=True, check=False,
                env={**os.environ, "PYTHONDONTWRITEBYTECODE": "1"})
            self.assertEqual(result.returncode, 0, result.stderr)
            expected = _rendered()
            for path, contents in expected.items():
                self.assertEqual((tree / path).read_text(), contents)
            self.assertEqual(
                set(result.stdout.splitlines()),
                {str(tree / path) for path in expected})

    def test_every_authored_model_layer_has_supported_structure(self):
        layers = sorted((INPUTS / "layers").rglob("*.yaml"))
        self.assertEqual(len(list(INPUTS.rglob("*.yaml"))), 303)
        self.assertEqual(len(discover_model_paths(INPUTS)), 88)
        self.assertEqual(len(layers), 180)

        for path in layers:
            with self.subTest(path=path.relative_to(INPUTS)):
                self.assertIn(_layer(path)["kind"], {
                    "architecture", "assembly", "module", "product"})

    def test_cli_output_exports_without_a_consumer_tree(self):
        with tempfile.TemporaryDirectory() as temp:
            output = pathlib.Path(temp)
            result = subprocess.run(
                [sys.executable, str(ROOT / "scripts/sgi-model.py"),
                 "--inputs", str(INPUTS), "--output", str(output)],
                cwd=ROOT, text=True, capture_output=True, check=False,
                env={**os.environ, "PYTHONDONTWRITEBYTECODE": "1"})
            self.assertEqual(result.returncode, 0, result.stderr)
            for path, contents in _rendered().items():
                self.assertEqual((output / path).read_text(), contents)

    def test_generation_uses_explicit_inputs_and_writes_only_catalogue_files(self):
        with tempfile.TemporaryDirectory() as temp:
            tree = pathlib.Path(temp)
            with mock.patch("sgi_model.model_qemu.render_qemu_inputs",
                            return_value=_rendered()):
                paths = generate_qemu_inputs(INPUTS, tree)
            self.assertEqual(
                {str(path.relative_to(tree)) for path in paths},
                {"hw/mips/sgi/sgi-machines.json", "hw/mips/sgi/sn-model.json"})
            files = {str(path.relative_to(tree)) for path in tree.rglob("*")
                     if path.is_file()}
            self.assertEqual(files, {
                "hw/mips/sgi/sgi-machines.json", "hw/mips/sgi/sn-model.json"})
            self.assertFalse((tree / "assets").exists())


class GraphicsPipeTests(unittest.TestCase):
    """The graphics slots, products and refusals each topology lists."""

    @classmethod
    def setUpClass(cls):
        cls.catalogue = json.loads(
            _rendered()["hw/mips/sgi/sgi-machines.json"])
        cls.families = model_graphics.load_graphics_products(INPUTS)

    def section(self, products, name="io3", **slot):
        return {"max_pipes": 1, "headless": True, "slots": [
            {"name": name, "description": "XIO slot",
             "placement": {"slot": "{name}"}, **slot,
             "families": [{"family": "mgras", "products": products}]}]}

    def resolve(self, section):
        return model_graphics.resolve_graphics("test", section, self.families)

    def topology(self, name):
        return next(item for item in self.catalogue["topologies"]
                    if item["name"] == name)

    def test_every_record_keeps_the_rules(self):
        seen = {}
        for topology in self.catalogue["topologies"]:
            graphics = topology.get("graphics")
            if graphics is None:
                continue
            self.assertGreaterEqual(graphics["max-pipes"], 1)
            self.assertLessEqual(graphics["max-pipes"],
                                 len(graphics["slots"]))
            self.assertEqual("headless-refused" in graphics,
                             not graphics["headless"])
            names = [slot["name"] for slot in graphics["slots"]]
            self.assertEqual(len(names), len(set(names)))
            texts = [slot["description"] for slot in graphics["slots"]]
            self.assertEqual(len(texts), len(set(texts)))
            defaults = [slot for slot in graphics["slots"] if "default" in slot]
            self.assertLessEqual(len(defaults), 1)
            if not defaults:
                self.assertTrue(graphics["headless"])
            for slot in graphics["slots"]:
                self.assertFalse(slot["changeable"])
                for refusal in slot.get("refusals", []):
                    self.assertFalse(refusal["reason"].endswith("."))
                for family in slot["families"]:
                    for product in family["products"]:
                        key = (family["family"], product["product"])
                        summary = (product["name"], product["description"])
                        self.assertEqual(seen.setdefault(key, summary),
                                         summary)
                        for setting in product["settings"]:
                            self.assertFalse(setting["changeable"])
                            self.assertIn(setting["default"],
                                          [v["value"] for v in
                                           setting["values"]])
                pipe = slot.get("default")
                if pipe is None:
                    continue
                family = next(item for item in slot["families"]
                              if item["family"] == pipe["family"])
                product = next(item for item in family["products"]
                               if item["product"] == pipe["product"])
                values = {item["name"]: item["value"]
                          for item in pipe["settings"]}
                self.assertEqual(sorted(values),
                                 sorted(s["name"] for s in product["settings"]))
                for refusal in slot.get("refusals", []):
                    self.assertFalse(model_graphics.refusal_matches(
                        refusal, pipe["family"], pipe["product"], values))

    def test_unmodelled_hardware_is_absent(self):
        text = json.dumps([topology.get("graphics")
                           for topology in self.catalogue["topologies"]])
        for absent in ('"reality"', '"v6"', '"v8"',
                       '"rad1"', '"rad4c-km"', "dplex"):
            self.assertNotIn(absent, text)
        # The GVO option board answers its option mask, its 0xc6 channel and
        # LoadXilinx (hw/misc/sgi-kona.c), so the DG5-2 with GVO is offered
        # as a display value. Its video output is not modelled, so the GVO
        # is never a family or product, and no other option board appears.
        # Only a "display" value entry named exactly dg5-2-gvo, in a
        # product's settings, may mention gvo, in any case.
        for topology in self.catalogue["topologies"]:
            self.assertEqual(self.gvo_mentions(topology.get("graphics")), [])
        lowered = text.lower()
        for absent in ("tvo", "hdgvo", "dvp", "sirius"):
            self.assertNotIn(absent, lowered)

    def gvo_mentions(self, node, allowed=False):
        """Return the strings and keys that mention gvo outside the one
        display value entry that may."""
        found = []
        if isinstance(node, dict):
            for key, child in node.items():
                if "gvo" in key.lower():
                    found.append(key)
                if key == "settings" and isinstance(child, list):
                    for setting in child:
                        is_display = (isinstance(setting, dict)
                                      and setting.get("name") == "display")
                        for k, v in (setting.items()
                                     if isinstance(setting, dict) else []):
                            if k == "values" and is_display:
                                for entry in v:
                                    ok = (isinstance(entry, dict) and
                                          entry.get("value") == "dg5-2-gvo")
                                    found += self.gvo_mentions(entry, ok)
                            else:
                                found += self.gvo_mentions(v)
                else:
                    found += self.gvo_mentions(child, allowed)
        elif isinstance(node, list):
            for child in node:
                found += self.gvo_mentions(child, allowed)
        elif isinstance(node, str):
            if "gvo" in node.lower() and not allowed:
                found.append(node)
        return found

    def test_gigachannel_graphics_is_at_io6(self):
        names = [slot["name"] for slot in
                 self.topology("origin200-gigachannel")["graphics"]["slots"]]
        self.assertEqual(names, ["io6", "pci-5", "pci-6", "pci-7"])

    def test_slots_need_their_node_count(self):
        slots = {slot["name"]: slot for slot in
                 self.topology("origin2000-rack")["graphics"]["slots"]}
        self.assertNotIn("requires", slots["io3"])
        self.assertEqual(slots["io12"]["requires"], {"min-nodes": 2})

    def test_carrier_slots_need_the_carrier(self):
        for name in ("origin2000-rack", "origin2000-deskside"):
            slots = {slot["name"]: slot for slot in
                     self.topology(name)["graphics"]["slots"]}
            for number in range(3):
                self.assertEqual(slots[f"io2-pci-{number}"]["requires-board"],
                                 {"product": "pci-carrier", "slot": "io2"})
            self.assertNotIn("requires-board", slots["io3"])

    def test_requires_board_is_checked(self):
        pci = {"bus": "io2.0", "addr": "0"}
        section = self.section([{"product": "si", "fidelity": "implemented"}],
                               placement=pci,
                               requires_board={"product": "pci-carrier",
                                               "slot": "io2"})
        self.assertEqual(self.resolve(section)["slots"][0]["requires_board"],
                         {"product": "pci-carrier", "slot": "io2"})
        section["slots"][0]["requires_board"]["slot"] = "io3"
        with self.assertRaisesRegex(ResolutionError, "not the board of"):
            self.resolve(section)
        section["slots"][0]["requires_board"] = {"product": "pci-carrier"}
        with self.assertRaisesRegex(ResolutionError, "product and a slot"):
            self.resolve(section)
        topology = {"name": "t", "board-slots": [
            {"name": "io2", "products": [{"product": "menet"}]}],
            "graphics": {"slots": [
                {"name": "a", "requires-board": {"product": "pci-carrier",
                                                 "slot": "io2"}}]}}
        with self.assertRaisesRegex(ValueError, "pci-carrier@io2"):
            model_graphics.check_board_requirements(topology)
        topology["board-slots"][0]["products"][0]["product"] = "pci-carrier"
        model_graphics.check_board_requirements(topology)
        topology["board-slots"] = []
        topology["io-boards"] = [{"label": "io2", "preset": "pci-carrier"}]
        model_graphics.check_board_requirements(topology)

    def test_pipe_limits(self):
        limits = {topology["name"]: topology["graphics"]["max-pipes"]
                  for topology in self.catalogue["topologies"]
                  if topology.get("graphics")}
        self.assertEqual(limits.pop("onyx3400-ir"), 4)
        self.assertEqual(limits.pop("onyx2-rack"), 2)
        self.assertEqual(limits.pop("onyx4-g2"), 2)
        self.assertEqual(limits.pop("indigo-ip20"), 2)
        self.assertEqual(limits.pop("indigo-ip12"), 2)
        self.assertEqual(set(limits.values()), {1})

    def test_max_pipes_above_the_slots_is_refused(self):
        section = self.section([{"product": "si", "fidelity": "implemented"}])
        section["max_pipes"] = 2
        section["max_pipes_sources"] = ["a manual"]
        with self.assertRaisesRegex(ResolutionError,
                                    "more than its 1 slots can hold"):
            self.resolve(section)

    def test_max_pipes_above_one_needs_sources(self):
        section = self.many_slots("XIO slot {number}")
        section["max_pipes"] = 2
        with self.assertRaisesRegex(ResolutionError, "max_pipes_sources"):
            self.resolve(section)
        section["max_pipes_sources"] = ["a manual"]
        self.assertEqual(self.resolve(section)["max_pipes"], 2)

    def test_several_pipes_take_at_most_four_slots(self):
        section = self.many_slots("XIO slot {number}")
        section["slots"][0]["names"] = ["io2", "io3", "io4", "io5", "io6"]
        section["max_pipes"] = 2
        section["max_pipes_sources"] = ["a manual"]
        with self.assertRaisesRegex(ResolutionError, "at most 4"):
            self.resolve(section)
        section["slots"][0]["names"] = ["io2", "io3", "io4", "io5"]
        self.resolve(section)

    def test_rack_second_pipe_needs_node_board_2(self):
        slots = {slot["name"]: slot for slot in
                 self.topology("onyx2-rack")["graphics"]["slots"]}
        self.assertNotIn("requires", slots["io3"])
        self.assertEqual(slots["io7"]["requires"], {"min-nodes": 2})
        records = {board["label"]: board for board in
                   self.topology("onyx2-rack")["io-boards"]}
        self.assertEqual(records["io7"]["other-identity-parts"],
                         records["io3"]["other-identity-parts"])

    def pipe_topology(self, *boards):
        return {"graphics": {"slots": [{"name": name} for name in
                                       ("p0", "p1", "p2", "p3", "p4")]},
                "io_boards": [dict(board) for board in boards]}

    def test_pipe_serials_follow_their_slot(self):
        g = lambda n: 0x51454d554700 | n
        ok = self.pipe_topology(
            {"id": "a", "board_kind": "KONA", "label": "p0", "serial": g(0)},
            {"id": "b", "board_kind": "KONA", "label": "p1", "serial": g(16)})
        model_graphics.check_pipe_serials(ok)
        with self.assertRaisesRegex(ValueError, "another pipe slot"):
            model_graphics.check_pipe_serials(self.pipe_topology(
                {"id": "b", "board_kind": "KONA", "label": "p1",
                 "serial": g(5)}))
        with self.assertRaisesRegex(ValueError, "already presents"):
            model_graphics.check_pipe_serials(self.pipe_topology(
                {"id": "b", "board_kind": "KONA", "label": "p1",
                 "serial": g(16)},
                {"id": "c", "board_kind": "MGRAS", "serial": g(18)}))
        with self.assertRaisesRegex(ValueError, "share serial"):
            model_graphics.check_pipe_serials(self.pipe_topology(
                {"id": "a", "board_kind": "KONA", "label": "p0",
                 "serial": g(0)},
                {"id": "b", "board_kind": "KONA", "label": "p1",
                 "serial": g(0)}))
        with self.assertRaisesRegex(ValueError, "first 4"):
            model_graphics.check_pipe_serials(self.pipe_topology(
                {"id": "e", "board_kind": "KONA", "label": "p4",
                 "serial": g(64)}))

    def test_gbrick_pipes_take_graphics_serials(self):
        serials = {board["label"]: board["serial"] for board in
                   self.topology("onyx3400-ir")["io-boards"]
                   if board["preset"] == "kona"}
        self.assertEqual(serials, {
            "gbrick0-pipe0-pipe": 0x51454d554700,
            "gbrick0-pipe1-pipe": 0x51454d554710,
            "gbrick1-pipe0-pipe": 0x51454d554720,
            "gbrick1-pipe1-pipe": 0x51454d554730})

    def test_slot_name_fits_the_migration_field(self):
        section = self.many_slots("XIO slot {number}")
        section["slots"][0]["names"] = ["g" * 31]
        section["slots"][0]["description"] = "a slot"
        self.resolve(section)
        section["slots"][0]["names"] = ["g" * 32]
        with self.assertRaisesRegex(ResolutionError, "32-byte slot field"):
            self.resolve(section)

    def test_pci_placement(self):
        slots = {slot["name"]: slot for slot in
                 self.topology("origin200-dual")["graphics"]["slots"]}
        self.assertEqual(slots["m0-pci-6"]["placement"],
                         [{"name": "bus", "value": "pci"},
                          {"name": "addr", "value": "6"}])

    def many_slots(self, description):
        return {"max_pipes": 1, "headless": True, "slots": [
            {"names": ["io2", "io3"], "description": description,
             "placement": {"slot": "{name}"},
             "families": [{"family": "mgras", "products": [
                 {"product": "si", "fidelity": "implemented"}]}]}]}

    def test_one_section_names_many_slots(self):
        graphics = self.resolve(self.many_slots("XIO slot {number}"))
        self.assertEqual([slot["name"] for slot in graphics["slots"]],
                         ["io2", "io3"])
        self.assertEqual(graphics["slots"][1]["placement"],
                         [{"name": "slot", "value": "io3"}])
        self.assertEqual([slot["description"] for slot in graphics["slots"]],
                         ["XIO slot 2", "XIO slot 3"])

    def test_slots_need_distinct_descriptions(self):
        with self.assertRaisesRegex(ResolutionError, "describes two slots"):
            self.resolve(self.many_slots("XIO slot"))

    def test_unknown_product_is_refused(self):
        with self.assertRaisesRegex(ResolutionError, "does not list"):
            self.resolve(self.section([{"product": "vpro",
                                        "fidelity": "implemented"}]))

    def test_approximation_needs_its_limitations(self):
        with self.assertRaisesRegex(ResolutionError, "without limitations"):
            self.resolve(self.section([{"product": "si",
                                        "fidelity": "approximated"}]))

    def test_reason_has_no_final_full_stop(self):
        with self.assertRaisesRegex(ResolutionError, "final full stop"):
            self.resolve(self.section(
                [{"product": "si", "fidelity": "implemented"}],
                refusals=[{"family": "kona", "reason": "not here."}]))

    def test_default_must_not_be_refused(self):
        with self.assertRaisesRegex(ResolutionError, "default is refused"):
            self.resolve(self.section(
                [{"product": "si", "fidelity": "implemented"}],
                default={"family": "mgras", "product": "si"},
                refusals=[{"family": "mgras", "product": "si",
                           "reason": "no"}]))

    def test_no_default_means_headless(self):
        section = self.section([{"product": "si", "fidelity": "implemented"}])
        section["headless"] = False
        section["headless_refused"] = "it needs a pipe"
        with self.assertRaisesRegex(ResolutionError, "headless"):
            self.resolve(section)

    def test_product_offered_elsewhere_needs_a_refusal(self):
        here = self.resolve(self.section(
            [{"product": "si", "fidelity": "implemented"}]))
        there = self.resolve(self.section(
            [{"product": "si", "fidelity": "implemented"},
             {"product": "ssi", "fidelity": "implemented"}]))
        with self.assertRaisesRegex(ValueError, "neither offers nor refuses"):
            model_graphics.check_catalogue([{"name": "a", "graphics": here},
                                            {"name": "b", "graphics": there}])
        here = self.resolve(self.section(
            [{"product": "si", "fidelity": "implemented"}],
            refusals=[{"family": "mgras", "product": "ssi",
                       "reason": "two boards do not fit"}]))
        model_graphics.check_catalogue([{"name": "a", "graphics": here},
                                        {"name": "b", "graphics": there}])

    def test_product_may_leave_a_setting_out_but_not_narrow_it(self):
        def slot(values):
            settings = [] if values is None else [
                {"name": "texture",
                 "values": [{"value": item} for item in values]}]
            product = {"product": "ir3", "settings": settings}
            return {"graphics": {"slots": [{
                "name": "a", "families": [
                    {"family": "kona", "products": [product]}]}]}}

        model_graphics.check_catalogue([
            {"name": "a", **slot(["256", "512"])}, {"name": "b", **slot(None)}])
        with self.assertRaisesRegex(ValueError, "neither offers nor refuses"):
            model_graphics.check_catalogue([
                {"name": "a", **slot(["256", "512"])},
                {"name": "b", **slot(["256"])}])

    def test_refusal_of_unoffered_product_is_refused(self):
        here = self.resolve(self.section(
            [{"product": "si", "fidelity": "implemented"}],
            refusals=[{"family": "mgras", "product": "ssi",
                       "reason": "two boards do not fit"}]))
        with self.assertRaisesRegex(ValueError, "which no slot offers"):
            model_graphics.check_catalogue([{"name": "a", "graphics": here}])


class StorageTests(unittest.TestCase):
    """Every offering names the writable stores a launcher attaches and the
    images that create them, with no launcher argument templates."""

    @classmethod
    def setUpClass(cls):
        cls.catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])

    def default_processor(self, name):
        topology = next(item for item in self.catalogue["topologies"]
                        if item["name"] == name)
        return topology["nodes"][0]["cpu-slots"][0]["assembly"]["id"]

    def test_every_offering_lists_consistent_storage(self):
        for offering in self.catalogue["offerings"]:
            with self.subTest(options=offering["machine-options"]):
                # processor= appears only where the module is not the
                # topology's own, so the default keeps its old spelling.
                processor = ("" if offering["processor"]["id"] ==
                             self.default_processor(offering["topology"])
                             else f",processor={offering['processor']['id']}")
                # population= appears only where the CPU total alone does
                # not name one population of the node count.
                same_total = [
                    other for other in self.catalogue["offerings"]
                    if other["topology"] == offering["topology"]
                    and other["nodes"] == offering["nodes"]
                    and other["smp"] == offering["smp"]
                    and other["processor"]["id"] ==
                    offering["processor"]["id"]]
                population = (
                    ",population=" + ":".join(
                        str(c) for c in offering["cpus-per-node"])
                    if len(same_total) > 1 else "")
                if offering.get("launch-recipe") in ("ip20", "ip12"):
                    # The IP20 board is the product's default; -cpu picks
                    # the IP12 board, which names its topology.
                    self.assertEqual(
                        offering["machine-options"],
                        offering["product"]
                        if offering["launch-recipe"] == "ip20" else
                        f"{offering['product']},"
                        f"topology={offering['topology']}")
                    self.assertEqual(offering["storage"], [{
                        "name": "nvram0", "size": 256, "read-only": False,
                        "initial": "zero"}])
                    self.assertEqual(offering["init-inputs"], [])
                    self.assertEqual(offering["firmware"]["kind"],
                                     offering["launch-recipe"] + "-prom")
                    continue
                if offering.get("launch-recipe") == "ia64":
                    self.assertEqual(
                        offering["machine-options"],
                        offering["product"] if offering["nodes"] == 1 else
                        f"{offering['product']},"
                        f"topology={offering['topology']},"
                        f"nodes={offering['nodes']}")
                    self.assertEqual(offering["storage"], [{
                        "name": f"node{node}-flash", "size": 8388608,
                        "read-only": False, "initial": "boot-prom"}
                        for node in range(offering["nodes"])])
                    self.assertEqual(offering["init-inputs"], [{
                        "name": "boot-prom", "kind": "altix350-prom",
                        "required": True}])
                    self.assertEqual(offering["firmware"]["kind"], "snprom")
                    continue
                if offering.get("launch-recipe") == "jazz":
                    self.assertEqual(offering["machine-options"], "magnum")
                    self.assertEqual(offering["storage"], [{
                        "name": "nvram0", "size": 8192, "read-only": False,
                        "initial": "zero",
                        "bind": {"kind": "global", "device": "ds1225y",
                                 "property": "filename", "form": "plain"}}])
                    self.assertEqual(offering["init-inputs"], [])
                    self.assertEqual(offering["firmware"]["kind"], "arc-prom")
                    continue
                if offering.get("launch-recipe") == "ip32":
                    self.assertEqual(offering["machine-options"],
                                     offering["product"] + processor)
                    self.assertEqual(
                        [(item["name"], item["size"], item["initial"])
                         for item in offering["storage"]],
                        [("node0-flash", 524288, "boot-prom"),
                         ("node0-flash-state", 512, "zero"),
                         ("nvram0", 512, "zero"),
                         ("nvram0-clock", 24, "zero")])
                    self.assertEqual(offering["firmware"]["kind"], "ip32-prom")
                    self.assertEqual(offering["init-inputs"], [{
                        "name": "boot-prom", "kind": "ip32-prom", "required": True}])
                    continue
                self.assertEqual(
                    offering["machine-options"],
                    f"{offering['product']},topology={offering['topology']}"
                    f",nodes={offering['nodes']}{population}{processor}")
                if offering.get("launch-recipe") == "ip53-discovery":
                    self.assertEqual(offering["firmware"]["kind"], "ip35-prom")
                else:
                    self.assertNotIn("firmware", offering)
                names = [item["name"] for item in offering["storage"]]
                self.assertEqual(len(names), len(set(names)))
                self.assertEqual(
                    [name for name in names if name.endswith("-flash")
                     and name.startswith("node")],
                    [f"node{index}-flash"
                     for index in range(offering["nodes"])])
                for name in names:
                    if name.startswith("nvram") and not name.endswith("-clock"):
                        self.assertIn(f"{name}-clock", names)
                inputs = {item["name"] for item in offering["init-inputs"]}
                for item in offering["storage"]:
                    self.assertFalse(item["read-only"])
                    self.assertTrue(item["initial"] in {"zero", "ip27-nvram",
                                                        "controller-nvram",
                                                        "kona-flash"}
                                    or item["initial"] in inputs)
                for resource in offering["resources"]:
                    self.assertIn(resource["kind"],
                                  {"identity-eeprom", "spd-eeprom", "ds1742",
                                   "boot-flash"})

    def test_two_node_origin2000_deskside(self):
        offering = next(
            item for item in self.catalogue["offerings"]
            if item["machine-options"] ==
            "origin2000,topology=origin2000-deskside,nodes=2")
        self.assertEqual(offering["init-inputs"], [
            {"name": "boot-prom", "kind": "ip27-prom", "required": True},
            {"name": "io-prom", "kind": "io6-prom", "required": True}])
        flash = {"size": 1048576, "read-only": False}
        self.assertEqual(offering["storage"], [
            {"name": "node0-flash", **flash, "initial": "boot-prom"},
            {"name": "node1-flash", **flash, "initial": "boot-prom"},
            {"name": "io0-flash", **flash, "initial": "io-prom"},
            {"name": "nvram0", "size": 32768, "read-only": False,
             "initial": "ip27-nvram"},
            {"name": "nvram0-clock", "size": 16, "read-only": False,
             "initial": "zero"},
            {"name": "module0-nvram", "size": 2048, "read-only": False,
             "initial": "controller-nvram"}])

    def test_ioc3_timekeeper_starts_from_the_fresh_ip27_image(self):
        """An IOC3 Timekeeper with no backing installs the fresh IP27
        image, so a new machine's NVRAM file starts from it too. A
        selected system Timekeeper turns that fixture off. The IP53
        DS1744-compatible profiles start their backed image from zeroes.
        An IX-brick's IO9 timekeeper starts from zeroes too."""
        ds1744_products = {"origin350", "onyx350", "onyx4", "tezro"}
        for offering in self.catalogue["offerings"]:
            nvram = {item["initial"] for item in offering["storage"]
                     if item["name"].startswith("nvram")
                     and not item["name"].endswith("-clock")}
            expected = (
                {"ip27-nvram"}
                if offering["product"] in {"origin200", "origin2000", "onyx2"}
                else {"zero"}
                if offering["product"] in ds1744_products
                or offering.get("launch-recipe") in ("ip32", "ip20", "ip12")
                else set()
                if offering.get("launch-recipe") in ("ip53-discovery", "ia64")
                else {"zero"})
            with self.subTest(options=offering["machine-options"]):
                self.assertEqual(nvram, expected)

    def test_origin200_dual_has_a_store_per_board(self):
        offering = next(
            item for item in self.catalogue["offerings"]
            if item["topology"] == "origin200-dual")
        self.assertEqual([item["name"] for item in offering["storage"]],
                         ["node0-flash", "node1-flash", "nvram0",
                          "nvram0-clock", "nvram1", "nvram1-clock",
                          "module0-nvram", "module1-nvram"])

    def test_module_controllers_have_a_configuration_nvram(self):
        """One store per module system controller: each Origin 200 module's
        embedded ELSC, each Origin 2000 or Onyx2 module's MSC, and none
        where an L1 or no controller manages the module."""
        for offering in self.catalogue["offerings"]:
            names = [item["name"] for item in offering["storage"]
                     if item["initial"] == "controller-nvram"]
            expected = {"origin200-dual": 2}.get(
                offering["topology"],
                1 if offering["product"] in {"origin200", "origin2000",
                                             "onyx2"} else 0)
            with self.subTest(options=offering["machine-options"]):
                self.assertEqual(names, [f"module{index}-nvram"
                                         for index in range(expected)])

    def test_scsi_adapters_follow_the_listed_pci_functions(self):
        """Every SCSI host adapter a topology's I/O boards list is one
        offered adapter, whichever spelling the board's own compiler
        record gives its kind: the IO9's ISP12160 counts as the IP45's
        does. Boards built from a preset list no functions here and are
        left to the preset."""
        topologies = {item["name"]: item
                      for item in self.catalogue["topologies"]}
        targets = {"isp1040": list(range(1, 8)),
                   "isp12160": list(range(1, 16))}
        for offering in self.catalogue["offerings"]:
            listed = [function["kind"]
                      for board in topologies[offering["topology"]]
                      ["io-boards"]
                      for function in board.get("pci-functions", [])]
            if not listed:
                continue
            # An I-brick's Fibre Channel card is built from its preset and
            # takes the first bus.
            fibre = sum(board["preset"] == "io7" and board.get("fibre-channel")
                        for board in topologies[offering["topology"]]
                        ["io-boards"])
            expected = [{"type": "scsi", "bus": f"scsi.{index + fibre}",
                         "targets": targets[kind], "boot-target": 1}
                        for index, kind in enumerate(
                            kind for kind in listed if kind in targets)]
            expected = [item for item in offering["scsi-adapters"]
                        if item["type"] == "fc-loop"] + expected
            with self.subTest(options=offering["machine-options"]):
                self.assertEqual(offering["scsi-adapters"], expected)

    def test_offerings_carry_the_facts_launchers_kept_in_tables(self):
        """Every offering names what its host id derives from, how its
        clock may be set, the devices it takes and the serial lines a
        launch backs, with no two lines at one -serial position. The O2
        counts instructions at shift 3 only."""
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        for row in catalogue["offerings"]:
            with self.subTest(offering=row["id"]):
                self.assertEqual(row["hostid-source"] == "o2",
                                 row["product"] in ("o2", "o2plus"))
                self.assertIn(row["hostid-source"],
                              {"text", "module", "address", "o2", "none"})
                self.assertIn("usb", row["devices"])
                positions = [line["serial"] for line in row["serial-lines"]
                             if "serial" in line]
                self.assertTrue(positions)
                self.assertEqual(len(positions), len(set(positions)))
                self.assertEqual(row["private-user-network"],
                                 row["product"] in ("octane", "octane2"))
                if row["product"] in ("o2", "o2plus"):
                    self.assertEqual(row["clock"]["icount-shifts"], [3])
                    self.assertEqual(row["clock"]["default-icount-shift"], 3)
                    # Without counting the O2 turns its CPU-time clock on.
                    self.assertEqual(row["clock"]["icount-off-setting"],
                                     "timer-cpu-time")
                    self.assertIn("timer-cpu-time", [
                        item["name"] for item in row["settings"]])
                else:
                    self.assertNotIn("icount-off-setting", row["clock"])

    def test_only_the_indigo_and_o2_hold_the_guest_to_real_time(self):
        """default-icount-sleep is optional and absent means false: only
        the Indigo and O2 boards name it."""
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        for row in catalogue["offerings"]:
            with self.subTest(offering=row["id"]):
                self.assertEqual(
                    row["clock"].get("default-icount-sleep"),
                    True if row["product"] in ("indigo", "o2", "o2plus")
                    else None)

    def test_default_icount_sleep_needs_a_default_shift(self):
        for machine in ("indigo", "o2", "octane", "altix350"):
            check_clock_record(machine, clock_record(machine))
        base = clock_record("octane")
        with self.assertRaisesRegex(ValueError, "default-icount-shift"):
            check_clock_record("octane", {**base, "default-icount-sleep": True})
        with self.assertRaisesRegex(ValueError, "default-icount-shift"):
            check_clock_record("altix350", {
                **clock_record("altix350"), "default-icount-sleep": True})
        check_clock_record("octane", {**base, "default-icount-shift": 3,
                                      "default-icount-sleep": True})
        with self.assertRaisesRegex(ValueError, "default-icount-sleep"):
            check_clock_record("octane", {**base, "default-icount-shift": 3,
                                          "default-icount-sleep": 1})

    def test_octane_second_serial_port_is_a_backed_line(self):
        """Both Octane products fit IOC3 serial port B and the machine
        reads it from the second -serial, so the catalogue lists it as a
        line a launch backs, with its transcript after port A's."""
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        rows = [row for row in catalogue["offerings"]
                if row["product"] in ("octane", "octane2")]
        self.assertEqual({row["product"] for row in rows},
                         {"octane", "octane2"})
        for row in rows:
            with self.subTest(offering=row["id"]):
                self.assertEqual(
                    [(line["name"], line["chardev"], line["kind"],
                      line["serial"]) for line in row["serial-lines"]],
                    [("ioc3-a", "ioc3_a", "console", 0),
                     ("ioc3-b", "ioc3_b", "second-port", 1),
                     ("ioc3-a-record", "ioc3_a_record", "record", 2),
                     ("ioc3-b-record", "ioc3_b_record", "record", 3)])

    def test_l2_links_are_one_line_per_cbrick_l1(self):
        """Each Origin 3000 C-brick L1 has a link line to a rack L2,
        bound by a controller-l2-chardev slot, and the Cx-brick's
        module-owned L1 has none. The link names the l2-controller
        setting, so no line lacks one: a launch can always say whether it
        starts the L2."""
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        topologies = {item["name"]: item for item in catalogue["topologies"]}
        for row in catalogue["offerings"]:
            links = [line for line in row["serial-lines"]
                     if line["kind"] == "l2-link"]
            with self.subTest(offering=row["id"]):
                if row["product"] != "origin3000" or \
                        row["topology"].startswith("origin3900"):
                    self.assertEqual(links, [])
                    continue
                topology = topologies[row["topology"]]
                controllers = [index for index, controller in
                               enumerate(topology["controllers"])
                               if controller["id"].startswith("c")
                               and controller["id"].endswith("-l1")]
                self.assertEqual([line["controller"] for line in links],
                                 controllers)
                self.assertEqual([line["property"] for line in links],
                                 [f"controller-l2-chardev.{i}"
                                  for i in range(len(links))])
                self.assertEqual([line["node"] for line in links],
                                 list(range(len(links))))
                self.assertEqual(len({line["chardev"] for line in links}),
                                 len(links))
                for line in links:
                    self.assertNotIn("serial", line)
                self.assertEqual(
                    [line.get("setting") for line in links],
                    ["l2-controller"] * len(links))
                self.assertIn("l2-controller",
                              [item["name"] for item in row["settings"]])
        definition = next(item for item in catalogue["setting-definitions"]
                          if item["name"] == "l2-controller")
        self.assertEqual(definition["kind"], "boolean")
        self.assertEqual(definition["target"], {"kind": "serial-lines"})
        # A serial-lines setting is offered exactly where a line names
        # it, and every line's setting is one its offering offers.
        for row in catalogue["offerings"]:
            offered = {item["name"] for item in row["settings"]
                       if next(d for d in catalogue["setting-definitions"]
                               if d["name"] == item["name"])["target"][
                                   "kind"] == "serial-lines"}
            named = {line["setting"] for line in row["serial-lines"]
                     if "setting" in line}
            self.assertEqual(offered, named, row["id"])
        optional_offerings = {row["topology"] for row in catalogue["offerings"]
                              if any("setting" in line
                                     for line in row["serial-lines"])}
        self.assertEqual(optional_offerings, {
            "onyx3000", "origin3200", "origin3200-two-ibricks",
            "origin3200-xbrick", "origin3200-with-pbrick",
            "origin3200-with-pxbrick",
            "origin3200-with-ixbrick"}
            | L2_DEFAULT_ON | L2_DEFAULT_OFF)

    def test_firmware_l1_lines_and_setting(self):
        """A topology the machine lets run its C-brick L1s as firmware
        (no routers, partitions, I/O assemblies or module-owned L1) lists,
        per C-brick, a board line, a node link and a signal link, a cable
        per pair, and per I-brick with one host a board line, a cable
        from its host's channel 1 and a console, and names the
        l1-controller setting, behavioural by default, on those lines and
        on each console line; no other offering lists a line of these
        kinds or the setting."""
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        topologies = {item["name"]: item for item in catalogue["topologies"]}
        kinds = {"l1-node-link", "l1-signals", "l1-board", "l1-cable"}
        seen = set()
        for row in catalogue["offerings"]:
            lines = row["serial-lines"]
            links = [line for line in lines if line["kind"] in kinds]
            found = [item for item in row["settings"]
                     if item["name"] == "l1-controller"]
            with self.subTest(offering=row["id"]):
                if row["topology"] not in ("onyx3000", "origin3200",
                                           "origin3200-two-ibricks",
                                           "origin3200-xbrick",
                                           "origin3200-with-pbrick",
                                           "origin3200-with-pxbrick",
                                           "origin3200-with-ixbrick"):
                    self.assertEqual((links, found), ([], []))
                    self.assertFalse([line for line in lines
                                      if line.get("setting") ==
                                      "l1-controller"])
                    continue
                seen.add(row["topology"])
                self.assertEqual(found, [{
                    "name": "l1-controller", "required": False,
                    "default": "behavioural",
                    "default-provenance": "approximated"}])
                signals = [line for line in links
                           if line["kind"] == "l1-signals"]
                nodes = [line for line in links
                         if line["kind"] == "l1-node-link"]
                cables = [line for line in links
                          if line["kind"] == "l1-cable"]
                self.assertEqual([line["controller"] for line in signals],
                                 [0, 1])
                self.assertEqual(
                    [line["property"] for line in signals],
                    [f"controller-l1-signal-chardev.{i}" for i in range(2)])
                self.assertEqual(
                    [(line["property"], line["transport"], line["controller"])
                     for line in nodes],
                    [(f"controller-l1-node-chardev.{i}", 0, i)
                     for i in range(2)])
                boards = [line for line in links if line["kind"] == "l1-board"]
                cbricks = [line for line in boards
                           if line["board"]["brick-type"] == "cbrick"]
                ibricks = [line for line in boards
                           if line["board"]["brick-type"] == "ibrick"]
                self.assertEqual([line["controller"] for line in cbricks],
                                 [0, 1])
                for line in signals + nodes:
                    # A link names its controller and wire, nothing else.
                    self.assertFalse({"board", "firmware-package"}
                                     & set(line))
                for line in boards:
                    self.assertEqual(line["firmware-package"], 0)
                    # Only the I-brick, whose logic board carries a station
                    # address, takes emu-id and mac; each board says which
                    # serials its firmware keeps.
                    self.assertEqual(
                        line.get("station-address", False),
                        line["board"]["brick-type"] == "ibrick")
                    pattern = re.compile(line["system-serial-pattern"])
                    self.assertTrue(pattern.fullmatch("L2100887"))
                    for bad in ("L0000000", "L3999999", "L4123456",
                                "L123456"):
                        self.assertFalse(pattern.fullmatch(bad), bad)
                    # The review's finding: a C-brick keeps no other letter.
                    self.assertEqual(
                        bool(pattern.fullmatch("M2100887")),
                        line["board"]["brick-type"] == "ibrick")
                    self.assertEqual(line["chardev"], "")
                    self.assertNotIn("property", line)
                    self.assertEqual(line["board"]["board-peers"], "on")
                for line in cbricks:
                    entry = topologies[row["topology"]]["controllers"][
                        line["controller"]]["l1"]["node-board"]
                    # One source: the model's node-board entry, whose part
                    # and revision are unknown and so not listed.
                    self.assertEqual(entry["name"], "IP35")
                    self.assertEqual(
                        {key: value for key, value in line["board"].items()
                         if key not in ("rack", "slot", "identity-index",
                                        "pimm0-psc", "pimm1-psc")}, {
                        "brick-type": "cbrick", "board-peers": "on",
                        "node-board-name": entry["name"]})
                # The behavioural L1's rack 1 and the module's number.
                self.assertEqual(
                    [(line["board"]["rack"], line["board"]["slot"])
                     for line in cbricks], [(1, 4), (1, 7)])
                # One module per two processors, each the part's code
                # (400 MHz R12000 8 MB is 2, R14000 500 is 1).
                psc = {"r12000-400mhz-8mb": 2, "r14000-500mhz-8mb": 1,
                       "r14000-600mhz-8mb": 3, "r16000-800mhz-8mb": 5}[
                    row["processor"]["id"]]
                for line in cbricks:
                    self.assertEqual(
                        {k: v for k, v in line["board"].items()
                         if k.startswith("pimm")},
                        {f"pimm{n}-psc": psc for n in range(
                            (row["cpus-per-node"][line["node"]] + 1) // 2)})
                # Distinct node board serials, or the PROM merges the hubs.
                self.assertEqual(
                    [line["board"]["identity-index"] for line in cbricks],
                    [line["node"] for line in cbricks])
                self.assertTrue(ibricks)
                for line in ibricks:
                    # A single I-brick keeps index 0 as the behavioural L1
                    # does; several take their module index, each distinct.
                    self.assertEqual(
                        set(line["board"]) - {"identity-index", "nic-index"},
                        {"brick-type", "board-peers", "rack", "slot"})
                # Each I-brick's NIC follows the earlier bricks' NICs, as
                # the machine numbers them: 0 for the first, then 1, 2.
                self.assertEqual(
                    [line["board"].get("nic-index", 0) for line in ibricks],
                    list(range(len(ibricks))))
                if len(ibricks) > 1:
                    numbers = [line["board"]["identity-index"]
                               for line in ibricks]
                    self.assertEqual(len(set(numbers)), len(numbers))
                else:
                    self.assertNotIn("identity-index", ibricks[0]["board"])
                # C to C on channel 0 at both ends, then each I-brick's
                # one host's channel 1 to the I-brick's channel 0.
                self.assertEqual(
                    [(line["controller"], line["channel"], line["peer"],
                      line["peer-channel"]) for line in cables],
                    [(0, 0, 1, 0)] + [
                        (line["controller"], 1, line["peer"], 0)
                        for line in cables[1:]])
                self.assertEqual({line["peer"] for line in cables[1:]},
                                 {line["controller"] for line in ibricks})
                self.assertEqual({line["setting"] for line in links},
                                 {"l1-controller"})
                # Every line but a board line, which names none, has its own.
                named = [line["chardev"] for line in lines
                         if line["kind"] != "l1-board"]
                self.assertEqual(len(set(named)), len(named))
                self.assertEqual(
                    [(line["name"], line["controller"]) for line in lines
                     if line.get("setting") == "l1-controller"
                     and line["kind"] not in kinds],
                    [("l1", 0), ("l1-node1", 1)] + [
                        (f"l1-ibrick{line['name'][len('l1-board-ibrick'):]}",
                         line["controller"]) for line in ibricks])
        self.assertEqual(len(seen), 7)
        definition = next(item for item in catalogue["setting-definitions"]
                          if item["name"] == "l1-controller")
        self.assertEqual((definition["kind"], definition["target"],
                          definition["values"]),
                         ("enum", {"kind": "serial-lines"},
                          ["behavioural", "firmware"]))

    def test_firmware_l1_lines_need_a_node_board_on_every_cbrick(self):
        """No model entry for the node board lists no firmware lines, and an
        entry on only some C-brick L1s is refused."""
        from sgi_model.model_compile import CompileError
        from sgi_model.model_emit import _l1_firmware_lines

        def topology(boards):
            return {"name": "t", "routers": [], "modules": [
                        {"nodes": [0], "initial_module_number": 4},
                        {"nodes": [1], "initial_module_number": 7}],
                    "controllers": [
                        {"kind": "L1", "module_index": i, "l1": {
                            "profile": "cbrick", **(
                                {"node_board": board} if board else {})}}
                        for i, board in enumerate(boards)]}

        def line(name, chardev, kind, node=0, serial=None, prop=None):
            return {"name": name, "chardev": chardev, "kind": kind,
                    "node": node}

        entry = {"processors": 4, "name": "IP35", "part": "",
                 "revision": ""}
        lines = [line("l1", "l1", "console"),
                 line("l1-node1", "l1_node1", "system-controller", 1)]
        self.assertEqual(
            _l1_firmware_lines(topology([None, None]), (0, 1), line, lines),
            [])
        with self.assertRaisesRegex(CompileError, "only some C-brick L1s"):
            _l1_firmware_lines(topology([entry, None]), (0, 1), line, lines)
        self.assertEqual(len(_l1_firmware_lines(
            topology([entry, entry]), (0, 1), line, lines)), 6)

    def test_l2_controller_defaults(self):
        """The L2 starts by default exactly where the model authors it: on,
        rated approximated, since starting it is a launch choice backed
        by model runs. Every other offering with an L2 link starts without
        it, and one with no link lists no setting."""
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        for row in catalogue["offerings"]:
            found = [item for item in row["settings"]
                     if item["name"] == "l2-controller"]
            with self.subTest(offering=row["id"]):
                if row["topology"] in L2_DEFAULT_ON:
                    self.assertEqual(
                        found, [{"name": "l2-controller", "required": False,
                                 "default": "on",
                                 "default-provenance": "approximated"}])
                elif (row["topology"] in L2_DEFAULT_OFF
                      or row["topology"] in ("onyx3000", "origin3200",
                                             "origin3200-two-ibricks",
                                             "origin3200-xbrick",
                                             "origin3200-with-pbrick",
                                             "origin3200-with-pxbrick",
                                             "origin3200-with-ixbrick")):
                    self.assertEqual(
                        found, [{"name": "l2-controller", "required": False,
                                 "default": "off",
                                 "default-provenance": "approximated"}])
                else:
                    self.assertEqual(found, [])

    def test_board_slots_list_the_baseio_slot_and_the_empty_xio_slots(self):
        """An Origin 2000 or Onyx 2 topology lists its BaseIO slot, whose
        card a machine property picks (a plain BaseIO may be built as the
        BaseIO-G, a BaseIO-G only as itself), and each empty XIO slot with
        the five cards it takes by -device. The Octanes and O2s have their
        own."""
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        with_slots = {item["name"] for item in catalogue["topologies"]
                      if "board-slots" in item}
        self.assertEqual(with_slots, {
            "o2", "o2plus", "octane", "octane2", "onyx2-deskside",
            "onyx2-rack", "origin200-gigachannel", "origin2000-deskside",
            "origin2000-rack"})
        for topology in catalogue["topologies"]:
            if topology["generation"] in ("ip30", "ip32"):
                continue
            for slot in topology.get("board-slots", []):
                with self.subTest(topology=topology["name"],
                                  slot=slot["name"]):
                    names = [item["product"] for item in slot["products"]]
                    if slot["name"] == "io1":
                        self.assertEqual(
                            names, ["io6", "io6g"] if slot["default"] == "io6"
                            else ["io6g"])
                        self.assertEqual(
                            {item["kind"] for item in slot["products"]},
                            {"machine-property"})
                    else:
                        self.assertNotIn("default", slot)
                        self.assertEqual(names, [
                            "menet", "mscsi", "pci-carrier", "pci-shoehorn",
                            "pci-expansion"])
                        self.assertEqual(
                            {item["kind"] for item in slot["products"]},
                            {"device"})

    def test_octane_board_slots_list_the_pci_shoehorn_and_module(self):
        """An Octane lists a PCI shoehorn, empty, in each XIO slot a graphics
        pipe can take, and the PCI module in the port of its own. The
        shoehorn carries the part and revision Octane inventories print, the
        one slot at device 1 and a flash window that reads high; the module
        has no properties of its own."""
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        for topology in catalogue["topologies"]:
            if topology["generation"] != "ip30":
                continue
            with self.subTest(topology=topology["name"]):
                slots = {slot["name"]: slot
                         for slot in topology["board-slots"]}
                self.assertEqual(list(slots), [
                    "widget-9", "widget-10", "widget-11", "widget-12",
                    "widget-13"])
                for name in ("widget-9", "widget-10", "widget-11",
                             "widget-12"):
                    [product] = slots[name]["products"]
                    self.assertEqual(
                        (product["product"], product["device"]),
                        ("pci-shoehorn", "sgi-pci-shoehorn"))
                    self.assertEqual(
                        {item["name"]: item["value"]
                         for item in product["properties"]},
                        {"board-part": "030-1275-004",
                         "board-revision": "A",
                         "flash-empty-reads-high": "true",
                         "first-slot": "1", "slots": "1"})
                [product] = slots["widget-13"]["products"]
                self.assertEqual(
                    (product["product"], product["device"],
                     product["properties"]),
                    ("pci-cage", "sgi-octane-pci-cage", []))

    def test_o2_board_slots_list_the_pci_option_slot_and_flat_panel(self):
        """An O2 or O2+ lists its one PCI slot, device 3 of bus mace.0, and
        the card a launch puts there, with no default: the slot is empty.
        The flat-panel slot is GBE's i2cfp bus and takes the 1600SW."""
        for topology in self.catalogue["topologies"]:
            if topology["generation"] != "ip32":
                continue
            with self.subTest(topology=topology["name"]):
                [slot, panel] = topology["board-slots"]
                self.assertEqual(
                    (panel["name"], panel["placement"]),
                    ("flatpanel", [{"name": "bus", "value": "i2cfp"}]))
                self.assertNotIn("default", panel)
                [adapter] = panel["products"]
                self.assertEqual(
                    (adapter["product"], adapter["device"], adapter["kind"],
                     adapter["properties"]),
                    ("1600sw-flat-panel-adapter",
                     "sgi-o2-1600sw-flat-panel-adapter", "device", []))
                self.assertEqual(slot["name"], "pci")
                self.assertNotIn("default", slot)
                self.assertEqual(
                    {item["name"]: item["value"]
                     for item in slot["placement"]},
                    {"bus": "mace.0", "addr": "3"})
                [product] = slot["products"]
                self.assertEqual(
                    (product["product"], product["device"], product["kind"],
                     product["properties"]),
                    ("lsi53c810", "lsi53c810", "device", []))

    def test_ip53_offerings_list_the_io9_isp12160(self):
        for offering in self.catalogue["offerings"]:
            if offering["product"] not in {"origin350", "onyx350", "tezro",
                                           "onyx4"}:
                continue
            with self.subTest(options=offering["machine-options"]):
                self.assertEqual(offering["scsi-adapters"], [
                    {"type": "scsi", "bus": "scsi.0",
                     "targets": list(range(1, 16)), "boot-target": 1}])

    def test_networks_follow_the_listed_pci_functions(self):
        """Every onboard Ethernet a topology's I/O boards list is one
        offered network, whichever spelling the board's compiler record
        gives its kind: the IO9's BCM5701 counts as an IOC3 does. Each
        derives its address from the machine's mac= plus its position,
        so none collide, and the first is the default."""
        topologies = {item["name"]: item
                      for item in self.catalogue["topologies"]}
        models = {"ioc3": ("ioc3-ethernet", "sgi-ioc3-eth", "ef"),
                  "bcm5701": ("bcm5701-ethernet", "bcm570x", "tg"),
                  "mace": ("mace-ethernet", "sgi-mace-eth", "ec")}
        for offering in self.catalogue["offerings"]:
            if offering.get("launch-recipe") in ("ia64", "jazz", "ip20", "ip12"):
                continue  # its record lists no I/O board
            listed = [function["kind"]
                      for board in topologies[offering["topology"]]
                      ["io-boards"]
                      for function in board.get("pci-functions", [])
                      if function["kind"] == "bcm5701"]
            networks = offering["networks"]
            with self.subTest(options=offering["machine-options"]):
                self.assertEqual(
                    [entry["kind"] for entry in networks
                     if entry["kind"] == "bcm5701-ethernet"],
                    ["bcm5701-ethernet"] * len(listed))
                derived = [entry for entry in networks
                           if entry["mac"]["derived"]]
                addresses = [entry["mac"]["default-address"]
                             for entry in derived]
                self.assertEqual(len(set(addresses)), len(addresses))
                self.assertEqual(
                    [entry["mac"]["offset"] for entry in derived],
                    [networks.index(entry) for entry in derived])
                self.assertEqual([entry["default"] for entry in networks],
                                 [True] + [False] * (len(networks) - 1))
                for entry in networks:
                    kind = next(key for key, value in models.items()
                                if value[0] == entry["kind"])
                    self.assertEqual(entry["nic-model"], models[kind][1])
                    self.assertTrue(entry["interface"].startswith(
                        models[kind][2]))
                    self.assertEqual(entry["nic-mac-option"], "macaddr")
                    if entry["mac"]["derived"]:
                        self.assertEqual(entry["mac"]["machine-property"],
                                         "mac")
                        self.assertTrue(entry["mac"]["default-address"]
                                        .startswith("08:00:69:"))
                    else:
                        self.assertEqual(entry["mac"], {"derived": False})
                netboot = offering["netboot-adapter"]
                if netboot != "unsupported":
                    self.assertEqual(netboot, networks[0]["kind"])

    def test_ip53_offerings_list_the_io9_bcm5701(self):
        for offering in self.catalogue["offerings"]:
            if offering["product"] not in {"origin350", "onyx350", "tezro",
                                           "onyx4"}:
                continue
            with self.subTest(options=offering["machine-options"]):
                self.assertEqual(offering["networks"], [{
                    "kind": "bcm5701-ethernet",
                    "argument": "-netdev ...,id=net0",
                    "nic-model": "bcm570x", "nic-mac-option": "macaddr",
                    "index": 0, "interface": "tg0", "default": True,
                    "required": False,
                    "mac": {"derived": True,
                            "machine-property": "mac", "offset": 0,
                            "default-address": "08:00:69:e1:00:00",
                            "required-prefix": "08:00:69"}}])


class Ip27FirmwareTests(unittest.TestCase):
    """Every SN0 topology carries its product's IP27 flash configuration
    values, and no other generation carries any."""

    def test_sn0_topologies_carry_product_values(self):
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        expected = {
            "origin200": {"machine-type": 1, "flash-read-cycles": 15,
                          "flash-write-cycles": 4},
            "origin2000": {"machine-type": 0, "flash-read-cycles": 8,
                           "flash-write-cycles": 1},
            "onyx2": {"machine-type": 0, "flash-read-cycles": 8,
                      "flash-write-cycles": 1},
        }
        for topology in catalogue["topologies"]:
            with self.subTest(topology=topology["name"]):
                if topology["generation"] == "sn0":
                    self.assertEqual(topology["ip27-firmware"],
                                     expected[topology["product"]])
                else:
                    self.assertNotIn("ip27-firmware", topology)


class Origin300TimekeeperTests(unittest.TestCase):
    def test_origin300_export_has_per_node_timekeeper_policy(self):
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        topologies = {row["name"]: row for row in catalogue["topologies"]
                      if row["product"] == "origin300"}
        policy = {"kind": "m48t35-compatible", "year-base": 1968,
                  "initial-ip27-fixture": False}
        for topology in topologies.values():
            fitted = [index for index, board in enumerate(topology["io-boards"])
                      if board["preset"] == "io8" and "ioc3-serial" in board]
            for index, board in enumerate(topology["io-boards"]):
                with self.subTest(topology=topology["name"], board=index):
                    if index in fitted:
                        self.assertEqual(board.get("system-timekeeper"), policy)
                    else:
                        self.assertNotIn("system-timekeeper", board)
            for offering in catalogue["offerings"]:
                if offering["topology"] != topology["name"]:
                    continue
                nvram = [item for item in offering["storage"]
                         if item["name"].startswith("nvram")]
                expected = []
                for index in range(len(fitted)):
                    expected += [
                        {"name": f"nvram{index}", "size": 32768,
                         "read-only": False, "initial": "zero"},
                        {"name": f"nvram{index}-clock", "size": 16,
                         "read-only": False, "initial": "zero"}]
                self.assertEqual(nvram, expected)
        pair = topologies["origin300-two-chassis"]
        self.assertEqual([board["id"] for board in pair["io-boards"]
                          if "system-timekeeper" in board],
                         ["master-xbridge-bridge-f", "slave-xbridge-bridge-f"])

    def test_origin300_timekeeper_rejects_empty_or_unknown_head(self):
        model = load_checked_system_model(
            INPUTS / "origin300.yaml", model_schema=schema(INPUTS))
        policy = {"kind": "m48t35-compatible", "year_base": 1968,
                  "initial_ip27_fixture": False}
        for head in ("xbridge-bridge-e", "absent", "ioc3"):
            altered = copy.deepcopy(model)
            altered["machine"]["emulation"]["system_timekeepers"] = {head: policy}
            with self.subTest(head=head), self.assertRaises(ResolutionError):
                model_composition.validate_system_timekeepers(altered)


class SourcesRequirementTests(unittest.TestCase):
    """Sources are required on hardware claims, not on harness choices."""

    @classmethod
    def setUpClass(cls):
        cls.schema = schema(INPUTS)
        cls.model = load_checked_system_model(
            INPUTS / "octane2.yaml", model_schema=cls.schema)

    def errors(self, model):
        import jsonschema
        return [error.message for error in
                jsonschema.Draft202012Validator(self.schema).iter_errors(model)]

    def test_harness_without_sources_is_accepted(self):
        model = copy.deepcopy(self.model)
        harness = model["machine"]["harness"]
        self.assertIn("sources", harness)
        del harness["provenance"], harness["sources"]
        self.assertEqual(self.errors(model), [])

    def test_hardware_claim_without_sources_is_refused(self):
        model = copy.deepcopy(self.model)
        wiring = model["machine"]["emulation"]["boot_flash_wiring"]
        del wiring["sources"]
        self.assertTrue(any("sources" in message
                            for message in self.errors(model)))
        model = copy.deepcopy(self.model)
        del model["machine"]["emulation"]["boot_flash_wiring"]["provenance"]
        self.assertTrue(any("provenance" in message
                            for message in self.errors(model)))


class FuelTests(unittest.TestCase):
    def test_fuel_offerings_keep_all_console_ports(self):
        """A fresh Fuel flash answers on L1, and IOC3 serial A and B
        follow it in the machine's serial-line order (A on line 1)."""
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        offerings = [row for row in catalogue["offerings"]
                     if row["product"] == "fuel"]
        self.assertEqual({row["topology"] for row in offerings}, {"fuel"})
        expected = [
            {"kind": "console", "node": 0, "line": 0,
             "argument": "-serial chardev:l1"},
            {"kind": "second-port", "node": 0, "line": 1,
             "argument": "-serial chardev:ioc3_a"},
            {"kind": "second-port", "node": 0, "line": 2,
             "argument": "-serial chardev:ioc3_b"},
        ]
        for row in offerings:
            with self.subTest(topology=row["topology"]):
                self.assertEqual(row["console"], "l1-uart")
                self.assertEqual(row["consoles"], expected)

    def test_bedrock_console_lines_follow_the_machines_line_map(self):
        """Every Origin 300 and Fuel console line is the one the machine
        reads: the L1 first in each node's block of five, then that
        node's IOC3 ports A and B (sgi_sn1_serial_line())."""
        header = (ROOT / "include/hw/mips/sgi/sn-machine.h").read_text()
        per_node = int(re.search(
            r"#define SGI_SN1_SERIAL_LINES_PER_NODE\s+(\d+)", header)[1])
        self.assertIn("node_index * SGI_SN1_SERIAL_LINES_PER_NODE + line",
                      header)
        offsets = {"l1": 0, "ioc3_a": 1, "ioc3_b": 2}
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        seen = 0
        for row in catalogue["offerings"]:
            if row["product"] not in ("origin300", "fuel"):
                continue
            for console in row["consoles"]:
                chardev = console["argument"].split("chardev:")[1]
                node = int(chardev[len("l1_node"):]) \
                    if chardev.startswith("l1_node") else console["node"]
                offset = 0 if chardev.startswith("l1") else offsets[chardev]
                with self.subTest(topology=row["topology"], chardev=chardev):
                    self.assertEqual(console["node"], node)
                    self.assertEqual(console["line"],
                                     node * per_node + offset)
                seen += 1
        self.assertGreater(seen, 0)
        self.assertTrue(any(c["line"] == per_node for row in
                            catalogue["offerings"]
                            for c in row["consoles"]
                            if row["product"] in ("origin300", "fuel")
                            and c["argument"].endswith("l1_node1")))

    def test_no_offering_or_assembly_lists_cpu_properties(self):
        """Every board fits its processor's values itself, so the
        catalogue names no CPU property a launcher must set, and offers
        no override of a reset-mode word the board drives."""
        text = _rendered()["hw/mips/sgi/sgi-machines.json"]
        self.assertNotIn("required-properties", text)
        catalogue = json.loads(text)
        for offering in catalogue["offerings"]:
            names = [item["name"] for item in offering["settings"]]
            with self.subTest(topology=offering["topology"]):
                self.assertNotIn("reset-mode", " ".join(names))

    def test_ip35_firmware_names_each_product_machine_type(self):
        """Keep current firmware words and the explicit Origin 300/Fuel
        policy without changing products that do not select that policy."""
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        ip53_words = {
            "origin350-ip53": 0x589bad85,
            "onyx350-ip53": 0x549caf85,
            "tezro-one-processor": 0x589bad85,
            "tezro-ip53": 0x589bad85,
            "tezro-rack-ip53": 0x589bad85,
            # The IP59 boards all share the 1 GHz, 16 MB word.
            "origin350-ip59": 0x4aedb385,
            "onyx350-ip59": 0x4aedb385,
            "onyx4": 0x4aedb385,
            "onyx4-g2": 0x4aedb385,
            "tezro-ip59": 0x4aedb385,
            "tezro-rack-ip59": 0x4aedb385,
        }
        for topology in catalogue["topologies"]:
            product = topology["product"]
            if topology["name"].endswith("-r16000"):
                # The 800 MHz R16000 C-brick's word is the PROM table's
                # class-0 row at that clock, an approximation.
                self.assertEqual(topology["ip35-firmware"], {
                    "machine-type": 0,
                    "cpu-mode-word": 0x569caf85})
                continue
            if topology["name"].endswith("-r14000-500mhz"):
                # The PROM table's class-0 row for nibble 1 (cbrick.md): the
                # 500 MHz, 8 MiB row, not a captured flash block.
                self.assertEqual(topology["ip35-firmware"], {
                    "machine-type": 0,
                    "cpu-mode-word": 0x549ca985})
                continue
            if topology["name"].endswith("-r14000-600mhz"):
                # The captured 600 MHz R14000 PIMM matches the PROM table's
                # class-0 row for nibble 3 (cbrick.md, the PIMM captures).
                self.assertEqual(topology["ip35-firmware"], {
                    "machine-type": 0,
                    "cpu-mode-word": 0x549cab85})
                continue
            if topology["name"] in ("origin3200", "origin3400", "onyx3000",
                                    "onyx3400-ir", "origin3200-two-ibricks",
                                    "origin3200-xbrick",
                                    "origin3200-with-pbrick",
                                    "origin3200-with-pxbrick",
                                    "origin3200-with-ixbrick",
                                    "origin3400-two-routers",
                                    "origin3400-two-partitions",
                                    "origin3800",
                                    "origin3800-high-bandwidth",
                                    "origin3800-64p",
                                    "origin3800-128p",
                                    "origin3800-256p",
                                    "origin3800-288p",
                                    "origin3800-320p",
                                    "origin3800-352p",
                                    "origin3800-384p",
                                    "origin3800-416p",
                                    "origin3800-448p",
                                    "origin3800-480p",
                                    "origin3800-512p"):
                # The C-brick's machine-type byte and reset-mode word come
                # from the PROM's CPU-configuration table row.
                self.assertEqual(topology["ip35-firmware"], {
                    "machine-type": 0,
                    "cpu-mode-word": 0x5414a785})
                continue
            if topology["name"] in ("origin3900-memory-node",
                                    "origin3900-with-ixbrick"):
                # The same Cx-brick word: the empty board and the I/O brick
                # add none.
                self.assertEqual(topology["ip35-firmware"], {
                    "machine-type": 0, "cpu-mode-word": 0x549cad85})
                continue
            if topology["name"] in ("origin3900-ip53", "origin3900-ip59",
                                    "origin3900-4cx", "origin3900-6cx",
                                    "origin3900-8cx", "origin3900-10cx",
                                    "origin3900-12cx", "origin3900-14cx",
                                    "origin3900-16cx", "origin3900-18cx",
                                    "origin3900-20cx", "origin3900-22cx",
                                    "origin3900-24cx", "origin3900-26cx",
                                    "origin3900-28cx", "origin3900-30cx",
                                    "origin3900-32cx"):
                # The Cx-brick's IP53 word is the table row for its
                # 700 MHz, 8 MiB fit; its IP59 word is the Origin 350's.
                self.assertEqual(topology["ip35-firmware"], {
                    "machine-type": 0,
                    "cpu-mode-word": 0x549cad85
                    if topology["board"] == "ip53"
                    else ip53_words["origin350-ip59"]})
                continue
            if product not in ("origin300", "fuel", "origin350",
                               "onyx350", "tezro", "onyx4"):
                self.assertNotIn("ip35-firmware", topology)
                continue
            with self.subTest(topology=topology["name"]):
                if product in {"origin300", "fuel"}:
                    machine_type = 2 if product == "fuel" else 1
                    expected_mode = 0x549aa985
                elif topology["name"] in ip53_words:
                    machine_type = 0
                    expected_mode = ip53_words[topology["name"]]
                else:
                    machine_type = 1
                    expected_mode = topology["nodes"][0]["cpu-slots"][0][
                        "assembly"]["mode-bits"]
                expected = {"machine-type": machine_type,
                            "cpu-mode-word": expected_mode}
                if product in {"origin300", "fuel"}:
                    expected["disable-empty-cpu-slots"] = product == "origin300"
                self.assertEqual(topology["ip35-firmware"], expected)

    def test_memory_only_board_is_an_extra_cx_brick_offering(self):
        """The Cx-brick sells a zero-processor node board (007-4572-001
        page 13), and the catalogue offers one brick that mixes three
        compute boards with one such board, as its own topology."""
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        [offering] = [item for item in catalogue["offerings"]
                      if item["topology"] == "origin3900-memory-node"]
        self.assertEqual(offering["cpus-per-node"], [4, 4, 4, 0])
        self.assertEqual(offering["smp"], 12)
        [topology] = [item for item in catalogue["topologies"]
                      if item["name"] == "origin3900-memory-node"]
        roles = [node.get("role") for node in topology["nodes"]]
        self.assertEqual(roles, [None, None, None, "memory"])
        # No other topology carries a memory node.
        for item in catalogue["topologies"]:
            if item["name"] != "origin3900-memory-node":
                self.assertTrue(all("role" not in node
                                    for node in item["nodes"]), item["name"])

    def test_two_routers_join_by_their_own_port_cables(self):
        """Each R-brick instance omits its port 1 and port 6 buses and the
        product authors one cable bus per router pair, so each router-to-
        router cable joins the two routers at equal port numbers and each
        router's port appears on one cable only."""
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        [topology] = [item for item in catalogue["topologies"]
                      if item["name"] == "origin3400-two-routers"]
        self.assertEqual(len(topology["routers"]), 2)
        ends = {cable["name"]: [(end["kind"], end["index"], end["port"])
                                for end in cable["ends"]]
                for cable in topology["cables"]}
        self.assertEqual(ends["router-link-1"],
                         [("router", 0, 1), ("router", 1, 1)])
        self.assertEqual(ends["router-link-6"],
                         [("router", 0, 6), ("router", 1, 6)])
        self.assertEqual(
            sorted(value for name, value in ends.items()
                   if not name.startswith("router-link")),
            [[("node", 0, 0), ("router", 0, 2)],
             [("node", 1, 0), ("router", 0, 3)],
             [("node", 2, 0), ("router", 1, 2)],
             [("node", 3, 0), ("router", 1, 3)]])
        router_ports = [end for value in ends.values() for end in value
                        if end[0] == "router"]
        self.assertEqual(len(router_ports), len(set(router_ports)))

    def test_two_partition_origin3400_holds_one_id_per_cbrick(self):
        """The minimum partitioned system (the partitioning datasheet): two
        C-bricks on R-brick ports 2 and 3, an I-brick on each, partition
        IDs 1 and 2 held by the C-brick controllers and none by the I/O or
        router controllers."""
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        topology = next(item for item in catalogue["topologies"]
                        if item["name"] == "origin3400-two-partitions")
        self.assertEqual(
            {c["id"]: c["l1"].get("partition")
             for c in topology["controllers"] if c.get("l1")},
            {"c0-l1": 1, "c1-l1": 2, "ibrick0-l1": None, "ibrick1-l1": None})
        self.assertEqual(
            [(cable["ends"][0]["index"], cable["ends"][1]["port"])
             for cable in topology["cables"]], [(0, 2), (1, 3)])
        self.assertEqual(len(topology["nodes"]), 2)
        io7 = [b for b in topology["io-boards"] if b["preset"] == "io7"]
        self.assertEqual(len(io7), 2)
        offering = next(item for item in catalogue["offerings"]
                        if item["topology"] == "origin3400-two-partitions")
        self.assertEqual(
            offering["machine-options"],
            "origin3000,topology=origin3400-two-partitions,nodes=2")
        # Nothing else carries a partition: no other product is partitioned.
        for other in catalogue["topologies"]:
            if other["name"] == "origin3400-two-partitions":
                continue
            for controller in other["controllers"]:
                self.assertNotIn("partition", controller.get("l1") or {})

    def _origin3800_cables(self, name):
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        [topology] = [item for item in catalogue["topologies"]
                      if item["name"] == name]
        self.assertEqual(len(topology["routers"]), 2)
        self.assertEqual(len(topology["nodes"]), 8)
        ends = {cable["name"]: [(end["kind"], end["index"], end["port"])
                                for end in cable["ends"]]
                for cable in topology["cables"]}
        self.assertEqual(
            sorted(value for name, value in ends.items()
                   if not name.startswith("router-link")),
            [[("node", node, 0), ("router", node // 4, 2 + node % 4)]
             for node in range(8)])
        router_ports = [end for value in ends.values() for end in value
                        if end[0] == "router"]
        self.assertEqual(len(router_ports), len(set(router_ports)))
        return ends, router_ports

    def test_origin3800_default_joins_two_routers_on_two_cables(self):
        """The shipped 32-processor Origin 3800 joins its two eight-port
        R-bricks with two cables, the guide's ten-cable drawing; the port
        numbers, 1 to 1 and 6 to 6, are the cabling draft's (inferred).
        Ports 7 and 8 stay unused. Every 32-processor bundle ships two
        R-bricks, so there is no third."""
        ends, router_ports = self._origin3800_cables("origin3800")
        self.assertEqual(sorted(name for name in ends
                                if name.startswith("router-link")),
                         ["router-link-1", "router-link-6"])
        for port in (1, 6):
            self.assertEqual(ends["router-link-%d" % port],
                             [("router", 0, port), ("router", 1, port)])
        self.assertEqual(len(router_ports), 12)

    def test_origin3800_high_bandwidth_adds_ports_7_and_8(self):
        """The high-bandwidth fit adds two cables, 7 to 7 and 8 to 8, as the
        cabling draft's 32-processor table has it (inferred); it is not an
        orderable option."""
        ends, router_ports = self._origin3800_cables(
            "origin3800-high-bandwidth")
        for port in (1, 6, 7, 8):
            self.assertEqual(ends["router-link-%d" % port],
                             [("router", 0, port), ("router", 1, port)])
        self.assertEqual(len(router_ports), 16)

    def test_origin3400_routers_disable_ports_7_and_8(self):
        """Only the two-router Origin 3400 carries six-port R-bricks; every
        other router keeps all eight ports on (datasheet: R-brick)."""
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        for item in catalogue["topologies"]:
            disabled = {router["id"]: router.get("disabled-ports")
                        for router in item["routers"]}
            with self.subTest(topology=item["name"]):
                if item["name"] == "origin3400-two-routers":
                    self.assertEqual(
                        disabled, {"rbrick0-router": [7, 8],
                                   "rbrick1-router": [7, 8]})
                else:
                    self.assertEqual(set(disabled.values()) - {None}, set())

    def test_later_node_ibricks_list_their_ioc3_lines_and_adapters(self):
        """An I-brick on node n lists its IOC3 port A and record on the
        machine's lines 5n+1 and 5n+3, and each SCSI adapter names its
        host node; the first node's lines stay the fixed ones."""
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        for topology in ("origin3200-two-ibricks", "origin3400-two-partitions"):
            [offering] = [item for item in catalogue["offerings"]
                          if item["topology"] == topology]
            lines = {line["name"]: line for line in offering["serial-lines"]}
            self.assertEqual(
                (lines["ioc3-a-node1"]["kind"], lines["ioc3-a-node1"]["serial"],
                 lines["ioc3-a-node1"]["chardev"]),
                ("second-port", 6, "ioc3_a_node1"), topology)
            self.assertEqual(
                (lines["ioc3-a-node1-record"]["kind"],
                 lines["ioc3-a-node1-record"]["serial"],
                 lines["ioc3-a-node1-record"]["chardev"]),
                ("record", 8, "ioc3_a_node1_record"), topology)
            self.assertNotIn("ioc3-b-node1", lines)
            self.assertEqual([a.get("node") for a in offering["scsi-adapters"]],
                             [0, 1], topology)
        [single] = [item for item in catalogue["offerings"]
                    if item["id"].startswith("origin3200.4-4.r12000")]
        self.assertEqual([line["name"] for line in single["serial-lines"]
                          if "node" in line["name"] and "ioc3" in line["name"]],
                         [])

    def test_second_ibrick_is_a_labelled_model_only_offering(self):
        """An I-brick on each C-brick is in no source, so the offering says
        so, keeps widgets 14 and 15 on each I-brick, and names the I-bricks
        by their host C-bricks (datasheet: a second I-brick)."""
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        [offering] = [item for item in catalogue["offerings"]
                      if item["topology"] == "origin3200-two-ibricks"]
        self.assertIn("not a documented configuration",
                      offering["display-name"])
        self.assertEqual(offering["cpus-per-node"], [4, 4])
        [topology] = [item for item in catalogue["topologies"]
                      if item["name"] == "origin3200-two-ibricks"]
        self.assertIn("not a documented configuration",
                      topology["description"])
        self.assertEqual(
            sorted((a["crossbar-index"], a["node-index"], a["widget"])
                   for a in topology["xio-attachments"]),
            [(0, 0, 14), (0, 0, 15), (1, 1, 14), (1, 1, 15)])
        self.assertEqual(
            [(c["name"], [e["index"] for e in c["ends"]])
             for c in topology["xio-cables"]],
            [("c0-to-ibrick", [0, 0]), ("c1-to-ibrick2", [1, 1])])

    def test_host_gpu_is_a_board_fact_not_a_setting(self):
        """Host GPU drawing is a launch option: the catalogue names the
        property on the boards that take it and lists no setting for it."""
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        self.assertNotIn("gpu", {item["name"] for item in
                                 catalogue["setting-definitions"]})
        self.assertNotIn("board-property", {
            item["target"]["kind"] for item in
            catalogue["setting-definitions"]})
        properties = {}
        for topology in catalogue["topologies"]:
            for slot in (topology.get("graphics") or {}).get("slots", []):
                for family in slot["families"]:
                    properties[family["device"]] = family.get("gpu-property")
        self.assertEqual(properties, {
            "sgi-odyssey": "x-gpu", "sgi-kona": "x-gpu",
            "sgi-mgras": "x-gpu", "psitech-rad4": None,
            "ati-r300": None, "sgi-lg1": None, "sgi-gr2": None})

    def test_settings_follow_what_each_machine_binds(self):
        """The Bedrock board values are offered only where a Bedrock, an
        L1 and an IO8 or Fuel board bind them, an Origin 2000's own
        BaseIO is a board slot rather than a setting, the processor
        part's registers are one prid and one fpu-id, and the O2 requires
        the inputs whose fitted values nobody knows."""
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        definitions = {item["name"] for item in
                       catalogue["setting-definitions"]}
        bedrock = ["board-id-word", "bedrock-revision", "l1-type-code",
                   "l1-revision"]
        records = ["chassis-eeprom", "board-eeprom"]
        routerless = {item["name"] for item in catalogue["topologies"]
                      if not item["routers"]}
        with_kona = {
            item["name"] for item in catalogue["topologies"]
            if any(family["family"] == "kona"
                   for slot in (item.get("graphics") or {}).get("slots", [])
                   for family in slot["families"])}
        self.assertTrue(with_kona)
        expected = {
            "fuel": bedrock + ["ioc3-subsystem-id", "prid"] + records +
                    ["fuel-mac-eeprom"],
            "origin300": bedrock + ["ioc3-subsystem-id", "prid"] + records +
                         ["spd-eeprom", "brick-serial", "debug-switches",
                          "origin300-l1cmd-compat"],
            "origin200": ["prid", "dip-switches", "junk-uart"],
            "origin2000": ["prid", "dip-switches"],
            "onyx2": ["prid", "dip-switches"],
            "origin3000": bedrock + ["prid", "poll-sleep"],
            "origin350": bedrock + ["prid"] + records,
            "onyx350": bedrock + ["prid"] + records,
            "onyx4": bedrock + ["prid"] + records,
            "tezro": bedrock + ["prid"] + records,
            "octane": ["flash-select", "flash-strap", "prid"],
            "octane2": ["flash-select", "flash-strap", "prid"],
            "o2": ["password-clear-input", "rom-at29c040a-protection",
                   "rom-at29c040a-lower-lock", "rom-at29c040a-upper-lock",
                   "identity-eprom-file"],
            "altix330": [],
            "altix350": [],
            "magnum": [],
            "altix3000": ["io9-ethernet-first"],
            "prism": ["l1-type-code"],
            "indigo": [],
        }
        expected["o2plus"] = expected["o2"]
        for row in catalogue["offerings"]:
            names = [item["name"] for item in row["settings"]]
            want = list(expected[row["product"]])
            if row["processor"]["part"] == "R3000A":
                # The IP12 board's own setting.
                want.append("aud1")
            if row["processor"]["part"] == "R12000" and "prid" in want:
                want.insert(want.index("prid") + 1, "fpu-id")
            if row["product"] in ("o2", "o2plus"):
                # The R12000's word and check stay big-endian.
                if row["processor"]["part"] != "R12000":
                    want.append("big-endian")
                want.append("timer-cpu-time")
            if row["product"] == "origin3000" and (
                    row["topology"] in routerless or
                    row["topology"] in L2_DEFAULT_ON or
                    row["topology"] in L2_DEFAULT_OFF):
                want.append("l2-controller")
            if row["topology"] == "onyx3400-ir":
                # The one origin3000 topology with a default pipe.
                want.append("rm-count")
            if row["topology"] in with_kona:
                want.extend(["pixel-depth", "display"])
            if row["topology"] in ("onyx3000", "origin3200",
                                   "origin3200-two-ibricks",
                                   "origin3200-xbrick",
                                   "origin3200-with-pbrick",
                                   "origin3200-with-pxbrick",
                                           "origin3200-with-ixbrick"):
                want.append("l1-controller")
            if "controller-brick-serial" in names:
                # The Origin 300 expansion topologies add their controllers.
                want += ["controller-brick-serial",
                         "controller-board-eeprom"]
            if row["product"] not in ("altix330", "altix350", "altix3000",
                                      "magnum", "prism", "indigo"):
                want.append("idle-detect")
            with self.subTest(offering=row["id"]):
                self.assertEqual(names, want)
                if "poll-sleep" in names:
                    # On from 128 processors unless set, as the machine does.
                    default = next(item["default"] for item in row["settings"]
                                   if item["name"] == "poll-sleep")
                    self.assertEqual(default,
                                     "on" if row["smp"] >= 128 else "off")
                self.assertLessEqual(set(names), definitions)
                for item in row["settings"]:
                    slots = item.get("slots")
                    if slots:
                        self.assertEqual(len(slots["keys"]),
                                         len(slots["labels"]))
                        self.assertEqual(len(set(slots["keys"])),
                                         len(slots["keys"]))
                    if item.get("group"):
                        self.assertIn(item["group"], [
                            g["name"] for g in row["setting-groups"]])
                for group in row["setting-groups"]:
                    self.assertLessEqual(set(group["members"]), set(names))
            for item in row["settings"]:
                if item["name"] == "rm-count":
                    self.assertEqual(
                        (item["default"], item["default-provenance"]),
                        ("2", "inferred"))
                if item["name"] == "junk-uart":
                    # Off unless fitted; no shipped machine is known to
                    # have the part, so there is no default to show.
                    self.assertNotIn("default", item)
                    self.assertFalse(item["required"])
            if row["product"] in ("o2", "o2plus"):
                # No O2 setting is required: each input has a default.
                self.assertEqual(
                    {item["name"] for item in row["settings"]
                     if item["required"]}, set())
                # Each default is an approximation: the board's four. The
                # CPU straps are in the module data, not settings.
                board = ["password-clear-input", "rom-at29c040a-protection",
                         "rom-at29c040a-lower-lock",
                         "rom-at29c040a-upper-lock"]
                self.assertEqual(
                    [item["name"] for item in row["settings"]
                     if "default" in item],
                    board + ["timer-cpu-time", "idle-detect"])
                # The boot matrix and recent runs use password-clear-input=0.
                self.assertEqual(
                    [item["default"] for item in row["settings"]
                     if "default" in item],
                    ["0", "disabled", "unlocked", "unlocked", "off", "off"])
        for row in catalogue["offerings"]:
            for gone in ("overrides", "hardware-inputs", "identity-inputs",
                         "synthesized-firmware-toggle", "disk-bus", "board"):
                self.assertNotIn(gone, row)

    def test_every_default_has_a_provenance_and_a_basis(self):
        """A default is shown with how well it is known and where it is
        read from; a setting with no default shows neither."""
        from sgi_model.settings import DEFAULT_BASIS
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        seen = set()
        for row in catalogue["offerings"]:
            for item in row["settings"]:
                with self.subTest(offering=row["id"], setting=item["name"]):
                    if "default" in item:
                        self.assertIn(item["default-provenance"], {
                            "established", "inferred", "approximated"})
                        self.assertIn(item["name"], DEFAULT_BASIS)
                        seen.add(item["name"])
                    else:
                        self.assertNotIn("default-provenance", item)
        self.assertEqual(seen, set(DEFAULT_BASIS))

    def test_board_id_word_default_is_the_chosen_options(self):
        """The Origin 3000's C-brick processor options bring their own
        board identity word, which the machine applies; the default shown
        is that word, not the unfitted topology's."""
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        topologies = {item["name"]: item for item in catalogue["topologies"]}
        checked = 0
        for row in catalogue["offerings"]:
            for option in topologies[row["topology"]].get(
                    "processor-options", []):
                if (option["assembly"]["id"] != row["processor"]["id"]
                        or "board-id-word" not in option):
                    continue
                default = next(item["default"] for item in row["settings"]
                               if item["name"] == "board-id-word")
                with self.subTest(offering=row["id"]):
                    self.assertEqual(default, str(option["board-id-word"]))
                checked += 1
        # Three options on the Origin 3400 and Onyx 3000 bases, and on each
        # of the Origin 3200's three populations.
        self.assertEqual(checked, 15)

    def test_origin2000_pipe_asks_for_the_baseio_g(self):
        """An Origin 2000's plain BaseIO has no keyboard or mouse port, so
        its graphics record asks a launch with a pipe for the BaseIO-G;
        no other topology's record asks for anything."""
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        for topology in catalogue["topologies"]:
            graphics = topology.get("graphics") or {}
            with self.subTest(topology=topology["name"]):
                if topology["product"] == "origin2000":
                    self.assertEqual(
                        graphics["machine-properties"]["properties"],
                        [{"name": "baseio-preset", "value": "io6g"}])
                    self.assertFalse(graphics["machine-properties"]
                                     ["reason"].endswith("."))
                else:
                    self.assertNotIn("machine-properties", graphics)

    def test_fuel_export_has_system_timekeeper(self):
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        topologies = {row["name"]: row for row in catalogue["topologies"]}
        self.assertIn("fuel", topologies)
        self.assertNotIn("fuel-m48t35-compatible", topologies)
        fitted = topologies["fuel"]["io-boards"]
        self.assertEqual([board["preset"] for board in fitted],
                         ["fuel", "odyssey"])
        self.assertEqual(fitted[0]["system-timekeeper"], {
            "kind": "m48t35-compatible", "year-base": 1968,
            "initial-ip27-fixture": False})
        for row in catalogue["offerings"]:
            if row["product"] != "fuel":
                continue
            self.assertEqual(row["default-topology"], "fuel")
            self.assertEqual(row["storage"], [
                {"name": "node0-flash", "size": 16777216, "read-only": False,
                 "initial": "boot-prom"},
                {"name": "nvram0", "size": 32768, "read-only": False,
                 "initial": "zero"},
                {"name": "nvram0-clock", "size": 16, "read-only": False,
                 "initial": "zero"}])
            self.assertEqual(row["init-inputs"], [
                {"name": "boot-prom", "kind": "ip35-prom",
                 "required": True}])

    def test_system_timekeeper_requires_fitted_fuel_board(self):
        model = load_checked_system_model(
            INPUTS / "fuel.yaml", model_schema=schema(INPUTS))
        for field, value in (("generation", "SN0"),):
            altered = copy.deepcopy(model)
            altered["machine"][field] = value
            with self.subTest(field=field), self.assertRaises(ResolutionError):
                model_composition.validate_system_timekeepers(altered)
        altered = copy.deepcopy(model)
        altered["machine"]["emulation"]["system_timekeepers"]["absent"] = (
            altered["machine"]["emulation"]["system_timekeepers"].pop(
                "ip34-system-board"))
        with self.assertRaises(ResolutionError):
            model_composition.validate_system_timekeepers(altered)

    def test_system_timekeeper_rejects_unknown_clock_policy(self):
        model = load_checked_system_model(
            INPUTS / "fuel.yaml", model_schema=schema(INPUTS))
        for field, value in (("kind", "ds1742"), ("year_base", 1970),
                             ("year_base", True),
                             ("initial_ip27_fixture", True)):
            altered = copy.deepcopy(model)
            altered["machine"]["emulation"]["system_timekeepers"][
                "ip34-system-board"][field] = value
            with self.subTest(field=field), self.assertRaises(ResolutionError):
                model_composition.validate_system_timekeepers(altered)



class Origin350ClockPolicyTests(unittest.TestCase):
    def test_ip53_catalogue_selects_backed_ds1744_timekeepers(self):
        catalogue = json.loads(_rendered()[
            "hw/mips/sgi/sgi-machines.json"])
        names = {"origin350-ip53", "origin350-ip59", "onyx350-ip53",
                 "onyx350-ip59", "onyx4", "tezro-one-processor",
                 "tezro-ip53", "tezro-ip59", "tezro-rack-ip53",
                 "tezro-rack-ip59"}
        topologies = [(row["name"], row) for row in catalogue["topologies"]
                      if row["name"] in names]
        self.assertEqual({name for name, _row in topologies}, names)
        self.assertEqual(len(topologies), len(names))

        for name, topology in topologies:
            with self.subTest(topology=name):
                board = next(row for row in topology["io-boards"]
                             if row["id"] == "io9")
                self.assertEqual(board["system-timekeeper"], {
                    "kind": "ds1744", "year-base": 1968,
                    "initial-ip27-fixture": False})
                self.assertNotIn("ds1742", board)
                self.assertNotIn("ds1742-fresh-year-base", board)
                offerings = [row for row in catalogue["offerings"]
                             if row["topology"] == name]
                self.assertTrue(offerings)
                for offering in offerings:
                    storage = {item["name"]: item
                               for item in offering["storage"]}
                    self.assertEqual(storage["nvram0"]["size"], 32768)
                    self.assertEqual(storage["nvram0-clock"]["size"], 16)
                    self.assertEqual(storage["nvram0"]["initial"], "zero")
                    self.assertEqual(storage["nvram0-clock"]["initial"],
                                     "zero")
                    self.assertFalse(any(
                        resource["kind"] == "ds1742"
                        for resource in offering["resources"]))


if __name__ == "__main__":
    unittest.main()
