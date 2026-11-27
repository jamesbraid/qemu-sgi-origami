# SPDX-License-Identifier: BSD-3-Clause
"""The Altix products run on qemu-system-ia64, not qemu-system-mips64."""
import copy
import functools
import json
import pathlib
import shutil
import sys
import tempfile
import unittest
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from sgi_model.model_compile import CompileError, compile_model
from sgi_model.model_qemu import render_qemu_inputs
from sgi_model.model_validation import load_checked_system_model, schema
from sgi_model.registry import (
    IMPLEMENTED_TOPOLOGIES, PLANNED_PRODUCTS, PRODUCT_MODELS, PRODUCT_NAMES,
)
MODELS = pathlib.Path(__file__).resolve().parents[2] / "hw/mips/sgi/models"
# The guide's drawn ring for each size, as module.port ends.
RINGS = {
    2: ["1.0-2.0", "1.1-2.1"],
    3: ["1.0-3.1", "1.1-2.0", "2.1-3.0"],
    4: ["1.0-2.0", "1.1-3.1", "2.1-4.1", "3.0-4.0"],
    5: ["1.0-3.1", "1.1-2.0", "2.1-4.0", "3.0-5.1", "4.1-5.0"],
    6: ["1.0-3.1", "1.1-2.0", "2.1-4.0", "3.0-5.1", "4.1-6.0", "5.0-6.1"],
    7: ["1.0-3.1", "1.1-2.0", "2.1-4.0", "3.0-5.1", "4.1-6.0", "5.0-7.1",
        "6.1-7.0"],
    8: ["1.0-3.1", "1.1-2.0", "2.1-4.0", "3.0-5.1", "4.1-6.0", "5.0-7.1",
        "6.1-8.0", "7.0-8.1"],
}


@functools.cache
def shipped_catalogue():
    return json.loads(render_qemu_inputs(MODELS)["hw/mips/sgi/sgi-machines.json"])


@functools.cache
def full_catalogue():
    """The catalogue with every planned Altix target implemented: the shipped
    one lists only those a machine builds."""
    with tempfile.TemporaryDirectory() as directory:
        copy_of = pathlib.Path(directory) / "models"
        shutil.copytree(MODELS, copy_of)
        for product in (copy_of / "layers/products").glob("altix*.yaml"):
            product.write_text(product.read_text().replace(
                "lifecycle: planned", "lifecycle: implemented"))
        return json.loads(render_qemu_inputs(copy_of)[
            "hw/mips/sgi/sgi-machines.json"])


