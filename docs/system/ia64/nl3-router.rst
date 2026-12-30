.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-nl3-router:

NUMAlink 3 router on an SN2 node
================================

The ``sgi-sn1-router`` device (``hw/misc/sgi-sn1-router.c``, chip part
``0x3017``) is the eight-port router of the Origin 3000 machines
(:ref:`sgi-sn1-router`). This page covers what it adds when a SHub reaches it
as a network port, as the original Altix 3700's R-brick would be reached. A
machine turns the additions on with the C function
``sgi_sn1_router_enable_sn2_mode()`` before it realizes the router. There is no
property for it, and a router made with ``-device`` never has it. Without the
call the router is the Origin 3000 one, unchanged. The mode excludes the Origin
3000 synthetic diagnostics: with both enabled, in either order, realize fails.
The router is separate from ``sgi-nl4-router`` (:ref:`sgi-nl4-router`), whose
registers the PROM addresses differently (*inferred*). The Altix 3700 Bx2
catalogue machine does not use this device: its two routers are NUMAlink 4
(below).

The registers have no published names, so each is named by what it does and
its offset. Facts are rated *established*, *observed*, *software expectation*,
*inferred*, *approximation* or *unknown*, as on the other SGI pages. A reading
of the stock PROM is a *software expectation*: it says what the PROM needs, not
what the chip does. The meaning of each register is *inferred*. No register has
a known reset value, and no register of a real one has been read.

Sources
-------

- chips ``software/firmware/snprom/numalink-neighbours.md`` at ``430f75f32``
  (independently reviewed): what the PROM does to a router of part ``0x3017``.
  Row facts below that are new cite the same page at ``41f9ef5c``.
- chips ``devices/router_nl3`` (the README and the register table page) at
  ``4f7e5855``: the router's register table, read from the SHub 1 PROM's own table (SNPROM
  10.54, SHub 1 image, sha256 ``51ccf9ad...34617``). It gives names,
  numbers and field positions, and no reset value, field encoding or side
  effect.
- chips ``devices/router_sn1/README.md`` at ``41f9ef5c``: the Origin 300 router
  of the same part, used here only for its revision label.
- chips ``platforms/sn2/altix-3000.md`` at ``3b41affab`` (reviewed): the
  R-brick port roles and the C-brick link rate of SGI 007-4579-001, and the
  driver guide's conflicting SC-brick rate.
- chips ``platforms/sn2/README.md`` at ``5092a162a``: the Altix 350's rate.
- chips ``devices/router_nl3/README.md`` at ``a46c19dc8``, "A real router's
  identification code": the JTAG scan of four R-bricks is its owner's own
  unpublished read, with no output retained, so it is *inferred*.

Which router, and which generation each row is about
----------------------------------------------------

The Altix 3700 Bx2's CR-brick holds two NUMAlink 4 routers (*established*:
SGI 007-4377-002 p.49, NUMAlink 4 with "two router switches" and the guide's
"NL4 router ASIC", chips ``platforms/sn2/altix-3700-bx2.md`` at ``41f9ef5c``).
Their part number, ``0x239``, is a *software expectation*: the guide does not
print it, and chips derives it from the SHub 1 PROM's chip match
(``devices/router_nl4/README.md`` at ``41f9ef5c``). The Bx2 catalogue machine builds them as ``sgi-nl4-router``, never
as this device. This device is in no catalogue machine.

Chips holds this router's register table, read from the SHub 1 PROM's own
table: 126 records, 38 chip-wide registers and 11 per port for each of 8 links.
Its names, numbers and field positions are a *software expectation* (analysis
of a shipped binary), and the roles are *inferred* from the names. It gives no
reset value, field encoding or read or write effect (*unknown*). That it
describes an SN2 R-brick's router rests on the part number, which a JTAG scan
of four real R-bricks read (*inferred*, below). In
the register table, Basis is "table" for a register the PROM's table names and
"PROM" for one known only from what the PROM does. The NUMAlink 4 router's
registers differ (register 0 has its position in bits 47:44 and the arrival
port in 43:40, chips ``devices/router_nl4/registers.md`` at ``41f9ef5c``).

