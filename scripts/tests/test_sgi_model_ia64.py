# SPDX-License-Identifier: BSD-3-Clause
"""The Altix products run on qemu-system-ia64, not qemu-system-mips64."""
import copy
import json
import pathlib
import sys
import unittest
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from sgi_model.describe import fixed_parts, processors
from sgi_model.model_compile import CompileError, compile_model
from sgi_model.model_emit import render_build
from sgi_model.model_qemu import catalogue_sources
from sgi_model.model_validation import load_checked_system_model, schema
MODELS = pathlib.Path(__file__).resolve().parents[2] / "hw/mips/sgi/models"


def _build(name):
    """The build record of @name, a planned machine's too."""
    model = load_checked_system_model(MODELS / f"{name}.yaml",
                                      model_schema=schema(MODELS))
    model["machine"]["emulation"]["lifecycle"] = "implemented"
    return render_build(compile_model(model), "altix")


class IA64CatalogueTests(unittest.TestCase):
    def model(self):
        return load_checked_system_model(MODELS / "altix350-single-plane.yaml",
                                         model_schema=schema(MODELS))

    def test_fixed_product(self):
        topology = compile_model(self.model())
        self.assertEqual(topology["generation"], "IA64")
        node = topology["nodes"][0]
        self.assertEqual(node["asic_kind"], "SHUB")
        self.assertEqual(len(node["cpu_slots"]), 2)
        self.assertEqual(node["accepted_memory_mib"], [2048])
        self.assertEqual(node["flash"]["size"], 6291456)

    def test_shared_asics_cite_contract_pages(self):
        components = {c["id"]: c for c in self.model()["components"]}
        for identifier in ("shub", "pic", "ioc4", "scsi", "ethernet"):
            with self.subTest(component=identifier):
                self.assertTrue(
                    components[f"m01-{identifier}"]["datasheet_contracts"])

    def test_fixed_inventory_and_population_are_required(self):
        for identifier in ("m01-shub", "m01-pic", "m01-scsi", "m03-ethernet",
                           "m01-cpu1"):
            model = self.model()
            model["components"] = [c for c in model["components"]
                                   if c["id"] != identifier]
            with self.subTest(component=identifier), self.assertRaises(CompileError):
                compile_model(model)
        model = copy.deepcopy(self.model())
        model["composition"]["population"]["memory_mib_per_node"][0] = 1024
        with self.assertRaises(CompileError):
            compile_model(model)

    def test_the_catalogue_lists_the_catalogued_altix_machines(self):
        self.assertEqual(sorted(n for n in catalogue_sources()
                                if n.startswith("altix")),
                         ["altix330", "altix3300", "altix350-single-plane",
                          "altix3700bx2", "altix450-iru", "altix4700-iru"])

    def test_altix4700_offers_the_montecito_types(self):
        topology = _build("altix4700-iru")
        self.assertEqual(
            [(o["assembly"]["id"], o["assembly"]["kind"],
              o["assembly"]["clock-hz"], o["assembly"]["cache-mib"],
              o["cpus-per-node"]) for o in topology["processor-options"]],
            [("madison-1600-3m", "MADISON", 1600000000, 3, [2]),
             ("montecito-9050", "MONTECITO", 1600000000, 12, [2]),
             ("montvale-9140n", "MONTVALE", 1600000000, 9, [2])])
        model = load_checked_system_model(MODELS / "altix4700-iru.yaml",
                                          model_schema=schema(MODELS))
        self.assertEqual(
            [(p["id"], p["default"], p["cpu-type"])
             for p in processors([compile_model(model)])],
            [("madison-1600-3m", True, "madison-1600-3m"),
             ("montecito-9050", False, "montecito-9050"),
             ("montvale-9140n", False, "montvale-9140n")])

    def test_the_other_altix_products_offer_only_the_madison(self):
        for name in ("altix450-iru", "altix350-single-plane", "altix3300"):
            with self.subTest(product=name):
                self.assertNotIn("processor-options", _build(name))

    def test_altix450_iru(self):
        topology = _build("altix450-iru")
        self.assertEqual([n["asic-kind"] for n in topology["nodes"]],
                         ["shub2"] * 4)
        # NI0 goes to the left router and NI1 to the right one, from slot 1.
        self.assertEqual(
            [[(e["kind"], e["index"], e["port"]) for e in c["ends"]]
             for c in topology["cables"]],
            [ends for node in range(4) for ends in (
                [("node", node, 0), ("router", 0, 5 - node)],
                [("node", node, 1), ("router", 1, 3 + node)])])
        # The full IRU is the default; the rest follow in fill order.
        self.assertEqual(
            [(r["nodes"], r["cables"]) for r in topology["node-populations"]],
            [(list(range(n)), list(range(2 * n))) for n in (4, 1, 2, 3)])

    def test_several_node_counts_need_parts_that_follow_the_nodes(self):
        model = load_checked_system_model(MODELS / "altix450-iru.yaml",
                                          model_schema=schema(MODELS))
        topology = compile_model(model)
        self.assertEqual(
            [(line["node"], line["serial"])
             for line in fixed_parts(topology)["serial-lines"]],
            [(n, n) for n in range(4)])
        # A SHub 1 machine has a flash store on each node.
        for node in topology["nodes"]:
            node["asic_kind"] = "SHUB"
        with self.assertRaisesRegex(CompileError, "several node counts"):
            fixed_parts(topology)

    def test_altix330(self):
        topology = _build("altix330")
        self.assertEqual(
            [(n["asic-kind"], len(n["cpu-slots"]), n["flash"]["size"])
             for n in topology["nodes"]], [("shub", 2, 6291456)])
        self.assertEqual((topology["cables"], topology["routers"],
                          topology["crossbars"], topology["io-boards"]),
                         ([], [], [], []))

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

    def test_altix330_ethernet_controller_hangs_off_the_pic(self):
        model = self.model330()
        components = {c["id"]: c for c in model["components"]}
        nic = components["ethernet"]
        self.assertEqual((nic["hardware_kind"], nic["parent"]),
                         ("bcm5701", "pic"))
        self.assertEqual(compile_model(model)["nic_nodes"], [0])

    def test_altix330_refuses_what_it_does_not_have(self):
        def refused(change):
            model = copy.deepcopy(self.model330())
            change(model)
            with self.assertRaises(CompileError):
                compile_model(model)

        def drop(identifier):
            return lambda m: m.update(components=[
                c for c in m["components"] if c["id"] != identifier])

        def third_processor(model):
            model["composition"]["topology"][
                "supported_cpu_populations"] = [[1], [2], [3]]

        def two_fitted(model):
            model["composition"]["population"]["cpus_per_node"] = [2]

        def second_ide(model):
            ide = next(c for c in model["components"] if c["id"] == "ide")
            model["components"].append({**ide, "id": "ide-2"})

        for change in (drop("pic"), drop("scsi"), drop("ide"),
                       drop("ethernet"), second_ide, drop("cpu1"),
                       third_processor, two_fitted):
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
        topology = _build("altix3300")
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

    def test_altix3700bx2_cr_brick(self):
        topology = _build("altix3700bx2")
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

    def test_altix3700bx2_is_in_the_catalogue(self):
        model = load_checked_system_model(MODELS / "altix3700bx2.yaml",
                                          model_schema=schema(MODELS))
        self.assertEqual(model["machine"]["emulation"]["lifecycle"],
                         "implemented")
        self.assertIn("altix3700bx2", catalogue_sources())

    def test_a_cr_brick_node_card_must_be_the_fixed_population(self):
        model = load_checked_system_model(MODELS / "altix3700bx2.yaml",
                                          model_schema=schema(MODELS))
        model["components"] = [c for c in model["components"]
                               if c["id"] != "cbrick-node2-cpu1"]
        with self.assertRaises(CompileError):
            compile_model(model)

    def test_altix4700_iru(self):
        topology = _build("altix4700-iru")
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
        # The entry draws no cables.
        self.assertEqual(topology["cables"], [])
        [row] = topology["node-populations"]
        self.assertEqual((row["grade"], row["nodes"], row["routers"],
                          row["cables"]), ("inferred", [0], [0, 1, 2, 3], []))
        self.assertEqual(topology["crossbars"], [])
        self.assertEqual(topology["io-boards"], [])

    def test_the_altix_models_name_their_machines(self):
        for file, machine, lifecycle in (
                ("altix330", "altix330", "implemented"),
                ("altix3300", "altix3000", "implemented"),
                ("altix350-single-plane", "altix350", "implemented"),
                ("altix3700bx2", "altix3000", "implemented"),
                ("altix4700-iru", "altix4700", "implemented"),
                ("altix450-iru", "altix450", "implemented")):
            model = load_checked_system_model(MODELS / f"{file}.yaml",
                                              model_schema=schema(MODELS))
            emulation = model["machine"]["emulation"]
            with self.subTest(model=file):
                self.assertEqual(emulation["machine_name"], machine)
                self.assertEqual(emulation["lifecycle"], lifecycle)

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
        self.assertEqual(topology["scsi_hbas"], ["mptsas1064"])
        self.assertEqual(topology["scsi_hba_nodes"], [0])
        self.assertEqual(topology["nic_nodes"], [0])
        self.assertEqual(topology["io_boards"], [])
        self.assertEqual(topology["l1_modules"], [0])

    def test_the_iru_catalogue_lists_the_controllers_the_model_fits(self):
        def parts(drop):
            model = self.iru_model()
            model["components"] = [c for c in model["components"]
                                   if c["id"] not in drop]
            return fixed_parts(compile_model(model))

        fitted = parts(())
        self.assertEqual([b["type"] for b in fitted["scsi-buses"]], ["sas"])
        self.assertEqual([n["nic-model"] for n in fitted["networks"]],
                         ["bcm570x"])
        bare = parts(("iru-sas", "iru-ethernet"))
        self.assertEqual((bare["scsi-buses"], bare["networks"]), ([], []))

    def test_a_router_must_be_the_eight_port_nl4_part(self):
        model = load_checked_system_model(
            MODELS / "altix350-single-plane.yaml", model_schema=schema(MODELS))
        router = next(c for c in model["components"]
                      if c["kind"] == "router-asic")
        router["identity"]["part"] = "0x3017"
        with self.assertRaises(CompileError):
            compile_model(model)

    def test_a_riser_must_be_the_fixed_population(self):
        model = self.model()
        model["components"] = [c for c in model["components"]
                               if c["id"] != "m03-ethernet"]
        with self.assertRaises(CompileError):
            compile_model(model)


