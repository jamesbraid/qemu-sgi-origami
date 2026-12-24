.. SPDX-License-Identifier: BSD-3-Clause

.. _altix3000:

Altix 3000
==========

The ``altix3000`` machine models the smallest Altix 3000, the Altix 3300: one
C-brick of two SHub 1 nodes, each with two Itanium 2 (Madison) processors and
2 GiB of memory, and one IX-brick that carries the IO9 base I/O card. The two
nodes are joined inside the C-brick by one NUMAlink port each and share one L1
controller. Its second topology is the Altix 3700 Bx2, one CR-brick of four such
nodes and two NUMAlink 4 routers (:ref:`altix3700bx2`). Everything below is the
3300 unless it names the Bx2. Each node runs the PROM from its own flash and prints through its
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
firmware bytes are distributed with QEMU. The facts rated *inferred* for a real
C-brick's topology listing and its cabling to an IX-brick and an Altix 350 node
are their owner's unpublished reads; no output is retained (chips
``platforms/sn2/altix-3000.md``, "Reported from real machines", at
``87bcf9ec7``).

Machine
-------

.. code-block:: shell

   qemu-system-ia64 -M altix3000,node0-flash=node0-flash,node1-flash=node1-flash,emu-id=N \
     -cpu madison-1600-3m -smp 4 -m 4096 \
     -blockdev driver=raw,node-name=node0-flash,file.driver=file,file.filename=node0-flash.raw \
     -blockdev driver=raw,node-name=node1-flash,file.driver=file,file.filename=node1-flash.raw \
     -chardev socket,id=l1,... -serial chardev:l1

The ``altix3000`` machine is an Altix 3300 of two nodes, and ``altix3700bx2`` a
3700 Bx2 of four: a C-brick has two nodes, and how C-bricks are
cabled to each other is *unknown*. ``-smp`` is 4,
two processors on each node, and ``-m`` is exactly 4 GiB. The one CPU model is
the Madison at 1.6 GHz with 3 MiB of cache; that the 3300 offers it is an
*approximation*, since its processor options are not read. The machine refuses
direct kernel loading and ``-numa``: the machine core refuses ``-numa``,
because the machine has no NUMA hooks.

``emu-id`` and ``mac`` give the IO9's Ethernet address as on the Altix 350.
``io9-ethernet-first`` is a boolean property, off by default, that swaps the
IO9's SCSI and Ethernet device numbers (:ref:`altix3000-ix-brick`). The table
of properties has no *observed* value, so it shows that default as *inferred*,
the nearest value below *established*, though the page rates the order
*observed*.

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
Ctrl-D on the serial port enters it (*software expectation*, L1 1.62.1). Until
then the serial port stays empty although the PROM runs: a launcher run of the 3300
without the byte left it at zero bytes and a run with it printed the PROM
transcript (in a model run). The launcher's PROM run sends the byte to a brick L1 with
more than one link, with the guest stopped until it is sent, so the console starts
at the first banner (in a model run, one run each of the 3300 and the Bx2). Which
node of the pair becomes the partition master and what a node that is not the
master prints on the master-only stream are *unknown*.

Network
-------

Each SHub has two NUMAlink ports. The C-brick's internal link joins NI0 of node
0 to NI0 of node 1 (the cable ``cbrick-internal-link``, a midplane cable).
Linux's topology listing of a real C-brick shows that link, NI0 to NI0, and the
brick's cable to another machine on NI1 (*inferred*). The guide gives each node
one external NUMAlink connector (printed page 105, *established*). The model leaves NI1 and the
external connectors uncabled. How a routerless C-brick keeps the two clocks
in step is *unknown*: the slave node reads the master node's counter
(*approximation*, see the SHub page).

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