The R-bricks of a real Altix 3000 rack have this router (*inferred*): a JTAG scan
of four of them read the identification code ``0x1301_7049`` from each, which is
part ``0x3017``, revision 1, manufacturer ``0x24``. No register of one has been
read. The published rates agree only in part. The
user's guide gives the C-brick's external NUMAlink links 1.6 GB/s in each
direction (*established*, SGI 007-4579-001 pp.101 and 105, chips
``platforms/sn2/altix-3000.md`` at ``3b41affab``), but the driver guide gives
the same SC-brick links 6.4 GB/s (007-4520-006 p.17), a conflict that page
leaves open. The Altix 350 guide gives NUMAlink 4 ports 3.2 GB/s in
each direction (*established*, chips ``platforms/sn2/README.md`` at
``5092a162a``), so 1.6 GB/s is the slower generation. The guide's "NUMAlink 3 cable" is the L1 control
cable, so it is no evidence for the router.

The PROM accepts part ``0x3017`` and part ``0x239`` alike, and no other
(*software expectation*, chips
``software/firmware/snprom/numalink-neighbours.md`` at ``430f75f32``). A stock
PROM run cannot tell this router from ``sgi-nl4-router``.

Identity
--------

Register 0 (``status_rev_id``) is a 64-bit read at offset 0 (alias
``0x600000``), reset *unknown*. The PROM reads it at the request address
``0x1_0000_0000`` (bit 32) for every object it finds, and the model answers
that address as register 0 (*software expectation*). In the Origin 3000 mode the
address is refused. Register 0 takes no write (the table lists it read-only,
the access *inferred*). Fields (positions *software expectation*, chips
``devices/router_nl3/README.md`` at ``4f7e5855``):

.. list-table::
   :header-rows: 1

   * - Bits
     - Contents
     - Model
     - Rating
   * - 55:52
     - port the request came in on
     - the router port, 1 to 8
     - *software expectation*; the 1-based numbering *inferred*
   * - 35+2L
     - link L working
     - set while the cable is up
     - *software expectation*; the condition, *approximation*
   * - 34+2L
     - link L reset failed
     - never set
     - *software expectation*; *approximation*
   * - 35:32
     - local errors (sideband, stuck, bad direction, tail)
     - never set
     - *software expectation*; *approximation*
   * - 31:28
     - revision
     - 1
     - *inferred*; other values *unknown*
   * - 27:12
     - chip part
     - ``0x3017``
     - *software expectation*
   * - 11:1
     - manufacturer
     - 0
     - *unknown*
   * - 0
     - forced to 1 (``FORCE1``)
     - reads 1
     - *software expectation*

There is no position field in register 0. The router's position bits are
``JBUS_CONTROL`` (``0x50``) bits 23:20 (below). The revision's value, 1, is what
a published Origin 300 inventory prints for the router of that part, a label
the tool prints and not a silicon revision (chips ``devices/router_sn1/README.md``
at ``41f9ef5c``, "Revision value"). That an SN2 router reports it is *inferred*
from the part number alone, and no SN2 router read is held.

Board connections
-----------------

``port1-cable`` to ``port8-cable``
    Links to the ``sgi-net-cable`` of ports 1 to 8, as ``sgi-nl4-router`` has
    them. The router implements the network port interface (``sgi-net-port``)
    with these ports, forwards on every one and reports a neighbour while the
    cable is up and both ends are enabled.

``chardev``
    The L1's link for the mailbox below: the chardev ``sgi-l1-sn2`` creates
    (``sgi_l1_sn2_link()``, :doc:`../mips/sgi/hardware/sn2-l1`). It exists only
    after ``sgi_sn1_router_enable_sn2_mode()``. With none set, bytes the PROM
    sends go nowhere and nothing is waiting to be read. The mode refuses the
    Origin 3000 ``l1-uart`` link: realize fails, as the SN2 registers would
    shadow its window.

