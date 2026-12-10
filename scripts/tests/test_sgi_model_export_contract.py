# SPDX-License-Identifier: BSD-3-Clause

#!/usr/bin/env python3
"""Exercise independent machine exports and explicit adoption."""

import copy
import hashlib
import json
import pathlib
import sys
import tempfile
import unittest
from unittest import mock

ROOT = pathlib.Path(__file__).resolve().parents[2]
INPUTS = ROOT / "hw/mips/sgi/models"
sys.path.insert(0, str(ROOT / "scripts"))
from sgi_model import model_qemu
from sgi_model.model_io import copy_data
from sgi_model.model_qemu import (
    generate_qemu_inputs, install_qemu_inputs,
    render_qemu_inputs,
)


# Presets whose builder fits an OHCI, and the PCI function kinds that are one.
OHCI_PRESETS = {"io7", "io8", "fuel"}
OHCI_KINDS = {"lucent-ohci", "nec-ohci"}
# Topologies that say usb but build no OHCI, so the launcher's keyboard has no
# bus. Fixing one means removing it from this set.
USB_FLAG_GAPS = {("origin3000", "origin3900-with-ixbrick")}


def usb_flag_gaps(catalogue):
    """(machine, topology) pairs whose offering says usb and whose
    topology builds no OHCI function."""
    topologies = {t["name"]: t for t in catalogue["topologies"]}
    gaps = set()
    for offering in catalogue["offerings"]:
        if not offering["devices"]["usb"]:
            continue
        boards = [b for b in topologies[offering["topology"]]["io-boards"]
                  if b["populated"]]
        if not any(b["preset"] in OHCI_PRESETS
                   or OHCI_KINDS & {f["kind"] for f in
                                    b.get("pci-functions") or []}
                   for b in boards):
            gaps.add((offering["product"], offering["topology"]))
    return gaps