class IA64CatalogueTests(unittest.TestCase):
    def model(self):
        return load_checked_system_model(MODELS / "altix350.yaml",
                                         model_schema=schema(MODELS))

    def catalogue(self):
        return shipped_catalogue()

    def planned(self):
        return full_catalogue()

    def topology(self, catalogue, name):
        return next(t for t in catalogue["topologies"] if t["name"] == name)

    def wiring(self, topology, row):
        """The row's cables as `module.port-module.port`, nodes counted
        from 1 and each cable's lower end first."""
        ends = lambda cable: sorted(
            (e["index"] + 1, e["port"]) for e in cable["ends"])
        return sorted("-".join(f"{n}.{p}" for n, p in ends(topology["cables"][i]))
                      for i in row["cables"])

    def test_fixed_product(self):
        topology = compile_model(self.model())
        self.assertEqual(topology["generation"], "IA64")
        node = topology["nodes"][0]
        self.assertEqual(node["asic_kind"], "SHUB")
        self.assertEqual(len(node["cpu_slots"]), 2)
        self.assertEqual(node["accepted_memory_mib"], [2048])
        self.assertEqual(node["flash"]["size"], 6291456)

    def test_offerings(self):
        catalogue = self.catalogue()
        offerings = [o for o in catalogue["offerings"]
                     if o["topology"] == "altix350"]
        self.assertEqual([(o["id"], o["smp"]) for o in offerings],
                         [("altix350.1", 1), ("altix350.2", 2)])
        for offering in offerings:
            self.assertEqual(offering["target"], "ia64")
            self.assertEqual(offering["machine-options"], "altix350")
            self.assertEqual(offering["prom-dialogue"], "efi-shell")
            self.assertEqual(offering["default-cpu-model"], "madison-1600-3m")
            self.assertEqual(offering["memory-per-node-mib"],
                             {"default": 2048, "accepted": [2048]})
            self.assertEqual(offering["clock"], {
                "icount-shifts": [], "icount-off": True, "rtc": ["host"],
                "default-rtc": "host", "vm-needs-icount": False})
            for field in ("resources", "settings", "setting-groups"):
                self.assertEqual(offering[field], [])
            # The one 8 MiB flash: the 6 MiB firmware and the PROM's variables.
            self.assertEqual(offering["storage"], [{
                "name": "node0-flash", "size": 8388608,
                "read-only": False, "initial": "boot-prom"}])
            self.assertEqual(offering["init-inputs"], [{
                "name": "boot-prom", "kind": "altix350-prom",
                "required": True}])
            self.assertEqual(offering["firmware"]["argument"], "-bios")
            self.assertEqual(offering["firmware"]["size"], 6291456)
            self.assertEqual(
                offering["firmware"]["sha256"],
                "51ccf9ad830b85ee6c88d6d73d2512322a86454e63db51c57454679283a34617")
            self.assertEqual([a["bus"] for a in offering["scsi-adapters"]],
                             ["scsi.0", "scsi.1"])
            self.assertEqual(offering["scsi-adapters"][0]["targets"],
                             list(range(1, 16)))
            self.assertEqual(offering["scsi-adapters"][0]["boot-target"], 1)
            self.assertEqual(offering["scsi-adapters"][1]["targets"], [])
            self.assertEqual(offering["serial-lines"], [
                {"name": "l1", "chardev": "l1", "kind": "console",
                 "node": 0, "serial": 0}])
            self.assertEqual(offering["consoles"], [
                {"kind": "console", "node": 0, "argument": "-serial chardev:l1",
                 "launcher-name": "l1"}])
            self.assertEqual(offering["hostid-source"], "address")
            self.assertEqual(offering["networks"][0]["nic-model"], "bcm570x")
            self.assertEqual(offering["networks"][0]["mac"], {
                "derived": True, "machine-property": "mac", "offset": 0,
                "default-address": "08:00:69:e1:00:00",
                "default-provenance": "approximated"})

    def test_shared_asics_cite_contract_pages(self):
        components = {c["id"]: c for c in self.model()["components"]}
        for identifier in ("shub", "pic", "ioc4", "scsi", "ethernet"):
            with self.subTest(component=identifier):
                self.assertTrue(components[identifier]["datasheet_contracts"])

    def test_fixed_inventory_and_population_are_required(self):
        for identifier in ("shub", "pic", "scsi", "ethernet", "cpu1"):
            model = self.model()
            model["components"] = [c for c in model["components"]
                                   if c["id"] != identifier]
            with self.subTest(component=identifier), self.assertRaises(CompileError):
                compile_model(model)
        model = copy.deepcopy(self.model())
        model["composition"]["population"]["memory_mib_per_node"] = [1024]
        with self.assertRaises(CompileError):
            compile_model(model)

    def test_ring_offerings_follow_the_guide_figures(self):
        catalogue = self.planned()
        topology = self.topology(catalogue, "altix350-ring")
        self.assertEqual(topology["product"], "altix350")
        self.assertEqual([m["initial-module-number"]
                          for m in topology["modules"]], list(range(1, 9)))
        self.assertEqual(len(topology["nodes"]), 8)
        self.assertEqual(topology["routers"], [])
        self.assertEqual([m["nodes"] for m in topology["modules"]],
                         [[i] for i in range(8)])
        offerings = {o["nodes"]: o for o in catalogue["offerings"]
                     if o["topology"] == "altix350-ring"}
        self.assertEqual(sorted(offerings), list(RINGS))
        for size, cables in RINGS.items():
            with self.subTest(modules=size):
                row = next(r for r in topology["node-populations"]
                           if len(r["nodes"]) == size)
                self.assertEqual(row["grade"], "established")
                self.assertEqual(row["routers"], [])
                self.assertEqual(self.wiring(topology, row), sorted(cables))
                offering = offerings[size]
                self.assertEqual(offering["id"],
                                 "altix350-ring." + "-".join(["2"] * size))
                self.assertEqual(offering["machine-options"],
                                 f"altix350,topology=altix350-ring,nodes={size}")
                self.assertEqual(offering["smp"], 2 * size)
                self.assertEqual([s["name"] for s in offering["storage"]],
                                 [f"node{i}-flash" for i in range(size)])
                self.assertTrue(offering["firmware"]["per-node-flash"])
                self.assertEqual(
                    [(c["kind"], c["node"], c["argument"])
                     for c in offering["consoles"]],
                    [("console", 0, "-serial chardev:l1")] +
                    [("system-controller", i, f"-serial chardev:l1_node{i}")
                     for i in range(1, size)])
                self.assertEqual(
                    [l["name"] for l in offering["serial-lines"]],
                    ["l1"] + [f"l1-node{i}" for i in range(1, size)])
                # Each riser's ISP12160 takes two buses and its NIC the
                # next station address.
                self.assertEqual([a["bus"] for a in offering["scsi-adapters"]],
                                 [f"scsi.{i}" for i in range(2 * size)])
                self.assertEqual(
                    [n["mac"]["offset"] for n in offering["networks"]],
                    list(range(size)))
                self.assertEqual([n["default"] for n in offering["networks"]],
                                 [True] + [False] * (size - 1))

    def test_single_module_offerings_keep_one_store_and_console(self):
        offerings = [o for o in self.catalogue()["offerings"]
                     if o["id"] in ("altix350.1", "altix350.2")]
        self.assertEqual([o["id"] for o in offerings],
                         ["altix350.1", "altix350.2"])
        for offering in offerings:
            self.assertEqual(len(offering["storage"]), 1)
            self.assertFalse(offering["firmware"]["per-node-flash"])
            self.assertEqual(len(offering["networks"]), 1)

    def planes(self):
        catalogue = self.planned()
        return {name: (self.topology(catalogue, name), next(
            o for o in catalogue["offerings"] if o["topology"] == name))
            for name in ("altix350-single-plane", "altix350-dual-plane")}

    def test_sixteen_module_layouts(self):
        pairs = ["1.0-5.0", "2.0-6.0", "3.0-7.0", "4.0-8.0", "9.0-13.0",
                 "10.0-14.0", "11.0-15.0", "12.0-16.0"]
        for name, (topology, offering) in self.planes().items():
            with self.subTest(layout=name):
                self.assertEqual(len(topology["nodes"]), 16)
                self.assertEqual(len(topology["modules"]), 16 + len(
                    topology["routers"]))
                [row] = topology["node-populations"]
                self.assertEqual(row["nodes"], list(range(16)))
                self.assertEqual(row["grade"], "inferred")
                self.assertEqual(offering["nodes"], 16)
                self.assertEqual(offering["smp"], 32)
                self.assertEqual(offering["id"], name + "." + "-".join(["2"] * 16))
                self.assertEqual(
                    offering["machine-options"],
                    f"altix350,topology={name},nodes=16")
                self.assertEqual(len(offering["storage"]), 16)
                self.assertEqual(len(offering["consoles"]), 16)
                self.assertEqual(
                    [r["part"] for r in topology["routers"]],
                    [0x239] * len(topology["routers"]))
                # The module pairs share NUMAlink 0 in both layouts.
                node_cables = sorted(
                    "-".join(f"{e['index'] + 1}.{e['port']}"
                             for e in sorted(c["ends"],
                                             key=lambda e: e["index"]))
                    for c in topology["cables"]
                    if all(e["kind"] == "node" for e in c["ends"]))
                self.assertEqual(node_cables, sorted(pairs))

    def test_router_connectors_run_a_to_h_in_module_order(self):
        routers = {name: topology["routers"] for name, (topology, _o)
                   in self.planes().items()}
        self.assertEqual([len(r) for r in routers.values()], [1, 2])
        for name, expected in (
                ("altix350-single-plane", [[5, 6, 7, 8, 9, 10, 11, 12]]),
                ("altix350-dual-plane", [[5, 6, 7, 8, 9, 10, 11, 12],
                                         [1, 2, 3, 4, 13, 14, 15, 16]])):
            topology = self.planes()[name][0]
            for router, modules in enumerate(expected):
                cables = sorted(
                    (next(e["port"] for e in c["ends"] if e["kind"] == "router"),
                     next(e["index"] + 1 for e in c["ends"]
                          if e["kind"] == "node"),
                     next(e["port"] for e in c["ends"] if e["kind"] == "node"))
                    for c in topology["cables"]
                    if any(e["kind"] == "router" and e["index"] == router
                           for e in c["ends"]))
                self.assertEqual(cables, [(port, module, 1) for port, module
                                          in enumerate(modules, 1)])

    def test_the_built_layouts_are_in_the_shipped_catalogue(self):
        offerings = {o["id"] for o in self.catalogue()["offerings"]}
        self.assertEqual(
            {o for o in offerings if o.startswith("altix350-")},
            {f"altix350-ring.{'-'.join(['2'] * n)}" for n in range(2, 9)} |
            {f"altix350-{plane}.{'-'.join(['2'] * 16)}"
             for plane in ("single-plane", "dual-plane")})

    def test_multi_module_offerings_name_no_guest(self):
        # Only PROM boots of them are recorded; the one module has Linux logins.
        guests = {o["id"]: o["supported-guests"]
                  for o in self.catalogue()["offerings"]
                  if o["topology"].startswith("altix350")}
        for identifier, names in guests.items():
            with self.subTest(offering=identifier):
                self.assertEqual(names, ["linux"] if identifier in (
                    "altix350.1", "altix350.2") else [])
        self.assertEqual(len(guests), 11)

    def test_the_committed_catalogue_lists_the_altix_machines(self):
        # Reads the file the emulator embeds, not the renderer's output.
        committed = json.loads(
            (MODELS.parent / "sgi-machines.json").read_text())
        self.assertTrue(committed["offerings"])
        self.assertTrue(committed["topologies"])
        self.assertEqual(
            sorted(o["id"] for o in committed["offerings"]
                   if o["product"].startswith("altix")),
            ["altix330.1", "altix3300.2-2",
             "altix350-dual-plane.2-2-2-2-2-2-2-2-2-2-2-2-2-2-2-2",
             "altix350-ring.2-2", "altix350-ring.2-2-2",
             "altix350-ring.2-2-2-2", "altix350-ring.2-2-2-2-2",
             "altix350-ring.2-2-2-2-2-2", "altix350-ring.2-2-2-2-2-2-2",
             "altix350-ring.2-2-2-2-2-2-2-2",
             "altix350-single-plane.2-2-2-2-2-2-2-2-2-2-2-2-2-2-2-2",
             "altix350.1", "altix350.2"])
        self.assertEqual(
            sorted(t["name"] for t in committed["topologies"]
                   if t["product"].startswith("altix")),
            ["altix330", "altix3300", "altix350", "altix350-dual-plane",
             "altix350-ring", "altix350-single-plane"])

    def test_planned_targets_are_not_in_the_shipped_catalogue(self):
        catalogue = self.catalogue()
        # The implemented Altixes are listed, so the checks below see input.
        rings = [f"altix350-ring.{'-'.join(['2'] * n)}" for n in range(2, 9)]
        planes = [f"altix350-{plane}.{'-'.join(['2'] * 16)}"
                  for plane in ("single-plane", "dual-plane")]
        self.assertEqual(sorted(o["id"] for o in catalogue["offerings"]
                                if o["product"].startswith("altix")),
                         sorted(["altix330.1", "altix3300.2-2", "altix350.1",
                                 "altix350.2"]
                                + rings + planes))
        self.assertEqual(sorted(t["name"] for t in catalogue["topologies"]
                                if t["product"].startswith("altix")),
                         ["altix330", "altix3300", "altix350",
                          "altix350-dual-plane", "altix350-ring",
                          "altix350-single-plane"])
        planned = ("altix3700bx2", "altix4700-iru")
        self.assertFalse([o["id"] for o in catalogue["offerings"]
                          if o["topology"] in planned])
        self.assertFalse([t["name"] for t in catalogue["topologies"]
                          if t["name"] in planned])
        # Neither SHub 2 product is listed: the 4700 is planned and the 450
        # has no model input at all.
        listed = ({o["product"] for o in catalogue["offerings"]} |
                  {t["product"] for t in catalogue["topologies"]})
        self.assertFalse({"altix4700", "altix450"} & listed)
        self.assertNotIn("altix450", PRODUCT_NAMES)
        self.assertEqual(sorted(n for n in IMPLEMENTED_TOPOLOGIES
                                if n.startswith("altix")),
                         ["altix330", "altix3300", "altix350",
                          "altix350-dual-plane", "altix350-ring",
                          "altix350-single-plane"])
        self.assertNotIn("shub2", {n["asic-kind"] for t in
                                   catalogue["topologies"]
                                   for n in t["nodes"]})

    def test_altix3300_is_in_the_shipped_catalogue(self):
        catalogue = self.catalogue()
        [offering] = [o for o in catalogue["offerings"]
                      if o["product"] == "altix3000"]
        self.assertEqual(offering["id"], "altix3300.2-2")
        self.assertEqual(offering["machine-options"],
                         "altix3000,topology=altix3300,nodes=2")
        self.assertEqual([s["name"] for s in offering["storage"]],
                         ["node0-flash", "node1-flash"])
        self.assertIn("altix3300", [t["name"] for t in catalogue["topologies"]])

    def test_altix330_is_in_the_shipped_catalogue_with_one_offering(self):
        catalogue = self.catalogue()
        topology = self.topology(catalogue, "altix330")
        self.assertEqual(topology["product"], "altix330")
        self.assertTrue(topology["machine-default"])
        self.assertEqual(
            [(n["asic-kind"], len(n["cpu-slots"]), n["flash"]["size"])
             for n in topology["nodes"]], [("shub", 2, 6291456)])
        self.assertEqual(topology["node-populations"][0][
            "supported-cpu-populations"], [{"cpus-per-node": [1]}])
        self.assertEqual((topology["cables"], topology["routers"],
                          topology["crossbars"], topology["io-boards"]),
                         ([], [], [], []))
        [offering] = [o for o in catalogue["offerings"]
                      if o["product"] == "altix330"]
        self.assertEqual(
            (offering["id"], offering["smp"], offering["target"],
             offering["machine-options"], offering["nodes"]),
            ("altix330.1", 1, "ia64", "altix330", 1))
        # The SAS controller is the one part behind the PIC that is
        # modelled: no NIC. The guest claim is RHEL 5.11 booted through the
        # launcher, so install media stay unlisted.
        self.assertEqual(offering["scsi-adapters"], [
            {"type": "sas", "bus": "scsi.0", "targets": [0, 1, 2, 3],
             "boot-target": 1},
            {"type": "ide", "bus": "ide.0", "targets": [0]}])
        self.assertEqual(
            (offering["networks"], offering["supported-guests"],
             offering["install-media"]),
            ([], ["linux"], []))
        self.assertEqual(offering["storage"], [{
            "name": "node0-flash", "size": 8388608,
            "read-only": False, "initial": "boot-prom"}])
        self.assertEqual(offering["serial-lines"], [
            {"name": "l1", "chardev": "l1", "kind": "console",
             "node": 0, "serial": 0}])
        self.assertEqual(offering["memory-per-node-mib"],
                         {"default": 2048, "accepted": [2048]})
        self.assertEqual((offering["default-cpu-model"],
                          offering["processor"]["id"]),
                         ("madison-1600-3m", "madison-1600-3m"))
        self.assertEqual(
            offering["firmware"]["sha256"],
            "51ccf9ad830b85ee6c88d6d73d2512322a86454e63db51c57454679283a34617")

    def test_only_the_altix330_lists_a_sas_bus(self):
        for name, catalogue in (("shipped", self.catalogue()),
                                ("planned", self.planned())):
            sas = sorted(o["id"] for o in catalogue["offerings"]
                         if any(a["type"] == "sas"
                                for a in o["scsi-adapters"]))
            with self.subTest(catalogue=name):
                self.assertEqual(sas, ["altix330.1"])

    def test_only_the_altix330_lists_an_ide_channel(self):
        for name, catalogue in (("shipped", self.catalogue()),
                                ("planned", self.planned())):
            ide = sorted(o["id"] for o in catalogue["offerings"]
                         if any(a["type"] == "ide"
                                for a in o["scsi-adapters"]))
            with self.subTest(catalogue=name):
                self.assertEqual(ide, ["altix330.1"])

    def test_altix330_ide_controller_hangs_off_the_pic(self):
        components = {c["id"]: c for c in self.model330()["components"]}
        ide = components["ide"]
        self.assertEqual(
            (ide["kind"], ide["hardware_kind"], ide["parent"],
             ide["datasheet_contracts"]),
            ("storage-hba", "sii680", "pic",
             ["qemu:docs/system/mips/sgi/hardware/sii680.rst#sgi-sii680"]))

    def test_altix330_sas_controller_hangs_off_the_pic(self):
        components = {c["id"]: c for c in self.model330()["components"]}
        sas = components["scsi"]
        self.assertEqual(
            (sas["kind"], sas["hardware_kind"], sas["parent"],
             sas["datasheet_contracts"]),
            ("storage-hba", "mptsas1064", "pic",
             ["qemu:docs/system/mips/sgi/hardware/mptsas1064.rst"
              "#sgi-mptsas1064"]))
        self.assertEqual(compile_model(self.model330())["scsi_hbas"],
                         ["mptsas1064", "sii680"])

    def test_altix330_refuses_what_it_does_not_have(self):
        def refused(change):
            model = copy.deepcopy(self.model330())
            change(model)
            with self.assertRaises(CompileError):
                compile_model(model)

        def drop(identifier):
            return lambda m: m.update(components=[
                c for c in m["components"] if c["id"] != identifier])

        def second_processor(model):
            model["composition"]["topology"][
                "supported_cpu_populations"] = [[1], [2]]

        def two_fitted(model):
            model["composition"]["population"]["cpus_per_node"] = [2]

        def second_ide(model):
            ide = next(c for c in model["components"] if c["id"] == "ide")
            model["components"].append({**ide, "id": "ide-2"})

        for change in (drop("pic"), drop("scsi"), drop("ide"), second_ide,
                       drop("cpu1"), second_processor, two_fitted):
            refused(change)

    def test_altix350_refuses_an_ide_controller(self):
        model = self.model()
        pic = next(c for c in model["components"]
                   if c.get("hardware_kind") == "pic")
        model["components"].append({
            "id": "ide", "name": "SiI680", "kind": "storage-hba",
            "hardware_kind": "sii680", "parent": pic["id"],
            "provenance": "derived", "sources": ["qemu:docs/system/ia64/"
                                                 "altix350.rst#altix350"]})
        with self.assertRaisesRegex(CompileError, "fixed ip57 population"):
            compile_model(model)

    def model330(self):
        return load_checked_system_model(MODELS / "altix330.yaml",
                                         model_schema=schema(MODELS))

    def test_altix3300_brick(self):
        catalogue = self.planned()
        topology = self.topology(catalogue, "altix3300")
        self.assertEqual(topology["product"], "altix3000")
        self.assertTrue(topology["machine-default"])
        self.assertEqual([m["initial-module-number"]
                          for m in topology["modules"]], [1, 2])
        self.assertEqual([n["module-index"] for n in topology["nodes"]], [0, 0])
        self.assertEqual([n["slot"] for n in topology["nodes"]], [0, 1])
        self.assertEqual([m["nodes"] for m in topology["modules"]],
                         [[0, 1], []])
        # The internal link joins NI0 of both nodes; each node's XIO goes
        # to its own host port of the IX-brick's PIC crossbar.
        [cable] = topology["cables"]
        self.assertEqual(cable["kind"], "midplane")
        self.assertEqual([(e["kind"], e["index"], e["port"])
                          for e in cable["ends"]],
                         [("node", 0, 0), ("node", 1, 0)])
        [crossbar] = topology["crossbars"]
        self.assertEqual((crossbar["kind"], crossbar["module-index"]),
                         ("pic", 1))
        self.assertEqual(
            [[(e["kind"], e["index"], e.get("port")) for e in c["ends"]]
             for c in topology["xio-cables"]],
            [[("node", 0, None), ("crossbar", 0, 0xa)],
             [("node", 1, None), ("crossbar", 0, 0xb)]])
        [row] = topology["node-populations"]
        self.assertEqual((row["grade"], row["nodes"], row["cables"]),
                         ("inferred", [0, 1], [0]))
        [offering] = [o for o in catalogue["offerings"]
                      if o["topology"] == "altix3300"]
        self.assertEqual(offering["id"], "altix3300.2-2")
        self.assertEqual(offering["machine-options"],
                         "altix3000,topology=altix3300,nodes=2")
        self.assertEqual(offering["target"], "ia64")
        self.assertEqual(offering["smp"], 4)
        self.assertEqual([s["name"] for s in offering["storage"]],
                         ["node0-flash", "node1-flash"])
        # One L1 for the brick, one riser-less IO9 in the IX-brick.
        self.assertEqual([c["kind"] for c in offering["consoles"]],
                         ["console"])
        self.assertEqual([a["bus"] for a in offering["scsi-adapters"]],
                         ["scsi.0", "scsi.1"])
        self.assertEqual(len(offering["networks"]), 1)

    def test_altix3700bx2_cr_brick(self):
        catalogue = self.planned()
        topology = self.topology(catalogue, "altix3700bx2")
        self.assertEqual(topology["product"], "altix3000")
        self.assertFalse(topology.get("machine-default"))
        self.assertEqual([n["slot"] for n in topology["nodes"]], [0, 1, 2, 3])
        self.assertEqual([n["module-index"] for n in topology["nodes"]],
                         [0] * 4)
        self.assertEqual([m["nodes"] for m in topology["modules"]],
                         [[0, 1, 2, 3], []])
        self.assertEqual([r["id"] for r in topology["routers"]],
                         ["cbrick-router-a", "cbrick-router-b"])
        self.assertEqual([(r["part"], r["module-index"], r["slot"])
                          for r in topology["routers"]],
                         [(0x239, 0, 0), (0x239, 0, 1)])
        # (node, NI, router, router port): Figure 5-2's links, read from the
        # picture, with nodes 2 and 3 on the near router's NI0 as drawn.
        links = [("node0-ni0", 0, 0, 0, 4), ("node0-ni1", 0, 1, 1, 2),
                 ("node1-ni0", 1, 0, 0, 3), ("node1-ni1", 1, 1, 1, 5),
                 ("node2-ni0", 2, 0, 1, 4), ("node2-ni1", 2, 1, 0, 2),
                 ("node3-ni0", 3, 0, 1, 3), ("node3-ni1", 3, 1, 0, 5)]
        self.assertEqual(
            sorted((c["name"], c["kind"], tuple(
                (e["kind"], e["index"], e["port"]) for e in c["ends"]))
                for c in topology["cables"]),
            sorted((f"cbrick-{name}-link", "midplane",
                    (("node", node, ni), ("router", router, port)))
                   for name, node, ni, router, port in links))
        [row] = topology["node-populations"]
        self.assertEqual((row["grade"], row["nodes"], row["routers"],
                          sorted(row["cables"])),
                         ("inferred", [0, 1, 2, 3], [0, 1], list(range(8))))
        self.assertEqual(
            [[(e["kind"], e["index"], e.get("port")) for e in c["ends"]]
             for c in topology["xio-cables"]],
            [[("node", 1, None), ("crossbar", 0, 0xa)],
             [("node", 3, None), ("crossbar", 0, 0xb)]])
        [offering] = [o for o in catalogue["offerings"]
                      if o["topology"] == "altix3700bx2"]
        self.assertEqual(offering["id"], "altix3700bx2.2-2-2-2")
        self.assertEqual(offering["machine-options"],
                         "altix3000,topology=altix3700bx2,nodes=4")
        self.assertEqual(offering["smp"], 8)
        self.assertEqual([s["name"] for s in offering["storage"]],
                         [f"node{n}-flash" for n in range(4)])
        self.assertEqual([c["kind"] for c in offering["consoles"]],
                         ["console"])

    def test_altix3700bx2_is_planned_until_a_prom_reaches_the_shell(self):
        model = load_checked_system_model(MODELS / "altix3700bx2.yaml",
                                          model_schema=schema(MODELS))
        self.assertEqual(model["machine"]["emulation"]["lifecycle"],
                         "planned")
        self.assertNotIn("altix3700bx2", [t["name"] for t in
                                          self.catalogue()["topologies"]])

    def test_a_cr_brick_node_card_must_be_the_fixed_population(self):
        model = load_checked_system_model(MODELS / "altix3700bx2.yaml",
                                          model_schema=schema(MODELS))
        model["components"] = [c for c in model["components"]
                               if c["id"] != "cbrick-node2-cpu1"]
        with self.assertRaises(CompileError):
            compile_model(model)

    def test_altix4700_iru(self):
        catalogue = self.planned()
        topology = self.topology(catalogue, "altix4700-iru")
        self.assertEqual(topology["product"], "altix4700")
        self.assertTrue(topology["machine-default"])
        # One compute blade, two processors, a SHub 2 node.
        [node] = topology["nodes"]
        self.assertEqual(node["asic-kind"], "shub2")
        self.assertEqual((node["module-index"], node["slot"]), (0, 0))
        self.assertEqual(len(node["cpu-slots"]), 2)
        self.assertEqual(node["accepted-memory-mib"], [2048])
        self.assertEqual(node["flash"]["size"], 12 * 1024 * 1024)
        # The IRU is the one module and carries the L1 and the routers.
        [module] = topology["modules"]
        self.assertEqual(module["initial-module-number"], 1)
        self.assertEqual(module["nodes"], [0])
        self.assertEqual(len(topology["routers"]), 4)
        self.assertEqual([r["part"] for r in topology["routers"]],
                         [0x239] * 4)
        self.assertEqual([r["module-index"] for r in topology["routers"]],
                         [0] * 4)
        self.assertEqual(len({r["serial"] for r in topology["routers"]}), 4)
        # The blade-to-router ports are unknown, so nothing is cabled.
        self.assertEqual(topology["cables"], [])
        [row] = topology["node-populations"]
        self.assertEqual((row["grade"], row["nodes"], row["routers"],
                          row["cables"]), ("inferred", [0], [0, 1, 2, 3], []))
        self.assertEqual(topology["crossbars"], [])
        self.assertEqual(topology["io-boards"], [])

    def test_altix4700_offering(self):
        catalogue = self.planned()
        [offering] = [o for o in catalogue["offerings"]
                      if o["product"] == "altix4700"]
        self.assertEqual(offering["id"], "altix4700-iru.2")
        self.assertEqual(offering["topology"], "altix4700-iru")
        self.assertEqual(offering["machine-options"],
                         "altix4700,topology=altix4700-iru,nodes=1")
        self.assertEqual((offering["target"], offering["nodes"],
                          offering["smp"]), ("ia64", 1, 2))
        self.assertEqual(offering["default-cpu-model"], "madison-1600-3m")
        self.assertEqual(offering["memory-per-node-mib"],
                         {"default": 2048, "accepted": [2048]})
        self.assertEqual(offering["clock"]["icount-shifts"], [])
        self.assertTrue(offering["clock"]["icount-off"])
        self.assertEqual(offering["hostid-source"], "address")
        # -bios is the only firmware input until the SHub 2 flash is read.
        self.assertEqual(offering["storage"], [])
        self.assertEqual(offering["init-inputs"], [])
        self.assertEqual(offering["firmware"], {
            "kind": "snprom", "argument": "-bios",
            "asset": "assets/firmware/snprom-10.54/shub2snprom.bin",
            "size": 12 * 1024 * 1024, "per-node-flash": False,
            "sha256": ("3ea833181fda8968a5297043f2260d2f"
                       "c255983ecca1d418292ee008b5e2c793")})
        # One L1 for the IRU; no base I/O blade, so no disk or NIC.
        self.assertEqual(offering["consoles"], [
            {"kind": "console", "node": 0, "argument": "-serial chardev:l1",
             "launcher-name": "l1"}])
        self.assertEqual(offering["scsi-adapters"], [])
        self.assertEqual(offering["networks"], [])
        self.assertEqual(offering["resources"], [])

    def test_the_first_machine_token_is_the_offering_product(self):
        planned = self.planned()
        # A product renamed in its model input drops out of the export, so
        # compare with a literal list, not the registry.
        self.assertEqual(
            {o["product"] for o in planned["offerings"]},
            {"o2", "fuel", "origin200", "origin2000", "origin300",
             "origin3000", "origin350", "onyx4", "onyx350", "tezro", "onyx2",
             "octane", "octane2", "o2plus", "magnum", "altix330", "altix350",
             "altix3000", "altix4700", "prism", "indigo-r4000", "indigo-r3000"})
        for name, catalogue in (("shipped", self.catalogue()),
                                ("planned", planned)):
            self.assertTrue(catalogue["offerings"])
            for offering in catalogue["offerings"]:
                with self.subTest(catalogue=name, offering=offering["id"]):
                    self.assertEqual(
                        offering["machine-options"].split(",")[0],
                        offering["product"])

    def test_the_altix_models_name_their_machines(self):
        # Model file, machine name, topology its offerings use, lifecycle.
        planned = (("altix330", "altix330", "altix330", "implemented"),
                   ("altix350-ring", "altix350", "altix350-ring",
                    "implemented"),
                   ("altix350-single-plane", "altix350",
                    "altix350-single-plane", "implemented"),
                   ("altix350-dual-plane", "altix350", "altix350-dual-plane",
                    "implemented"),
                   ("altix3700bx2", "altix3000", "altix3700bx2", "planned"),
                   ("altix4700-iru", "altix4700", "altix4700-iru", "planned"))
        offerings = self.planned()["offerings"]
        for file, machine, topology, lifecycle in planned:
            model = load_checked_system_model(MODELS / f"{file}.yaml",
                                              model_schema=schema(MODELS))
            emulation = model["machine"]["emulation"]
            with self.subTest(model=file):
                self.assertEqual(emulation["machine_name"], machine)
                self.assertEqual(emulation["lifecycle"], lifecycle)
                self.assertTrue([o for o in offerings
                                 if o["topology"] == topology and
                                 o["product"] == machine])

    def test_altix4700_is_a_planned_product_without_a_450(self):
        self.assertEqual(PRODUCT_MODELS["altix4700"], "altix4700-iru")
        self.assertEqual(PLANNED_PRODUCTS, ("altix4700",))
        self.assertNotIn("altix450", PRODUCT_MODELS)

    def iru_model(self):
        return load_checked_system_model(MODELS / "altix4700-iru.yaml",
                                         model_schema=schema(MODELS))

    def test_a_blade_must_be_the_fixed_population(self):
        for identifier in ("blade-shub2", "blade-cpu1", "blade-board"):
            model = self.iru_model()
            model["components"] = [c for c in model["components"]
                                   if c["id"] != identifier]
            with self.subTest(component=identifier), self.assertRaises(
                    CompileError):
                compile_model(model)

    def test_an_iru_router_must_be_the_eight_port_nl4_part(self):
        model = self.iru_model()
        router = next(c for c in model["components"]
                      if c["kind"] == "router-asic")
        router["identity"]["part"] = "0x3017"
        with self.assertRaises(CompileError):
            compile_model(model)

    def test_a_single_blade_iru_has_no_pic_and_no_riser(self):
        topology = compile_model(self.iru_model())
        self.assertEqual(topology["scsi_hbas"], [])
        self.assertEqual(topology["scsi_hba_nodes"], [])
        self.assertEqual(topology["nic_nodes"], [])
        self.assertEqual(topology["l1_modules"], [0])

    def test_a_row_may_not_reuse_a_port(self):
        model = self.ring_model()
        rows = model["composition"]["topology"]["node_populations"]
        rows[0]["fabric_links"] = ["cable-1-0-2-0", "cable-1-0-3-1"]
        with self.assertRaises(CompileError):
            compile_model(model)

    def ring_model(self):
        return load_checked_system_model(MODELS / "altix350-ring.yaml",
                                         model_schema=schema(MODELS))

    def test_a_cable_no_row_lists_is_refused(self):
        model = self.ring_model()
        row = model["composition"]["topology"]["node_populations"][-1]
        row["fabric_links"].remove("cable-7-0-8-1")
        with self.assertRaisesRegex(CompileError, "cable-7-0-8-1.*no row"):
            compile_model(model)

    def test_a_router_must_be_the_eight_port_nl4_part(self):
        model = load_checked_system_model(
            MODELS / "altix350-single-plane.yaml", model_schema=schema(MODELS))
        router = next(c for c in model["components"]
                      if c["kind"] == "router-asic")
        router["identity"]["part"] = "0x3017"
        with self.assertRaises(CompileError):
            compile_model(model)

    def test_a_riser_must_be_the_fixed_population(self):
        model = self.ring_model()
        model["components"] = [c for c in model["components"]
                               if c["id"] != "m3-ethernet"]
        with self.assertRaises(CompileError):
            compile_model(model)


