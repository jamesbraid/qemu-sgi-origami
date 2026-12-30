.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-nl4-router:

NUMAlink 4 router: eight-port crossbar
======================================

The NUMAlink 4 router is the eight-port crossbar of the later Altix machines:
the router option of the Altix 350, the 3700 Bx2 CR-brick and the 4700 and 450
routers. The ``sgi-nl4-router`` device (``hw/misc/sgi-nl4-router.c``) is the
part a SHub reaches over a cable. It has no window in any address space. Its
registers answer vector requests only, issued by a SHub's vector engine
(:ref:`sgi-shub`), and it forwards a request on to the next device. It is not
user-creatable: machine code creates it and joins it to SHubs with
``sgi-net-cable`` objects, as the ``x-nl4-router-test`` fixture does. The
``altix3000`` machine builds two of them for the 3700 Bx2's CR-brick
(:ref:`altix3700bx2`). The Altix 350 guide prints it in the 16-module layouts
(:ref:`altix350`).

SGI's register list names every register (``R4_`` names, below) and its fields.
The mapping to the register description table the PROM carries
is in the chips repository, ``devices/router_nl4/registers.md`` and
``devices/router_nl4/README.md``. Facts are rated *established*,
*observed*, *software expectation*, *inferred*, *approximation* or *unknown*, as
in the SGI pages of the manual. A reading of the stock PROM is a *software
expectation* here: it says what the PROM needs, not what the chip does. Values
read from one router brick on an Altix 350, with SGI's ``errdmp`` at the EFI
shell and over the L2, are *inferred*: their owner has not published the reads.
No register has a known reset value.

Sources
-------

- SGI's register list for the chip, as its ``sscope`` tool carries it
  (``nl4rtr_01_mmrs`` on :src:`cd-ist-3.24 nl4rtr_01_mmrs`, the file
  ``stand/sysco/lib/sscope/nl4rtr_01_mmrs.pm`` in the ``sscope`` RPM of the
  tarball): names,
  one-line notes and fields (*established*); it has no access types and no
  reset values.
- Unpublished ``errdmp`` register dumps of the router of an Altix 350, one of them with the
  machine at the EFI shell.
- chips ``devices/router_nl4/README.md`` and ``devices/router_nl4/registers.md``
  at ``11cd46e1``: the register offsets, the block layout and the chip part.
- chips ``devices/router_nl4/global-config.md`` at ``20e0214`` and ``3d806a3``
  (not independently reviewed): the table writer's two modes, the table sizes
  and the values it writes.
- chips ``software/firmware/snprom/numalink-neighbours.md`` at ``78736fb``
  (independently reviewed): what the PROM does to a router on a linked port,
  including the lock, the first scratch word and the L1 mailbox.
- chips ``platforms/sn2/altix-350.md`` at ``435480ce081`` (not independently
  reviewed): the connector letters and the printed router layouts.
- The published *Altix 3000* and *Altix 4700* user's guides, SGI 007-4579-001
  printed pages 135 and 140 and SGI 007-4823-001 printed page 61: an
  eight-port crossbar with connectors 1 to 8 or A to H, and an L1 in the dense
  router module.

Identity
--------

