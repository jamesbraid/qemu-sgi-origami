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
*unknown*, and the table near the end lists each one with its evidence. What a
Linux guest did on the model is under "Open" at the end; it shows the model's
behaviour, not what a real 3300 does.

Sources
-------

The chips repository's Altix 3000 page (``platforms/sn2/altix-3000.md``) holds
the product reading: the C-brick's L1 type, the IX-brick's two XIO connectors
and the IO9 slot conflict. Its second-node identity and neighbour pages
(``software/firmware/snprom/numalink-neighbours.md``) hold what the PROM needs
of a second node. Both are readings of the SGI Altix 3000 user's guide
(007-4579-001) and of the shipped L1 and PROM images, and none is independently
reviewed. A reading of a shipped image is a *software expectation*. The
qualified PROM is the Altix 350's, :src:`snprom-10.54-shub1` (build
70399, SAL 5.04), SHA256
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
cabled to each other is *unknown* (the guide does not print it: chips
``platforms/sn2/altix-3000.md@2992fba75``, "Multi-C-brick cabling"; no machine
has two C-bricks, so no boot reaches it). ``-smp`` is 4,
two processors on each node, and ``-m`` is exactly 4 GiB. The one CPU model is
the Madison at 1.6 GHz with 3 MiB of cache; that the 3300 offers it is an
*approximation*, since its processor options are not read (every boot runs this
part; a 3300 boot log's processor banner would settle it, and none is held). The machine refuses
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
Altix 350, and the node and its L1 link agree on them. The PROM takes them from
its L1 and accepts any value (chips ``software/firmware/snprom/numalink-neighbours.md``
at ``88066b666``, "Identity of one node", *software expectation*); the L1's own defaults are
not in any source read, and every boot names ``module/001c01`` (in a model run).
Its memory is the *i*-th 2 GiB of the machine's RAM. Splitting 4 GiB into two
2 GiB nodes is an *approximation*, as the 350's 2 GiB is, with the 350's SPD
answers; Linux reports about 1.97 GB for each node (in a model run).

Both SHubs reset to NASID 0 (*approximation*, as for the 350: no source gives the
reset value, and the PROM numbers the nodes before a boot depends on it). The PROM numbers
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
port in arrival order with no node tag, as the Bx2's L1 does (*software expectation*,
L1 1.62.1: chips ``platforms/sn2/altix-3700-bx2.md`` at ``d3ca2a0e``, "Console
and reset"). The L1 starts at its command processor, outside console mode;
Ctrl-D on the serial port enters console mode and Ctrl-T leaves it (same page),
and out of console mode the L1 discards node output. Until
then the serial port stays empty although the PROM runs: a launcher run of the 3300
without the byte left it at zero bytes and a run with it printed the PROM
transcript (in a model run). The launcher's PROM run sends the byte to a brick L1 with
more than one link, with the guest stopped until it is sent, so the console starts
at the first banner (in a model run, one run each of the 3300 and the Bx2). Which
node of the pair becomes the master is the PROM's election, not the model's: the
highest score wins and the earlier list entry takes a tie (*software expectation*, chips
``software/firmware/snprom/numalink-neighbours.md`` at ``88066b666``, "Candidate arrays and the election").
The L1 has no master node: console mode prints every node's output (*software expectation*,
same page), as the model does, so a boot shows each node's lines (in a model run).

Network
-------

Each SHub has two NUMAlink ports. The C-brick's internal link joins NI0 of node
0 to NI0 of node 1 (the cable ``cbrick-internal-link``, a midplane cable).
Linux's topology listing of a real C-brick shows that link, NI0 to NI0, and the
brick's cable to another machine on NI1 (*inferred*). The guide gives each node
one external NUMAlink connector (printed page 105, *established*). The model leaves NI1 and the
external connectors uncabled. How a routerless C-brick keeps the two clocks
in step is *unknown*: the slave node reads the master node's counter
(*approximation*, see the SHub page). The PROM sets every node but the first to
follow another clock source (``rtc_ctl`` source select 2, field names from the
2.4 SHub header, chips ``software/firmware/snprom/smp-and-timers.md`` at
``676e4e3fa073``); whether such a node counts on its own until that clock
arrives is open there ("Unknown", ``software/firmware/snprom/numalink-neighbours.md`` at ``88066b666``).
Every boot takes the path (in a model run: node 1's counter equals node 0's, below).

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
``platforms/sn2/altix-3000.md@2992fba75``; the module number is as printed, the
reading of it as the first C-brick is chips'). That page quotes no such line for
any other node, and whether the capture printed one is *unknown*. The model
attaches the IX-brick to both of its nodes, XIO 10 to node 0 and XIO 11 to node
1, so it offers a peer on a node where the capture shows none: an
*approximation*. The check that settles it for a 3300 is which nodes print ``Found I/O
brick`` in a boot log of a 3300, with a single C-brick or two. The model prints
the line for both nodes of the 3300 and for nodes 1 and 3 of the Bx2 (in a model
run), which follows from its attachment and says nothing about hardware. The SHub's link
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
The chip's RAM is not cleared by a reset, as on the 350 (*approximation*: no
source gives it, and no boot resets the chip). A RHEL 5.11 boot sets its clock
to the host's UTC time (in a model run, the ``Setting clock`` line); that the
host's time is used is the model's choice.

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
``6fe34cf93``, the stock PROM, SAL 5.04, *software expectation*). It probes
devices 1 to 4 and keeps a valid-device mask of 3, devices 1 and 2, unless the
bus is head 0 of widget 12, the L1 reported ``=`` and an IOC4 answered in one
of the probed slots; then the mask is ``0xf``. The model presents all three:
the IOC4 at device 1 of head 0 of widget 12, ``=`` from the L1 and the ISP12160
and BCM5701 at devices 3 and 4. The PROM keeps the IOC4 flag per node, so the
order in which it attaches the PICs matters. What the PROM does with devices 3
and 4 under a mask of 3 was not traced (*unknown*), and no boot reaches it,
because the model meets the conditions for ``0xf``. The mask did widen for the
SCSI device: the stock PROM's EFI shell lists the ISP12160's disk as
``Pci(3|0)/Scsi(Pun3,Lun0)`` and boots from it, on the 3300 and the Bx2
(in a model run; the consoles are kept in the evidence store, directories
``ia64-3300-lane-2026-12-24`` and ``ia64-bx2-lane-2026-12-24``).
That the Ethernet device attaches is shown by no boot (*unknown*); an EFI
device listing in a model run would show it.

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
- An installed RHEL 5.11 disk boots to a login (under "Open", in a model run).

