.. SPDX-License-Identifier: BSD-3-Clause

.. _altix3000:

Altix 3000
==========

The ``altix3000`` machine models the smallest Altix 3000, the Altix 3300: one
C-brick of two SHub 1 nodes, each with two Itanium 2 (Madison) processors and
2 GiB of memory, and one IX-brick that carries the IO9 base I/O card. The two
nodes are joined inside the C-brick by one NUMAlink port each and share one L1
controller. Each node runs the PROM from its own flash and prints through its
own 16550, and the two consoles leave through the L1 to the first serial port.
The machine builds both nodes with the node device the Altix 350 uses
(:doc:`shub`), so a node behaves as it does there. The machine supplies no PAL,
SAL, EFI or boot tables and does not change a processor's reset entry.

Behaviour that no source describes is an *approximation*, *inferred* or
*unknown*, and the table near the end lists each one with its evidence. Whether
a guest kernel works is not claimed.

Sources
-------

The chips repository's Altix 3000 page (``platforms/sn2/altix-3000.md``) holds
the product reading: the C-brick's L1 type, the IX-brick's two XIO connectors
and the IO9 slot conflict. Its second-node identity and neighbour pages
(``software/firmware/snprom/numalink-neighbours.md``) hold what the PROM needs
of a second node. Both are readings of the SGI Altix 3000 user's guide
(007-4579-001) and of the shipped L1 and PROM images, and none is independently
reviewed. A reading of a shipped image is a *software expectation*. The
qualified PROM is the Altix 350's, ``shub1snprom.bin`` from snprom 10.54 build
70399 (SAL 5.04), SHA256
``51ccf9ad830b85ee6c88d6d73d2512322a86454e63db51c57454679283a34617``. No
firmware bytes are distributed with QEMU.

Machine
-------

.. code-block:: shell

   qemu-system-ia64 -M altix3000,topology=altix3300,nodes=2,node0-flash=node0-flash,node1-flash=node1-flash,emu-id=N \
     -cpu madison-1600-3m -smp 4 -m 4096 \
     -blockdev driver=raw,node-name=node0-flash,file.driver=file,file.filename=node0-flash.raw \
     -blockdev driver=raw,node-name=node1-flash,file.driver=file,file.filename=node1-flash.raw \
     -chardev socket,id=l1,... -serial chardev:l1

``topology`` accepts ``altix3300`` and ``nodes`` accepts 2: a C-brick has two
nodes, and how C-bricks are cabled to each other is *unknown*. ``-smp`` is 4,
two processors on each node, and ``-m`` is exactly 4 GiB. The one CPU model is
the Madison at 1.6 GHz with 3 MiB of cache; that the 3300 offers it is an
*approximation*, since its processor options are not read. The machine refuses
direct kernel loading and ``-numa``: the machine core refuses ``-numa``,
because the machine has no NUMA hooks. ``topology=`` selects the wiring and
``-smp`` and ``-m`` the population within it, so a host ``-numa`` layout would
be a second, unchecked description of the same topology.

``emu-id`` and ``mac`` give the IO9's Ethernet address as on the Altix 350.
``io9-ethernet-first`` is a boolean catalogue setting, off by default, that
swaps the IO9's SCSI and Ethernet device numbers
(:ref:`altix3000-ix-brick`). The settings table has no *observed* value, so it
shows that default as *inferred*, the nearest value below *established*, though
the page rates the order *observed*.

Nodes
-----

Each node is one ``sgi-sn2-node``: a SHub, two processors on slices 0 and 2,
2 GiB of memory, a boot flash and the junk-bus 16550 that talks to the L1.
Node *i* has index *i*, slab *i* and the brick's rack 1, bay 1 and partition 0.
The rack, bay and partition are the model's choice (*approximation*), as on the
Altix 350, and the node and its L1 link agree on them.
Its memory is the *i*-th 2 GiB of the machine's RAM. Splitting 4 GiB into two
2 GiB nodes is an *approximation*, as the 350's 2 GiB is, with the 350's SPD
answers.

Both SHubs reset to NASID 0 (*approximation*, as for the 350). The PROM numbers
them: with the SAL 5.04 defaults, in list order, node 0 takes NASID 0 and node 1
NASID 2 (*software expectation*). Until then each node sees only its own memory
and registers, and a claim of a node's memory in the shared address space is on
only while its NASID is unique and its cable is up.

