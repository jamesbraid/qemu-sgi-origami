# SPDX-License-Identifier: BSD-3-Clause

"""Tests for the Origin 3800 topologies of 288 processors and more.

The rows are the cabling draft's tables, written out here in their printed
order, not read from the topology plans. Each table up to 384 processors
repeats the rows of the one before and adds some, as the comments say.
"""

import functools
import json
import pathlib
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
INPUTS = ROOT / "hw/mips/sgi/models"
sys.path.insert(0, str(ROOT / "scripts"))

from sgi_model.model_qemu import render_qemu_inputs

C_UNITS = [10, 13, 16, 21, 24, 29, 32, 35]

# Rows are "rack, U, port" at each end of a cable between two R-bricks.
# Port 8 of each rack router goes to a MetaRouter (U38), Table 2-24.
UPLINKS_288 = """
001 19 8 002 38 3
001 27 8 012 38 7
002 19 8 003 38 3
002 27 8 013 38 7
003 19 8 002 38 4
003 27 8 012 38 8
004 19 8 003 38 4
004 27 8 013 38 8
005 19 8 004 38 4
005 27 8 014 38 8
011 19 8 012 38 4
011 27 8 002 38 8
012 19 8 013 38 4
012 27 8 003 38 8
013 19 8 012 38 3
013 27 8 002 38 7
014 19 8 013 38 3
014 27 8 003 38 7
"""
TABLES = {}
# Each table lists its racks in the order of its C-brick rows, then the rows
# a larger table adds to the smaller one's. "neighbours" are rack pairs joined
# on port 7 at both units. Table 2-26 prints 003-005 and 013-015 on port 1 only.
TABLES[288] = dict(
    racks="001 002 003 004 011 012 013 014 005",
    neighbours="001 002 003 004 011 012 013 014",
    uplinks="",
    meta="002 38 1 004 38 1\n012 38 1 014 38 1\n",
    counts=(118, 24), metas=6)
TABLES[320] = dict(
    racks="001 002 003 004 011 012 013 014 005 015",
    neighbours="001 002 003 004 011 012 013 014",
    uplinks="015 19 8 014 38 3\n015 27 8 004 38 7\n",
    meta="002 38 1 004 38 1\n002 38 2 004 38 2\n"
         "012 38 1 014 38 1\n012 38 2 014 38 2\n",
    counts=(132, 26), metas=6)
TABLES[352] = dict(
    racks="001 002 003 004 011 012 013 014 005 006 015",
    neighbours="001 002 003 004 011 012 013 014 005 006",
    uplinks="015 19 8 014 38 3\n015 27 8 004 38 7\n"
            "006 19 8 005 38 4\n006 27 8 015 38 8\n",
    meta="002 38 1 004 38 1\n002 38 2 004 38 2\n003 38 1 005 38 1\n"
         "012 38 1 014 38 1\n012 38 2 014 38 2\n013 38 1 015 38 1\n",
    counts=(148, 30), metas=8)
TABLES[384] = dict(
    racks="001 002 003 004 011 012 013 014 005 006 015 016",
    neighbours="001 002 003 004 011 012 013 014 005 006 015 016",
    uplinks="015 19 8 014 38 3\n015 27 8 004 38 7\n"
            "006 19 8 005 38 4\n006 27 8 015 38 8\n"
            "016 19 8 015 38 3\n016 27 8 005 38 7\n",
    meta="002 38 1 004 38 1\n002 38 2 004 38 2\n"
         "003 38 1 005 38 1\n003 38 2 005 38 2\n"
         "012 38 1 014 38 1\n012 38 2 014 38 2\n"
         "013 38 1 015 38 1\n013 38 2 015 38 2\n",
    counts=(164, 32), metas=8)