Only one C-brick is offered. A 3300 of two or three C-bricks has no routers, and
how its C-bricks are cabled to each other is *unknown*, as are which node links
join and which C-brick XIO connectors the IX-brick reaches (none is printed in
the guide, chips ``platforms/sn2/altix-3000.md@2992fba75``, and no cabling guide
is held; a boot cannot reach them).

.. _altix3700bx2:

Altix 3700 Bx2
--------------

The ``altix3700bx2`` topology is one CR-brick and one IX-brick. The CR-brick
holds four SHub 1 nodes, each with two Itanium 2 processors and 2 GiB of
memory, two NUMAlink 4 routers and one L1. Nodes 1 and 3 reach the IX-brick by
XIO. The guide is the Altix 3700 Bx2 user's guide, 007-4377-002; this page
cites it through the chips repository's page ``platforms/sn2/altix-3700-bx2.md``
at ``133f0a24`` (the L1 identity section is not independently reviewed), and takes no figure from the guide directly.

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
  (*established*, ``platforms/sn2/altix-3700-bx2.md@133f0a24``). The
  model fits all four nodes. That a brick holds either none or all eight
  processors is the design's own reading of the guide's system drawing, not on
  that page (*inferred*); the page says "up to eight".
- The node chip is labelled SHub 1.2 on an IP57 node card in the guide's
  figures (*established*). The vendor's package listing names the Bx2 for the SHub 1 PROM
  image (*software expectation*: a text file in a firmware package), which chips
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
every node's two NI pins, one to each router (``platforms/sn2/altix-3700-bx2.md@133f0a24``,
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
A port B. Each node has one link to each router and the router-port letter of each of the
eight links is *established* by the guide's Figure 5-2 (007-4377-002, chips
``platforms/sn2/altix-3700-bx2.md`` at ``133f0a24``). The CR-brick L1's own port
table names every link as router board, node and NI pin and agrees with all eight
(*software expectation*; sysco ``software/firmware/l1/arm-vortix-channels-1.62.1.md``
at ``f9e4da34``, chips ``platforms/sn2/altix-3700-bx2.md`` at ``133f0a24``,
"The L1's view of the links and routers"). The table also gives the pins the figure does not: nodes 2
and 3 have NI0 on router B (*software expectation*), as the model has them (``/sgi-altix3000/bx2/wiring`` reads
each port's node and NI). The eight cables are midplane cables named
``cbrick-node<n>-ni<k>-link``, and a test can take any one down.

The rear connectors, ports A, F, G and H of each router, are not cabled. The
guide's rear panel lists the eight in an upper and a lower row; which row
belongs to which router is *inferred*: the upper row router A's and the lower
row router B's, from the boards' places in Figure 5-2 (chips ``platforms/sn2/altix-3700-bx2.md``
at ``e50744c1``, Notes; the figure itself joins neither row to a router, and the
L1 holds no cable map). The model assigns none. No CR-brick to CR-brick or R-brick cable map is held or read
(*unknown*: the guide says only that R-brick ports B to E normally take
CR-bricks, chips ``platforms/sn2/altix-3000.md@2992fba75``), so no other brick is modelled and
no boot reaches the rows. The routers store the PROM's route tables and do not route by them
(:ref:`sgi-nl4-router`); a request is forwarded by its route nibbles.

The brick's one ``sgi-l1-sn2`` answers both routers, each on a channel of its
own after the four nodes' (``router-links``): both get the same module word
(rack 1, bay 1), type ``@`` and slot 0, and router A is slab 4 and router B slab
5 (*software expectation*, the CR-brick L1 firmware: chips ``platforms/sn2/altix-3700-bx2.md``
at ``133f0a24``, "The L1's view of the links and routers"; the nodes are slabs 0
to 3). The router's mailbox is wired to its channel. The real L1 reaches the
router ASICs through scan chains, which the model replaces by that direct wiring
(*approximation*; the L1's end of the mailbox is *inferred*, chips
``software/firmware/snprom/numalink-neighbours.md`` at ``88066b666``, "The router's L1 mailbox"). Every Bx2
boot's router count goes through it (in a model run). The answers of two routers
must differ or the PROM merges them into one object (*software expectation*, chips
``software/firmware/snprom/numalink-object-count.md`` at ``133f0a24``), and the
slabs do that. The NUMAlink 4 router's register 0 revision and position field (bits 47:44,
chips ``devices/router_nl4/registers.md`` at ``41f9ef5c``) are the router
device's own (*approximation*); the PROM's walk reads only register 0's part,
arrival port and position from a router (same page), so no boot reads the
revision.

