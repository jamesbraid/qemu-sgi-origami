# SPDX-License-Identifier: BSD-3-Clause

#!/usr/bin/env python3
"""Exercise independent machine exports."""

import copy
import pathlib
import re
import sys
import tempfile
import unittest
from unittest import mock

import yaml

ROOT = pathlib.Path(__file__).resolve().parents[2]
INPUTS = ROOT / "hw/mips/sgi/models"
sys.path.insert(0, str(ROOT / "scripts"))
from sgi_model import catalogue, model_qemu
from sgi_model.exceptions import ResolutionError
from sgi_model.model_graphics import load_graphics_products
from sgi_model.model_io import copy_data
from sgi_model.model_qemu import generate_qemu_inputs, render_qemu_inputs
from sgi_model.model_validation import check_schema, schema
from sgi_model.system_model import load_system_model


# Presets whose builder fits an OHCI, and the PCI function kinds that are one.
OHCI_PRESETS = {"io7", "io8", "fuel"}
OHCI_KINDS = {"lucent-ohci", "nec-ohci"}
# Topologies that say usb but build no OHCI, so the launcher's keyboard has no
# bus. Fixing one means removing it from this set.
USB_FLAG_GAPS = {("origin3000", "origin3900-with-ixbrick")}


ORIGIN300 = {"origin300", "origin300-numalink-pci-expansion",
             "origin300-pci-expansion", "origin300-two-chassis"}


def usb_flag_gaps(topologies):
    """(machine, topology) pairs whose description says usb-input and whose
    build record has no OHCI function."""
    gaps = set()
    for name, topology in topologies.items():
        if not topology["describe"]["usb-input"]:
            continue
        boards = [b for b in topology["build"]["io-boards"]
                  if b["populated"]]
        if not any(b["preset"] in OHCI_PRESETS
                   or OHCI_KINDS & {f["kind"] for f in
                                    b.get("pci-functions") or []}
                   for b in boards):
            gaps.add((topology["build"]["product"], name))
    return gaps


# An option as a command line spells it, or a file in the asset store.
LAUNCH_TEXT = re.compile(r"(^|\s)-[a-zA-Z][a-z]* \S+[=:,]\S|\bassets/")


def launch_text(value):
    """The strings under @value that belong to a launcher."""
    if isinstance(value, dict):
        return [t for item in value.values() for t in launch_text(item)]
    if isinstance(value, list):
        return [t for item in value for t in launch_text(item)]
    return ([value] if isinstance(value, str) and LAUNCH_TEXT.search(value)
            else [])


class LauncherBoundaryTests(unittest.TestCase):
    """QEMU describes machines; names, recipes and files are a launcher's."""

    def test_a_model_file_cannot_carry_launcher_facts(self):
        def payload(model):
            return model["machine"]["emulation"]["firmware_payload"]

        cases = {
            "display name": lambda m: m["machine"].update(name="SGI Onyx 350"),
            "launch policy": lambda m: m["machine"].update(harness={}),
            "launch recipe": lambda m: m["machine"]["emulation"].update(
                launch_recipe="ip53-discovery"),
            "command line": lambda m: payload(m).update(argument="-bios"),
            "asset path": lambda m: payload(m).update(
                path="assets/firmware/prom.bin"),
        }
        checked = schema(INPUTS)
        original = load_system_model(INPUTS / "onyx350.yaml")
        self.assertEqual(check_schema(original, checked), [])
        for name, change in cases.items():
            with self.subTest(name):
                model = copy.deepcopy(original)
                change(model)
                self.assertTrue(check_schema(model, checked))

    def test_a_graphics_product_cannot_carry_a_name(self):
        name = "graphics-products.yaml"
        original = yaml.safe_load((INPUTS / name).read_text())
        for owner in ("families", "products"):
            with self.subTest(owner), tempfile.TemporaryDirectory() as tmp:
                document = copy.deepcopy(original)
                entry = document["families"][0]
                if owner == "products":
                    entry = entry["products"][0]
                entry["name"] = "InfiniteReality"
                (pathlib.Path(tmp) / name).write_text(yaml.safe_dump(document))
                with self.assertRaisesRegex(ResolutionError, "invalid"):
                    load_graphics_products(pathlib.Path(tmp))

    def test_no_generated_text_is_a_command_line_or_an_asset(self):
        for text in ("-serial chardev:l1", "-drive if=none,id=nvram0",
                     "assets/boot/kernel"):
            self.assertEqual(launch_text([{"text": text}]), [text])
        self.assertEqual(launch_text(catalogue.load(ROOT)), [])