R-brick ports 1, 6, 7 and 8 join routers only, and ports 2 to 5 take C-bricks
or routers (*established*, SGI 007-4579-001 p.137, Figure 8-2, chips
``platforms/sn2/altix-3000.md`` at ``3b41affab``). The model enforces none of
this: it forwards on every port.

Vector requests
---------------

A request arrives on a port with its route as nibbles. With none left it is
answered from the registers. Otherwise the low nibble names the absolute output
port, 1 to 8, and the router sends the request out of it, appends the arrival
port to the reply path and counts the hop. A nibble naming a port with no
cable, a down cable or a value outside 1 to 8 gets no reply, and the SHub's
poll times out. The route nibble convention is the one ``sgi-nl4-router`` uses
(*inferred*; the PROM's route building is a *software expectation*). The 15-hop
limit is the network port interface's, an *approximation*. The router reports
its neighbours to the interface, so a SHub finds a node by NASID across it. No
Origin 3000 path reads that hook.

Registers
---------

An address is a register number, 8-byte aligned. Reset values are 0
(*approximation*; the table gives none). Basis is "table" for a register the
PROM's table names and "PROM" for one known only from the PROM's accesses. Field
positions in the table are a *software expectation*; no row's field encoding
or effect is known. A register the table names and this page does not list is
refused unless a row below says otherwise.

.. list-table::
   :header-rows: 1
   :widths: 12 8 30 22 28

   * - Offset
     - Basis
     - What it is
     - Model
     - Rating
   * - ``0x8``, ``0x30``
     - table
     - port reset and diagnostic parameters; the PROM never touches them
     - read 0, write refused
     - *approximation*; effect *unknown*
   * - ``0x10``
     - table
     - protection config: 13 directory compare disable, 12 force local table,
       11:8 global id, 7:0 per-port reset ok. The PROM reads it, sets bit 13 and
       replaces bit 12 and bits 11:8
     - 64-bit storage
     - fields *software expectation*; the width, *approximation*
   * - ``0x18``
     - table
     - global port definition: minus and plus global neighbour id, valid and
       port (bits 15:0). The PROM writes it once at the end of its table writer
     - 64-bit storage, new in the SN2 mode
     - fields *software expectation*; the width, *approximation*
   * - ``0x20``, ``0x28``
     - table
     - global parameters 0 and 1, which the PROM reads and rewrites
     - 64-bit storage
     - *software expectation*; the width, *approximation*
   * - ``0x50``
     - table
     - ``JBUS_CONTROL``: 23:20 position bits, 19:16 read data strobe, 15:8 write
       and output enable hold, 7:0 address setup and hold. The PROM reads it on
       first contact
     - 64-bit storage; a read replaces bits 21:20 with the low two bits of the
       role nibble an L1 drives, and bits 23:22 are plain storage. The table
       gives the four bits as one field with no source named
     - fields *software expectation*; the role as the source of bits 21:20
       *inferred* from the Origin 3000 model; bits 23:22 have no source, and the
       table's flags mark the position as status (a read-only guess, *inferred*),
       which writable storage contradicts. The model *approximation*
   * - ``0x100`` to ``0x120``
     - table
     - scratch 0 to 4; scratch 0 is the PROM's advertisement word
     - 64-bit storage for 0x100 to 0x110, 1 bit for 0x118 and 0x120
     - *software expectation*; the widths, *approximation*
   * - ``0x118``, ``0x518``
     - table
     - the lock: scratch 3 and its alias. Write 0 to ``0x118`` frees it, poll
       ``0x518``
     - a read of ``0x518`` returns the bit and sets it
     - *inferred*; the other aliases (``0x500`` to ``0x510``, ``0x520``) are
       refused
   * - ``0x8000`` to ``0x80f8``
     - table
     - the table names one register, ``0x8000`` (``VECTOR_HW_BAR``)
     - 32 words of storage, 26 bits each
     - *approximation*: the 32-word window is the Origin 3000 header's, and
       differs from the table
   * - ``0x50000``
     - PROM
     - read once by the PROM's router simulation-data routine (image address
       ``0xffa912d0``), which builds a record from the low 24
       bits ``v``: word 0 is ``(v >> 2) + 1`` and word 1 is 16, 18, 26 or 28 as
       ``v & 3`` is 0 to 3 (*software expectation*, chips
       ``software/firmware/snprom/numalink-neighbours.md`` at ``700c3d13``)
     - reads 0, refuses a write
     - *approximation*; what the register is in silicon is *unknown*
   * - ``0x240`` to ``0x258``
     - PROM
     - controller mailbox, four registers. The table names ``0x240`` to
       ``0x278`` as eight registers ``JBUS1_0`` to ``JBUS1_7``, with no fields
     - below
     - *software expectation* for the four indices; *inferred* that the
       requests travel through it
   * - port block ``+0x0``
     - table
     - port parameters: 29 mip reset enable, 28 user barrier request enable,
       27:24 output deadlock timeout, 23:21 port mate, 20 histogram enable,
       19:18 histogram select, 17:16 DAMQ histogram VC select, 15:10 null
       timeout, 9:0 max burst. The PROM sets max burst to 400
     - 30-bit storage
     - *software expectation*
   * - port block ``+0x8``
     - table
     - port status: error flags in 38:32 (power not ok 38, deadlock 37, warm
       reset 36, link reset 35, retry timeout 34, FIFO overflow 33, illegal port
       32), counts in 31:0 (deadlock timeout 31:28, receiver tail timeout
       27:24, retry 23:16, CB error 15:8, SN error 7:0). The PROM reads it, and
       writes bit 38 and reads it back per port
     - 64-bit storage, new in the SN2 mode; no flag or count is ever set
     - positions *software expectation*; the storage *approximation*; reset
       and what a write does *unknown*
   * - port block ``+0x18``
     - table
     - reset mask, bits 7:0 one reset-ok bit per port
     - 8-bit storage
     - *software expectation*
   * - port block ``+0x88``
     - table
     - error clear: the same positions as ``+0x8``, but bit 38 is named
       ``POWER_OK``. The PROM reads it once per port and discards the value
     - reads 0 in every bit, refuses a write, clears nothing
     - positions *software expectation*; what a read clears *unknown*; the
       value, *approximation*
   * - port block ``+0x100``
     - table
     - global route table, 16 entries 8 bytes apart; one slot per entry, bits
       2:0 port select and 3 virtual channel
     - 64-bit words, stored and never decoded in the SN2 mode
     - slot *software expectation*; the entry count is the Origin 3000 header's
       and the PROM writer's, *inferred* for this table; the 64-bit storage is a
       model choice, *approximation*, width and reset *unknown*
   * - port block ``+0x200``
     - table
     - local route table, 128 entries 8 bytes apart; three 4-bit slots, each a
       3-bit port select and a virtual channel bit: local 2:0 and 3, plus-global
       6:4 and 7, minus-global 10:8 and 11. Nothing is named above bit 11
     - 64-bit words, stored and never decoded in the SN2 mode
     - slots *software expectation*; the entry count *inferred*; the 64-bit
       storage is a model choice, *approximation*, width and reset *unknown*