A node's identity word, ``SH_SCRATCH2``, holds the rack, bay, slab and partition
its L1 answers with. Node 0 resets to ``0x0410006c`` and node 1, slab 1, to
``0x0411006c`` (*software expectation* of the PROM's decode: low byte
``0x6c``, slab in bits 18:16). The L1 link of a node answers the same slab, so
the PROM's self-recognition compare agrees. That the slab is the node number
inside the C-brick is *inferred*.

Flash
-----

Each node has its own 8 MiB flash store, ``node0-flash`` and ``node1-flash``,
as on the Altix 350 (:ref:`altix350`): the image sits in the top 6 MiB and the
reset window of a node's processors shows its own store (*inferred*: every node
fetches its reset vector from its own SHub, and the C-brick's nodes run the PROM
independently). ``-bios`` is refused, because it would fill one flash and leave
the other node's empty. Outside qtest both stores must be bound. Under qtest the
generic tests create the machine with no stores and the flashes start erased
(all ones), as on the 350.

L1 and consoles
---------------

One ``sgi-l1-sn2`` serves the brick, with two links (:ref:`sgi-sn2-l1-links`).
It reports brick type ``0x35``, the character ``5``, which the L1 firmware takes
from an ``IP41`` product name in its board record (*software expectation*; that
a real brick's record says ``IP41`` is *inferred*). Link 0 answers slab 0 and
link 1 slab 1, and the all-slab reply is the same on both: two nodes, four
processors and each slab's presence and enable. One L1 for both nodes is a
*software expectation* of the L1 code and agrees with the guide, which lists one
L1 for each C-brick (printed page 33, *established*).

The model sends both nodes' console text through the L1 to the first serial
port in arrival order with no node tag. The L1 starts outside console mode, and
Ctrl-D on the serial port enters it (*software expectation*, L1 1.62.1). Which
node of the pair becomes the partition master and what a node that is not the
master prints on the master-only stream are *unknown*.

Network
-------

Each SHub has two NUMAlink ports. The C-brick's internal link joins NI0 of node
0 to NI0 of node 1 (the cable ``cbrick-internal-link``, a midplane cable).
That NI0 is the in-brick port is *inferred* from the L1 firmware's handling of
several SHubs in one brick and the guide's one external NUMAlink connector for
each node (printed page 105, *established*). The model leaves NI1 and the
external connectors uncabled. Each node counts its own time: how a
routerless C-brick keeps the two clocks in step is *unknown*, so the counters
are independent (*approximation*).

.. _altix3000-ix-brick:

IX-brick
--------

The IX-brick has three PCI-X host bridge adapters (*established*, driver guide
007-4520-006 printed pages 18 to 19), which the IX addendum 007-4604-001 calls
PIC ASICs (*established*). The model makes the middle PIC a crossbar with two host
ports (*inferred*: the crossbar's widget numbers are):
XIO 10 joins node 0's XIO port to the crossbar's port A (link 10) and XIO 11
joins node 1's to port B (link 11), so both nodes reach the same three PICs
through their own links. The bottom and top PICs hang off crossbar links 12 and
13, and each node sees widgets 0, 12, 13 and 15 through its own host port. The
two XIO cables are *established* for the PX-brick, whose back panel is the only
drawing, and *inferred* for the IX-brick. That the IX-brick's outer PICs sit on
links 12 and 13 is *inferred* from the crossbar.

Which nodes have an I/O brick attached is not settled by a capture. The Altix
3300 console capture records one line, ``Found I/O brick attached to
module/001c04/slab/0/node``, on a system with two C-bricks, and reads it as the
IX-brick hanging from the first C-brick's node 0 (chips
``platforms/sn2/altix-3000.md@a6676fe9``; the module number is as printed, the
reading of it as the first C-brick is chips'). That page quotes no such line for
any other node, and whether the capture printed one is *unknown*. The model
attaches the IX-brick to both of its nodes, XIO 10 to node 0 and XIO 11 to node
1, so it offers a peer on a node where the capture shows none: an
*approximation*. The check that settles it is which nodes print ``Found I/O
brick`` in a boot log of a 3300, with a single C-brick or two. The SHub's link
status bit 13, which the PROM reads to decide that a brick is attached, reads 1
only when an XIO peer is linked to the node (*software expectation*,
:doc:`shub`). Both nodes of this model have a peer, so both read link up and
both find the brick. A node with no peer reads link down. The wiring is
unchanged here.

The IO9 is on bus 1 of the bottom PIC (head 0): the IOC4 at device 1, an
ISP12160 at device 3 and, with a ``-nic model=bcm570x``, a BCM5701 at device 4.
Those numbers are *observed* on one console capture of an Altix 3300 with one
IX-brick, a Usenet post to ``comp.sys.sgi.admin`` of 15 July 2005 (SAL 3.01),
read in chips ``platforms/sn2/altix-3000.md@61e2402a``. A second post, of an Altix
with an IO9 whose brick type is not stated, shows the same devices 1, 3 and 4 in
an EFI listing (the same chips page). Both are readings that have not been
independently reviewed. The driver guide's Figure 2-3
swaps the Ethernet and SCSI labels. ``io9-ethernet-first=on`` swaps the two for
debugging and is not a hardware choice. The IOC4's ATA channel takes the first two
``-drive if=ide`` drives and its time-of-day chip reads host UTC, as on the 350.
The chip's RAM is not cleared by a reset, as on the 350 (*approximation*).

The PROM gives all three PICs the same interrupt target: the host SHub's own
widget id, in bits 51:48 of the PIC's word at ``+0x38``, whatever the PIC (the
chips repository, ``ca8d2099``, a reading that has not been independently
reviewed; *software expectation*). The number on hardware is unknown, since the crossbar
assigns it. A widget id of 0xa for a host on XIO 10 (port A) and 0xb for a host
on XIO 11 (port B) is *inferred*, with 0xa the PROM's preference. The machine
leaves every PIC's ``pxbow-host-widget`` at its default of 0xa, so a PIC's
interrupts go out of host port A to node 0 until the PROM says otherwise
(*inferred*). The PIC takes the id from ``+0x38`` once the PROM writes it
(:doc:`../mips/sgi/hardware/pic`), so which node serves a PIC's interrupts
after that is the PROM's choice.

The PROM asks the I/O brick's own L1 for the brick's type with a destination
whose controller type is 4, against 0 for the node's L1 (*software expectation*,
chips ``4165e5f0``). The machine sets the L1's ``io-brick-type`` to ``0x3d``,
``=``, so requests ``0x0003`` and ``0x0013`` to controller type 4 answer
``0x3d`` and the same requests to type 0 answer the C-brick's ``0x35``, on both
nodes' links. That the node's L1 forwards a type 4 request to the IX-brick's
own L1 is *inferred*; the model has one L1 for both.