Which nodes have an I/O brick attached depends on the cabling, and no capture of
a two-C-brick system settles it. On a real C-brick cabled to an IX-brick and an
Altix 350 node, Linux placed the IX-brick's buses on the C-brick's node 1 only
(*inferred*): one XIO peer, on slab 1. The Altix
3300 console capture records one line, ``Found I/O brick attached to
module/001c04/slab/0/node``, on a system with two C-bricks, and reads it as the
IX-brick hanging from the first C-brick's node 0 (chips
``platforms/sn2/altix-3000.md@a6676fe9``; the module number is as printed, the
reading of it as the first C-brick is chips'). That page quotes no such line for
any other node, and whether the capture printed one is *unknown*. The model
attaches the IX-brick to both of its nodes, XIO 10 to node 0 and XIO 11 to node
1, so it offers a peer on a node where the capture shows none: an
*approximation*. The check that settles it for a 3300 is which nodes print ``Found I/O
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

The machine type ``altix3000`` has one configuration, two processors on each of
two nodes.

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

.. _altix3700bx2:

Altix 3700 Bx2
--------------

The ``altix3700bx2`` topology is one CR-brick and one IX-brick. The CR-brick
holds four SHub 1 nodes, each with two Itanium 2 processors and 2 GiB of
memory, two NUMAlink 4 routers and one L1. Nodes 1 and 3 reach the IX-brick by
XIO. The guide is the Altix 3700 Bx2 user's guide, 007-4377-002; this page
cites it through the chips repository's page ``platforms/sn2/altix-3700-bx2.md``
at ``eb8c68aa`` (the CR-brick facts reviewed, the internal wiring table, the
R-brick paragraph, the SHub revision paragraph and the L1 identity section
not), and takes no figure from the guide directly.

.. code-block:: shell

   qemu-system-ia64 -M altix3700bx2,node0-flash=node0-flash,...,node3-flash=node3-flash \
     -cpu madison-1600-3m -smp 8 -m 8192 -blockdev ... -chardev socket,id=l1,... -serial chardev:l1

``-smp`` is 8 and ``-m`` is exactly 8 GiB; the machine refuses any other size.
All four stores, ``node0-flash`` to ``node3-flash``, are bound outside qtest,
each holding the PROM. The machine builds the nodes, the PICs and the IO9 as
for the 3300 above. What it adds is below.

CR-brick
~~~~~~~~

- The CR-brick holds up to four nodes, each a SHub and two processors, and two
  NL4 router ASICs, each reaching four of the eight rear connectors
  (*established*, ``platforms/sn2/altix-3700-bx2.md@eb8c68aa``, reviewed). The
  model fits all four nodes. That a brick holds either none or all eight
  processors is the design's own reading of the guide's system drawing, not on
  that page and not reviewed (*inferred*); the page says "up to eight".
- The node chip is labelled SHub 1.2 on an IP57 node card in the guide's
  figures (*established*). Only the vendor's package listing is *established*:
  it names the Bx2 for the SHub 1 PROM image, which chips
  ``software/firmware/snprom/images.md@16859347`` calls vendor intent, not
  evidence of a boot. The image reached ``Shell>`` on the model in one launcher run
  of a build that listed the topology as implemented (in a model run, below).
  Every node reports revision 3, as the SHub 1.2 nodes of a real Prism do
  (*inferred* there), so all SHub 1 machines take the same side of the PROM's
  revision tests (the tests are *software expectation* in chips
  ``software/firmware/snprom/boot-sequence.md@83694df1``, unreviewed). That the
  IP57 node card is the Altix 350's board is *inferred*.
- Each node has slab *n*, its own flash, 16550 and L1 link, and the brick's
  rack 1, bay 1 and partition 0, as in the 3300. Node *n*'s memory is the *n*-th
  2 GiB of the machine's RAM, and all four reset to NASID 0
  (*approximation*, as above). The processor is the Madison at 1.6 GHz
  (*approximation*: the PROM's processor banner against a Bx2 boot log would
  settle it, and none is held).

Routers and cables
~~~~~~~~~~~~~~~~~~

The two routers are ``sgi-nl4-router`` devices (:ref:`sgi-nl4-router`) named
``cbrick-router-a`` and ``cbrick-router-b``. The guide's block diagram draws
every node's two NI pins, one to each router (``platforms/sn2/altix-3700-bx2.md@eb8c68aa``,
unreviewed; the lines cannot be checked in the figure's text layer). The model
cables them as this table, a router port number being its letter from A as 1:

.. list-table::
   :header-rows: 1

   * - Node, NI
     - Router A port
     - Router B port
   * - node 0, NI0 and NI1
     - D (4)
     - B (2)
   * - node 1, NI0 and NI1
     - C (3)
     - E (5)
   * - node 2, NI0 and NI1
     - B (2)
     - D (4)
   * - node 3, NI0 and NI1
     - E (5)
     - C (3)

Read across a row: node 0's NI0 is on router A and its NI1 on router B; for node
2 the near router is B, so its NI0 is on router B port D and its NI1 on router
A port B. That each node has one link to each router and the router-port letter
of each of the eight links is *inferred*. Which pin of nodes 2 and 3 is NI0 is an
*approximation*: the guide's labels for those two boards could not be matched to
pins, and treating the pin on the node's own side as NI0 follows nodes 0 and 1.
A capture of a SHub's NI0 and NI1 link-status registers on a real CR-brick
would settle it. The eight cables are midplane cables named
``cbrick-node<n>-ni<k>-link``, and a test can take any one down.

The rear connectors, ports A, F, G and H of each router, are not cabled. The
guide's rear panel lists the eight in an upper and a lower row; which row
belongs to which router is *unknown*, and the model assigns none. No CR-brick to
CR-brick or R-brick cable map is held or read (*unknown*), so no other brick is
modelled. The routers store the PROM's route tables and do not route by them
(:ref:`sgi-nl4-router`); a request is forwarded by its route nibbles.

Each router has an ``sgi-l1-sn2`` of its own with no console, set to the
CR-brick's type letter, rack and bay, and the router's mailbox is wired to its
link. A test checks the type letter and that a reply arrives; the rack and bay
equal the L1's defaults, so no test tells them from unset. The real brick has one L1 (the guide, printed page 67,
*established*), and how the router ASICs' mailboxes reach it is *unknown*, so
three L1 devices stand for one (*approximation*). Both router L1s answer
identically, so the PROM sees two routers that report the same module, slot
and slab (*approximation*); a Bx2 capture or the CR-brick L1's code would
settle what they should report. The router's revision and its position pins are
the router device's own (*approximation*).

L1 and consoles
~~~~~~~~~~~~~~~

One ``sgi-l1-sn2`` with four links serves the brick, link *n* answering slab *n*
(*inferred* from the 3300's reading). Its all-slab reply names four nodes and
eight processors. The brick type is ``0x40``, the character ``@``
(*inferred*): the controller firmware stores that letter for a brick that sets
up four IP57 nodes and two NL4 routers, and the PROM folds it to the compute
brick's ``c`` (*software expectation*, ``platforms/sn2/altix-3700-bx2.md@eb8c68aa``,
unreviewed). No string in the firmware names a CR-brick, so the tie rests on the
node and router counts, and the real brick's board record is *unknown*. The
firmware reading excludes ``c`` and the 3300's ``5``, and nothing held tells
``@`` from another letter; a real Bx2 ``config`` line or board record would
settle it. The letter is fixed in the machine; a setting to change it is not
offered. A request
with controller type 4 answers ``0x3d``, ``=``, as for the 3300 (*software
expectation*, chips ``devices/l1/host-link.md@b14fd118``).

The model has no L2 (*approximation*): the Bx2 has none, an L1 emulating one
only when a USB-to-Ethernet adapter is attached (chips
``devices/l2/README.md@aab9097c``, unreviewed). The L1 answers the PROM's L2
probe with a non-zero status, so the PROM concludes there is none, and partition
0 keeps the PROM off the path that would stop on it (*software expectation*,
same page).

IX-brick
~~~~~~~~