The port blocks are ``0x10000``, ``0x10800``, ``0x20000``, ``0x20800``,
``0x30000``, ``0x30800``, ``0x40000`` and ``0x40800`` for ports 1 to 8
(*software expectation*). In the Origin 3000 mode a local route entry keeps its
low 12 bits (three slots) and a global one its low 4 (one slot): an R-brick's
field diagnostic requires that readback (*software expectation*, chips
``devices/router_sn1/README.md`` at ``3df61ff8``) and the silicon is
*inferred*. The SN2 mode keeps all 64 bits: that is a model choice
(*approximation*), the silicon's width there is *unknown*, and no readback
from an Altix router is held. The SAL
runtime's register table allows each block's ``+0x20`` and ``+0x28``, and the
PROM's link-status command reads and clears them (*software expectation*); they
are not modelled and are refused. Packets that carry a source route leave by
its nibbles, so the tables do not steer them. The Origin 3000 machine fabric
does read the tables: it takes the low 3 bits of the local entry for the
arrival port and the destination as the turn at the next router (model
policy, *approximation*; how the silicon indexes its tables is *unknown*). No
Altix path reads them. ``+0x8`` and ``+0x88`` are error words, not
route entries.

The mailbox
-----------

The PROM reaches the router's controller through registers at
``0x240 + 8 * i`` (*software expectation*, with a divisor of 13 in the PROM's
own set-up). That the module, slot and slab requests travel through it is
*inferred*: those request bodies were not read. The PROM's framing layer, which
is shared with the NUMAlink 4 router's, uses four of the eight indices
(*software expectation*, chips
``software/firmware/snprom/numalink-neighbours.md@700c3d13``, read from the SHub 1
image). The model has those four and refuses the rest of ``0x240`` to ``0x278``.