The router carries chip part ``0x239`` (*software expectation*: the PROM's
chip-match function compares the identification halfword with that value and
treats any other as an unknown chip). Register 0 is the chip word. Its fields
are, by position (*software expectation*, from the PROM's register table):

.. list-table::
   :header-rows: 1

   * - Bits
     - Contents
     - Model
     - Rating
   * - 0
     - one bit
     - reads 1
     - *inferred*
   * - 11:1
     - manufacturer
     - ``0x24``
     - *inferred*
   * - 27:12
     - chip part
     - ``0x239``
     - *inferred*
   * - 31:28
     - revision
     - 1
     - *inferred*
   * - 39:32
     - one bit per port, port n at bit 31 + n
     - set for a port whose cable is up and whose far end is enabled
     - *inferred*
   * - 43:40
     - port the request arrived on
     - the router port, 1 to 8
     - *inferred* for port 1
   * - 47:44
     - position pins
     - ``0xf``, an ordinary router
     - *inferred*
   * - 56:48
     - an error bit per port, A to H, and one for the local block
     - read 0; the model raises no error
     - *inferred*
   * - 57
     - local power good
     - reads 0
     - *inferred*

Those values are those of one router brick on an Altix 350, whose
register 0 read ``0xf101_1023_9049`` over the L2 with the SHub on port A. The
bit names are from SGI's register list for the chip. The PROM tests none of
bit 0, bits 11:1, the revision, bits 56:48 or bit 57. The pin values of an
R-brick in either plane of the dual-plane layout are *unknown*. With ``0xf`` the PROM
writes six multicast translation entries (an ordinary router) and not two (a
meta router), and its flag setters leave the router record's two loop and
neighbour-group flags at 0 for a one- or two-router stand-in (*inferred*).

The address bit 32 of a request names the chip word: the PROM reads
``0x1_0000_0000`` to learn what is on a linked port, and the model answers it
as register 0. That the router decodes bit 32 so is *inferred*, because the
PROM has no other read for it. Any other address with bit 32 set is refused.
Register 0 takes no write.

These registers do not store what is written:

- The link state of a port, at ``+0x1898`` in its block, reads ``0x514e`` while
  the port has a neighbour and ``0x7f3`` when it has none (*inferred*; an empty
  port was also read as ``0xbf3``). A write is accepted and has no effect.
- The error clears, ``R4_LB_ERROR_CLEAR`` at ``0x2018`` and
  ``R4_PORTn_ERROR_CLEAR`` at ``+0x2208`` of a port, are aliases of the error
  summaries at ``0x2010`` and ``+0x2200``. A one written to a clear clears that
  bit of the summary (*established* for the local block, whose note makes a
  write of one clear the bit; *inferred* for the ports). A read returns the summary
  (*inferred*).

Board connections
-----------------

``port1-cable`` to ``port8-cable``
    Links to the ``sgi-net-cable`` on connectors A to H, as ports 1 to 8. The
    connector letters are *established* (the Altix 3000 and 4700 guides listed under Sources); the numbering 1 to 8 is the model's
    index, an *approximation*. The router implements the network port
    interface (``sgi-net-port``) with these ports, forwards on every one and
    reports a neighbour while the cable is up and both ends are enabled.

``chardev``
    The L1's link, for the mailbox below: the chardev the ``sgi-l1-sn2`` device
    creates (``sgi_l1_sn2_link()``, :doc:`../mips/sgi/hardware/sn2-l1`). With
    none set the mailbox drops what the PROM writes and logs it once.

Vector requests
---------------

A request arrives on a port with the route still to take as nibbles. A
terminal request (no nibble left) is answered from the registers. Otherwise the
low nibble names the absolute output port, 1 to 8, and the router sends the
request out of it, appends the arrival port to the reply path and counts the
hop (``sgi_net_port_forward()``). The PROM's routes name absolute output ports
at each router after the first hop (*software expectation*, from its route
building); that the hardware forwards a request so is *inferred*. The
SHub's own first nibble, 1 for NI0 and 2 for NI1, is not the router's: the
SHub consumes it. A route that ends with the nibble ``0xf`` is converted by the
SHub, so the router never sees it.

A nibble naming a port with no cable, a cable that is down, an end that is
disabled or a value outside 1 to 8 gets no reply. The issuing SHub then shows
no reply and its poll times out, as for a lone node. The model also logs a
nibble outside 1 to 8. The 15-hop limit is the network port interface's, an
*approximation*. What a router does on a protection error or a failed hop, which
reply type it returns and what the chip does with the terminal values 0 and 4 of
a route table entry are *unknown*.

Register map
------------

An address is a register number, 8-byte aligned and below ``0x1000_0000`` (the
64-bit width is *inferred*: every number the PROM uses is a multiple of 8). Bits
27:24 select a block: 0 the local block, 1 the global and debug registers, 2 the
arbiters, 8 to 15 ports 1 to 8 (*software expectation*, a pattern of the
PROM's table). Port n's block starts at ``0x800_0000 + (n - 1) * 0x100_0000``.
The model stores every register the PROM's table names and refuses every other
offset, logging it under ``-d unimp``. The list below is what the model gives a
name to. All other registers read 0 until written and keep what is written (an *approximation*:
the reset values and the write behaviour of a read-only or self-clearing
field are *unknown*, so a read-modify-write preserves what the PROM does not
set).

.. list-table::
   :header-rows: 1

   * - Offset
     - What it is
     - Model
     - Rating
   * - ``0x0``
     - chip word, register 0
     - above
     - *software expectation*
   * - ``0x10``, ``0x20``
     - ``R4_GLOBAL_PARM0`` and ``1``
     - storage; bits 23:16 of the first read 0 first
     - *software expectation*; real ones read ``0xf009`` and ``0x1f`` at the EFI
       shell (*inferred*)
   * - ``0x30``
     - ``R4_ASIC_TO_L1_STATUS``, mailbox transmit status
     - reads 0, always idle
     - *approximation*
   * - ``0x38``
     - ``R4_ASIC_TO_L1_DATA``, mailbox transmit data
     - a write sends eight frame bytes to the L1
     - *software expectation*
   * - ``0x40``
     - ``R4_L1_TO_ASIC_STATUS``, mailbox receive status
     - bit 0 set while a reply word waits; a write of 0 takes it
     - *software expectation*
   * - ``0x48``
     - ``R4_L1_TO_ASIC_DATA``, mailbox receive data
     - the waiting reply word
     - *software expectation*
   * - ``0x1000``
     - ``R4_SCRATCH0``, 64 bits
     - reads 0 first, then storage
     - *software expectation*
   * - ``0x1010``, ``0x1020``
     - ``R4_SCRATCH1`` and ``2``, 64 bits
     - storage
     - *software expectation*
   * - ``0x1030``
     - ``R4_SCRATCH3``, one bit: the lock
     - storage; a write of 0 frees it
     - *software expectation*
   * - ``0x1038``
     - ``R4_SCRATCH3_ALIAS``, the lock's alias
     - a read returns the word and sets bit 0
     - *inferred*
   * - ``0x1040``
     - ``R4_SCRATCH4``, one bit
     - storage
     - *software expectation*
   * - ``0x1050`` to ``0x1090``
     - ``R4_SCRATCH5`` to ``9``, eight bits
     - storage
     - *software expectation*
   * - other ``0x1008`` to ``0x1098``
     - the scratch aliases
     - refused
     - *unknown*
   * - port ``+0x0`` to ``+0x1840``
     - local table (512 entries), global table (256), neighbour table (8)
     - storage
     - *software expectation*
   * - ``0x5000`` to ``0x6800``
     - ``R4_LB_LOCAL_TABLE`` (512 entries) and the local block's global table
     - storage
     - *software expectation*
   * - ``0x2010``, ``0x2018``
     - ``R4_LB_ERROR_SUMMARY`` and ``R4_LB_ERROR_CLEAR``
     - storage and its write-one-to-clear alias
     - above
   * - port ``+0x1898``
     - ``R4_PORTn_LLP_STATE``: send state in 15:10, receive state in 9:4, reset
       state in 3:0
     - above
     - *inferred*
   * - port ``+0x2200``, ``+0x2208``, ``+0x2210``
     - ``R4_PORTn_ERROR_SUMMARY``, ``ERROR_CLEAR`` and ``FIRST_ERROR``
     - storage, its write-one-to-clear alias and storage. While the port has no
       neighbour bit 0, ``POWER_NOT_OK``, reads 1 in the first and the last
     - *inferred* (the bit, on all seven open ports of a router the PROM had
       cleared); the clear is as above
   * - port ``+0x2218``
     - ``R4_PORTn_ERROR_REPORT_MASK``
     - storage
     - *software expectation*
   * - everything else in the PROM's table
     - clock, reset, credit, ageing, test and counter registers
     - storage
     - *approximation*

The table entries are stored and never used: the model routes a request by its
nibbles, and NASID traffic by the SHub's cached map, so table-routed traffic is
not modelled (an *approximation*, logged once). The PROM's table writer
runs in two modes. A router it finds fresh gets every entry written
(write-everything mode, *inferred* for a cold boot) and the model accepts those
writes. A router whose first scratch word already has bit 40 set is compared
entry by entry in the other mode, which the model also supports because
registers read back what was written. The PROM writes 1 to the error clear of
each port, which is its ``POWER_NOT_OK`` bit, and reads the summary (*software
expectation*).

The lock
--------

The PROM reads the alias at ``0x1038`` and tests bit 0: clear means it holds the
lock, set means retry, for up to 10 s (*software expectation*). It frees the
lock by writing 0 to ``0x1030``. A plain stored bit and a test-and-set alias
cannot be told apart by what the PROM does; that a read of the alias sets the
bit is *inferred* from the SHub's pair of the same names. The model
returns the word and sets bit 0 on a read of the alias, takes a write of 0 at
``0x1030`` as a release, and refuses a write to the alias.

The L1 mailbox
--------------

The router has no UART. The PROM talks to the router's L1 through four words
at ``0x30`` to ``0x48`` in the router's own register space, carrying the L1
frames of :doc:`../mips/sgi/hardware/sn2-l1` (*software expectation*, chips
``software/firmware/snprom/numalink-neighbours.md`` at ``78736fb``). A frame
leaves as 64-bit words with the first byte in bits 7:0 and ``0x7e`` filling
the last. Before each word the PROM reads the transmit status and waits while
bit 0 is set, up to 5 s a word. A reply comes one word at a time: bit 0 of the
receive status is set and the word is in the receive data register until the PROM
writes 0 to the status. The L1's request numbers and the frame check are the
node link's.

The model sends each transmit word's eight bytes to the L1's link and
queues the L1's reply bytes, 512 at most, presenting eight at a time with the
same fill. The transmit status reads idle because a word is delivered inside
the write (*approximation*; the other bits of both status words and the real
latency are *unknown*). A read of the receive data with no word waiting is
logged as a guest error and returns 0. A write of a non-zero value to the
receive status is refused. The L1 behind the router answers module id, slot and
slab as ``sgi-l1-sn2`` is configured; the router's own L1 index and L2 address
are not printed, so those answers are an *approximation*. Silence parks the PROM's boot
processor after 3 s of its clock (*software expectation*), so a router built
without an L1 gets a PROM that stops.

Reset
-----

A machine reset clears every register, the lock and the reply queue. That a
router resets with the nodes and that its registers reset to 0 are both
*unknown*; clearing them is the model's choice and the one the PROM needs, since
it reads the first scratch word as 0 on a cold boot (*software expectation*).

Migration
---------

The device state is saved with a ``VMStateDescription``: the register words, the
reply queue, the word on offer and whether it has been taken. The IA-64
processor cannot migrate, so no machine using the router can either.

Model limits
------------

- Register values other than those listed are storage. The status, counter,
  credit, clock and debug registers do nothing.
- Routing tables are stored and not used. There is no virtual channel,
  credit, ageing, partition fence or real-time-clock distribution.
- A reply carries no reply-type field: a refused access gets no reply
  that a SHub can tell from a down link. Which condition the hardware reports
  as a protection error is *unknown*.
- Rated *approximation*: the mailbox timing and the L1's answers.

Tests
-----

``tests/qtest/sgi-nl4-router-test.c`` runs on the ``x-nl4-router-test`` fixture
machine (``hw/ia64/sgi-nl4-router-test.c``): a SHub whose NI0 is cabled to a
router, with an optional second SHub on another router port and an optional L1
on the mailbox. It reads register 0 through the chip-word address, checks the
whole low word, the arrival port, the pins, the per-port bits and link states, and that nothing else
with bit 32 set answers. It covers the first scratch word and the narrow
scratch words (including the one-bit ones), the lock's read-and-set and release, a frame sent through the
mailbox and its reply taken a word at a time with the handshake, the mailbox
with no L1 and a non-zero write to its receive status, forwarding by the absolute port to the second SHub and back to the
issuer, a three-hop route that re-enters the router, no reply for a port
without a cable, an out-of-range nibble and a down cable, a full
write-everything pass over one port's three tables with the neighbouring ports
checked, the error summaries of open and cabled ports with their clears, and a
reset. No test
sends a route nibble 0: the SHub ends a route at a 0 nibble, so no fixture can
deliver one.
