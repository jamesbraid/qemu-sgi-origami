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
registers the PROM addresses differently (*inferred*).

The registers have no published names, so each is named by what it does and
its offset. Facts are rated *established*, *observed*, *software expectation*,
*inferred*, *approximation* or *unknown*, as on the other SGI pages. A reading
of the stock PROM is a *software expectation*: it says what the PROM needs, not
what the chip does. The meaning of each register is *inferred*. No register has
a known reset value, and no register of a real one has been read.

Sources
-------

- chips ``software/firmware/snprom/numalink-neighbours.md`` at ``2ff41592``
  (independently reviewed): what the PROM does to a router of part ``0x3017``.
- chips ``platforms/sn2/altix-3000.md`` at ``a3189b80`` (reviewed): the
  R-brick port roles and the C-brick link rate of SGI 007-4579-001, and the
  driver guide's conflicting SC-brick rate.
- chips ``platforms/sn2/README.md`` at ``2c040fcb``: the Altix 350's rate.
- chips ``devices/router_nl3/README.md`` at ``a46c19dc8``, "A real router's
  identification code": the JTAG scan of four R-bricks is its owner's own
  unpublished read, with no output retained, so it is *inferred*.

Which router an Altix 3700 has
------------------------------

The R-bricks of a real Altix 3000 rack have this router (*inferred*): a JTAG scan
of four of them read the identification code ``0x1301_7049`` from each, which is
part ``0x3017``, revision 1, manufacturer ``0x24``. No register of one has been
read. The published rates agree only in part. The
user's guide gives the C-brick's external NUMAlink links 1.6 GB/s in each
direction (*established*, SGI 007-4579-001 pp.101 and 105, chips
``platforms/sn2/altix-3000.md`` at ``a3189b80``), but the driver guide gives
the same SC-brick links 6.4 GB/s (007-4520-006 p.17), a conflict that page
leaves open. The Altix 350 guide gives NUMAlink 4 ports 3.2 GB/s in
each direction (*established*, chips ``platforms/sn2/README.md`` at
``2c040fcb``), so 1.6 GB/s is the slower generation. The guide's "NUMAlink 3 cable" is the L1 control
cable, so it is no evidence for the router.

The PROM accepts part ``0x3017`` and part ``0x239`` alike, and no other
(*software expectation*, chips
``software/firmware/snprom/numalink-neighbours.md`` at ``2ff41592``). A stock
PROM run cannot tell this router from ``sgi-nl4-router``.

Identity
--------

Register 0 is the chip word. The PROM reads it at the request address
``0x1_0000_0000`` (bit 32) for every object it finds, and the model answers
that address as register 0 (*software expectation*). In the Origin 3000 mode
the address is refused. Register 0 takes no write, as on the Origin 3000
router (*approximation*). The PROM reads these fields
(*software expectation*):

.. list-table::
   :header-rows: 1

   * - Bits
     - Contents
     - Model
     - Rating
   * - 27:12
     - chip part
     - ``0x3017``
     - *software expectation*
   * - 31:28
     - revision
     - 1, the Origin 3000 router's
     - *approximation*
   * - 55:52
     - port the request came in on
     - the router port, 1 to 8
     - *inferred*

The PROM takes the arrival port from bits 55:52 less one, so the field holds
the 1-based connector number only by inference. The revision's value is
*unknown*. The other bits keep the Origin 3000 router's layout, link-up
flags included (*approximation*).

Board connections
-----------------

``port1-cable`` to ``port8-cable``
    Links to the ``sgi-net-cable`` of ports 1 to 8, as ``sgi-nl4-router`` has
    them. The router implements the network port interface (``sgi-net-port``)
    with these ports, forwards on every one and reports a neighbour while the
    cable is up and both ends are enabled.

``chardev``
    The L1's link for the UART below: the chardev ``sgi-l1-sn2`` creates
    (``sgi_l1_sn2_link()``, :doc:`../mips/sgi/hardware/sn2-l1`). It exists only
    after ``sgi_sn1_router_enable_sn2_mode()``. With none set, bytes the PROM
    sends go nowhere and nothing is waiting to be read. The mode refuses the
    Origin 3000 ``l1-uart`` link: realize fails, as the SN2 registers would
    shadow its window.

R-brick ports 1, 6, 7 and 8 join routers only, and ports 2 to 5 take C-bricks
or routers (*established*, SGI 007-4579-001 p.137, Figure 8-2, chips
``platforms/sn2/altix-3000.md`` at ``a3189b80``). The model enforces none of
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

An address is a register number, 8-byte aligned. Unless a row says otherwise
the register is the Origin 3000 router's, with the Origin 3000 mode's width.
Every register not listed is refused. Reset values are 0 (*approximation*).