The IX-brick is the 3300's. XIO 10 joins node 1's XIO port to the crossbar's
port A and XIO 11 joins node 3's to port B, so only those two nodes see the
three PICs; nodes 0 and 2 have no XIO port in the model. That nodes 1 and 3 are
the two the guide brings out is *established* (``platforms/sn2/altix-3700-bx2.md@eb8c68aa``,
reviewed), and that they take XIO 10 and 11 in that order is *inferred* from the
PX-brick's drawing. The PX-brick is not modelled. The IO9 numbers, the PIC
interrupt target and its inferred value are as for the 3300, with node 1 on host
port A.

.. _altix3700bx2-catalogue:

Altix 3700 Bx2 catalogue entry
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

``altix3700bx2`` has one configuration, two processors on each of four nodes.
``query-sgi-machines`` lists it, and like the 3300 it takes the selection
properties ``nodes=`` (4) and ``processor=`` (``madison-1600-3m``) that a
launcher puts on every ``-M``; a different value is refused. The model's
module is ``altix-cr-brick`` (four nodes, two routers, the eight cables and
one L1) and the IX-brick module is the 3300's; the assembly is ``ip57``, a bare IP57 node
card. The rear connectors are catalogued and recorded empty. The catalogue lists
the same eight cables as the machine, and one population, as the brick is taken to hold all eight processors or none.

The catalogue's SCSI boot target is 1, as for the 3300 and the Altix 350: the
EFI shell maps a disk bound at id 1 as ``Scsi(Pun1,Lun0)`` on both machines (in
a model run, a blank disk, so no filesystem was booted). The Linux boots below
bound their disk at id 3, which works as well; the choice is the launcher
command's, not the machine's.

The topology is ``lifecycle: implemented``: the stock PROM reaches ``Shell>`` and
an installed RHEL 5.11 disk boots to a login (below). It is the machine
``altix3700bx2``, and the 3300 is ``altix3000``.

- That the Bx2 node chip is a SHub 1 and the PROM the Altix 350's is
  not shown to boot (above).
- The four nodes, two routers and eight cables are *inferred* (the node-to-port
  assignment) with the pin of nodes 2 and 3 an *approximation*.
- The rear connectors are catalogued, not cabled, and their row is *unknown*.
- Memory is 2 GiB for each node and the processor the Madison at 1.6 GHz, each
  an *approximation* as for the 3300.

Reset
-----

A machine reset enters the brick's L1 first (on the Bx2 the two routers' L1s
follow it), then the SHubs, then on the Bx2 the two routers, and holds each
processor once (in a model run on both machines;
``tests/qtest/sgi-altix3000-test.c`` reads the order from the
``resettable_phase_enter_exec`` and ``resettable_phase_hold_exec`` trace
events). An L1 is on no bus, so the board registers it for reset itself, ahead
of the system bus, whose devices follow, the latest realized first. A processor
is on no bus either, so the node registers each one the same way after
realizing it; it is also reset once at realize (in a model run: one ``cpu_reset``
event for each, before the first machine reset). An L1 has only an enter method
and a SHub only a hold method, so the L1's reset action runs before the SHubs'
whichever order they are registered in (*inferred*, from the order the three
reset phases run in). The order on a real brick is *unknown*.

A reset clears a processor's state whole, a checkstop and any pending interrupt
included, and puts ip at ``0xffffffb0``, Madison's reset entry (*inferred*; the
vector was already the model's choice). The qtest checks the clearing on
cr.iva, which a program in the flash sets on each processor and a machine reset
zeroes (in a model run; ip cannot show it, because the program starts at the reset
vector). Before this change a machine reset left every processor running
(in a model run): a running PROM stayed unresponsive on the 350, and on the 3300 it
died on a read of a memory claim the SHubs' reset had withdrawn (that cause is
*inferred*). With it, a processor at the EFI shell is back in the PAL a few
seconds after ``system_reset`` and reaches the shell again (in a model run: one run
each on a 350 with two processors, which printed two banners, and a 3300, in a
build that held only the registration). A Linux guest's ``reboot`` on the 3300
then reaches a login (below). A machine reset does not clear the flash and
clears each node's RAM (:ref:`SN2 node <altix350-sn2-node>`); whether a real
machine's memory survives a warm reset is *unknown*. Every virtual CPU is
paused for the whole reset, so the order of the processors against the L1 and
the SHubs cannot be seen by a guest (*inferred*, from the main loop's
``pause_all_vcpus``; not tested).

