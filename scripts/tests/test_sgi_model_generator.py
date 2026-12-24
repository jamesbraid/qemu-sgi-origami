# SPDX-License-Identifier: BSD-3-Clause

"""Tests for the standalone SGI machine-model generator."""

import copy
import functools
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
ONE_MODULE = (pathlib.Path(__file__).resolve().parent
              / "system-model-fixtures/one-module")
# The machines of C-bricks, without and with a router.
ROUTERLESS_IP35 = {"onyx3000", "origin3200"}
ROUTED_IP35 = {"origin3400", "onyx3400", "origin3800"}
sys.path.insert(0, str(ROOT / "scripts"))

from sgi_model import catalogue
from sgi_model import model_composition
from sgi_model import model_graphics
from sgi_model.exceptions import ResolutionError
from sgi_model.model_validation import load_checked_system_model, schema
from sgi_model.model_qemu import generate_qemu_inputs, render_qemu_inputs
from sgi_model.model_validation import discover_model_paths
from sgi_model.system_model import _layer
from sgi_model import running_doc
from sgi_model.model_emit import render_build
from sgi_model.model_qemu import compile_topologies
from sgi_model.modules import MODULE_TYPES
from sgi_model.registry import (
    MACHINES, check_clock_record, clock_record,
)


@functools.cache
def _rendered():
    """The catalogue export, rendered once: a render parses every model
    file, and the tests only read it."""
    return render_qemu_inputs(INPUTS)


@functools.cache
def _catalogue():
    return catalogue.parse(_rendered())


@functools.cache
def _builds():
    """Every configuration the catalogue is made from, as a build record."""
    families = {name: spec["family"] for spec in MACHINES.values()
                for name in spec.get("builds", ())}
    for kind in MODULE_TYPES:
        for name, _ids in kind["from"]:
            families[name] = next(
                spec["family"] for spec in MACHINES.values()
                if kind["name"] in spec.get("modules", ()))
    return {name: render_build(entry, families[name])
            for name, entry in compile_topologies(INPUTS).items()}


@functools.cache
def _descriptions():
    """What QEMU says of each machine's default configuration, with the name
    of the build record it comes from; the manual keeps a copy that
    tests/functional/mips64/test_sgi_manual_commands.py holds current."""
    return running_doc.load(ROOT)["configurations"]


def _record(spec):
    """The build record @spec's node boards come from: all of a machine that
    is not assembled from modules."""
    machine, _, processor = spec.partition(":")
    entry = MACHINES[machine]
    records = [_builds()[name]
               for name in entry.get("builds", entry.get("nodes-from"))]
    if processor:
        return next(record for record in records
                    for slot in record["nodes"][0]["cpu-slots"]
                    if slot["assembly"]["id"] == processor)
    return records[0]


def _fixed():
    """Each description of a machine built from one record, with both."""
    return [(name, description, _record(name))
            for name, description in _descriptions().items()
            if "builds" in MACHINES[name.partition(":")[0]]]


def _place(topology):
    """The location a part of a one-module machine gives, if it has modules."""
    return {"at": module["at"] for module in topology.get("modules", [])}


class GeneratorTests(unittest.TestCase):
    def test_onyx4_builds_only_the_ip59(self):
        topology = _builds()["onyx4"]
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

    def test_ip27_chassis_default_to_the_shipped_256_mib_node_board(self):
        # SGI sold no Origin 2000 or Onyx2 node board under 256 MB
        # (remanufactured Origin 2000 guide 1068 printed page 7, Onyx2
        # guide 1073 printed page 3), so every topology defaults to 256 MiB
        # per node while the 64 MiB DIMM pair stays selectable
        # (007-3439-002 printed page 35).
        fitted = [item for item in _catalogue()["machines"]
                  if MACHINES[item["name"]]["family"]
                  in ("origin2000", "onyx2")]
        self.assertTrue(fitted)
        for item in fitted:
            for processor in item["processors"]:
                memory = processor["memory"]
                with self.subTest(machine=item["name"],
                                  processor=processor["id"]):
                    self.assertEqual(memory["default-mib"], 256)
                    self.assertIn(64, memory["accepted-mib"])
                    self.assertIn(256, memory["accepted-mib"])

    def test_default_export_is_complete(self):
        self.assertEqual({machine["name"]
                          for machine in _catalogue()["machines"]},
                         set(MACHINES))
        self.assertEqual(set(_catalogue()["builds"]),
                         {name for spec in MACHINES.values()
                          for name in spec.get("builds", ())})
        self.assertEqual({name for spec in MACHINES.values()
                          if "builds" not in spec
                          for name in spec.get("modules", ())},
                         {kind["name"] for kind in MODULE_TYPES})
        for name, record in _catalogue()["builds"].items():
            with self.subTest(build=name):
                self.assertEqual(record["build"], _builds()[name])

    def test_every_authored_model_layer_has_supported_structure(self):
        layers = sorted((INPUTS / "layers").rglob("*.yaml"))
        self.assertEqual(len(list(INPUTS.rglob("*.yaml"))), 186)
        self.assertEqual(len(discover_model_paths(INPUTS)), 46)
        self.assertEqual(len(layers), 138)

        for path in layers:
            with self.subTest(path=path.relative_to(INPUTS)):
                self.assertIn(_layer(path)["kind"], {
                    "architecture", "assembly", "module", "product"})

    def test_cli_exports_to_an_empty_tree(self):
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
                set(_rendered()))
            self.assertEqual(set(paths), {
                path for path in tree.rglob("*") if path.is_file()})