class PrismCatalogueTests(unittest.TestCase):
    def model(self):
        return load_checked_system_model(MODELS / "prism-power.yaml",
                                         model_schema=schema(MODELS))

    def offering(self):
        [offering] = [o for o in shipped_catalogue()["offerings"]
                      if o["product"] == "prism"]
        return offering

    def test_the_offering_is_two_modules_of_two_processors(self):
        offering = self.offering()
        self.assertEqual(
            (offering["id"], offering["machine-options"], offering["target"],
             offering["smp"], offering["nodes"], offering["topology"]),
            ("prism-power.2-2", "prism,topology=prism-power,nodes=2", "ia64",
             4, 2, "prism-power"))
        self.assertEqual(offering["memory-per-node-mib"],
                         {"default": 2048, "accepted": [2048]})
        self.assertEqual([s["name"] for s in offering["storage"]],
                         ["node0-flash", "node1-flash"])
        # Only the base module has I/O: the IO9's one controller and NIC.
        self.assertEqual([a["bus"] for a in offering["scsi-adapters"]],
                         ["scsi.0", "scsi.1"])
        self.assertEqual(len(offering["networks"]), 1)
        # Added with the launcher run that boots the T2/Linux ISO.
        self.assertEqual(offering["supported-guests"], ["linux"])
        self.assertEqual([(l["name"], l["node"])
                          for l in offering["serial-lines"]],
                         [("l1", 0), ("l1-node1", 1)])

    def test_the_xg2n_l1_letter_is_a_required_slot_of_l1_type_code(self):
        [entry] = self.offering()["settings"]
        self.assertEqual(entry["name"], "l1-type-code")
        self.assertTrue(entry["required"])
        self.assertNotIn("default", entry)
        self.assertEqual(entry["values"], ["94", "98", "108"])
        self.assertEqual(entry["slots"]["keys"], ["1"])
        self.assertEqual(entry["slots"]["labels"], ["XG2N module L1"])
        [definition] = [d for d in shipped_catalogue()["setting-definitions"]
                        if d["name"] == "l1-type-code"]
        # The MIPS machines' plain integer; the slots make it the list.
        self.assertEqual(definition["target"], {
            "kind": "machine", "property": "l1-type-code", "form": "plain"})

    def test_the_pipe_is_a_catalogue_slot_on_the_tioca_bus(self):
        [topology] = [t for t in shipped_catalogue()["topologies"]
                      if t["name"] == "prism-power"]
        graphics = topology["graphics"]
        self.assertEqual((graphics["max-pipes"], graphics["headless"]),
                         (1, True))
        [slot] = graphics["slots"]
        self.assertEqual({p["name"]: p["value"] for p in slot["placement"]},
                         {"bus": "tioca-pci", "addr": "0"})
        default = slot["default"]
        # A real Prism carries an R420; the R350 stays the alternative.
        self.assertEqual((default["family"], default["product"]),
                         ("voyager", "x3"))
        [offer] = slot["families"]
        self.assertEqual([p["product"] for p in offer["products"]],
                         ["x3", "x2"])
        for product in offer["products"]:
            self.assertEqual(product["fidelity"], "approximated")
            self.assertTrue(product["limitations"])
            # What the pipe is, as product facts: no setting is a launch input.
            self.assertEqual(
                {s["name"]: s["default"] for s in product["settings"]},
                {"vram-mib": "128", "agp": "on", "vga-posted": "on",
                 "secondary-function": "on", "monitor": "vga"})
        x3, x2 = offer["products"]
        self.assertEqual((x3["pairing"], x2["pairing"]),
                         ("established", "inferred"))
        self.assertTrue(any("a real Prism carries an R420" in item
                            for item in x2["limitations"]))
        self.assertEqual([r["product"] for r in slot["refusals"]], ["x1"])
        # Fitted unless headless, and no offering setting names it.
        names = [s["name"] for s in self.offering()["settings"]]
        self.assertEqual(names, ["l1-type-code"])

    def test_one_cable_joins_the_two_nodes(self):
        [topology] = [t for t in shipped_catalogue()["topologies"]
                      if t["name"] == "prism-power"]
        self.assertEqual(
            [[(e["index"], e["port"]) for e in c["ends"]]
             for c in topology["cables"]], [[(0, 0), (1, 0)]])
        self.assertEqual([m["nodes"] for m in topology["modules"]],
                         [[0], [1]])

    def test_the_xg2n_must_be_the_fixed_population(self):
        model = self.model()
        model["components"] = [c for c in model["components"]
                               if c["id"] != "m2-cpu1"]
        with self.assertRaises(CompileError):
            compile_model(model)


if __name__ == "__main__":
    unittest.main()