.. list-table::
   :header-rows: 1

   * - Offset
     - What it is
     - Model
     - Rating
   * - ``0x10``
     - global word; the PROM reads it, then sets bit 13 and replaces bit 12 and
       bits 11:8
     - 64-bit storage
     - *software expectation*; the width, *approximation*
   * - ``0x18``
     - written once at the end of the table writer
     - 64-bit storage, new in the SN2 mode
     - *approximation*
   * - ``0x20``, ``0x28``
     - global words the PROM reads and rewrites
     - 64-bit storage
     - *software expectation*; the width, *approximation*
   * - ``0x50``
     - read on first contact
     - role pins in bits 21:20, the rest storage
     - *approximation*
   * - ``0x100``
     - advertisement word
     - 64-bit storage
     - *software expectation*; the width, *approximation*
   * - ``0x118``, ``0x518``
     - the lock: write 0 to ``0x118`` frees it, poll ``0x518``
     - a read of ``0x518`` returns the bit and sets it
     - *inferred*
   * - ``0x50000``
     - read by one data path
     - reads 0, refuses a write
     - *approximation*
   * - ``0x240`` to ``0x278``
     - controller UART
     - below
     - *inferred*
   * - port block ``+0x0``
     - the PROM sets its low 10 bits to 400
     - 30-bit storage
     - *software expectation*; the width, *approximation*
   * - port block ``+0x8``
     - read for link status, written and read back
     - 64-bit storage, new in the SN2 mode
     - *approximation*
   * - port block ``+0x18``
     - reset mask
     - 8-bit storage
     - *software expectation*; the width, *approximation*
   * - port block ``+0x88``
     - read once, value discarded
     - reads 0, refuses a write
     - *software expectation*; the value, *approximation*
   * - port block ``+0x100``, ``+0x200``
     - 16 and 128 route table entries
     - 64-bit storage in the SN2 mode, one nibble otherwise
     - *approximation*

The port blocks are ``0x10000``, ``0x10800``, ``0x20000``, ``0x20800``,
``0x30000``, ``0x30800``, ``0x40000`` and ``0x40800`` for ports 1 to 8
(*software expectation*). The width and effect of each are *unknown*: whether
a read of ``+0x8`` or ``+0x88`` clears anything, what ``0x50000`` returns and
the width of a table entry. The SAL runtime's register table allows each
block's ``+0x20`` and ``+0x28``, and the PROM's link-status command reads and
clears them (*software expectation*); they are not modelled and are refused.
The route tables are stored and never used: the model routes by nibbles.

The UART
--------

The PROM reaches the router's controller through eight registers at
``0x240 + 8 * i`` (*software expectation*), with a divisor of 13. That the
module, slot and slab requests travel through it is *inferred*: those request
bodies were not read. The model puts a 16550 there, one register to each 8
bytes, with the L1 link behind it. The cited page infers the index map from the
NUMAlink 4 router's and says it was not read; its framing layer uses indexes 0
to 3 as for that router. The model takes the SHub's own 16550 map instead,
because the UART routines are shared with the SHub's, so which index is data
and which is status is *inferred* and the two readings differ. The SHub's
wrapper toggles the transmit-empty interrupt on an interrupt-enable write, as
the PROM's console code relies on; this one does not, since no source shows the
controller UART needing it (*approximation*). The frames are the L1 link's
(:doc:`../mips/sgi/hardware/sn2-l1`). The divisor latch keeps 13
(*approximation*: the model has no bit clock).

Reset and migration
-------------------

A reset, or an L1 power cycle, clears every register, the lock, the tables
and the UART (the model's choice; the hardware's reset is *unknown*). The SN2
state is a migration subsection sent only in the SN2 mode, so an Origin
3000 router's stream is unchanged. A destination without the mode refuses the
subsection before any of it loads.

Model limits
------------

- Which C-brick connector goes to which port, and how routers join, are
  *unknown*: Figure 3-4 of the guide is schematic (chips
  ``platforms/sn2/altix-3000.md`` at ``a3189b80``), so a machine's pairing is
  its own choice, an *approximation*. A cabling guide or a capture would
  settle it.
- Neither the first-contact accesses nor the UART ran against the PROM.

Tests
-----

``tests/qtest/sgi-nl3-router-test.c`` runs on the ``x-nl3-router-test``
fixture (``hw/ia64/sgi-nl3-router-test.c``), with an optional second SHub and
L1. It covers the registers, forwarding, the UART and the L1, a reset and a
power cycle, four migration pairs, the mode off and its refusals.
``sgi-sn1-router-test`` also covers the mode on a MIPS machine through a test
device, without a SHub (no chip word, no frames). The Origin 3000 router
tests (``sn-builder-test``, the ``sn1-`` tests) run unchanged.