# Tables 2-28 to 2-31 print every cable again, and rack 005 on joins the others
# differently, so their uplink rows are complete.
UPLINKS_416 = """
001 19 8 002 38 3
001 27 8 012 38 7
002 19 8 003 38 3
002 27 8 013 38 7
003 19 8 002 38 4
003 27 8 012 38 8
004 19 8 003 38 4
004 27 8 013 38 8
005 19 8 006 38 3
005 27 8 016 38 7
006 19 8 005 38 3
006 27 8 015 38 7
007 19 8 006 38 4
007 27 8 016 38 8
011 19 8 012 38 4
011 27 8 002 38 8
012 19 8 013 38 4
012 27 8 003 38 8
013 19 8 012 38 3
013 27 8 002 38 7
014 19 8 013 38 3
014 27 8 003 38 7
015 19 8 016 38 4
015 27 8 006 38 8
016 19 8 015 38 4
016 27 8 005 38 8
"""
META_416 = """
002 38 1 004 38 8
002 38 2 004 38 1
002 38 5 004 38 2
006 38 1 004 38 4
006 38 2 004 38 5
006 38 5 004 38 6
003 38 1 005 38 1
003 38 2 005 38 2
012 38 1 014 38 4
012 38 2 014 38 5
012 38 5 014 38 6
016 38 1 014 38 8
016 38 2 014 38 1
016 38 5 014 38 2
013 38 1 015 38 1
013 38 2 015 38 2
"""
TABLES[416] = dict(
    racks="001 002 003 004 011 012 013 014 005 006 007 015 016",
    neighbours="001 002 003 004 011 012 013 014 005 006 015 016",
    full=True, uplinks=UPLINKS_416, meta=META_416, repeat=(4, 14),
    counts=(184, 36), metas=10)
UPLINKS_448 = UPLINKS_416 + "017 19 8 016 38 3\n017 27 8 006 38 7\n"
META_448 = """
002 38 1 004 38 8
002 38 2 004 38 1
002 38 5 004 38 2
002 38 6 004 38 3
006 38 1 004 38 4
006 38 2 004 38 5
006 38 5 004 38 6
006 38 6 004 38 7
003 38 1 005 38 1
003 38 2 005 38 2
012 38 1 014 38 4
012 38 2 014 38 5
012 38 5 014 38 6
012 38 6 014 38 7
016 38 1 014 38 8
016 38 2 014 38 1
016 38 5 014 38 2
016 38 6 014 38 3
013 38 1 015 38 1
013 38 2 015 38 2
"""
TABLES[448] = dict(
    racks="001 002 003 004 011 012 013 014 005 006 007 015 016 017",
    neighbours="001 002 003 004 011 012 013 014 005 006 015 016",
    full=True, uplinks=UPLINKS_448, meta=META_448, repeat=(4, 14),
    counts=(200, 38), metas=10)
UPLINKS_480 = """
001 19 8 002 38 3
001 27 8 012 38 7
002 19 8 003 38 3
002 27 8 013 38 7
003 19 8 002 38 4
003 27 8 012 38 8
004 19 8 003 38 4
004 27 8 013 38 8
005 19 8 006 38 3
005 27 8 016 38 7
006 19 8 007 38 3
006 27 8 017 38 7
007 19 8 006 38 4
007 27 8 016 38 8
008 19 8 007 38 4
008 27 8 017 38 8
011 19 8 012 38 4
011 27 8 002 38 8
012 19 8 013 38 4
012 27 8 003 38 8
013 19 8 012 38 3
013 27 8 002 38 7
014 19 8 013 38 3
014 27 8 003 38 7
015 19 8 016 38 4
015 27 8 006 38 8
016 19 8 017 38 4
016 27 8 007 38 8
017 19 8 016 38 3
017 27 8 006 38 7
"""
META_480 = """
002 38 1 004 38 8
002 38 2 004 38 1
002 38 5 004 38 2
002 38 6 004 38 3
006 38 1 004 38 4
006 38 2 004 38 5
006 38 5 004 38 6
006 38 6 004 38 7
003 38 1 005 38 8
003 38 2 005 38 1
003 38 5 005 38 2
007 38 1 005 38 4
007 38 2 005 38 5
007 38 5 005 38 6
012 38 1 014 38 4
012 38 2 014 38 5
012 38 5 014 38 6
012 38 6 014 38 7
016 38 1 014 38 8
016 38 2 014 38 1
016 38 5 014 38 2
016 38 6 014 38 3
013 38 1 015 38 4
013 38 2 015 38 5
013 38 5 015 38 6
017 38 1 015 38 8
017 38 2 015 38 1
017 38 5 015 38 2
"""
TABLES[480] = dict(
    racks="001 002 003 004 011 012 013 014 005 006 007 008 015 016 017",
    neighbours="001 002 003 004 011 012 013 014 005 006 007 008 015 016",
    full=True, uplinks=UPLINKS_480, meta=META_480, repeat=(4, 5, 14, 15),
    counts=(222, 42), metas=12)