class UsbFlagTests(unittest.TestCase):
    @staticmethod
    def topologies(usb, preset, kinds):
        return {"t": {
            "describe": {"usb-input": usb},
            "build": {"product": "m", "io-boards": [{
                "populated": True, "preset": preset,
                "pci-functions": [{"kind": k} for k in kinds]}]}}}

    def test_usb_needs_an_ohci_function_or_a_board_that_has_one(self):
        for preset, kinds in (("io8", []), ("pic", ["nec-ohci"]),
                              ("pic", ["lucent-ohci"])):
            with self.subTest(preset=preset, kinds=kinds):
                self.assertEqual(
                    usb_flag_gaps(self.topologies(True, preset, kinds)), set())
        # The rule asks for an OHCI function; an EHCI alone does not meet it.
        self.assertEqual(
            usb_flag_gaps(self.topologies(True, "pic", ["nec-ehci", "ioc4"])),
            {("m", "t")})
        self.assertEqual(
            usb_flag_gaps(self.topologies(False, "pic", ["ioc4"])), set())

    def test_shipped_usb_flags_have_an_ohci_to_use(self):
        self.assertEqual(
            usb_flag_gaps(catalogue.load(ROOT)["topologies"]), USB_FLAG_GAPS)


class ExportTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.checked_models = model_qemu.load_checked_system_models(
            model_qemu.discover_model_paths(INPUTS), model_root=INPUTS)
        patcher = mock.patch.object(
            model_qemu, "load_checked_system_models",
            side_effect=lambda _paths, **_kwargs: copy_data(cls.checked_models))
        patcher.start()
        cls.addClassCleanup(patcher.stop)

    def test_checked_in_export_matches_model_inputs(self):
        rendered = render_qemu_inputs(INPUTS)
        self.assertEqual(
            {str(path.relative_to(ROOT)) for path in
             (ROOT / catalogue.CATALOGUE_DIR).iterdir()}, set(rendered))
        for relative, expected in rendered.items():
            with self.subTest(path=relative):
                self.assertEqual((ROOT / relative).read_text(), expected)

    def test_selected_export_is_complete_and_repeatable(self):
        with tempfile.TemporaryDirectory() as directory:
            tree = pathlib.Path(directory)
            paths = generate_qemu_inputs(INPUTS, tree, machines=("origin300",))
            self.assertEqual(
                {p.name for p in paths},
                {"machines.json", "properties.json"} |
                {f"{name}.json" for name in ORIGIN300})
            before = {p: (p.read_bytes(), p.stat().st_mtime_ns) for p in paths}
            generate_qemu_inputs(INPUTS, tree, machines=("origin300",))
            self.assertEqual(before, {p: (p.read_bytes(), p.stat().st_mtime_ns)
                                      for p in paths})

    def test_default_topology_follows_the_products_base_composition(self):
        # Origin 2000's default is named for its module, not the product,
        # so a second compiled topology must not make its default ambiguous.
        product_models = {
            "origin2000": {"composition": {"product": "origin2000-rack"}}
        }
        model_qemu._check_default_topology(
            [{"name": "origin2000-rack"}, {"name": "origin2000-pci-shoehorn"}],
            {"origin2000-rack": "origin2000",
             "origin2000-pci-shoehorn": "origin2000"}, product_models)
        with self.assertRaisesRegex(ValueError, "default"):
            model_qemu._check_default_topology(
                [{"name": "origin2000-a"}, {"name": "origin2000-b"}],
                {"origin2000-a": "origin2000", "origin2000-b": "origin2000"},
                {"origin2000": {"composition": {"product": "origin2000"}}})

    def test_a_full_export_removes_a_dropped_topology(self):
        with tempfile.TemporaryDirectory() as directory:
            tree = pathlib.Path(directory)
            stale = tree / catalogue.CATALOGUE_DIR / "gone.json"
            stale.parent.mkdir(parents=True)
            stale.write_text("{}")
            generate_qemu_inputs(INPUTS, tree)
            self.assertFalse(stale.exists())

    def test_every_machine_names_its_emulator_target(self):
        targets = {machine["name"]: machine["target"]
                   for machine in catalogue.load(ROOT)["machines"]}
        self.assertEqual(targets.pop("altix330"), "ia64")
        self.assertEqual(targets.pop("altix350"), "ia64")
        self.assertEqual(targets.pop("altix3000"), "ia64")
        self.assertEqual(targets.pop("magnum"), "mips64el")
        self.assertEqual(targets.pop("prism"), "ia64")
        self.assertEqual(set(targets.values()), {"mips64"})

    def test_graphics_profiles_are_in_the_origin300_export(self):
        outputs = render_qemu_inputs(INPUTS, machines=("origin300",))
        self.assertEqual(set(catalogue.parse(outputs)["topologies"]),
                         ORIGIN300)

    def test_planned_target_stays_out_of_the_export(self):
        # A planned target compiles but the emulator cannot build it yet,
        # so the export leaves it out.
        selected = []
        for path, model in self.checked_models:
            if path.name == "origin300-two-chassis.yaml":
                model = copy.deepcopy(model)
                model["machine"]["emulation"]["lifecycle"] = "planned"
            selected.append((path, model))
        with mock.patch.object(model_qemu, "load_checked_system_models",
                               return_value=selected):
            outputs = render_qemu_inputs(INPUTS, machines=("origin300",))
        self.assertEqual(set(catalogue.parse(outputs)["topologies"]),
                         ORIGIN300 - {"origin300-two-chassis"})

    def test_bad_selection_does_not_create_destination(self):
        with tempfile.TemporaryDirectory() as directory:
            destination = pathlib.Path(directory) / "absent"
            with self.assertRaisesRegex(ValueError, "unsupported QEMU machine"):
                generate_qemu_inputs(ROOT, destination, machines=("unknown",))
            self.assertFalse(destination.exists())

    def test_origin2000_graphics_module_hubs_report_ni_revision_5(self):
        """The Origin 2000 rack model selects Hub NI revision 5.

        The Hub's network-interface status is described in
        docs/system/mips/sgi/hardware/hub.rst. All four node-board Hubs in the rack model
        must compile to revision 5. Origin 200's Hubs use the same
        node-board model and retain the baseline revision 3.
        """
        outputs = render_qemu_inputs(INPUTS, machines=("origin2000", "origin200"))
        topologies = catalogue.parse(outputs)["topologies"]

        graphics_hubs = {
            node["id"]: node["identity"]["ni-revision"]
            for node in topologies["origin2000-rack"]["build"]["nodes"]
        }
        self.assertEqual(graphics_hubs, {
            "node-board-1-hub": 5, "node-board-2-hub": 5,
            "node-board-3-hub": 5, "node-board-4-hub": 5,
        })

        for name in ("origin200", "origin200-dual"):
            baseline_hubs = {
                node["id"]: node["identity"]["ni-revision"]
                for node in topologies[name]["build"]["nodes"]
            }
            self.assertTrue(baseline_hubs, f"{name} compiled no nodes")
            self.assertTrue(
                all(revision == 3 for revision in baseline_hubs.values()),
                f"{name} Hub(s) {baseline_hubs} should stay at the unoverridden "
                "general baseline")

    def test_origin200_gigachannel_hub_reports_ni_revision_5(self):
        """The GIGAchannel Origin 200 selects Hub NI revision 5 (Hub 2.3).

        A real GIGAchannel Origin 200 carrying SI+TRAM reports Hub revision
        5, and the IRIX SI Viz attach declines the head on a lower master
        Hub, so the default 3 left IMPACT unconfigured after install.
        """
        outputs = render_qemu_inputs(INPUTS, machines=("origin200",))
        topologies = catalogue.parse(outputs)["topologies"]

        hubs = {
            node["id"]: node["identity"]["ni-revision"]
            for node in topologies["origin200-gigachannel"]["build"]["nodes"]
        }
        self.assertEqual(hubs, {"base-hub": 5})


if __name__ == "__main__":
    unittest.main()