A guest ``reboot`` reaches a machine reset on the 3300. Just before it asks the
system controller for a reset, the PROM stores ``0x8000000000000005`` to
``SH_IPI_INT`` (``0x110000380``), delivery type 5, taken to be INIT, and the
SHub parks the processor the store names (*software expectation*, with the park
an *approximation*: see the :ref:`SHub page <sgi-shub>`). Before the SHub
delivered type 5 it refused the store, the processor checkstopped and QEMU quit
(in a model run on the 3300 with SUSE Linux Enterprise Server 9 and the ProPack
4 SP3 kernel, one run). Now a Debian 7 guest's ``reboot`` on a 3300 with two
nodes and the stock PROMs came back to the login prompt in 2 of 2 restarts in a
review of the node memory clear, and in 3 of 3 on an earlier combined tree (in
model runs). The Bx2 and ProPack were not rebooted since the change.

After a machine reset the model's multi-link L1 comes up at its prompt, outside
console mode, so the serial port stays empty until Ctrl-D is sent (in a model run
of the L1's reset method; that no banner followed a later reset until the byte
was sent is *inferred* from one throwaway 3300 run). What a real brick's L1
does after a reset is *unknown*. A real machine's L1 behaviour after a reset,
or the L1 firmware's rule for console mode, would settle it.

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
exist in the object tree, that a machine reset enters the L1s, then the
SHubs, then the Bx2's routers, and holds each processor once, that a machine
reset clears the ``cr.iva`` a program set on each of the 3300's four processors,
and the refusals (``-bios``, ``-numa``, ``-m``,
``-smp``, an unbound or shared flash store, a topology or node count the machine
lacks). Node 1 is reached the way the PROM reaches it, by a vector write that
gives it NASID 2.

For the Bx2 the same file checks that the four nodes, the two routers and the
eight cables exist; that each router answers register 0 as part ``0x239`` on the
port node 0 reaches it by, with the four node ports marked and the rear ports
not; that out of each of the eight router ports the node and the NI the table
above gives answer, and that a port without a cable gets no reply; that a cable
taken down cuts only that NI; that all four L1 links answer their own slab with
type ``0x40``, the all-slab reply of four nodes and eight processors, and
``0x3d`` to type 4 requests; that each router's mailbox reaches an L1 and gets a
reply; that only nodes 1 and 3 reach the IX-brick, on host ports A and B, with
the PIC identity and the IO9 devices; that an error interrupt follows the id
stored in ``+0x38`` to node 1 or node 3; that each node has its own 2 GiB; and the
Bx2's refusals (a node count, ``-m`` and ``-smp`` that do not fit the topology, a
fourth store on the 3300), and that the Bx2 takes a bound store. Nodes 1 to 3 are
numbered through router A, as the PROM reaches them.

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
     - none
   * - One flash per node, the same PROM in both
     - *inferred*
     - a capture of a 3300's flash
   * - A slave node's RTC reads the master's count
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
   * - Bx2: four nodes and two routers in one CR-brick
     - *established*
     - nothing open: the reviewed guide facts
   * - Bx2: runs the SHub 1 PROM image (the vendor lists it; no boot)
     - *unknown*
     - a Bx2 boot log
   * - Bx2: the model boots the SHub 1 PROM image to ``Shell>``
     - one model run, which rates nothing about hardware
     - nothing open for the model; says nothing about a real Bx2
   * - Bx2: the PROM counts one router where the model has two
     - *unknown*
     - what a real Bx2 PROM reports for its routers
   * - Bx2: every node's NI0 and NI1 cabled to one port each of the two
       routers, as the table above gives
     - *inferred*
     - a reviewed reading of the guide's figure or a capture of the NI link
       status registers
   * - Bx2: which pin of nodes 2 and 3 is NI0
     - *approximation*
     - the same capture
   * - Bx2: which row of rear connectors belongs to which router
     - *unknown*
     - the guide's cabling chapter
   * - Bx2: three L1 devices, each router's with no console, for one L1
     - *approximation*
     - a Bx2 capture or the CR-brick L1's code
   * - Bx2: both router L1s answer the same module, slot and slab
     - *approximation*
     - what a CR-brick's routers report
   * - Bx2: L1 type ``@`` (``0x40``), not ``5``
     - *inferred*
     - a real Bx2 ``config`` line or board record
   * - Bx2: the PROM folds ``@`` to ``c``
     - *software expectation*
     - a Bx2 boot log
   * - Bx2: nodes 1 and 3 on XIO 10 and 11
     - *inferred*
     - an IX-brick cabling drawing
   * - Bx2: every node reports SHub revision 3
     - *inferred* on a Prism's SHub 1.2
     - none
   * - Bx2: no L2
     - *approximation*
     - a Bx2 with an adapter plugged in
   * - Bx2: nodes 0 and 2 have no XIO peer and the SHub still reports the II
       link up
     - *approximation*
     - what an XIO port with nothing attached reads