UPLINKS_512 = UPLINKS_480 + "018 19 8 017 38 3\n018 27 8 007 38 7\n"
META_512 = META_480 + ("003 38 6 005 38 3\n007 38 6 005 38 7\n"
                       "013 38 6 015 38 7\n017 38 6 015 38 3\n")
TABLES[512] = dict(
    racks="001 002 003 004 011 012 013 014 005 006 007 008 015 016 017 018",
    neighbours="001 002 003 004 011 012 013 014 005 006 007 008 015 016 017 018",
    full=True, uplinks=UPLINKS_512, meta=META_512, repeat=(4, 5, 14, 15),
    counts=(240, 44), metas=12)


def _rows(text):
    for line in text.strip().splitlines():
        a, au, ap, b, bu, bp = line.split()
        yield frozenset({(int(a), int(au), int(ap)), (int(b), int(bu), int(bp))})


def printed_router_cables(size):
    table = TABLES[size]
    racks = [int(r) for r in table["racks"].split()]
    cables = set()
    for r in racks:
        cables |= {frozenset({(r, 19, 1), (r, 27, 1)}),
                   frozenset({(r, 19, 6), (r, 27, 6)})}
    nb = [int(r) for r in table["neighbours"].split()]
    for a, b in zip(nb[::2], nb[1::2]):
        cables |= {frozenset({(a, u, 7), (b, u, 7)}) for u in (19, 27)}
    cables |= set(_rows(table["uplinks"] if table.get("full")
                        else UPLINKS_288 + table["uplinks"]))
    cables |= set(_rows(table["meta"]))
    return cables


@functools.cache
def _catalogue():
    """Render once for every size: each render takes tens of seconds."""
    return json.loads(render_qemu_inputs(INPUTS)[
        "hw/mips/sgi/sgi-machines.json"])