class UsbFlagTests(unittest.TestCase):
    @staticmethod
    def catalogue(usb, preset, kinds):
        return {
            "topologies": [{"name": "t", "io-boards": [{
                "populated": True, "preset": preset,
                "pci-functions": [{"kind": k} for k in kinds]}]}],
            "offerings": [{"product": "m", "topology": "t",
                           "devices": {"usb": usb}}],
        }

    def test_usb_needs_an_ohci_function_or_a_board_that_has_one(self):
        for preset, kinds in (("io8", []), ("pic", ["nec-ohci"]),
                              ("pic", ["lucent-ohci"])):
            with self.subTest(preset=preset, kinds=kinds):
                self.assertEqual(
                    usb_flag_gaps(self.catalogue(True, preset, kinds)), set())
        # The rule asks for an OHCI function; an EHCI alone does not meet it.
        self.assertEqual(
            usb_flag_gaps(self.catalogue(True, "pic", ["nec-ehci", "ioc4"])),
            {("m", "t")})
        self.assertEqual(
            usb_flag_gaps(self.catalogue(False, "pic", ["ioc4"])), set())

    def test_shipped_usb_flags_have_an_ohci_to_use(self):
        catalogue = json.loads(
            (ROOT / "hw/mips/sgi/sgi-machines.json").read_text())

        self.assertEqual(usb_flag_gaps(catalogue), USB_FLAG_GAPS)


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
        for relative, expected in render_qemu_inputs(INPUTS).items():
            with self.subTest(path=relative):
                self.assertEqual((ROOT / relative).read_text(), expected)

    def test_selected_export_is_complete_and_repeatable(self):
        with tempfile.TemporaryDirectory() as directory:
            tree = pathlib.Path(directory)
            paths = generate_qemu_inputs(INPUTS, tree, machines=("origin300",))
            self.assertEqual(
                {p.name for p in paths},
                {"sn-model.json", "sgi-machines.json"})
            manifest = json.loads((tree / "hw/mips/sgi/sn-model.json").read_text())
            self.assertEqual(manifest["format"], 4)
            self.assertEqual(manifest["format_key"], "sgi-sn")
            for path, expected in manifest["outputs"].items():
                self.assertEqual(hashlib.sha256((tree / path).read_bytes()).hexdigest(),
                                 expected)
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

    def test_every_offering_names_its_emulator_target(self):
        catalogue = json.loads(
            (ROOT / "hw/mips/sgi/sgi-machines.json").read_text())
        targets = {offering["product"]: offering["target"]
                   for offering in catalogue["offerings"]}
        self.assertEqual(targets.pop("altix330"), "ia64")
        self.assertEqual(targets.pop("altix350"), "ia64")
        self.assertEqual(targets.pop("altix3000"), "ia64")
        self.assertEqual(targets.pop("magnum"), "mips64el")
        self.assertEqual(targets.pop("prism"), "ia64")
        self.assertEqual(set(targets.values()), {"mips64"})

    def test_diagnostic_guests_follow_the_run_commands(self):
        # run mdk and run smdk check these names before launching.
        catalogue = json.loads(
            (ROOT / "hw/mips/sgi/sgi-machines.json").read_text())
        for offering in catalogue["offerings"]:
            guests = offering["supported-guests"]
            with self.subTest(offering=offering["id"]):
                self.assertEqual("smdk" in guests, "smdk" in offering)
                self.assertEqual("mdk" in guests, offering["product"]
                                 in ("origin200", "origin2000"))
                if "smdk" in guests:
                    self.assertIn("irix", guests)

    def test_graphics_profiles_are_in_the_origin300_export(self):
        outputs = render_qemu_inputs(INPUTS, machines=("origin300",))
        catalogue = json.loads(outputs["hw/mips/sgi/sgi-machines.json"])
        self.assertEqual(sorted(topology["name"] for topology in catalogue["topologies"]),
                         ["origin300",
                          "origin300-numalink-pci-expansion",
                          "origin300-pci-expansion",
                          "origin300-two-chassis"])
        self.assertEqual({offering["topology"] for offering in catalogue["offerings"]},
                         {"origin300",
                          "origin300-numalink-pci-expansion",
                          "origin300-pci-expansion",
                          "origin300-two-chassis"})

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
        catalogue = json.loads(outputs["hw/mips/sgi/sgi-machines.json"])
        self.assertEqual({topology["name"] for topology in catalogue["topologies"]},
                         {"origin300",
                          "origin300-numalink-pci-expansion",
                          "origin300-pci-expansion"})
        self.assertEqual({offering["topology"] for offering in catalogue["offerings"]},
                         {"origin300",
                          "origin300-numalink-pci-expansion",
                          "origin300-pci-expansion"})

    def test_bad_selection_does_not_create_destination(self):
        with tempfile.TemporaryDirectory() as directory:
            destination = pathlib.Path(directory) / "absent"
            with self.assertRaisesRegex(ValueError, "unsupported QEMU machine"):
                generate_qemu_inputs(ROOT, destination, machines=("unknown",))
            self.assertFalse(destination.exists())

    def test_adoption_requires_only_the_declared_format(self):
        with tempfile.TemporaryDirectory() as directory:
            tree = pathlib.Path(directory)
            with self.assertRaisesRegex(ValueError, "format declarations"):
                install_qemu_inputs(INPUTS, tree, machines=("origin300",))
            target = tree / "hw/mips"
            target.mkdir(parents=True)
            contract = target / "origami-model-formats.json"
            for declaration in ({}, {"sgi-sn": 1}, {"sgi-sn": 2}, {"sgi-sn": 3},
                                {"sgi-sn": True}):
                contract.write_text(json.dumps(declaration))
                with self.assertRaisesRegex(ValueError, "does not accept"):
                    install_qemu_inputs(INPUTS, tree, machines=("origin300",))
                self.assertFalse((target / "sgi/sgi-machines.json").exists())
            contract.write_text('{"sgi-sn": 4}')
            install_qemu_inputs(INPUTS, tree, machines=("origin300",))
            self.assertTrue((target / "sgi/sgi-machines.json").is_file())

    def test_firmware_path_metadata_stays_out_of_the_catalogue(self):
        original = next(model for path, model in self.checked_models
                        if path.name == "origin300.yaml")

        def export(model):
            selected = [
                (path, model if path.name == "origin300.yaml" else candidate)
                for path, candidate in self.checked_models
            ]
            with mock.patch.object(model_qemu, "load_checked_system_models",
                                   return_value=selected):
                outputs = render_qemu_inputs(INPUTS, machines=("origin300",))
            return (json.loads(outputs["hw/mips/sgi/sgi-machines.json"]),
                    json.loads(outputs["hw/mips/sgi/sn-model.json"]))

        expected_catalogue, expected_manifest = export(original)
        changed = copy.deepcopy(original)
        changed["machine"]["emulation"]["firmware_payload"]["path"] = (
            "firmware/renamed.bin")
        actual_catalogue, actual_manifest = export(changed)
        self.assertEqual(actual_manifest["outputs"],
                         expected_manifest["outputs"])
        self.assertNotEqual(actual_manifest["source_sha256"],
                            expected_manifest["source_sha256"])
        self.assertEqual(actual_catalogue, expected_catalogue)
        self.assertNotIn("firmware/renamed.bin", json.dumps(actual_catalogue))

    def test_origin2000_graphics_module_hubs_report_ni_revision_5(self):
        """The Origin 2000 rack model selects Hub NI revision 5.

        The Hub's network-interface status is described in
        docs/system/mips/sgi/hardware/hub.rst. All four node-board Hubs in the rack model
        must compile to revision 5. Origin 200's Hubs use the same
        node-board model and retain the baseline revision 3.
        """
        outputs = render_qemu_inputs(INPUTS, machines=("origin2000", "origin200"))
        catalogue = json.loads(outputs["hw/mips/sgi/sgi-machines.json"])
        topologies = {topology["name"]: topology for topology in catalogue["topologies"]}

        graphics_hubs = {
            node["id"]: node["identity"]["ni-revision"]
            for node in topologies["origin2000-rack"]["nodes"]
        }
        self.assertEqual(graphics_hubs, {
            "node-board-1-hub": 5, "node-board-2-hub": 5,
            "node-board-3-hub": 5, "node-board-4-hub": 5,
        })

        for name in ("origin200", "origin200-dual"):
            baseline_hubs = {
                node["id"]: node["identity"]["ni-revision"]
                for node in topologies[name]["nodes"]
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
        catalogue = json.loads(outputs["hw/mips/sgi/sgi-machines.json"])
        topologies = {topology["name"]: topology for topology in catalogue["topologies"]}

        hubs = {
            node["id"]: node["identity"]["ni-revision"]
            for node in topologies["origin200-gigachannel"]["nodes"]
        }
        self.assertEqual(hubs, {"base-hub": 5})


if __name__ == "__main__":
    unittest.main()