L1 and consoles
~~~~~~~~~~~~~~~

One ``sgi-l1-sn2`` with four links serves the brick, link *n* answering slab *n*
(*inferred* from the 3300's reading; the CR-brick L1's firmware numbers the four
nodes 0 to 3, chips ``platforms/sn2/altix-3700-bx2.md`` at ``133f0a24``). Its all-slab reply names four nodes and
eight processors. The brick type is ``0x40``, the character ``@``
(*inferred*): the controller firmware stores that letter for a brick that sets
up four IP57 nodes and two NL4 routers, and the PROM folds it to the compute
brick's ``c`` (*software expectation*, ``platforms/sn2/altix-3700-bx2.md@133f0a24``,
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
the two the guide brings out is *established* (``platforms/sn2/altix-3700-bx2.md@133f0a24``,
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

- That the Bx2 node chip is a SHub 1 is *established* by the guide's figure.
  That the Altix 350's PROM is the Bx2's is the vendor's listing (*software
  expectation*, vendor intent and not a boot), and it boots here (above);
  that SHub 1.2 reports revision 3 is *inferred* on a Prism's SHub 1.2.
- The four nodes, two routers and eight cables are *established* by the guide's
  Figure 5-2; the pin of each cable, from the L1's port table, is a *software
  expectation*.
- The rear connectors are catalogued, not cabled, and their row is *inferred*.
- Memory is 2 GiB for each node and the processor the Madison at 1.6 GHz, each
  an *approximation* as for the 3300.

Reset
-----

A machine reset enters the brick's L1 first, then on the Bx2 the two routers, then the SHubs, and
holds each processor once (in a model run on both machines;
``tests/qtest/sgi-altix3000-test.c`` reads the order from the
``resettable_phase_enter_exec`` and ``resettable_phase_hold_exec`` trace
events). An L1 is on no bus, so the board registers it for reset itself, ahead
of the system bus, whose devices follow, the latest realized first. A processor
is on no bus either, so the node registers each one the same way after
realizing it; it is also reset once at realize (in a model run: one ``cpu_reset``
event for each, before the first machine reset). An L1 has only an enter method
and a SHub only a hold method, so the L1's reset action runs before the SHubs'
whichever order they are registered in (*inferred*, from the order the three
reset phases run in). The L1 firmware holds the SHubs and then the routers, and
releases the routers and then the SHubs (sysco
``software/firmware/l1/arm-vortix-console-reset-1.62.1.md`` at ``3dba5c2a``, chips
``platforms/sn2/altix-3700-bx2.md`` at ``d3ca2a0e``, "Console and reset"). A reset here walks every phase in one
order, the latest realized first, so the Bx2's routers are realized after its
SHubs and come first in each phase: the release order is right, which is the
one a guest could see, and the hold order is the reverse of the firmware's
(*approximation*). The firmware does not reset the L1 itself; the model's L1
keeps its console mode through a reset and clears only its target and half-read
frames (below). Power-rail sequencing and the reset pulse length are *unknown*.

A reset clears a processor's state whole, a checkstop and any pending interrupt
included, and puts ip at ``0xffffffb0``, Madison's reset entry (*inferred*; the
vector was already the model's choice). The qtest checks the clearing on
cr.iva, which a program in the flash sets on each processor and a machine reset
zeroes (in a model run; ip cannot show it, because the program starts at the reset
vector). A processor at the EFI shell is back in the PAL a few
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

A real brick's L1 is not itself reset by a brick reset and keeps its console
state (*software expectation*, sysco
``software/firmware/l1/arm-vortix-console-reset-1.62.1.md`` at ``3dba5c2a``, chips
``platforms/sn2/altix-3700-bx2.md`` at ``d3ca2a0e``). The model's multi-link L1
instead comes up at its prompt, outside console mode, after every machine reset,
so the launcher sends Ctrl-D once at the start and again after a reset. That is
an *approximation*: ``sgi-machine-describe-test`` restarts every line that lists
a start input at the prompt, and it would fail on a model that kept the mode.
A blank L1 reports rack 0, bay 0 and partition 0 (*software expectation*, sysco
``software/firmware/l1/sn2-l1-settings-defaults-1.62.1.md`` at ``29e8ed0b``, chips
``platforms/sn2/altix-3700-bx2.md`` at ``e50744c1``); a module named ``001c01`` is one whose
rack and bay were set, as the model's are.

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
chips ``devices/pic/README.md@6fe34cf93``), that both nodes, the L1 links and the cable
exist in the object tree, that a machine reset enters the L1, then the
Bx2's routers, then the SHubs, and holds each processor once, that a machine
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
``0x3d`` to type 4 requests; that each router's mailbox reaches the L1, which
answers the module word and slot, router A's as slab 4 and router B's as slab 5;
that only nodes 1 and 3 reach the IX-brick, on host ports A and B, with
the PIC identity and the IO9 devices; that an error interrupt follows the id
stored in ``+0x38`` to node 1 or node 3; that each node has its own 2 GiB; and the
Bx2's refusals (a node count, ``-m`` and ``-smp`` that do not fit the topology, a
fourth store on the 3300), and that the Bx2 takes a bound store. Nodes 1 to 3 are
numbered through router A, as the PROM reaches them.