Open
----

The stock PROM reached ``Shell>`` on 20 of 20 launcher boots of the 3300 on
this tree (in a model run; ``-machine altix3000``, ``-smp 4 -m 4096``, QEMU
``8de7cc216bd``, one PROM image, no ``-d`` options). Launch to ``Shell>`` took
58 to 96 s, median 72 s, on a shared host. All 20 consoles show
``Found 2 objects (2 chipsets, 0 routers, 0 iochipsets)``,
``4 CPUs on 2 nodes found.``, the EFI boot manager's 1 C-brick, 2 nodes, 4
CPUs, 1 I/O brick and 4 GB, and an I/O topology table of six IXbrick PCI
segments on widgets 12, 13 and 15 of both nodes. None showed a PAL fault, a
``Timed out waiting`` line or a stop short of ``Shell>``. Twenty boots on one
build and one PROM do not bound a rarer fault. Nothing past ``Shell>`` was
driven in these boots. ``tests/functional/ia64/test_altix3300_prom.py`` runs
the same boot and needs the PROM image in ``ALTIX3300_PROM``.

Linux has been started on this machine in nine recorded login runs plus one
reboot run (``-smp 4 -m 4096``, stock PROM). Eight of the nine login runs were
on QEMU ``042cff2c072`` and one on a throwaway patched build. Two logins have
their console archived, in the Origami repository's ``docs/boot-logs`` (not in
this tree); a login in an archived console is shown by that console.
``linux.boot.2026-11-24T23:09:39-07:00`` is RHEL 5.11 (kernel 2.6.18-398.el5),
which reached a login in all four of its runs.
``linux.boot.2026-11-25T02:09:16-07:00`` is SUSE Linux Enterprise Server 9 SP3
with ProPack 4 SP3 (kernel 2.6.5-7.244-sn2), which reached a login in two of
its four runs on ``042cff2c072`` and stopped in the other two at "Setting up
the CMOS clock". The other seven login runs are not archived. The reboot run
is a tenth run, not one of the nine: ProPack 4 SP3 reached a login in 269 s
and ``reboot`` then ended with QEMU exiting, on a build from before the SHub
delivered INIT (the reboot paragraph above gives the current behaviour). Its
console is not archived, so its login is not shown by an
archived console.

Both ProPack stops predate a SHub change, QEMU ``a1fbca85d54`` ("make a
slave's SH_RTC read its master's count"). ``042cff2c072`` is an ancestor of
that commit and does not contain it; this tree (``8de7cc216bd``) does. Before
it, node 1's ``SH_RTC`` read 2967 to 3371 counts (50 ns each) ahead of node
0's in five ProPack runs with the guest stopped; in all ten runs on the build
with the change they were equal (in a model run). Before it, the stop at "Setting
up the CMOS clock" appeared in 3 of 9 unmodified ProPack runs (2 of the 4
above, and 1 of 5 in the 2026-11-25 acceptance session). On the build with the
change there was no hang in 10 of 10 runs (in a model run): each reached a login,
answered ping, read the disk and ran four CPUs under load. If the rate were
unchanged at 3 in 9, ten clean runs would happen with probability about 1.7 %.
Ten clean runs are therefore evidence against an unchanged rate, not proof
that the rate is zero, and this page does not claim the hang is gone. That the
clock difference causes the stop is *inferred*: RHEL 5.11 reached a login and
passed the same checks with the difference present, and none of three traced
runs without the change hung, so the trigger itself was not caught.