class PrismCatalogueTests(unittest.TestCase):
    def model(self):
        return load_checked_system_model(MODELS / "prism-power.yaml",
                                         model_schema=schema(MODELS))

    def test_one_cable_joins_the_two_nodes(self):
        topology = _build("prism-power")
        self.assertEqual(
            [[(e["index"], e["port"]) for e in c["ends"]]
             for c in topology["cables"]], [[(0, 1), (1, 0)]])
        self.assertEqual([m["nodes"] for m in topology["modules"]],
                         [[0], [1]])

    def test_the_shipped_prism_keeps_its_letter_slot_pipes_and_cable(self):
        shipped = json.loads((MODELS.parent / "catalogue/prism-power.json")
                             .read_text())
        [letter] = shipped["parts"]["properties"]
        self.assertEqual(
            (letter["name"], letter["default"], letter["default-provenance"],
             letter["values"], letter["slots"]["keys"]),
            ("xg2n-type-code", "98", "inferred", ["94", "98", "108"], ["1"]))
        graphics = shipped["build"]["graphics"]
        self.assertEqual(graphics["max-pipes"], 2)
        self.assertEqual(
            [(s["name"], {p["name"]: p["value"] for p in s["placement"]},
              "default" in s) for s in graphics["slots"]],
            [("xg2n-pipe", {"bus": "tioca-pci", "addr": "0"}, True),
             ("xg2n-pipe-1", {"bus": "tioca1-pci", "addr": "0"}, False)])
        self.assertEqual(
            [[(e["index"], e["port"]) for e in c["ends"]]
             for c in shipped["build"]["cables"]], [[(0, 1), (1, 0)]])

    def test_the_xg2n_must_be_the_fixed_population(self):
        model = self.model()
        model["components"] = [c for c in model["components"]
                               if c["id"] != "m2-cpu1"]
        with self.assertRaises(CompileError):
            compile_model(model)


if __name__ == "__main__":
    unittest.main()