Which devices the PROM attaches on the IO9's bus depends on that answer (chips
``d8d595b5``, the stock PROM, SAL 5.04, *software expectation*). It probes
devices 1 to 4 and keeps a valid-device mask of 3, devices 1 and 2, unless the
bus is head 0 of widget 12, the L1 reported ``=`` and an IOC4 answered in one
of the probed slots; then the mask is ``0xf``. The model presents all three:
the IOC4 at device 1 of head 0 of widget 12, ``=`` from the L1 and the ISP12160
and BCM5701 at devices 3 and 4. The PROM keeps the IOC4 flag per node, so the
order in which it attaches the PICs matters. What the PROM does with devices 3
and 4 under a mask of 3 was not traced (*unknown*), and no run of the stock PROM
on this machine has shown the mask widen or the SCSI and Ethernet devices
attach (*unknown*).

Catalogue
---------

.. _altix3300-catalogue:

Altix 3300 catalogue entry
~~~~~~~~~~~~~~~~~~~~~~~~~~

The product is ``altix3000``, the machine type, as ``origin3000`` serves the
Origin 3200, 3400 and 3800 topologies. Its one topology, ``altix3300``, is the
machine default, and its one offering is ``altix3300.2-2`` with the machine
option ``altix3000,topology=altix3300,nodes=2``. The catalogue lists it, and it
runs with ``--machine altix3000``.

The topology is one C-brick and one IX-brick. The C-brick has two SHub 1 nodes,
two processors and 2 GiB each, and one L1. The IX-brick carries the IO9 base I/O
card, with its IOC4, ISP12160 and BCM5701, behind a PIC crossbar.

- That the 3300's node chip is a SHub 1 is *inferred*. So is that the SHub 1
  PROM image's board name, ``IP41``, names the 3300's own board, which is why
  the catalogue's assembly is ``ip41``.
