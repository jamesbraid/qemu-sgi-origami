#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Check the standard Origin 3800s of several racks against SGI's tables.

QEMU assembles each size from a rule (hw/mips/sgi/sgi-compose.c). The rows
here are the cabling draft's tables, written out in their printed order, not
read from that rule. Each table up to 384 processors repeats the rows of the
one before and adds some, as the comments say. No machine is started:
check-sgi-machine describes each.
"""

from qemu_test import QemuSystemTest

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
# Each table's racks in the order of its rows. "neighbours" are joined on port 7
# at both units; Table 2-26 prints 003-005 and 013-015 on port 1 only.
TABLES[288] = {
    "racks": "001 002 003 004 011 012 013 014 005",
    "neighbours": "001 002 003 004 011 012 013 014",
    "uplinks": "",
    "meta": "002 38 1 004 38 1\n012 38 1 014 38 1\n",
    "counts": (118, 24), "metas": 6}
TABLES[320] = {
    "racks": "001 002 003 004 011 012 013 014 005 015",
    "neighbours": "001 002 003 004 011 012 013 014",
    "uplinks": "015 19 8 014 38 3\n015 27 8 004 38 7\n",
    "meta": "002 38 1 004 38 1\n002 38 2 004 38 2\n"
         "012 38 1 014 38 1\n012 38 2 014 38 2\n",
    "counts": (132, 26), "metas": 6}
TABLES[352] = {
    "racks": "001 002 003 004 011 012 013 014 005 006 015",
    "neighbours": "001 002 003 004 011 012 013 014 005 006",
    "uplinks": "015 19 8 014 38 3\n015 27 8 004 38 7\n"
            "006 19 8 005 38 4\n006 27 8 015 38 8\n",
    "meta": "002 38 1 004 38 1\n002 38 2 004 38 2\n003 38 1 005 38 1\n"
         "012 38 1 014 38 1\n012 38 2 014 38 2\n013 38 1 015 38 1\n",
    "counts": (148, 30), "metas": 8}
TABLES[384] = {
    "racks": "001 002 003 004 011 012 013 014 005 006 015 016",
    "neighbours": "001 002 003 004 011 012 013 014 005 006 015 016",
    "uplinks": "015 19 8 014 38 3\n015 27 8 004 38 7\n"
            "006 19 8 005 38 4\n006 27 8 015 38 8\n"
            "016 19 8 015 38 3\n016 27 8 005 38 7\n",
    "meta": "002 38 1 004 38 1\n002 38 2 004 38 2\n"
         "003 38 1 005 38 1\n003 38 2 005 38 2\n"
         "012 38 1 014 38 1\n012 38 2 014 38 2\n"
         "013 38 1 015 38 1\n013 38 2 015 38 2\n",
    "counts": (164, 32), "metas": 8}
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
TABLES[416] = {
    "racks": "001 002 003 004 011 012 013 014 005 006 007 015 016",
    "neighbours": "001 002 003 004 011 012 013 014 005 006 015 016",
    "full": True, "uplinks": UPLINKS_416, "meta": META_416, "repeat": (4, 14),
    "counts": (184, 36), "metas": 10}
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
TABLES[448] = {
    "racks": "001 002 003 004 011 012 013 014 005 006 007 015 016 017",
    "neighbours": "001 002 003 004 011 012 013 014 005 006 015 016",
    "full": True, "uplinks": UPLINKS_448, "meta": META_448, "repeat": (4, 14),
    "counts": (200, 38), "metas": 10}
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
TABLES[480] = {
    "racks": "001 002 003 004 011 012 013 014 005 006 007 008 015 016 017",
    "neighbours": "001 002 003 004 011 012 013 014 005 006 007 008 015 016",
    "full": True, "uplinks": UPLINKS_480, "meta": META_480, "repeat": (4, 5, 14, 15),
    "counts": (222, 42), "metas": 12}
UPLINKS_512 = UPLINKS_480 + "018 19 8 017 38 3\n018 27 8 007 38 7\n"
META_512 = META_480 + ("003 38 6 005 38 3\n007 38 6 005 38 7\n"
                       "013 38 6 015 38 7\n017 38 6 015 38 3\n")
TABLES[512] = {
    "racks": "001 002 003 004 011 012 013 014 005 006 007 008 015 016 017 018",
    "neighbours": "001 002 003 004 011 012 013 014 005 006 007 008 015 016 017 018",
    "full": True, "uplinks": UPLINKS_512, "meta": META_512, "repeat": (4, 5, 14, 15),
    "counts": (240, 44), "metas": 12}

# The sizes with no MetaRouter pairs, from Tables 2-14, 2-18 and 2-23.
TABLES[64] = {
    "racks": "001 002", "neighbours": "001 002", "full": True,
    # Racks 001 and 002 also cross on port 8, unit 19 to unit 27.
    "uplinks": "001 19 8 002 27 8\n001 27 8 002 19 8\n", "meta": "",
    "counts": (24, 4), "metas": 0}
TABLES[128] = {
    "racks": "001 002 003 004", "neighbours": "001 002 003 004", "full": True,
    "uplinks": "001 19 8 003 19 8\n001 27 8 003 27 8\n"
            "002 19 8 004 19 8\n002 27 8 004 27 8\n", "meta": "",
    "counts": (48, 8), "metas": 0}
TABLES[256] = {
    "racks": "001 002 003 004 011 012 013 014",
    "neighbours": "001 002 003 004 011 012 013 014", "full": True,
    "uplinks": """