The generic tests (``qom-test``, ``device-introspect-test``, ``test-hmp``)
create the machine bare.

Behaviours and their ratings
----------------------------

Each row gives its rating, what is known about it and whether a boot reaches it,
and what would settle it. "Boot" means the stock PROM, or a RHEL 5.11 login, on
the model (in a model run; the 3300 and the Bx2 unless a row says one). A row
that no boot reaches is held as it is until a supported guest uses it, and the
model keeps its stated limit. ``chips`` is the chips repository at ``88066b666``
unless a commit is named; its ``software/firmware/snprom/numalink-neighbours.md`` and
``software/firmware/snprom/numalink-object-count.md`` are under ``software/firmware/snprom/``.

.. list-table::
   :header-rows: 1
   :widths: 24 14 36 26

   * - Behaviour
     - Rating
     - Evidence and reach
     - What would settle it
   * - Node chip is a SHub 1, PROM board name ``IP41``
     - *inferred*
     - Every boot runs the Altix 350's PROM on it.
     - a board record of a 3300
   * - Two nodes, two processors each, 2 GiB each
     - *approximation*
     - None held for the 3300's options. Every boot; Linux reports about 1.97 GB
       for each node.
     - the 3300's memory and processor options
   * - Both SHubs reset to NASID 0
     - *approximation*
     - None for the reset value. The PROM numbers the nodes before a boot
       depends on it.
     - the SHub's reset value in a register description
   * - Slab is the node number in the C-brick
     - *inferred*
     - chips ``software/firmware/snprom/numalink-neighbours.md@88066b666``, "Identity of one node": the slab is the
       SHub's index in the brick for the PROM (*software expectation*); that a 3300 numbers
       the same way is inferred.
     - a brick-identity page
   * - L1 type ``0x35``, one L1 and two links for the C-brick
     - *software expectation*
     - Every boot.
     - the L1's board record
   * - Internal link on NI0 of both nodes
     - *inferred*
     - Every boot.
     - none
   * - One flash per node, the same PROM in both
     - *inferred*
     - Every boot.
     - a 3300's flash layout
   * - A slave node's RTC reads the master's count
     - *approximation*
     - chips ``software/firmware/snprom/smp-and-timers.md`` at ``676e4e3fa073`` decodes the ``rtc_ctl``
       word the PROM writes (source select 2 follows the SHub); what a following
       node counts is open in ``software/firmware/snprom/numalink-neighbours.md@88066b666``. Every boot; node 1's
       counter equals node 0's in 10 of 10 runs.
     - the 2.4 header's ``SH_GC_SRC_CTRL`` field text against the router's
       clock-source fields
   * - Which node is the partition master
     - *software expectation*
     - The PROM's election decides it, not the model (chips
       ``software/firmware/snprom/numalink-neighbours.md@88066b666``, "Candidate arrays and the election").
     - nothing open
   * - Console mode prints every node's output, untagged, in arrival order; the
       L1 has no master node
     - *software expectation*
     - chips ``platforms/sn2/altix-3700-bx2.md`` at ``d3ca2a0e`` (L1 1.62.1). Every boot.
     - nothing open
   * - XIO 10 on node 0 port A, XIO 11 on node 1 port B
     - *established* for the PX-brick, *inferred* for the IX-brick
     - Every boot reaches the IX-brick on both nodes.
     - an IX-brick drawing
   * - The IX-brick is attached to both nodes
     - *approximation*; the capture shows ``Found I/O brick`` on one node, and is silent on the rest (*unknown*)
     - chips ``platforms/sn2/altix-3000.md@2992fba75`` (one line, two C-bricks). The model prints
       the line on both nodes of the 3300 and on nodes 1 and 3 of the Bx2.
     - the nodes that print ``Found I/O brick`` in a 3300 boot log (none held)
   * - IX-brick PICs on crossbar links 12 and 13
     - *inferred*
     - Every boot lists six IXbrick segments.
     - an IX-brick drawing
   * - Every PIC names widget id 0xa, host port A, until the PROM stores one
     - *inferred*
     - Every boot (the PROM stores its own id).
     - the crossbar's widget id assignment
   * - The L1 answers ``=`` (``0x3d``) to a controller type 4 request
     - *software expectation*
     - Every boot; the PROM prints no unknown-brick message.
     - an IX-brick L1 reply or a PROM trace
   * - The PROM's valid-device mask widens to devices 1 to 4 for this bus
     - *software expectation* for the SCSI device, *unknown* for the Ethernet device
     - In a model run the stock PROM's EFI shell lists the disk as
       ``Pci(3|0)/Scsi(Pun3,Lun0)`` and boots from it, on both topologies. No boot
       lists the Ethernet device.
     - an EFI device listing from a model run
   * - What the PROM does with devices 3 and 4 under a mask of 3
     - *unknown*
     - None; no boot reaches it, as the model gives the PROM mask ``0xf``.
     - a PROM trace of the probe under mask 3
   * - IO9 device numbers: IOC4 1, SCSI 3, Ethernet 4
     - *observed*, one unreviewed capture
     - chips ``platforms/sn2/altix-3000.md@61e2402a``. Every boot.
     - a PCI listing from a 3300 IX-brick that is independently reviewed
   * - Rack 1, bay 1 and partition 0
     - *approximation*
     - A blank L1 reports rack 0, bay 0 and partition 0, so module ``001c01`` is a
       stored setting (*software expectation*, chips ``platforms/sn2/altix-3700-bx2.md`` at ``e50744c1``).
       The PROM accepts any value its L1 gives (chips ``software/firmware/snprom/numalink-neighbours.md@88066b666``,
       "Identity of one node"). Every boot.
     - nothing open: the value is a configuration choice
   * - The middle PIC is a crossbar with host ports on links 10 and 11
     - *inferred*
     - Every boot.
     - the crossbar's widget numbering
   * - TOD RAM is not cleared by reset
     - *approximation*
     - None held. No boot resets the chip.
     - a register description of the IOC4's time-of-day part
   * - Time-of-day chip reads host UTC
     - *approximation*
     - A RHEL 5.11 boot sets its clock to the host's UTC time. The host's time is
       the model's choice.
     - nothing: a real chip keeps its own time
   * - Madison 1.6 GHz is the one CPU model
     - *approximation*
     - None held. Every boot runs it.
     - the 3300's processor options
   * - A ``cr.itm`` write that a host stall left behind the ITC (by 100 ms at most)
       raises the timer interrupt
     - *approximation*
     - The ITC follows host time, and on silicon the gap between a guest's read of
       ``ar.itc`` and its write of ``cr.itm`` is a few cycles, so there a match is never
       behind the ITC on write. The SDM says nothing on it, as for a match that fell due
       before a rewrite. In a model run of the Debian 7 kernel on the Bx2 with 2 host
       CPUs for 8 vCPUs, a stall of more than one tick in that gap lost the first tick
       and stopped the boot at ``Calibrating delay loop`` in 2 of 30 starts of
       ``f4d4edd85b1c`` and 1 of 30 of a second build (the console tail, ``cr.itm`` and
       ITC of each stop are in evidence ``ia64-bx2-hang-rate-2026-12-30``). The 100 ms
       bound is the model's choice: in a four-processor boot trace 753 of 5454 kernel
       ticks fired more than 4 ms late, 6 of them more than 100 ms. Not raised: a write
       further behind, a write at or behind an ITC the guest has already read, a rewrite
       of the same value, and a masked ``cr.itv`` (the next row covers the unmask). With
       the change, 40 of 40 Bx2 starts on the same setup reached ``Brought up 8 CPUs``; at
       the old rate of about 1 in 12 that would happen 3% of the time, and it says
       nothing about rarer stops.
     - a silicon trace of ``cr.itm`` written after the ITC passed it
   * - A ``cr.itv`` write that unmasks the timer, with the ITC at most 100 ms past a
       ``cr.itm`` match that has not been raised, raises the timer interrupt once
     - *approximation*
     - The PROM's countdown writes ``ar.itc``, then ``cr.itm`` ``0xf42400`` with ``cr.itv``
       masked, then ``cr.itv`` ``0xef``, which unmasks it. On silicon the gap between the
       writes is a few cycles; the model's ITC follows host time. A model trace of one
       stopped Bx2 start (2 host CPUs for 8 vCPUs) shows CPU 0 making these writes with
       the ITC already past ``0xf42400`` at both the ``cr.itm`` and the ``cr.itv`` write
       (the first by 3.0 ms), nothing armed, and the countdown staying at ``7`` (QEMU
       commit ``b1c0bbff9013``). The trace slowed the timer setup, so the unperturbed
       1-in-60 stop is not shown to have the same ITC: the mechanism is the best
       supported, not proven, and no run shows that the repair cures that stop. The
       bound and the guard on a match the guest has seen the ITC pass are those of the
       row above. Not raised: a write further behind, a write at or behind an ITC the
       guest has already read or written, a ``cr.itv`` write that leaves the timer
       masked or finds it unmasked, and a match already raised. A raised match stays
       spent until ``cr.itm`` is written with another value or the ITC is written, so a
       guest that masks and unmasks ``cr.itv`` after taking a tick gets no second one.
       One traced Debian 7 boot on the 3300 (4 CPUs on 2 host CPUs) raised 380,553
       matches, 1 of them with no arm before it (a repair), and none twice.
     - a silicon trace of ``cr.itv`` unmasked after the ITC passed ``cr.itm``
   * - Bx2: four nodes and two routers in one CR-brick
     - *established*
     - chips ``platforms/sn2/altix-3700-bx2.md@133f0a24``.
     - nothing open: the guide's facts
   * - Bx2: the vendor lists the SHub 1 PROM image for the Bx2
     - *software expectation* (vendor intent only)
     - chips ``software/firmware/snprom/images.md@16859347``.
     - nothing open
   * - Bx2: the model boots the SHub 1 PROM image to ``Shell>`` and an installed RHEL
       5.11 to a login, all four nodes and eight processors found
     - none; 3 of 3 launcher boots on commit ``096d03f93812``, in a model run (see "Open")
     - Says nothing about a real Bx2.
     - nothing open for the model; a real Bx2 boot log for hardware
   * - Bx2: the PROM counts two routers, as the model has
     - none; 3 of 3 boots with routers on slabs 4 and 5, in a model run
     - Every Bx2 boot prints ``Found 6 objects (4 chipsets, 2 routers, 0 iochipsets)``.
     - what a real Bx2 PROM reports for its routers
   * - Bx2: every node's NI0 and NI1 cabled to one port each of the two
       routers, as the table above gives, nodes 2 and 3 with NI0 on router B
     - *established* by Figure 5-2; the NI pins of nodes 2 and 3 are a *software expectation*
     - The L1's port table, matching all eight links of Figure 5-2 (chips
       ``platforms/sn2/altix-3700-bx2.md`` at ``133f0a24``). ``/sgi-altix3000/bx2/wiring``. Every
       Bx2 boot.
     - nothing open
   * - Bx2: which row of rear connectors belongs to which router
     - *inferred*: the upper row router A's, the lower router B's
     - chips ``platforms/sn2/altix-3700-bx2.md`` at ``e50744c1``, Notes: the figure joins
       neither row to a router and the L1 holds no cable map. The model assigns
       none and no boot reaches it.
     - the guide's cabling chapter (not read)
   * - Bx2: no cable map to other bricks
     - *unknown*
     - chips ``platforms/sn2/altix-3000.md@2992fba75``: R-brick ports B to E normally take
       CR-bricks, the pairing is not stated. No topology has another brick.
     - the guide's cabling chapter (not read)
   * - Bx2: the one L1 answers both routers, slab 4 (A) and 5 (B), the same
       module word, type ``@`` and slot 0
     - *software expectation*
     - The CR-brick L1 firmware (chips ``platforms/sn2/altix-3700-bx2.md`` at ``133f0a24``);
       ``/sgi-altix3000/bx2/router-slab`` fails on slabs 0 and 1. Every Bx2 boot.
     - nothing open
   * - Bx2: the routers' mailbox is wired straight to the L1's channels
     - *approximation*
     - The real L1 reaches them through scan chains, known only by name (chips
       ``software/firmware/snprom/numalink-neighbours.md@88066b666``, "The router's L1 mailbox"). Every Bx2 boot.
     - the L1's scan-chain side
   * - Bx2: router revision and position field are the router device's own
     - *approximation*
     - The PROM reads only register 0's part, arrival port and position from a
       router (chips ``software/firmware/snprom/numalink-object-count.md@133f0a24``); no boot reads the revision.
     - a CR-brick router's register 0
   * - Bx2: L1 type ``@`` (``0x40``), not ``5``
     - *inferred*
     - chips ``platforms/sn2/altix-3700-bx2.md@133f0a24``, "L1 identity". Every Bx2 boot.
     - a real Bx2 ``config`` line or board record
   * - Bx2: the PROM folds ``@`` to ``c``
     - *software expectation*
     - chips ``software/firmware/snprom/numalink-neighbours.md@88066b666``; every Bx2 boot.
     - a Bx2 boot log
   * - Bx2: nodes 1 and 3 on XIO 10 and 11
     - *inferred*
     - The guide brings out nodes 1 and 3 (*established*); the order is inferred.
       Every Bx2 boot lists the I/O brick on slabs 1 and 3 only.
     - an IX-brick cabling drawing
   * - Bx2: every node reports SHub revision 3
     - *inferred* on a Prism's SHub 1.2
     - ``/sgi-altix3000/bx2/wiring`` reads revision 3 on all four nodes; the
       Prism's SHub 1.2 is the basis.
     - none
   * - Bx2: no L2
     - *approximation*
     - chips ``devices/l2/README.md@aab9097c`` (unreviewed). Every Bx2 boot: the
       PROM concludes there is none.
     - a Bx2 with an adapter plugged in
   * - Bx2: nodes 0 and 2 have no XIO peer and the SHub reports the II link down
     - *software expectation*
     - The link status bit 13 rule of :doc:`shub` (chips ``devices/shub_ii/README.md``);
       ``/sgi-altix3000/bx2/xio-link-status`` checks all four nodes. Every Bx2 boot
       finds the I/O brick on slabs 1 and 3 only.
     - the other bits of an empty port, open on the SHub page
   * - Reset order on a real brick: SHubs and routers held, then routers and
       SHubs released
     - *software expectation* (L1 firmware); the model releases in that order and holds
       in the reverse (*approximation*)
     - chips ``platforms/sn2/altix-3700-bx2.md`` at ``d3ca2a0e``; ``/sgi-altix3000/reset-order``
       fails with the SHubs first. No boot reaches a machine reset. The power-rail
       sequence and the pulse length are *unknown*.
     - nothing open for the order; the L1 firmware for the rest
   * - Linux reaches a login after a machine reset
     - *unknown*
     - Not run.
     - a launcher run that resets a booted guest and boots again
   * - Whether a real machine's memory survives a warm reset
     - *unknown*
     - None held. No boot reaches it.
     - a register description of the SHub's reset
   * - The L1 starts outside console mode (Ctrl-D enters, Ctrl-T leaves)
     - *software expectation*
     - chips ``platforms/sn2/altix-3700-bx2.md`` at ``d3ca2a0e`` (L1 1.62.1). The
       launcher sends Ctrl-D once.
     - nothing open
   * - A brick reset leaves the L1's console mode alone
     - *software expectation*; the model returns the L1 to its prompt, an
       *approximation*
     - The same page. No boot reaches it; ``sgi-machine-describe-test`` restarts
       each line at the prompt.
     - a start-input description that allows for a kept console mode
   * - Cause of the ``PAL reported a fault`` stop seen in three of five 3300 runs
     - *unknown*
     - The store is the PROM's fatal-error exit; the die routine's rewrites of
       ``0x1_5003_1500 + 0x10 k`` would tell the callers apart (chips
       ``software/firmware/snprom/numalink-neighbours.md@88066b666``). None of 27 boots on the current tree.
     - a log of the node's stores before the stop
   * - Whether a real IX-brick matches the model's six segments
     - *unknown*
     - The table shows what the PROM accepts. Every boot lists them.
     - the IX-brick's own L1 board record
   * - A console chunk the PROM accepts between the interrupt handler's transmit-ready
       report and its transmit-off call stays unsent, so a login prompt can stop
       (see "Open"; the Altix 350 page has the PROM's code)
     - *established* for the PROM's code, *inferred* for a real node
     - 22 stalls, 9 traced to the sequence; the Bx2 window is 0.29 ms and its lock wait
       30% of that (see "Open"). 3 of 16 Bx2 starts and 0 of 16 330 starts stalled after
       the speedup.
     - a trace of a real node's UART around the transmit-off call; for the width, a list of
       the SHub registers whose read has effects, which lock-free reads need
   * - C-brick cabling, node links and XIO connectors of several C-bricks
     - *unknown*
     - chips ``platforms/sn2/altix-3000.md@2992fba75``, "Multi-C-brick cabling": not printed.
       Only one C-brick is offered.
     - a cabling guide for the 3300 (none held)

Open
----

The stock PROM reached ``Shell>`` on 20 of 20 launcher boots of the 3300 on
this tree (in a model run; ``-machine altix3000``, ``-smp 4 -m 4096``, one
PROM image, no ``-d`` options). Launch to ``Shell>`` took
58 to 96 s, median 72 s, on a shared host. All 20 consoles show
``Found 2 objects (2 chipsets, 0 routers, 0 iochipsets)``,
``4 CPUs on 2 nodes found.``, the EFI boot manager's 1 C-brick, 2 nodes, 4
CPUs, 1 I/O brick and 4 GB, and an I/O topology table of six IXbrick PCI
segments on widgets 12, 13 and 15 of both nodes. None showed a PAL fault, a
``Timed out waiting`` line or a stop short of ``Shell>``. Twenty boots on one
build and one PROM do not bound a rarer fault. Nothing past ``Shell>`` was
driven in these boots. ``tests/functional/ia64/test_altix3300_prom.py`` runs
the same boot and needs the PROM image in ``ALTIX3300_PROM``.

Linux boots on this machine. RHEL 5.11 (kernel 2.6.18-398.el5), started from
an installed disk through ELILO on the stock PROM, reached a login on the
integration branch (``e60f695fa1ea``, four runs of four, ``-smp 4 -m 4096``): the
kernel reported two logical nodes with a memory chunk each, ``Brought up 4 CPUs`` and
``Memory: 3845200k``, and after login ``node0`` held CPUs 0 and 1 with
1,967,408 kB and ``node1`` CPUs 2 and 3 with 1,959,488 kB (in a model run; the
four consoles are kept in the evidence store, directory
``ia64-3300-lane-2026-12-24``, and the first run's counts are the ones quoted).
Four runs do not bound a rarer fault. The launcher had to send Ctrl-D to the
brick L1 first (above), or the serial port stayed empty.

Earlier runs, on an older build of this machine, were nine recorded
login runs plus one reboot run (``-smp 4 -m 4096``, stock PROM), eight of
them on that build and one on a patched build. Their consoles are
not archived with this page, so what follows is the record's
reading and not an archived capture. RHEL 5.11 reached a login in all four of
its runs, and SUSE Linux Enterprise Server 9 SP3 with ProPack 4 SP3 (kernel
2.6.5-7.244-sn2) in two of its four runs, stopping in the other two at
"Setting up the CMOS clock". The other seven login runs are not archived. The
reboot run is a tenth run, not one of the nine: ProPack 4 SP3 reached a login
in 269 s and ``reboot`` then ended with QEMU exiting, the observation in the
reboot paragraph above.

Both ProPack stops predate a SHub change, "make a slave's SH_RTC read its
master's count", which the older build lacks and this tree has. Before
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
runs were on a build before the IX-brick's ``+0x38`` interrupt steering and
the five-run trial on one after it. Two SHub behaviours stopped those builds, described next.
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
hardware is *unknown* (chips ``software/firmware/snprom/numalink-neighbours.md`` at ``88066b666``: the
2.4 header's ``SH_GC_SRC_CTRL`` field text against the router's clock-source
fields would settle it).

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
request. The L1 answers ``0x3d`` to a type 4 request (above), and in the 20
boots above the PROM printed no unknown-brick message and listed six IXbrick
segments (in a model run). Whether a real IX-brick is as the model's is *unknown*:
the table shows what the PROM accepts, not what hardware reports; the IX-brick's
own L1 board record would settle it, and no boot reaches a difference.

On the Bx2 the stock PROM reaches ``Shell>`` about 60 to 105 s after the guest
starts, once the launcher has sent Ctrl-D to the brick L1 (in a model run, two
runs). The link status of each node's II follows the linked peer (the ``link
status bit 13`` software expectation in ``sgi-shub.c``), so nodes 0 and 2, which
have no IX-brick, read it down. The PROM counts the two routers because each answers a different L1 slab
(4 and 5).

Linux on the Bx2, with the stock PROM, ``-smp 8 -m 8192`` and the RHEL 5.11
Itanium disk installed on the Altix 350 (kernel 2.6.18-398.el5, a disposable copy
bound at SCSI target 3), reached a login in 3 of 3 launcher boots of
``altix3700bx2.2-2-2-2`` on commit ``096d03f93812`` of this branch (in a model run;
one PROM image, a loaded host, so no time is claimed). Each console shows the PROM's
``Found 6 objects (4 chipsets, 2 routers, 0 iochipsets)`` four times, once per
node, the kernel's ``Number of logical nodes in system = 4``, ``8 CPUs available,
8 CPUs total``, ``Brought up 8 CPUs``, the QLA12160 and ``Attached scsi disk
sda``, and then the RHEL init banner and ``login:``. None shows a panic, a
checkstop, a machine check, a soft lockup or an IA-32 line; the only ``Oops``
lines are ``timer tick before it's due`` messages, 1471, 1447 and 1177 in the
three boots, each with the interval time counter behind the match register.
Their cause is *unknown*, and the model's timer may produce them (the Altix 350
page, :ref:`altix350`, discusses the same line in other model runs).
That is evidence about the model, not about a real Bx2.