``0x240`` (index 0)
    transmit data. A write of one 8-byte word sends its bytes, first byte in
    bits 7:0, down the L1 link; with no L1 the word is dropped and logged once.
    A read is refused.
``0x248`` (index 1)
    transmit status. Bit 0 is busy; a word goes out at once, so it reads 0. A
    write is refused.
``0x250`` (index 2)
    receive data: the word waiting, bytes padded with the frame flag ``0x7e``,
    which stays until taken. A read with none waiting returns 0 and is logged.
    A write is refused.
``0x258`` (index 3)
    receive status. Bit 0 set means a word is waiting; a write of 0 takes it and
    presents the next one. Any other write is refused.

The model sends a frame the PROM wrote as the L1 link's bytes and hands the
L1's reply back eight bytes at a time (:doc:`../mips/sgi/hardware/sn2-l1`). The
word width, the status bits and the take-by-writing-0 are the PROM's
(*software expectation*); the model's choice is that a word goes out at once
and a reply word waits until taken, with up to 256 bytes buffered
and a short last word padded with ``0x7e`` (*approximation*: the real FIFO depth,
the receive padding and the transmit time are *unknown*; the source covers the
transmit side). The
SHub's 16550 register map is not used here.

Reset and migration
-------------------

A reset, or an L1 power cycle, clears every register, the lock, the tables
and the mailbox, dropping any reply word (the model's choice; the hardware's
reset is *unknown*). The SN2
state is a migration subsection sent only in the SN2 mode, so an Origin
3000 router's stream is unchanged. A destination without the mode refuses the
subsection before any of it loads.

Model limits
------------

- Which C-brick connector goes to which port, and how routers join, are
  *unknown*: Figure 3-4 of the guide is schematic (chips
  ``platforms/sn2/altix-3000.md`` at ``3b41affab``), so a machine's pairing is
  its own choice, an *approximation*. A cabling guide or a capture would
  settle it.
- Neither the first-contact accesses nor the mailbox ran against the PROM.

Reach and evidence of the open rows
-----------------------------------

No catalogue offering has this router: the original Altix 3700 and its R-brick
are not offered, and the router exists only in the ``x-nl3-router-test`` fixture
(``hw/ia64/sgi-nl3-router-test.c``). No boot of a supported guest reaches a row
on this page, and each *approximation* is held as it is, with the limit stated
there, until one does. What the PROM does to a part ``0x3017`` is a reading of
the image (*software expectation*, chips ``software/firmware/snprom/numalink-neighbours.md``
at ``430f75f32``, "NUMAlink 3 router"), not a run. The qtest checks the model
value of each row, so a change to one fails. Chips lists the open items under
"Unknown, and the route that would settle it" (same file at ``88066b666``); the
route for the register rows is the router's L1 side in the sysco repository, or
a document that gives the registers, and none is held.