001 19 8 002 38 3
003 19 8 002 38 4
013 27 8 002 38 7
011 27 8 002 38 8
002 19 8 003 38 3
004 19 8 003 38 4
014 27 8 003 38 7
012 27 8 003 38 8
013 19 8 012 38 3
011 19 8 012 38 4
001 27 8 012 38 7
003 27 8 012 38 8
014 19 8 013 38 3
012 19 8 013 38 4
002 27 8 013 38 7
004 27 8 013 38 8
""", "meta": "", "counts": (104, 20), "metas": 4}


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
    return cables | set(_rows(table["meta"]))


def brick(at):
    """001r19 as (1, "r", 19)."""
    return int(at[:3]), at[3], int(at[4:])


class Origin3800Cabling(QemuSystemTest):

    def setUp(self):
        super().setUp()
        self.vm.set_machine('none')
        self.vm.launch()

    def check(self, size):
        table = TABLES[size]
        racks = [int(r) for r in table["racks"].split()]
        reply = self.vm.cmd('check-sgi-machine', machine='origin3800',
                            smp=size)
        self.assertEqual(reply['problems'], [])
        machine = reply['configuration']
        self.assertEqual(machine['population'], [4] * (size // 4))
        self.assertEqual(machine['memory-per-node-mib'], 1024)

        placed = [(m['type'], *brick(m['at'])) for m in machine['modules']]
        self.assertEqual(len({p[1:] for p in placed}), len(placed))
        # Node boards are numbered rack by rack, up the rack's bays.
        self.assertEqual([p for p in placed if p[0] == 'c-brick'],
                         [('c-brick', r, 'c', u) for r in racks
                          for u in C_UNITS])
        self.assertEqual([p[1:] for p in placed if p[2] == 'i'],
                         [(101, 'i', 20)])
        # Racks 004, 005, 014 and 015 repeat in the architecture manual's
        # 512-processor figure.
        metas = {(r, t) for t, r, _, unit in placed if unit == 38}
        self.assertEqual(len(metas), table['metas'])
        self.assertEqual({r for r, t in metas if t == 'repeat-router'},
                         set(table.get('repeat', ())))
        self.assertEqual({t for r, t in metas} - {'repeat-router'},
                         {'metarouter'} if metas else set())

        routers, c_bricks, used = set(), {}, []
        for cable in machine['cables']:
            ends = []
            for end in cable['ends']:
                at, port = end.split('/')
                used.append(end)
                ends.append((*brick(at), port))
            if {e[1] for e in ends} == {'r'}:
                routers.add(frozenset((r, u, int(p)) for r, _, u, p in ends))
            elif 'i' not in {e[1] for e in ends}:
                ends.sort(key=lambda e: e[1])
                c_bricks[ends[0][0], ends[0][2]] = (ends[1][0], ends[1][2],
                                                    int(ends[1][3]))
        self.assertEqual(len(used), len(set(used)))
        self.assertEqual(routers, printed_router_cables(size))
        # A rack's first four C-bricks are on ports 2 to 5 of its unit-19
        # router, the others on its unit-27 router.
        self.assertEqual(c_bricks, {
            (r, C_UNITS[n]): (r, 19 if n < 4 else 27, 2 + n % 4)
            for r in racks for n in range(8)})
        self.assertEqual((len(routers) + len(c_bricks),
                          sum(p[2] == 'r' for p in placed)), table['counts'])

    def test_every_size_is_the_printed_table(self):
        for size in TABLES:
            with self.subTest(size=size):
                self.check(size)


if __name__ == '__main__':
    QemuSystemTest.main()