class MetaRouterRacks(unittest.TestCase):
    SIZE = None

    @classmethod
    def setUpClass(cls):
        if cls.SIZE is None:
            raise unittest.SkipTest("base class")
        name = f"origin3800-{cls.SIZE}p"
        catalogue = _catalogue()
        [cls.topology] = [t for t in catalogue["topologies"]
                          if t["name"] == name]
        [cls.offering] = [o for o in catalogue["offerings"]
                          if o["topology"] == name]
        cls.racks = [int(r) for r in TABLES[cls.SIZE]["racks"].split()]
        cls.nodes = 8 * len(cls.racks)
        modules = cls.topology["modules"]
        cls.where = [(modules[r["module-index"]]["rack"],
                      modules[r["module-index"]]["initial-module-number"])
                     for r in cls.topology["routers"]]

    def end(self, e):
        rack, unit = self.where[e["index"]]
        return (rack, unit, e["port"])

    def test_the_router_cables_are_the_printed_rows(self):
        found, c_bricks = set(), {}
        for cable in self.topology["cables"]:
            ends = cable["ends"]
            if ends[0]["kind"] == "router":
                found.add(frozenset(self.end(e) for e in ends))
            else:
                node, router = ends
                c_bricks[node["index"]] = self.end(router)
        self.assertEqual(found, printed_router_cables(self.SIZE))
        # C-bricks 0 to 3 of a rack on ports 2 to 5 of its unit-19 router,
        # 4 to 7 on its unit-27 router.
        self.assertEqual(c_bricks, {
            n: (self.racks[n // 8], 19 if n % 8 < 4 else 27, 2 + n % 4)
            for n in range(self.nodes)})

    def test_repeat_routers_pair_port_p_with_p_plus_4(self):
        far = {}
        for cable in self.topology["cables"]:
            if cable["ends"][0]["kind"] != "router":
                continue
            a, b = (self.end(e) for e in cable["ends"])
            far[a], far[b] = b, a
        for rack in TABLES[self.SIZE].get("repeat", ()):
            for port in (1, 2, 3, 4):
                near, other = (rack, 38, port), (rack, 38, port + 4)
                if near in far and other in far:
                    self.assertEqual(far[near][2], far[other][2],
                                     (rack, port))

    def test_counts_are_the_printed_ones(self):
        cables, routers = TABLES[self.SIZE]["counts"]
        self.assertEqual(len(self.topology["cables"]), cables)
        self.assertEqual(len(self.topology["routers"]), routers)

    def test_every_unit_38_router_has_the_metarouter_role(self):
        roles = {self.where[i]: r.get("role")
                 for i, r in enumerate(self.topology["routers"])}
        repeat = TABLES[self.SIZE].get("repeat", ())
        for (rack, unit), role in roles.items():
            want = (12 if rack in repeat else 14) if unit == 38 else None
            self.assertEqual(role, want, (rack, unit))
        self.assertEqual(sum(u == 38 for _, u in roles),
                         TABLES[self.SIZE]["metas"])

    def test_no_router_port_is_cabled_twice(self):
        ports = [self.end(e) for c in self.topology["cables"]
                 for e in c["ends"] if e["kind"] == "router"]
        self.assertEqual(len(ports), len(set(ports)))

    def test_c_bricks_are_nodes_at_the_drawn_racks_and_bays(self):
        placed = {m["nodes"][0]: (m["rack"], m["initial-module-number"])
                  for m in self.topology["modules"]
                  if m.get("brick-type") == "C"}
        self.assertEqual(placed, {n: (self.racks[n // 8], C_UNITS[n % 8])
                                  for n in range(self.nodes)})

    def test_offering_defaults_to_one_gib_a_node(self):
        self.assertEqual(self.offering["nodes"], self.nodes)
        self.assertEqual(self.offering["smp"], 4 * self.nodes)
        self.assertEqual(self.offering["memory-per-node-mib"],
                         {"default": 1024, "accepted": [1024]})
        self.assertEqual(
            self.offering["machine-options"],
            f"origin3000,topology=origin3800-{self.SIZE}p,nodes={self.nodes}")


class At288(MetaRouterRacks):
    SIZE = 288

    def test_rack_005_has_no_neighbour_and_port_7_is_empty(self):
        cabled = {c for cable in printed_router_cables(288) for c in cable}
        self.assertFalse({p for p in cabled if p[0] == 5 and p[2] == 7})


class At320(MetaRouterRacks):
    SIZE = 320

    def test_port_2_joins_the_metarouters_of_two_racks_pairs(self):
        found = {frozenset(self.end(e) for e in c["ends"])
                 for c in self.topology["cables"]
                 if c["ends"][0]["kind"] == "router"}
        self.assertIn(frozenset({(2, 38, 2), (4, 38, 2)}), found)
        self.assertIn(frozenset({(12, 38, 2), (14, 38, 2)}), found)


class At352(MetaRouterRacks):
    SIZE = 352

    def test_racks_003_005_and_013_015_are_joined_by_port_1_only(self):
        found = {frozenset(self.end(e) for e in c["ends"])
                 for c in self.topology["cables"]
                 if c["ends"][0]["kind"] == "router"}
        for a, b in ((3, 5), (13, 15)):
            self.assertIn(frozenset({(a, 38, 1), (b, 38, 1)}), found)
            self.assertNotIn(frozenset({(a, 38, 2), (b, 38, 2)}), found)


class At384(MetaRouterRacks):
    SIZE = 384

    def test_all_four_metarouter_pairs_join_on_ports_1_and_2(self):
        found = {frozenset(self.end(e) for e in c["ends"])
                 for c in self.topology["cables"]
                 if c["ends"][0]["kind"] == "router"}
        for a, b in ((2, 4), (3, 5), (12, 14), (13, 15)):
            for port in (1, 2):
                self.assertIn(frozenset({(a, 38, port), (b, 38, port)}), found)


class At416(MetaRouterRacks):
    SIZE = 416

    def test_the_table_has_184_cables_not_the_drawings_204(self):
        # The drawing says 204; no source lists the other 20, so none is built.
        self.assertEqual(len(self.topology["cables"]), 184)


class At448(MetaRouterRacks):
    SIZE = 448


class At480(MetaRouterRacks):
    SIZE = 480


class At512(MetaRouterRacks):
    SIZE = 512

    def test_the_repeat_routers_are_the_figure_s_racks(self):
        # The architecture manual's 512-processor figure labels racks 004,
        # 005, 014 and 015 as repeat routers and 002, 003, 006, 007, 012,
        # 013, 016 and 017 as MetaRouters.
        roles = {self.where[i]: r.get("role")
                 for i, r in enumerate(self.topology["routers"])}
        self.assertEqual({k[0] for k, v in roles.items() if v == 12},
                         {4, 5, 14, 15})
        self.assertEqual({k[0] for k, v in roles.items() if v == 14},
                         {2, 3, 6, 7, 12, 13, 16, 17})


if __name__ == "__main__":
    unittest.main()