- The two nodes are joined by an internal NUMAlink 4 link on NI0 of both. That
  NI0 is the in-brick port is *inferred* (above). The external connectors are
  not cabled.
- The IX-brick is dual-ported: XIO 10 joins node 0's XIO to the middle PIC's
  port A and XIO 11 joins node 1's to port B, and the catalogue records both
  cables. That is *established* for the PX-brick, whose back panel is the only
  drawing, and *inferred* for the IX-brick.
- One L1 serves the C-brick, which the guide lists as one L1 for each C-brick
  (007-4579-001 printed page 33, *established*). That the L1 code serves several
  SHubs in a brick is a *software expectation* of the L1 firmware. The
  catalogue carries no brick type for it.
- The PROM is the Altix 350's. That the 3300 runs it is *inferred*.
- Memory is 2 GiB for each node, an *approximation* as for the Altix 350. The
  processor is the Madison at 1.6 GHz, also an *approximation* for the 3300.

Only one C-brick is offered. A 3300 of two or three C-bricks has no routers, and
how its C-bricks are cabled to each other is *unknown*, as are which node links
join and which C-brick XIO connectors the IX-brick reaches.

Tests
-----

``tests/qtest/sgi-altix3000-test.c`` checks, on the machine itself, that node 1's
``SH_SCRATCH2`` resets to ``0x0411006c`` and node 0's to ``0x0410006c``, that
both L1 links answer their own slab with type ``0x35`` and the same all-slab
reply, that each node's flash is its own store (a word programmed through node
1's window reaches node 1's file only), that node 1's memory is the second 2 GiB,
that NI0 is up on both nodes and the cable down takes node 1 off the network,
that the IX-brick's crossbar and PICs answer through both nodes' host ports, that
the IO9 enumerates in both device orders, that every PIC's host widget is 0xa and
the id stored in ``+0x38`` picks the node an error interrupt reaches, that the
L1 answers ``0x3d`` to type 4 requests and ``0x35`` to type 0 requests on both
links, that both heads of every PIC read the PIC identity with manufacturer
``0x24`` and device id ``0xd102`` (head 0) or ``0xd112`` (head 1), which public
PIC definitions give (:doc:`../mips/sgi/hardware/pic`, *software expectation*;
chips ``devices/pic/README.md@d8d595b5``), that both nodes, the L1 links and the cable
exist in the object tree, and the refusals (``-bios``, ``-numa``, ``-m``,
``-smp``, an unbound or shared flash store, a topology or node count the machine
lacks). Node 1 is reached the way the PROM reaches it, by a vector write that
gives it NASID 2.

The generic tests (``qom-test``, ``device-introspect-test``, ``test-hmp``)
create the machine bare.

Behaviours and their ratings
----------------------------

.. list-table::
   :header-rows: 1

   * - Behaviour
     - Rating
     - What would settle it
   * - Node chip is a SHub 1, PROM board name ``IP41``
     - *inferred*
     - a board record or a capture of a 3300
   * - Two nodes, two processors each, 2 GiB each
     - *approximation*
     - the 3300's memory and processor options
   * - Both SHubs reset to NASID 0
     - *approximation*
     - a capture of a reset SHub
   * - Slab is the node number in the C-brick
     - *inferred*
     - a brick-identity page or a capture
   * - L1 type ``0x35``, one L1 and two links for the C-brick
     - *software expectation*
     - the L1's board record
   * - Internal link on NI0 of both nodes
     - *inferred*
     - a C-brick cabling page or a ``hinv`` naming the port
   * - One flash per node, the same PROM in both
     - *inferred*
     - a capture of a 3300's flash
   * - Per-node RTC, no clock distribution
     - *approximation*
     - how a routerless C-brick shares a clock
   * - XIO 10 on node 0 port A, XIO 11 on node 1 port B
     - *established* for the PX-brick, *inferred* for the IX-brick
     - an IX-brick drawing or capture
   * - The IX-brick is attached to both nodes
     - *approximation*; the capture shows ``Found I/O brick`` on one node, and is silent on the rest (*unknown*)
     - the nodes that print ``Found I/O brick`` in a 3300 boot log
   * - IX-brick PICs on crossbar links 12 and 13
     - *inferred*
     - an IX-brick drawing or capture
   * - Every PIC names widget id 0xa, host port A, until the PROM stores one
     - *inferred*
     - the crossbar's widget id assignment
   * - The L1 answers ``=`` (``0x3d``) to a controller type 4 request
     - *software expectation*
     - an IX-brick L1 reply or a PROM trace
   * - The PROM's valid-device mask widens to devices 1 to 4 for this bus
     - *unknown*
     - a run of the stock PROM that prints the attached devices
   * - IO9 device numbers: IOC4 1, SCSI 3, Ethernet 4
     - *observed*, one unreviewed capture
     - a PCI listing from a 3300 IX-brick that is independently reviewed
   * - Rack 1, bay 1 and partition 0
     - *approximation*
     - a board record of a 3300
   * - The middle PIC is a crossbar with host ports on links 10 and 11
     - *inferred*
     - the crossbar's widget numbering
   * - TOD RAM is not cleared by reset
     - *approximation*
     - a capture
   * - Time-of-day chip reads host UTC
     - *approximation*
     - a capture
   * - Madison 1.6 GHz is the one CPU model
     - *approximation*
     - the 3300's processor options