class GraphicsPipeTests(unittest.TestCase):
    """The graphics slots, products and refusals each topology lists."""

    @classmethod
    def setUpClass(cls):
        cls.families = model_graphics.load_graphics_products(INPUTS)

    def section(self, products, name="io3", **slot):
        return {"max_pipes": 1, "headless": True, "slots": [
            {"name": name, "description": "XIO slot",
             "placement": {"slot": "{name}"}, **slot,
             "families": [{"family": "mgras", "products": products}]}]}

    def resolve(self, section):
        return model_graphics.resolve_graphics("test", section, self.families)

    def topology(self, name):
        return _builds()[name]

    def test_every_record_keeps_the_rules(self):
        seen = {}
        for topology in _builds().values():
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
                        self.assertEqual(
                            seen.setdefault(key, product["description"]),
                            product["description"])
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
                           for topology in _builds().values()])
        for absent in ('"reality"', '"v6"', '"v8"',
                       '"rad1"', '"rad4c-km"', "dplex"):
            self.assertNotIn(absent, text)
        # The GVO option board answers its option mask, its 0xc6 channel and
        # LoadXilinx (hw/misc/sgi-kona.c), so the DG5-2 with GVO is offered
        # as a display value. Its video output is not modelled, so the GVO
        # is never a family or product, and no other option board appears.
        # Only a "display" value entry named exactly dg5-2-gvo, in a
        # product's settings, may mention gvo, in any case.
        for topology in _builds().values():
            self.assertEqual(self.gvo_mentions(topology.get("graphics")), [])
        lowered = text.lower()
        for absent in ("hdgvo", "dvp", "sirius"):
            self.assertNotIn(absent, lowered)
        # The TVO's box control channel is modelled: it is the display value
        # dg5-2-tvo, the refusals of that value and a limitation's wording.
        for topology in _builds().values():
            self.assertEqual(self.tvo_mentions(topology.get("graphics")), [])

    def tvo_mentions(self, node, allowed=False):
        """Return the strings and keys that mention tvo outside a display
        value entry named dg5-2-tvo, a refusal and a limitation."""
        found = []
        if isinstance(node, dict):
            ok = allowed or node.get("value") == "dg5-2-tvo"
            for key, child in node.items():
                if "tvo" in key.lower() and not ok:
                    found.append(key)
                found += self.tvo_mentions(
                    child, ok or key in ("refusals", "limitations"))
        elif isinstance(node, list):
            for child in node:
                found += self.tvo_mentions(child, allowed)
        elif isinstance(node, str):
            if "tvo" in node.lower() and not allowed:
                found.append(node)
        return found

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

    def test_pipe_limits(self):
        limits = {topology["name"]: topology["graphics"]["max-pipes"]
                  for topology in _builds().values()
                  if topology.get("graphics")}
        self.assertEqual(limits.pop("onyx3400-ir"), 4)
        self.assertEqual(limits.pop("onyx2-rack"), 2)
        self.assertEqual(limits.pop("onyx4-g2"), 2)
        self.assertEqual(limits.pop("indigo-ip20"), 2)
        self.assertEqual(limits.pop("indigo-ip12"), 2)
        self.assertEqual(limits.pop("prism-power"), 2)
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
        self.assertEqual(slots["pci-6"]["placement"],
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
    """Every topology names the writable stores a launcher attaches and the
    images that create them."""

    def test_ioc3_timekeeper_starts_from_the_fresh_ip27_image(self):
        """An IOC3 Timekeeper with no backing installs the fresh IP27
        image, so a new machine's NVRAM file starts from it too. A
        selected system Timekeeper turns that fixture off. The IP53
        DS1744-compatible profiles start their backed image from zeroes.
        An IX-brick's IO9 timekeeper starts from zeroes too."""
        for name, topology in _descriptions().items():
            nvram = {item["initial"] for item in topology["stores"]
                     if item["name"].startswith("nvram")
                     and not item["name"].endswith("-clock")}
            build = _record(name)
            expected = (
                {"ip27-nvram"} if build["generation"] == "sn0" else
                set() if build["nodes"][0]["asic-kind"] == "shub" else
                {"zero"})
            with self.subTest(topology=name):
                self.assertEqual(nvram, expected)

    def test_module_controllers_have_a_configuration_nvram(self):
        """One store per module system controller: each Origin 200 module's
        embedded ELSC, each Origin 2000 or Onyx2 module's MSC, and none
        where an L1 or no controller manages the module."""
        for name, topology in _descriptions().items():
            names = [item["name"] for item in topology["stores"]
                     if item["initial"] == "controller-nvram"]
            expected = 1 if _record(name)["generation"] == "sn0" else 0
            with self.subTest(topology=name):
                self.assertEqual(names, [f"module{index}-nvram"
                                         for index in range(expected)])

    def test_scsi_adapters_follow_the_listed_pci_functions(self):
        """Every SCSI host adapter a topology's I/O boards list is one
        described bus, whichever spelling the board's own compiler
        record gives its kind: the IO9's ISP12160 counts as the IP45's
        does. Boards built from a preset list no functions here and are
        left to the preset."""
        targets = {"isp1040": list(range(1, 8)),
                   "isp12160": list(range(1, 16))}
        for name, topology, record in _fixed():
            boards = record["io-boards"]
            listed = [function["kind"] for board in boards
                      for function in board.get("pci-functions", [])]
            if not listed:
                continue
            # An I-brick's Fibre Channel card is built from its preset and
            # takes the first bus.
            fibre = sum(board["preset"] == "io7" and board.get("fibre-channel")
                        for board in boards)
            expected = [{"type": "scsi", "bus": f"scsi.{index + fibre}",
                         "targets": targets[kind], "boot-target": 1,
                         **_place(topology)}
                        for index, kind in enumerate(
                            kind for kind in listed if kind in targets)]
            expected = [item for item in topology["scsi-buses"]
                        if item["type"] == "fc-loop"] + expected
            with self.subTest(topology=name):
                self.assertEqual(topology["scsi-buses"], expected)

    def test_descriptions_carry_the_facts_launchers_need(self):
        """Every machine names what its host id derives from and how its
        clock may be set, and its configuration the serial lines a launch
        backs, with no two at one -serial position."""
        for name, found in _descriptions().items():
            with self.subTest(machine=name):
                positions = [line["serial"] for line in found["serial-lines"]
                             if "serial" in line]
                self.assertTrue(positions)
                self.assertEqual(len(positions), len(set(positions)))
        for machine in _catalogue()["machines"]:
            name = machine["name"]
            with self.subTest(machine=name):
                self.assertEqual(machine["hostid-source"] == "o2",
                                 name in ("o2", "o2plus"))
                self.assertIn(machine["hostid-source"],
                              {"text", "module", "address", "o2", "none"})

    def test_no_machine_counts_instructions_unasked(self):
        optional = ("default-icount-shift", "default-icount-sleep",
                    "icount-off-setting")
        for machine in _catalogue()["machines"]:
            with self.subTest(machine=machine["name"]):
                self.assertFalse(set(optional) & set(machine["clock"]))
        clock = clock_record("o2")
        self.assertEqual((clock["icount-shifts"], clock["icount-off"]),
                         ([], True))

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
        for name in ("octane", "octane2"):
            with self.subTest(topology=name):
                self.assertEqual(
                    [(line["name"], line["chardev"], line["kind"],
                      line["serial"])
                     for line in _descriptions()[name]["serial-lines"]],
                    [("ioc3-a", "ioc3_a", "console", 0),
                     ("ioc3-b", "ioc3_b", "second-port", 1),
                     ("ioc3-a-record", "ioc3_a_record", "record", 2),
                     ("ioc3-b-record", "ioc3_b_record", "record", 3)])

    def test_l2_links_are_one_line_per_cbrick_l1(self):
        """Each Origin 3000 C-brick L1 has a link line to a rack L2,
        bound by a controller-l2-chardev slot, and the Cx-brick's
        module-owned L1 has none. The link names the l2-controller
        property, so no line lacks one: a launch can always say whether it
        starts the L2."""
        for name, topology in _descriptions().items():
            links = [line for line in topology["serial-lines"]
                     if line["kind"] == "l2-link"]
            with self.subTest(topology=name):
                if name not in ROUTERLESS_IP35 | ROUTED_IP35:
                    self.assertEqual(links, [])
                    continue
                self.assertEqual([line["controller"] for line in links],
                                 list(range(len(topology["population"]))))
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
        definitions = {item["name"]: item
                       for item in _catalogue()["properties"]}
        definition = definitions["l2-controller"]
        self.assertEqual(definition["kind"], "boolean")
        self.assertEqual(definition["target"], {"kind": "serial-lines"})
        # A serial-lines property is described exactly where a line names it.
        for name, topology in _descriptions().items():
            offered = {
                item["name"] for item in topology["properties"]
                if definitions[item["name"]]["target"]["kind"] ==
                "serial-lines"}
            named = {line["setting"] for line in topology["serial-lines"]
                     if "setting" in line}
            self.assertEqual(offered, named, name)

    def test_firmware_l1_lines_and_property(self):
        """A topology the machine lets run its C-brick L1s as firmware
        (no routers, partitions, I/O assemblies or module-owned L1) lists,
        per C-brick, a board line, a node link and a signal link, a cable
        per pair, and per I-brick with one host a board line, a cable
        from its host's channel 1 and a console, and names the
        l1-controller property, behavioural by default, on those lines and
        on each console line; no other topology lists a line of these
        kinds or the property."""
        kinds = {"l1-node-link", "l1-signals", "l1-board", "l1-cable"}
        for name, topology in _descriptions().items():
            lines = topology["serial-lines"]
            links = [line for line in lines if line["kind"] in kinds]
            found = [item for item in topology["properties"]
                     if item["name"] == "l1-controller"]
            with self.subTest(topology=name):
                if name not in ROUTERLESS_IP35:
                    self.assertEqual((links, found), ([], []))
                    self.assertFalse([line for line in lines
                                      if line.get("setting") ==
                                      "l1-controller"])
                    continue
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
                    entry = _record(name)["controllers"][
                        line["controller"]]["l1"]["node-board"]
                    # One source: the model's node-board entry, whose part
                    # and revision are unknown and so not listed.
                    self.assertEqual(entry["name"], "IP35")
                    self.assertEqual(
                        {key: value for key, value in line["board"].items()
                         if key not in ("rack", "slot", "identity-index")}, {
                        "brick-type": "cbrick", "board-peers": "on",
                        "node-board-name": entry["name"],
                        # A 400 MHz R12000 processor module's code.
                        "pimm0-psc": 2, "pimm1-psc": 2})
                # The behavioural L1's rack 1 and the module's number.
                self.assertEqual(
                    [(line["board"]["rack"], line["board"]["slot"])
                     for line in cbricks], [(1, 4), (1, 7)])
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
        definition = next(item for item in _catalogue()["properties"]
                          if item["name"] == "l1-controller")
        self.assertEqual((definition["kind"], definition["target"],
                          definition["values"]),
                         ("enum", {"kind": "serial-lines"},
                          ["behavioural", "firmware"]))

    def test_the_l2_controller_is_off_by_default(self):
        """Starting the L2 is a launch choice, not a fact of the machine."""
        for name, topology in _descriptions().items():
            found = [item for item in topology["properties"]
                     if item["name"] == "l2-controller"]
            with self.subTest(topology=name):
                self.assertEqual(found, [
                    {"name": "l2-controller", "required": False,
                     "default": "off", "default-provenance": "approximated"}]
                    if name in ROUTERLESS_IP35 | ROUTED_IP35 else [])

    def test_board_slots_list_the_baseio_slot_and_the_empty_xio_slots(self):
        """An Origin 2000 or Onyx 2 topology lists its BaseIO slot, whose
        card a machine property picks (a plain BaseIO may be built as the
        BaseIO-G, a BaseIO-G only as itself), and each empty XIO slot with
        the five cards it takes by -device. The Octanes, O2s and I-bricks
        have their own."""
        ibricks = {"origin3200", "origin3400", "origin3800", "origin3900",
                   "onyx3000", "onyx3400"}
        with_slots = {name for name, item in _descriptions().items()
                      if "board-slots" in item} - ibricks
        self.assertEqual(with_slots, {
            "o2", "o2plus", "octane", "octane2", "onyx2-deskside",
            "onyx2-rack", "origin2000-deskside",
            "origin2000-rack"})
        for name, topology in _descriptions().items():
            if (_record(name)["generation"] in ("ip30", "ip32")
                    or name in ibricks):
                continue
            for slot in topology.get("board-slots", []):
                with self.subTest(topology=name,
                                  slot=slot["name"]):
                    names = [item["product"] for item in slot["products"]]
                    if slot["name"] == "io1":
                        self.assertEqual(
                            names, ["io6", "io6g"] if slot["default"] == "io6"
                            else ["io6g"])
                        self.assertEqual(
                            {item["kind"] for item in slot["products"]},
                            {"machine-property"})
                        # The Onyx2 has no baseio-preset to give.
                        self.assertEqual(
                            [len(item["properties"])
                             for item in slot["products"]],
                            [1, 1] if len(names) > 1 else [0])
                    else:
                        self.assertNotIn("default", slot)
                        self.assertEqual(names, [
                            "menet", "mscsi", "pci-carrier", "pci-shoehorn",
                            "pci-expansion"])
                        self.assertEqual(
                            {item["kind"] for item in slot["products"]},
                            {"device"})
                        self.assertEqual(slot["placement"], [
                            {"name": "slot", "value": slot["name"]}])
        # The deskside has one Crossbow, the rack one for each two node boards.
        self.assertEqual(
            {name: [slot["name"] for slot in _descriptions()[name]["board-slots"]]
             for name in ("onyx2-deskside", "onyx2-rack")},
            {"onyx2-deskside": ["io1", "io2", "io3", "io5", "io6"],
             "onyx2-rack": ["io1", "io2", "io4", "io5", "io6",
                            "io8", "io9", "io10", "io11", "io12"]})

    def test_i_brick_board_slots_list_the_free_pci_slots(self):
        """An I-brick lists its PCI slots the default machine leaves empty,
        each with the bus and device number of a Fibre Channel adapter."""
        for name in ("origin3200", "origin3400", "origin3800", "origin3900",
                     "onyx3000", "onyx3400"):
            with self.subTest(topology=name):
                slots = _descriptions()[name]["board-slots"]
                self.assertEqual(
                    [(slot["name"].partition("-")[2],
                      [item["value"] for item in slot["placement"]],
                      [item["device"] for item in slot["products"]])
                     for slot in slots],
                    [(f"pci{bus}-{device}",
                      [f"ibrick-brick-head-{head}.0", str(device)],
                      ["qlogic-isp2200"])
                     for bus, head, device in ((1, "f", 2), (1, "f", 3),
                                               (2, "e", 1), (2, "e", 2))])

    def test_octane_board_slots_list_the_pci_shoehorn_and_module(self):
        """An Octane lists a PCI shoehorn, empty, in each XIO slot a graphics
        pipe can take, and the PCI module in the port of its own. The
        shoehorn carries the part and revision Octane inventories print, the
        one slot at device 1 and a flash window that reads high; the module
        has no properties of its own."""
        for name in ("octane", "octane2"):
            with self.subTest(topology=name):
                slots = {slot["name"]: slot
                         for slot in _descriptions()[name]["board-slots"]}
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
        for name in ("o2", "o2plus"):
            with self.subTest(topology=name):
                [slot, panel] = _descriptions()[name]["board-slots"]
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

    def test_ip53_machines_list_the_io9_isp12160(self):
        for name, topology in _descriptions().items():
            if _record(name)["product"] not in {"origin350", "onyx350",
                                                  "tezro", "onyx4"}:
                continue
            with self.subTest(topology=name):
                self.assertEqual(topology["scsi-buses"], [
                    {"type": "scsi", "bus": "scsi.0",
                     "targets": list(range(1, 16)), "boot-target": 1,
                     **_place(topology)}])

    def test_networks_follow_the_listed_pci_functions(self):
        """Every onboard Ethernet a topology's I/O boards list is one
        described network, whichever spelling the board's compiler record
        gives its kind: the IO9's BCM5701 counts as an IOC3 does. Each
        derives its address from the machine's mac= plus its position,
        so none collide, and the first is the default."""
        models = {"ioc3": ("ioc3-ethernet", "sgi-ioc3-eth", "ef"),
                  "bcm5701": ("bcm5701-ethernet", "bcm570x", "tg"),
                  "mace": ("mace-ethernet", "sgi-mace-eth", "ec")}
        for name, topology in _descriptions().items():
            if _record(name)["generation"] in ("ia64", "jazz", "ip20",
                                                 "ip12", "visws"):
                continue  # its record lists no I/O board
            listed = [function["kind"]
                      for board in _record(name)["io-boards"]
                      for function in board.get("pci-functions", [])
                      if function["kind"] == "bcm5701"]
            networks = topology["networks"]
            with self.subTest(topology=name):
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

    def test_ip53_machines_list_the_io9_bcm5701(self):
        for name, topology in _descriptions().items():
            if _record(name)["product"] not in {"origin350", "onyx350",
                                                  "tezro", "onyx4"}:
                continue
            with self.subTest(topology=name):
                self.assertEqual(topology["networks"], [{
                    "kind": "bcm5701-ethernet",
                    "nic-model": "bcm570x", "nic-mac-option": "macaddr",
                    "index": 0, "interface": "tg0", "default": True,
                    **_place(topology),
                    "required": False,
                    "mac": {"derived": True,
                            "machine-property": "mac", "offset": 0,
                            "default-address": "08:00:69:e1:00:00",
                            "required-prefix": "08:00:69"}}])


class Ip27FirmwareTests(unittest.TestCase):
    """Every SN0 topology carries its product's IP27 flash configuration
    values, and no other generation carries any."""

    def test_sn0_topologies_carry_product_values(self):
        expected = {
            "origin200": {"machine-type": 1, "flash-read-cycles": 15,
                          "flash-write-cycles": 4},
            "origin2000": {"machine-type": 0, "flash-read-cycles": 8,
                           "flash-write-cycles": 1},
            "onyx2": {"machine-type": 0, "flash-read-cycles": 8,
                      "flash-write-cycles": 1},
        }
        for topology in _builds().values():
            with self.subTest(topology=topology["name"]):
                if topology["generation"] == "sn0":
                    self.assertEqual(topology["ip27-firmware"],
                                     expected[topology["product"]])
                else:
                    self.assertNotIn("ip27-firmware", topology)


class Origin300TimekeeperTests(unittest.TestCase):
    def test_origin300_export_has_per_node_timekeeper_policy(self):
        topologies = {name: row for name, row in _builds().items()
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
        pair = topologies["origin300-two-chassis"]
        self.assertEqual([board["id"] for board in pair["io-boards"]
                          if "system-timekeeper" in board],
                         ["master-xbridge-bridge-f", "slave-xbridge-bridge-f"])

    def test_origin300_timekeeper_rejects_empty_or_unknown_head(self):
        model = load_checked_system_model(
            ONE_MODULE / "origin300.yaml", model_schema=schema(INPUTS))
        policy = {"kind": "m48t35-compatible", "year_base": 1968,
                  "initial_ip27_fixture": False}
        for head in ("xbridge-bridge-e", "absent", "ioc3"):
            altered = copy.deepcopy(model)
            altered["machine"]["emulation"]["system_timekeepers"] = {head: policy}
            with self.subTest(head=head), self.assertRaises(ResolutionError):
                model_composition.validate_system_timekeepers(altered)


class SourcesRequirementTests(unittest.TestCase):
    """Sources are required on hardware claims."""

    @classmethod
    def setUpClass(cls):
        cls.schema = schema(INPUTS)
        cls.model = load_checked_system_model(
            INPUTS / "octane2.yaml", model_schema=cls.schema)

    def errors(self, model):
        import jsonschema
        return [error.message for error in
                jsonschema.Draft202012Validator(self.schema).iter_errors(model)]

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
    def test_fuel_keeps_all_console_ports(self):
        """A fresh Fuel flash answers on L1, and IOC3 serial A and B
        follow it in the machine's serial-line order (A on line 1; B is
        where the machine's tablet goes)."""
        self.assertEqual(
            [(line["name"], line["kind"], line["node"], line["serial"])
             for line in _descriptions()["fuel"]["serial-lines"]
             if line["kind"] != "record"],
            [("l1", "console", 0, 0), ("ioc3-a", "second-port", 0, 1),
             ("ioc3-b", "tablet", 0, 2)])

    def test_bedrock_console_lines_follow_the_machines_line_map(self):
        """Every Origin 300, Origin 3000 and Fuel console line is the one the machine
        reads: the L1 first in each node's block of five, then that
        node's IOC3 ports A and B (sgi_sn1_serial_line())."""
        header = (ROOT / "include/hw/mips/sgi/sn-machine.h").read_text()
        per_node = int(re.search(
            r"#define SGI_SN1_SERIAL_LINES_PER_NODE\s+(\d+)", header)[1])
        self.assertIn("node_index * SGI_SN1_SERIAL_LINES_PER_NODE + line",
                      header)
        offsets = {"l1": 0, "ioc3_a": 1, "ioc3_b": 2}
        seen = set()
        for name, topology in _descriptions().items():
            if _record(name)["product"] not in (
                    "origin300", "origin3000", "fuel"):
                continue
            for line in topology["serial-lines"]:
                if line["kind"] == "record" or "serial" not in line:
                    continue
                chardev = line["chardev"]
                node = int(chardev[len("l1_node"):]) \
                    if chardev.startswith("l1_node") else line["node"]
                offset = 0 if chardev.startswith("l1") else offsets[chardev]
                with self.subTest(topology=name, chardev=chardev):
                    self.assertEqual(line["node"], node)
                    self.assertEqual(line["serial"], node * per_node + offset)
                seen.add((chardev, line["serial"]))
        self.assertIn(("l1_node1", per_node), seen)

    def test_nothing_lists_cpu_properties_a_launcher_must_set(self):
        """Every board fits its processor's values itself, so the
        catalogue names no CPU property a launcher must set, and takes no
        override of a reset-mode word the board drives."""
        text = "".join(_rendered().values())
        self.assertNotIn("required-properties", text)
        self.assertFalse([item["name"] for item in _catalogue()["properties"]
                          if "reset-mode" in item["name"]])

    def test_ip35_firmware_names_each_product_machine_type(self):
        """Keep current firmware words and the explicit Origin 300/Fuel
        policy without changing products that do not select that policy."""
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
        for topology in _builds().values():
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

    def test_two_routers_join_by_their_own_port_cables(self):
        """Each R-brick instance omits its port 1 and port 6 buses and the
        product authors one cable bus per router pair, so each router-to-
        router cable joins the two routers at equal port numbers and each
        router's port appears on one cable only."""
        topology = _builds()["origin3400-two-routers"]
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

    def test_origin3400_routers_disable_ports_7_and_8(self):
        """Only the two-router Origin 3400 carries six-port R-bricks; every
        other router keeps all eight ports on (datasheet: R-brick)."""
        for item in _builds().values():
            disabled = {router["id"]: router.get("disabled-ports")
                        for router in item["routers"]}
            with self.subTest(topology=item["name"]):
                if item["name"] == "origin3400-two-routers":
                    self.assertEqual(
                        disabled, {"rbrick0-router": [7, 8],
                                   "rbrick1-router": [7, 8]})
                else:
                    self.assertEqual(set(disabled.values()) - {None}, set())

    def test_host_gpu_is_a_board_fact_not_a_machine_property(self):
        """Host GPU drawing is a launch option: the catalogue names the
        property on the boards that take it and not among the machine's."""
        self.assertNotIn("gpu", {item["name"] for item in
                                 _catalogue()["properties"]})
        self.assertNotIn("board-property", {
            item["target"]["kind"] for item in _catalogue()["properties"]})
        properties = {}
        for topology in _builds().values():
            for slot in (topology.get("graphics") or {}).get("slots", []):
                for family in slot["families"]:
                    properties[family["device"]] = family.get("gpu-property")
        self.assertEqual(properties, {
            "sgi-odyssey": "x-gpu", "sgi-kona": "x-gpu",
            "sgi-mgras": "x-gpu", "psitech-rad4": None,
            "ati-r300": None, "sgi-lg1": None, "sgi-gr2": None})

    def test_properties_follow_what_each_machine_binds(self):
        """The Bedrock board values are described only where a Bedrock, an
        L1 and an IO8 or Fuel board bind them, an Origin 2000's own
        BaseIO is a board slot rather than a property, and the processor
        part's registers are one prid and one fpu-id, on the processor."""
        definitions = {item["name"] for item in _catalogue()["properties"]}
        bedrock = ["bedrock-revision", "l1-type-code", "l1-revision"]
        records = ["chassis-eeprom", "board-eeprom"]
        with_kona = {
            name for name, item in _descriptions().items()
            if any(family["family"] == "kona"
                   for slot in (item.get("graphics") or {}).get("slots", [])
                   for family in slot["families"])}
        self.assertTrue(with_kona)
        expected = {
            "fuel": bedrock + ["ioc3-subsystem-id"] + records +
                    ["fuel-mac-eeprom"],
            "origin300": bedrock + ["ioc3-subsystem-id"] + records +
                         ["spd-eeprom", "brick-serial", "debug-switches",
                          "origin300-l1cmd-compat"],
            "origin200": ["dip-switches", "junk-uart"],
            "origin2000": ["dip-switches"],
            "onyx2": ["dip-switches"],
            "origin3000": bedrock + ["poll-sleep"],
            "origin350": bedrock + records,
            "onyx350": bedrock + records,
            "onyx4": bedrock + records,
            "tezro": bedrock + records,
            "octane": ["flash-select", "flash-strap"],
            "octane2": ["flash-select", "flash-strap"],
            "o2": ["password-clear-input", "rom-at29c040a-protection",
                   "rom-at29c040a-lower-lock", "rom-at29c040a-upper-lock",
                   "identity-eprom-file", "iris-renderer", "vice"],
            "altix330": [],
            "altix350": [],
            "altix4700": [],
            "magnum": [],
            "altix3000": ["io9-ethernet-first"],
            "prism": ["xg2n-type-code"],
            "indigo": [],
            "visws": [],
        }
        expected["o2plus"] = expected["o2"]
        for name, topology in _descriptions().items():
            machine = _record(name)["product"]
            names = [item["name"] for item in topology["properties"]]
            want = list(expected[machine])
            if name in ROUTERLESS_IP35 | ROUTED_IP35:
                want.append("l2-controller")
            if name == "onyx3400":
                # The one origin3000 topology with a default pipe.
                want.append("rm-count")
            if name in with_kona:
                want.extend(["pixel-depth", "display"])
            if name in ROUTERLESS_IP35:
                want.append("l1-controller")
            if "controller-brick-serial" in names:
                # The Origin 300 expansion topologies add their controllers.
                want += ["controller-brick-serial",
                         "controller-board-eeprom"]
            if machine not in ("altix330", "altix350", "altix3000",
                               "altix4700", "magnum", "prism", "indigo",
                               "visws"):
                want.append("idle-detect")
            if "board-id-word" in _record(name)["nodes"][0].get(
                    "bedrock", {}):
                want.append("board-id-word")
            part = topology["processor"].partition("-")[0]
            if part == "r3000a":
                want.append("aud1")
            elif machine in ("o2", "o2plus"):
                # The R12000's word and check stay big-endian.
                if part != "r12000":
                    want.append("big-endian")
            elif part.startswith("r") and machine != "indigo":
                want.append("prid")
                if part == "r12000":
                    want.append("fpu-id")
            defaults = {item["name"]: item.get("default")
                        for item in topology["properties"]}
            with self.subTest(topology=name):
                self.assertEqual(names, want)
                if "poll-sleep" in names:
                    # On from 128 processors unless set, as the machine does.
                    self.assertEqual(
                        defaults["poll-sleep"],
                        "on" if sum(topology["population"]) >= 128 else "off")
                for group in topology["property-groups"]:
                    self.assertLessEqual(set(group["members"]), set(names))
                # No shipped machine is known to have the junk UART, so
                # there is no default to show.
                self.assertIsNone(defaults.get("junk-uart"))
            for item in topology["properties"]:
                self.assertIn(item["name"], definitions)
                if "slots" in item:
                    keys = item["slots"]["keys"]
                    self.assertEqual(len(keys), len(item["slots"]["labels"]))
                    self.assertEqual(len(keys), len(set(keys)))
        [modules] = [item for item in
                     _descriptions()["onyx3400"]["properties"]
                     if item["name"] == "rm-count"]
        self.assertEqual((modules["default"], modules["default-provenance"]),
                         ("2", "inferred"))
        # The boot matrix uses password-clear-input=0.
        self.assertEqual(
            [item["default"] for item in _descriptions()["o2"]["properties"]
             if "default" in item],
            ["0", "disabled", "unlocked", "unlocked", "off", "on", "off"])

    def test_every_default_has_a_provenance_and_a_basis(self):
        """A default is shown with how well it is known and where it is
        read from; a property with no default shows neither."""
        from sgi_model.properties import DEFAULT_BASIS
        seen = set()
        for name, topology in _descriptions().items():
            for item in topology["properties"]:
                with self.subTest(topology=name, property=item["name"]):
                    if "default" in item:
                        self.assertIn(item["default-provenance"], {
                            "established", "inferred", "approximated"})
                        self.assertIn(item["name"], DEFAULT_BASIS)
                        seen.add(item["name"])
                    else:
                        self.assertNotIn("default-provenance", item)
        # The Altix 3300 alone has it, on another emulator.
        self.assertEqual(seen, set(DEFAULT_BASIS) - {"io9-ethernet-first"})

    def test_origin2000_pipe_asks_for_the_baseio_g(self):
        """An Origin 2000's plain BaseIO has no keyboard or mouse port, so
        its graphics record asks a launch with a pipe for the BaseIO-G;
        no other topology's record asks for anything."""
        for topology in _builds().values():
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
        fitted = _builds()["fuel"]["io-boards"]
        self.assertEqual([board["preset"] for board in fitted],
                         ["fuel", "odyssey"])
        self.assertEqual(fitted[0]["system-timekeeper"], {
            "kind": "m48t35-compatible", "year-base": 1968,
            "initial-ip27-fixture": False})
        described = _descriptions()["fuel"]
        self.assertEqual(described["stores"], [
            {"name": "node0-flash", "local-name": "node0-flash",
             "size": 16777216, "read-only": False, "initial": "boot-prom"},
            {"name": "nvram0", "local-name": "nvram0",
             "size": 32768, "read-only": False, "initial": "zero"},
            {"name": "nvram0-clock", "local-name": "nvram0-clock",
             "size": 16, "read-only": False, "initial": "zero"}])
        [firmware] = described["firmware"]
        self.assertEqual((firmware["name"], firmware["kind"]),
                         ("boot-prom", "ip35-prom"))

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
        names = {"origin350-ip53", "origin350-ip59", "onyx350-ip53",
                 "onyx350-ip59", "onyx4", "tezro-one-processor",
                 "tezro-ip53", "tezro-ip59", "tezro-rack-ip53",
                 "tezro-rack-ip59"}
        for name in names:
            topology = _builds()[name]
            with self.subTest(topology=name):
                board = next(row for row in topology["io-boards"]
                             if row["id"] == "io9")
                self.assertEqual(board["system-timekeeper"], {
                    "kind": "ds1744", "year-base": 1968,
                    "initial-ip27-fixture": False})
                self.assertNotIn("ds1742", board)
                self.assertNotIn("ds1742-fresh-year-base", board)
        for name in ("origin350", "onyx350", "onyx4", "tezro", "tezro-rack"):
            stores = {item["name"]: item
                      for item in _descriptions()[name]["stores"]}
            with self.subTest(machine=name):
                self.assertEqual(stores["nvram0"]["size"], 32768)
                self.assertEqual(stores["nvram0-clock"]["size"], 16)
                self.assertEqual(stores["nvram0"]["initial"], "zero")
                self.assertEqual(stores["nvram0-clock"]["initial"], "zero")


if __name__ == "__main__":
    unittest.main()