.. list-table::
   :header-rows: 1
   :widths: 30 14 36 20

   * - Row
     - Rating
     - Evidence
     - What would settle it
   * - Choosing this router for the original Altix 3700, and the generation of
       its external links (the Bx2 uses NUMAlink 4, *established*; its part
       ``0x239`` is a *software expectation*)
     - *approximation* over *unknown*
     - The PROM accepts parts ``0x3017`` and ``0x239`` alike (chips
       ``software/firmware/snprom/numalink-neighbours.md`` at ``430f75f32``); the guide rates the C-brick
       link at 1.6 GB/s (007-4579-001 pp.101, 105, chips ``platforms/sn2/altix-3000.md@3b41affab``).
     - a document that names the R-brick's router part
   * - The SC-brick link rate (6.4 against 1.6 GB/s)
     - *unknown*
     - 007-4520-006 p.17 against 007-4579-001 p.105, left open in chips
       ``platforms/sn2/altix-3000.md@3b41affab``.
     - an erratum or a third source
   * - Register 0: no write, revision 1, working flags only, position kept in
       ``0x50`` (bits 23:22 of it with no source, see that row)
     - *approximation*; the SN2 revision, reset and manufacturer *unknown*
     - The PROM reads the part and the arrival port (*software expectation*, chips
       ``software/firmware/snprom/numalink-neighbours.md`` at ``430f75f32``); the
       fields are the table's (chips ``devices/router_nl3/README.md`` at
       ``4f7e5855``); revision 1 is the Origin 300 inventory's label (chips
       ``devices/router_sn1/README.md`` at ``41f9ef5c``), *inferred* for SN2.
     - a register 0 read from an SN2 NUMAlink 3 router
   * - The 15-hop limit
     - *approximation*
     - The network port interface's limit, not a router fact; none held.
     - the router's register description
   * - Registers ``0x10``, ``0x18``, ``0x20``, ``0x28``, ``0x50``, ``0x100``,
       ``0x50000``, the port block words and the route tables: widths, reset
       values and what a read or write does
     - *approximation*; width and effect *unknown*
     - Which registers the PROM touches, and how, is a *software expectation*
       (same chips page); their width and effect is the open item chips names.
     - the router's L1 side in the sysco repository
   * - The controller mailbox: transmit at once, reply buffer of 256 bytes, its
       hardware reset
     - *approximation*; the FIFO depth, transmit time and reset *unknown*
     - The PROM's four indices are a *software expectation* (chips
       ``software/firmware/snprom/numalink-neighbours.md@700c3d13``, above); the
       model has those four. The mailbox did not run against the PROM.
     - the controller's register description, or a PROM trace of a frame with a
       busy transmit status
   * - Which C-brick connector goes to which port, and how routers join
     - *unknown*; the machine's pairing an *approximation*
     - chips ``platforms/sn2/altix-3000.md@3b41affab``, Figure 3-4: schematic, the pairing is not
       printed.
     - a cabling guide for the Altix 3700 (none held)

Tests
-----

``tests/qtest/sgi-nl3-router-test.c`` runs on the ``x-nl3-router-test``
fixture (``hw/ia64/sgi-nl3-router-test.c``), with an optional second SHub and
L1. It covers the registers, forwarding, the mailbox and the L1, a reset and a
power cycle, five migration pairs, the mode off and its refusals.
``sgi-sn1-router-test`` also covers the mode on a MIPS machine through a test
device, without a SHub (no chip word, no frames). The Origin 3000 router
tests (``sn-builder-test``, the ``sn1-`` tests) run unchanged.