The console can also stop part-way through the login prompt until a key is
pressed or the kernel prints something. In 7 launches of the Debian 7 disk on
the trunk build ``85258c1cc367``, 6 reached ``login:`` and 1 stopped after the
hostname. A 3300 run of the same guest did the same in 1 of 3. At the stop of a
3300 and a Bx2 run the UART's interrupt enable was 1 (receive only), its
transmitter was empty, and no console interrupt was pending on any processor.
In every stall the order was the same: processor 0 read the transmit-ready
status, a second processor handed the PROM another chunk, and processor 0 then
turned the transmit interrupt off without sending it. The PROM's transmit-off
call does not look for a pending frame (*established*; see the Altix 350 page,
:ref:`altix350`, for the source and the observed counts). On the stalled 3300,
sending the console interrupt again put out nothing, and setting the transmit
enable put out ``login:`` at once, so the bytes were in the PROM's buffer. Boots
that reach the login lose the same race one to eleven times, and the next
console output hides it. That a real node has this window is *inferred* and its
width is *unknown*; the model's slow PROM calls may widen it. This is a guest
and firmware race and not a lost model interrupt: at 22 stalls on the 330, the
3300 and the Bx2 the UART's interrupt enable was 1, its transmitter empty and
no console interrupt pending, one store of the transmit enable made the PROM
send the missing text in 9 of 9 traced stalls, and one Return released all 11
it was tried on (evidence ``ia64-console-stall-2026-12-31``). The model loses
nothing, so it is not changed for the race. How wide the window is does belong
to the model. The window runs from processor 0's read of the UART status to its
transmit-off write. On the 330 with two processors, in trace builds with nothing
typed, its median over boots went from 0.52 ms to 0.19 ms with the commit that
stops ``mov psr.l`` from flushing the TLB when only mode bits change
(``ae25b7ac0ee1``, evidence ``ia64-speed-2026-12-31``). Starts that stalled, a stall being 120 s of console
silence after the banner with no login, with nothing sent to the console:

.. list-table::
   :header-rows: 1
   :widths: 30 35 35

   * - Machine
     - Before the speedup
     - After
   * - Altix 330, 2 processors
     - 8 of 15
     - 0 of 16
   * - Altix 3700 Bx2
     - 3 of 10
     - 3 of 16 (p = 0.64: no change shown)
   * - Altix 3300
     - 2 of 6
     - not repeated (2 starts, 2 logins)

Sixteen starts do not exclude a rate of several percent, the series ran under
different host loads (load average 100 to 190 after), and a shorter window makes
the race rarer, not absent. On the Bx2 the window is 0.29 ms (median of 8 boots'
medians, range 0.24 to 0.54), against 0.19 ms (0.11 to 0.23) on the 330. It is
not longer in guest work: the median window runs the same path on both, 485
translation-block dispatches and 126 SHub register accesses. It is longer in
host time, because the eight vCPUs queue on QEMU's big lock for every SHub
register access: the wait was 30% of the window's host cycles on the Bx2 and 3%
on the 330, and the longest tenth of the Bx2's windows took a median of 1.5 ms.
Of the 160 microseconds the Bx2's median window is longer in an instrumented
build (359 against 197), about 50 are the lock wait and 30 slower register
accesses; the rest is guest code running about twice as slowly in host time, for
a cause not found (evidence ``ia64-bx2-window-2026-12-31``). The link between
the longer window and the Bx2's stalls is *inferred*. Reading SHub registers
without the lock would need to know which SHub registers a read changes state
in on hardware (not looked into) and a locking design, since one memory region
cannot be lockless for reads only and the handlers share slot state and raise
interrupts; it is not done. The SHub 2 machines have no 16550 and none of
this measures them. The launcher's ``--wake-after`` step sends one Return and
counts the run as assisted.

A later build, with the SHub and router values read from a real Altix 350
(:ref:`sgi-shub`, :ref:`sgi-nl4-router`) and the topology set implemented, booted
the stock PROM twice to ``Shell>``, in 36 and 40 s. All four nodes printed ``Found 5
objects (4 chipsets, 1 routers, 0 iochipsets)`` and the PROM ``8 CPUs on 4 nodes
found.`` The second run went on to boot T2 Linux 26-svn (kernel 7.3.6) from a disk
on the IO9's ISP12160 to a login prompt: eight processors, four memory nodes of
two processors each at distance 25, and the disk and BCM5701 interrupts taken on
node 1's processors (in a model run).