Open
----

No PROM has been run on this tree. The measurements below are of earlier
builds of this machine. The first nine runs were on the IX-brick commit before
its ``+0x38`` interrupt steering (``8aea4df74ee``) and the five-run trial on the
IX-brick commit after it (``9d0f4845d58``). Two SHub behaviours stopped those
builds, described next. The first run had neither fix, four runs stored only
the ``SH_LB_ERROR_SUMMARY`` register, four more added a counter that runs under
clock source 2, and the five-run trial had both fixes, all applied locally.
Both fixes have since landed in the SHub: ``SH_LB_ERROR_SUMMARY`` reads as zero
and a slave node's RTC counts without its enable bit.

On those builds the stock PROM did not reliably reach ``Shell>``, so
``tests/functional/ia64/test_altix3300_prom.py`` is not in the tree. The
two-PROM path (the election, the tree barrier and the global barrier for two
nodes that each have processors) is a *software expectation* read in the image.
The runs put the stock PROM in both flashes with ``-smp 4 -m 4096`` and
``-d unimp,guest_errors``. The evidence store holds each run's whole console
log with the spinner characters removed, not excerpts and not raw captures. The
register values and wall times read over the monitor in a first draft of this
page were not saved, and the page quotes only what the logs show.

The first run stopped with a bus error on a load of ``SH_LB_ERROR_SUMMARY``
(``0x1_1005_0580``) through the node's global window, which the SHub then did not
model. The SHub register description rates that register as read as zero
(*inferred*; chips ``bfd32ccf``, ``devices/shub/registers.md``). With only that
register stored as a cell, discovery completes on both nodes: each prints
``Found 2 objects (2 chipsets, 0 routers, 0 iochipsets)``, the same line, then
``4 CPUs on 2 nodes found.``. Two of four such runs then print ``ERROR: RTC is
not advancing on module/001c01/slab/1/node``, disable node 1's processors and
spin in the PROM. The PROM's board walk sets every node but the first to follow
another clock source (*software expectation*), and the SHub then counted its RTC
only while the run bit was set; what a node that follows another source does on
hardware is *unknown*.

With both SHub fixes applied locally on the later build, five runs on the Altix
3300 gave this:

- one reached ``Shell>`` after 284 s (the EFI boot manager shows 1 C-brick,
  2 nodes, 4 CPUs, 1 I/O brick and 4 GB);
- three ended 7 to 13 s in with the PROM's fatal-error exit, ``PAL reported a
  fault``, a store to ``0x1_2000_0000`` after the processor self-test's
  training-register writes. It happens with or without those SHub changes, and
  its cause is *unknown*;
- one stalled for the whole 20 minutes. Node 0 printed ``Timed out waiting for
  module/001c01/slab/0/node reason: Chipset not done yet``, and node 1 then
  initialised node 0 as a headless node. A node claimed before its own first
  ``SH_SCRATCH1`` publication loses the claim (*inferred*), so this is the
  claim race. Its timing under TCG differs from hardware, so one run in five
  says only that it can happen.

In the run that reached ``Shell>`` the PROM printed an unknown-I/O-brick message
naming type ``0x35`` for widgets 12, 13 and 15 of both nodes and its I/O topology
table was empty. That run was on a model whose L1 answered ``0x35`` to every
request. The L1 now answers ``0x3d`` to a type 4 request (above); the stock PROM
has not been run on it, so what the PROM then attaches is *unknown*.