The measurements below are of earlier builds of this machine. The first nine
runs were on the IX-brick commit before its ``+0x38`` interrupt steering
(``8aea4df74ee``) and the five-run trial on the IX-brick commit after it
(``9d0f4845d58``). Two SHub behaviours stopped those builds, described next.
The first run had neither fix, four runs stored only the
``SH_LB_ERROR_SUMMARY`` register, four more added a counter that runs under
clock source 2, and the five-run trial had both fixes, all applied locally.
Both fixes have since landed in the SHub: ``SH_LB_ERROR_SUMMARY`` reads as zero
and a slave node's RTC counts without its enable bit.

On those builds the stock PROM did not reliably reach ``Shell>``. The two-PROM
path (the election, the tree barrier and the global barrier for two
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
  training-register writes. It happens with or without those SHub changes. The
  16-module Altix 350 took the same exit because the model's ALAT store log
  dropped whole tables (:ref:`altix350`, "ALAT"), since corrected; that these
  three had that cause is *inferred*, and the runs were not repeated;
- one stalled for the whole 20 minutes. Node 0 printed ``Timed out waiting for
  module/001c01/slab/0/node reason: Chipset not done yet``, and node 1 then
  initialised node 0 as a headless node. A node claimed before its own first
  ``SH_SCRATCH1`` publication loses the claim (*inferred*), so this is the
  claim race. Its timing under TCG differs from hardware, so one run in five
  says only that it can happen.

In the run that reached ``Shell>`` the PROM printed an unknown-I/O-brick message
naming type ``0x35`` for widgets 12, 13 and 15 of both nodes and its I/O topology
table was empty. That run was on a model whose L1 answered ``0x35`` to every
request. The L1 now answers ``0x3d`` to a type 4 request (above), and in the 20
boots above the PROM printed no unknown-brick message and listed six IXbrick
segments (in a model run). Whether a real IX-brick is as the model's is *unknown*:
the table shows what the PROM accepts, not what hardware reports.

On the Bx2, an earlier run of the stock PROM stopped before it printed anything:
node 0's boot processor read the crossbar's identity word at widget 0 of its own
XIO port and the model answered with a bus error, because the SHub reported the II
link up with no peer cabled. The link status now follows the linked peer (the
``link status bit 13`` software expectation in ``sgi-shub.c``), nodes 0 and 2 read
it down, and that stop is gone. Two later runs of the stock PROM with the
topology set implemented in the build reached ``Shell>`` about 60 to 105 s after the
guest started once the launcher had sent Ctrl-D (in a model run); the PROM counted
one router where the model has two (in a model run). The runs that printed
nothing on the serial port had the L1 outside console mode and were not stalls. The committed topology is ``lifecycle: planned``, so
the shipped catalogue still makes no PROM-boot claim for the Bx2.

A later build, with the SHub and router values read from a real Altix 350
(:ref:`sgi-shub`, :ref:`sgi-nl4-router`) and the topology set implemented, booted
the stock PROM twice to ``Shell>``, in 36 and 40 s. All four nodes printed ``Found 5
objects (4 chipsets, 1 routers, 0 iochipsets)`` and the PROM ``8 CPUs on 4 nodes
found.`` The second run went on to boot T2 Linux 26-svn (kernel 7.3.6) from a disk
on the IO9's ISP12160 to a login prompt: eight processors, four memory nodes of
two processors each at distance 25, and the disk and BCM5701 interrupts taken on
node 1's processors (in a model run).
