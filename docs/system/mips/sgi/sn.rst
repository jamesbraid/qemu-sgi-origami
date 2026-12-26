.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-sn:

==============================================
Scalable Node (SN0 and SN1) machines: overview
==============================================

SGI's Scalable Node machines are cache-coherent NUMA multiprocessors
built from :term:`nodes <node>`. Each node is a board with processors, local memory and
a node controller that joins them to the memory's coherence directory,
to one :term:`XIO` port for I/O and to one network port for other nodes. :term:`SN0`
uses the :term:`Hub` node controller and the :term:`CrayLink` interconnect (*established*,
:src:`007-3439-002 Figure 2-1`). :term:`SN1` uses the :term:`Bedrock` node controller
and :term:`NUMAlink` 3, and describes itself as a distributed shared memory,
global-address-space, cache-coherent design (*established*,
:src:`007-4311-002 p. 9`; :src:`108-0240-002 pp. 2-11 to 2-17`).

QEMU builds both generations from one machine base, ``sgi-sn``
(``TYPE_SGI_SN_MACHINE``, ``hw/mips/sgi/sn-machine.c``). This page
covers what the generations share and the mechanisms the base gives
every product: the catalogue, topology and population rules, graphics
pipes, firmware and writable storage, the serial-line order, board
devices and launch metadata. Each platform's products, wiring and limits
are on its own page: :ref:`sgi-ip27`, :ref:`sgi-ip35` and
:ref:`sgi-ip53`. Chips and boards are on the part pages listed under
:ref:`sgi-sn-devices`.

Facts are rated as described in :ref:`sgi-ratings`.

.. _sgi-sn-product-family:

Product family
==============

.. _sgi-sn-family-table:

Family summary
--------------

.. list-table::
   :header-rows: 1

   * - Product
     - Generation, platform and :term:`node board`
     - Interconnect
     - QEMU
   * - Origin 200
     - SN0, :term:`IP27 <IP number>` platform, IP29 system board
     - one tower, or two joined Hub to Hub by a CrayLink cable
       (*established*, :src:`007-3708-002 pp. 5-6`)
     - ``origin200``
   * - Origin 2000
     - SN0, IP27 platform, IP27 node boards
     - Routers within and between :term:`modules <module>` (*established*,
       :src:`007-3439-002 p. 59`)
     - ``origin2000``, one module
   * - Onyx2
     - SN0, IP27 platform, IP27 node boards
     - as the Origin 2000
     - ``onyx2``, one module
   * - Origin 300
     - SN1, IP35 platform, IP45 board
     - NUMAlink 3, LINK to LINK for two modules or through a NUMAlink
       module (*established*, :src:`007-4365-002 p. 38`;
       :src:`007-4498-002 pp. 10-11`)
     - ``origin300``
   * - Fuel
     - SN1, IP35 platform, IP34 board
     - none in the model, one node
     - ``fuel``
   * - Origin 3200
     - SN1, IP35 platform, C-brick (IP35 board)
     - two C-bricks joined LINK to LINK by NUMAlink 3, no R-brick
       (*established*, :src:`007-4240-002 pp. 124-125`;
       :src:`007-4311-002 p. 87`)
     - ``origin3200`` (:ref:`sgi-sn-origin3200`)
   * - Origin 3400
     - SN1, IP35 platform, C-bricks
     - NUMAlink 3 through R-bricks (*established*,
       :src:`007-4311-002 pp. 76-78`)
     - ``origin3400``
   * - Origin 3800
     - SN1, IP35 platform, C-bricks
     - NUMAlink 3 through R-bricks (*established*,
       :src:`007-4311-002 pp. 79-80`)
     - ``origin3800``, 16 to 512 processors (:ref:`sizes <sgi-sn-origin3800>`)
   * - Onyx 3000
     - SN1, IP35 platform, C-bricks with G-brick or V-brick graphics
       (*established*, :src:`007-4264-002 pp. 8, 10`)
     - as the Origin 3000 servers
     - ``onyx3000`` and ``onyx3400``
   * - Origin 3900, Onyx 3900
     - SN1, CX-brick with one to four IP53 node boards
       (*established*, :src:`007-4426-001 p. xi`;
       :src:`007-4572-001 pp. 1, 3`)
     - NUMAlink 3 through the CX-brick's own router board
       (*established*, :src:`007-4572-001 pp. 4-5`)
     - ``origin3900``, one to 32 Cx-bricks
       (:ref:`sgi-sn-origin3900-cx-sizes`); no Onyx 3900
   * - Origin 350, Onyx 350, Tezro, Onyx4
     - SN1, IP35 platform, IP53 board
     - NUMAlink 3 on one LINK connector, and a NUMAlink module for more
       than two modules (*established*, :src:`007-4566-001 p. 69`)
     - ``origin350``, ``onyx350``, ``tezro``, ``onyx4``

The Origin 3000 series sizes are 2 to 8 processors in a short rack for
the Origin 3200, 4 to 32 for the Origin 3400 and 16 to 512 for the
Origin 3800 (*established*, :src:`007-4311-002 p. 10`). The Origin 3400
grows to eight four-processor C-bricks and the Origin 3800 to 128
(*established*, :src:`007-4311-002 p. 83`). A CX-brick holds the
equivalent of four C-bricks and one R-brick (*established*,
:src:`007-4572-001 pp. 1, 3`). The Onyx 3000 is *observed* in one
published 12-processor inventory (:src:`nekonomicon-16719632`). The
machines of the family are assembled from :term:`brick` types
(:ref:`sgi-composition`); :doc:`hardware/bricks` describes each brick.

A Hub carries two processors on one processor interface
(*established*, :src:`007-3439-002 Figure 2-1`). A Bedrock carries up to
four on two interfaces (*established*, :src:`108-0240-002 p. 2-12`;
:re:`chips devices/bedrock/README.md#bedrock @54384fb55f09; established;
spec page`).
SN0 I/O is a :term:`Bridge`, behind a :term:`Crossbow` where the module has one. SN1 I/O
is an :term:`XBridge`, or a :term:`PIC` on the IP53 board. The system controller is the
:term:`ELSC` or the module system controller on SN0 and an :term:`L1` on SN1. The part
pages rate and cite each of these.

The Onyx2 is Origin 2000 silicon with graphics: the same IP27 node
boards, memory and stock :term:`PROM`, told apart only by the hardware its
machines fit. The IP53 machines are software profiles of one capture
or manual each, not qualified models of every configuration of the
product (:ref:`sgi-ip35-ip53`). The machine classes are in
``hw/mips/sgi/sn-machine.c`` with the SN0 node in ``hw/mips/sgi/sn0.c``,
and in ``hw/mips/sgi/sn1.c`` with the SN1 node in
``hw/mips/sgi/sn1-node.c``. Every class parents ``sgi-sn`` and takes the
same options and compiled catalogue. Only the node device
is generation-specific.

.. _sgi-sn-shared-model:

What the generations share
==========================

Both generations use a flat physical address space striped by node. Two
attribute bits above the node number select the cached, uncached or
special-space window. The address maps are on :ref:`sgi-ip27-address-map`
and :ref:`sgi-ip35-address-map`, each with its own ratings and sources.
Both boot a stock PROM in the same container format, with the same entry
points and configuration block (:doc:`prom-image`).

.. _sgi-sn-catalogue:

The catalogue
-------------

The catalogue is the directory ``hw/mips/sgi/catalogue/``, generated from
the model files and embedded in the emulator:

- ``machines.json`` lists the machine types with their processors and, for
  a machine that is one fixed unit, its sizes.
- A file per configuration of such a machine holds its build record
  (``SGIModelTopology`` in ``qapi/sgi-topologies.json``). It names every
  node, module, fabric link, I/O board and controller, and stays inside
  QEMU.
- ``modules/`` holds the same for each brick or chassis that a larger
  machine is assembled from. ``hw/mips/sgi/sgi-compose.c`` joins them into
  one build record when the machine is created.

The ``query-sgi-machines`` QMP command describes the machines the running
binary registers and the module types they take (``SGIMachine`` and
``SGIModuleType`` in ``qapi/sgi-machines.json``), so a package build can read
them from the binary it ships. They hold no launch policy: the disk to boot,
the guest, the PROM dialogue and the display are the caller's.
``check-sgi-machine`` takes one machine as it would be launched. It returns
what is wrong with it, or its full configuration: the memory each processor
takes, every writable store with its size and starting contents, the firmware
images, the SCSI buses, networks and serial lines, the graphics and board
slots, and the properties.

.. _sgi-sn-topology:

Choosing the size of a machine
==============================

A machine type is one product in one chassis: ``origin2000-rack`` and
``origin2000-deskside`` are two. ``-smp`` picks its size and ``processor=``
one of the processor modules it was sold with::

  -M origin3800 -smp 512
  -M origin3900,processor=r16000-1000mhz-16mb -smp 16

- Every processor is its own single-core socket. ``-smp N`` alone names
  the count, and ``cores=`` or ``threads=`` is refused. A ``sockets=``
  that differs from ``maxcpus`` is refused. ``-smp N,maxcpus=M`` is
  accepted up to the most processors the machine holds, except on the IP53
  machines. An ``onyx2-deskside`` holds four.
- Without ``-smp``, ``modules``, ``population=`` and ``nodes=`` give the
  count, or else it is the machine's first size.
- Each machine has standard sizes, which ``query-sgi-machines`` and the
  platform pages list (:ref:`sgi-ip27-sizes`, :ref:`sgi-ip35-products`,
  :ref:`sgi-ip53-products`). A count that no size has is refused with the
  counts that exist.
- ``nodes=`` picks between sizes with the same number of processors, and
  ``population=`` names the processors on each node board, in node order:
  ``4:2`` is four on the first board and two on the second. A ``0`` is a
  board with memory only. Without it, an uneven count puts the extra pair
  on the first boards.
- ``-m`` splits evenly across the node boards, and each board's share must
  be one of the sizes its processor module accepts. A refused size is
  reported with the sizes that are accepted. Without ``-m`` every board gets
  the machine's default.
- ``-cpu`` is not needed, since the processor module brings its CPU type.
  One that differs is refused.

The machine has one processor module and one memory size: a mix of either
is not modelled. An absent node board has no node controller, processors or
boot flash. The choices are part of the machine configuration, so a snapshot
restores only into a machine with the same ones.

The abstract base refuses ``-numa`` outright, since the node boards already
are the NUMA nodes. Every product also refuses ``-kernel``. A guest reaches
its kernel or standalone program through the PROM's own TFTP netboot or a
disk image, the same as on real hardware.

.. _sgi-composition:

Building a machine from modules
===============================

The Origin 200, Origin 300 and Origin 3000 family, the Origin 2000 and Onyx2
racks, and the Altix 350, are assembled from bricks or chassis and the cables
between them. A standard size is a short way to ask for such a list.
``modules`` gives another one, to fit an extra I/O brick, a partly filled rack
or other cabling. This is an Origin 3400 of a full C-brick and a half-filled
one::

  -M origin3400,\
     modules.0.type=c-brick,modules.0.at=001c04,\
     modules.1.type=c-brick,modules.1.at=001c07,modules.1.nodes.0=2,\
     modules.2.type=i-brick,modules.2.at=001i14,\
     modules.3.type=r-brick,modules.3.at=001r19 -smp 6

Each module has:

- ``type``, one of the machine's module types. Any machine of the Origin
  3000 family takes any of that family's bricks.
- ``at``, where it is. A brick's place is rack, letter and unit as its L1
  shows them, ``001c04``. The rack ends in a digit from 1 to 8 (up to 38) or
  is 101 to 174 ending in 1 to 4, since the PROM has no number for a module
  in any other. The unit is 01 to 62. A chassis is a number, up to 62 too, or
  up to 255 on an Origin 200, Origin 2000 or Onyx2. The limit of 62 is that of
  the model's L1, which keeps the number in six bits and takes 63 for none.
- ``nodes``, the processors on each of its node boards. Boards without it
  share the rest of ``-smp``, or have as many as fit without it.
- ``partition``, the partition number a C-brick's L1 holds.

Node boards are numbered in the order the modules are listed. The first one
needs a processor. A machine takes at most 256 modules, and a Cx-brick must be
among the first 100 listed.

The serial line of kind ``console`` is the one the PROM uses, wherever its
module is listed. That is the lowest-numbered module's on an Origin 300, Origin
350 or Altix 350 (*observed* with two modules, and on the Origin 300 also with
three; *inferred* for more). On an Origin 3200 of two C-bricks and an I-brick it
is that of the C-brick the I-brick is cabled to (*observed*). It is the first
module's on an Origin 200 or Origin 2000 (*observed* with two) and on an Origin
3200 of two C-bricks in order, each with processors and an I-brick (*observed*).
Other machines, among them the Onyx 350 and the larger Origin 3000 and Onyx 3000
machines, and those with partitions, give the first module's, which has not been
checked. On an Origin 300 or Origin 350 the network port marked ``default`` is
the console module's, which the PROM tries to boot from (*observed* with two
modules). On that Origin 3200 of two I-bricks it is that of the I-brick on the
first C-brick (*observed*). The others mark the first port, which has not been
checked. The Altix 350's firmware lists no network device to boot from
(*observed*).

Without ``cables``, modules that match a cabling SGI's manuals print are
cabled that way, and each I/O brick goes to the next C- or Cx-brick. Others
are refused with what is missing. ``cables`` lists every cable by its two ends,
each a module's location and a port of it, and replaces the standard ones::

  cables.0.ends.0=001c04/link,cables.0.ends.1=001r19/2,\
  cables.1.ends.0=001c07/link,cables.1.ends.1=001r19/3,\
  cables.2.ends.0=001c04/xio,cables.2.ends.1=001i14/a

.. list-table::
   :header-rows: 1

   * - Module type
     - Ports
   * - ``c-brick``
     - ``link`` (NUMAlink), ``xio`` (its I/O brick)
   * - ``cx-brick``
     - ``1``, ``6``, ``7``, ``8`` of its router; ``xio0`` to ``xio3``, one a
       node board, of which one can be cabled: how a Cx-brick's L1 numbers a
       second I/O brick is *unknown*
   * - ``r-brick``, ``metarouter``, ``repeat-router``
     - ``1`` to ``8``; node boards go on ``2`` to ``5`` only
   * - ``r-brick-six-port``
     - ``1`` to ``6``, as above
   * - ``i-brick``, ``p-brick``, ``x-brick``, ``v-brick``
     - ``a`` (its node board), ``b`` (a graphics pipe)
   * - ``ix-brick``, ``px-brick``
     - ``a``
   * - ``n-brick``
     - ``a0``, ``b0`` to ``a2``, ``b2``, a pair for each crossbar
   * - ``g-brick``
     - ``pipe0``, ``pipe1``, both of which are cabled
   * - ``origin200-module``, ``origin300-module``, ``origin350``,
       ``onyx350``, ``pci-expansion-module``
     - ``link``
   * - ``origin2000``, ``onyx2``
     - ``r1-link1`` to ``r1-link3`` and ``r2-link1`` to ``r2-link3``, the
       external links of its two Routers
   * - ``numalink-module``
     - ``1`` to ``8``; an expansion module goes on ``2`` to ``5``
   * - ``altix350-module``
     - ``link0``, ``link1``
   * - ``altix350-router``
     - ``1`` to ``8``

``check-sgi-machine`` takes the same lists and names the module, port or
cable that is wrong. C-bricks and Cx-bricks in one machine, a second
NUMAlink module and a third Altix 350 router are not modelled, and it says
so.

An Origin 2000 or Onyx2 rack takes up to eight modules
(:ref:`sgi-sn-family-origin2000-xpress`). With more than one, a slot's name
starts with its module, counted from ``m0`` in the order they are listed:
``m1-io5`` is slot ``io5`` of the second.

An Origin 350 or Onyx 350 takes up to eight modules
(:ref:`sgi-ip53-several-modules`).

The Origin 2000 and Onyx2 desksides are one module. The Onyx4 and Tezro are
modelled as one, though a real Onyx4 can be cabled to others and a Tezro rack
can have a second enclosure. ``modules`` takes that one, with ``1`` for its
place, and refuses a second.

.. _sgi-sn-graphics-pipes:

Graphics pipes
==============

A graphics pipe is one ``-device`` of its family's device type, on the
Scalable Node machines and on ``octane`` and ``octane2``:
``sgi-mgras`` (IMPACT), ``sgi-odyssey`` (VPro), ``sgi-kona``
(InfiniteReality), ``psitech-rad4`` (PsiTech RAD4) and ``ati-r300`` (the
Onyx4 G2's ATI pipes). It is placed with
the properties QEMU already has for it. ``slot=`` names an XIO slot by
its label (``io6``) or a crossbar port (``widget-11`` on an Octane,
``widget-13`` on a Fuel, ``widget-12`` on an IP53 machine), and a
PsiTech or ATI card is a PCI card placed with ``bus=`` and ``addr=``.
``product=`` names the product, and an InfiniteReality pipe takes its
further settings, ``geometry``, ``rm-type``, ``rm-count``,
``texture-mb`` and ``display``, as properties of the same names::

    -M origin200,modules.0.type=origin200-gigachannel-module,modules.0.at=1 -device sgi-mgras,slot=io6,product=si-t
    -M onyx2-deskside -device sgi-kona,slot=io4,product=ir2,geometry=ge14-2,display=dg5-2
    -M origin200 -device psitech-rad4,bus=pci,addr=5,product=rad4
    -M onyx4-g2 -device ati-r300,bus=pic-g2-head-0.0,addr=1,product=x1

``query-sgi-machines`` lists, under each topology's ``graphics`` record,
every slot QEMU can put a pipe in, with a plain description, the
``-device`` properties that reach it, the families it takes, each
family's products with every setting's values and default, the pipe the
machine fits by default, whether the topology suits a launch without a
pipe, and the reason for each combination it refuses. It lists
only what QEMU builds: a product or value it does not model appears
nowhere, not even as a refusal. The products, their names and every
setting's values live once in
``hw/mips/sgi/models/graphics-products.yaml``. Each product layer lists
its slots and what each offers, and ``scripts/sgi-model.py`` checks the
rules below before it emits the records:

* a default names a family, product and values its slot offers, and no
  refusal matches it; at most one slot of a topology has one;
* where one slot offers a product or a setting value and another slot of
  the same family does not, that slot carries a refusal with the reason;
* no refusal names a product or value no slot offers;
* a reason is a phrase with no final full stop;
* a slot exists from the node count its Crossbow port's node board needs,
  given as ``requires``;
* a slot that sits on a removable board names it as ``requires-board``, a
  board ``product`` and the board ``slot`` it is fitted in, and that slot
  must take that product. The Origin 2000's ``io2-pci-0`` to ``io2-pci-2``
  name ``pci-carrier`` at ``io2``. A launcher lists such a slot and accepts
  a pipe in it only with the board fitted, and fits the board first. QEMU
  refuses the pipe without the board because the board's bus does not
  exist yet.

A topology whose own boards do not suit a pipe says so in
``machine-properties``: the ``-M`` properties a launch that fits any pipe
adds, and the reason. The Origin 2000 lists ``baseio-preset=io6g``. QEMU
does not add these properties itself, because it builds the BaseIO card
while the machine initializes, before any ``-device`` exists, and a
``-device scsi-hd`` needs the card's SCSI bus by then
(:ref:`sgi-ip27-graphics`).

A refusal matches a requested pipe when its family matches, its product
matches if it names one, and every setting it lists has the requested
value. Every slot and setting is ``changeable: false`` until a machine's
graphics can change between boots.

Default pipes follow QEMU's display-adapter convention. A machine that
ships with graphics fits its catalogue default unless a graphics
``-device`` or ``-vga none`` is given. Any graphics ``-device`` replaces
the default, whichever slot it names, so an Octane with
``-device sgi-mgras,slot=widget-9`` leaves ``widget-11`` empty. A
``-device`` that leaves a setting unset takes the slot's default for it.
A flag setting (``agp``) is unset when off, as a number is when zero, so a
``-device`` that gives ``off`` takes the slot's value. Each machine's slots and
defaults are on :ref:`sgi-ip27-graphics`, :ref:`sgi-ip35-graphics`,
:ref:`sgi-ip53-graphics` and :ref:`sgi-ip30-graphics`. A slot on a PCI bus
(the Prism's, :ref:`prism-graphics-slot`) has its default realized on the bus its
``bus`` placement names, once every ``-device`` exists, as the other defaults
are; the Prism's machine is the only one with such a default.

A ``-global`` for a property the catalogue sets on the default pipe
(``product``, a placement property or a setting the default lists) is
refused when the default pipe is fitted, because the pipe would overwrite
it; name the pipe with ``-device`` instead.

The machine option ``rm-count`` sets the default pipe's raster managers
where the catalogue offers it, and is refused when a ``-device`` pipe
replaces the default or the launch has none.

``-vga none`` and ``-nodefaults`` skip the default pipe. With no pipe
``-device``, every topology then starts with no graphics. The machine
cannot tell the two options apart, so it refuses neither. The
catalogue's ``headless`` flag only tells a launcher which machines to
offer without graphics, with the reason in ``headless-refused`` where it
is false. The machine itself does not enforce it. No SGI machine takes a
PC display adapter, so a ``-vga`` value the machine can tell from the
default, such as ``std``, is refused. A machine sees only the adapter
type ``-vga`` leaves behind, and with no ``-vga`` QEMU picks Cirrus
where the binary has it, so ``-vga cirrus`` cannot be told from no
``-vga`` and is taken as the default.

The machine checks each pipe before it realizes, as its pre-plug
handler, so the check sees the device's final property values,
``-global`` included. It fits the default once every ``-device`` exists,
from its machine-init-done notifier. The device is created while the
machine initializes, so it is not taken for a hot-plugged one, and it is
realized only when no ``-device`` turned out to be a pipe. Where a pipe
is a slot of the topology's own I/O board records, as the Onyx2's
InfiniteReality pipe and the Fuel's VPro are, the builder fits nothing
there. The pipe that claims the slot takes the record's port, identity
records and the node controller its packets go to, keeping the QOM name
the builder gave it (``io4``, ``io3``, ``graphics-slot``). A Crossbow
port such a record names starts empty, as an empty XIO slot's does,
until its pipe attaches.

QEMU refuses a pipe with one of these messages, where ``<machine>`` is
the ``-M`` name, ``<t>`` the topology and ``<reason>`` the catalogue's
own text, given where a refusal matches:

.. list-table::
   :header-rows: 1

   * - Case
     - Message
   * - ``-vga`` other than ``none``
     - ``<machine>: -vga <type> is not a display an SGI machine takes; use
       -vga none for no graphics, or a graphics -device such as sgi-mgras``
   * - No slot given
     - ``<machine>: <device> needs slot= naming one of the graphics slots
       of topology '<t>': <slot> (<placement>), ...``, or ``bus= and
       addr=`` for a PCI card
   * - PCI card off every slot
     - ``<machine>: topology '<t>' has no graphics slot at
       bus=<b>,addr=<n>; its graphics slots are <slot> (<placement>),
       ...``
   * - Slot not in the record
     - ``<machine>: topology '<t>' has no graphics slot <slot>; its
       graphics slots are <slot> (<placement>), ...``
   * - Family not taken at the slot
     - ``<machine>: graphics slot <slot> of topology '<t>' takes
       <devices>, not <device>[: <reason>]``
   * - Product not offered at the slot
     - ``<machine>: graphics slot <slot> of topology '<t>' does not offer
       <device> product=<p>; it offers <products>[: <reason>]``
   * - Setting value not offered
     - ``<machine>: graphics slot <slot> of topology '<t>' does not offer
       <device> product=<p> with <setting>=<value>; it offers
       <values>[: <reason>]``
   * - Product setting the slot offers no choice for
     - ``<machine>: graphics slot <slot> of topology '<t>' offers
       <device> product=<p> no <setting> choice, so <setting>=<value> does
       not fit[: <reason>]``
   * - Combination the catalogue refuses
     - ``<machine>: graphics slot <slot> of topology '<t>' does not take
       this <device>: <reason>``, for a combination whose every value is
       offered
   * - Slot the node count does not fit
     - ``<machine>: graphics slot <slot> of topology '<t>' exists from
       nodes=<n>, and this machine fits <m>``
   * - More pipes than the topology builds
     - ``<machine>: topology '<t>' builds at most <n> graphics pipe, and
       <slot> already holds one``
   * - Topology with no graphics record
     - ``<machine>: topology '<t>' has no graphics slots, so it takes no
       <device>``

The machine property ``x-uncatalogued-graphics=on`` skips all of this:
the machine fits no default pipe, accepts any ``-vga`` and checks no
graphics ``-device``. It is for register-contract qtests that use a
machine to carry a board in a slot or combination no SGI system had, such
as the InfiniteReality pipe the KONA qtests fit to an Origin 2000.

Each topology's ``max-pipes`` says how many pipes it builds at once: four
on ``onyx3400``, two on ``onyx2-rack`` (``io3`` and, from two node
boards, ``io7``, the graphics module's second pipe) and two on
``onyx4-g2`` (one on each head of the G2's PIC), one everywhere else.
A second pipe takes another slot with a second ``-device``. A node board
controls at most one pipe
(:src:`origin-onyx2-quick-reference-booklet p. 131`), *established*. ``io7``
takes one or two raster managers because the model places it on the
module's left-hand Ktown connector, an *approximation*.

Each pipe presents serials of its own. A pipe slot's records take
graphics serial instances sixteen per slot, numbered by the slot's place
in the catalogue's slot list, not by the order the pipes are given in:
the geometry board takes the pipe record's own serial (G0, G16, G32 and
G48 on ``onyx3400``), and the raster, texture and display boards the
slot's later instances. A board two pipes share keeps one serial: the
Onyx2 rack's ``io7`` lists the graphics module's Ktown with ``io3``'s
serial. Whether a real second pipe's chain lists the Ktown at all is
*unknown*, so listing it is an *approximation*. A topology with several
pipes lists at most four slots, so pipe serials stay below instance 64,
where boards fitted by slot name start theirs.

A pipe fitted by slot name takes the slot's name as its device id, and
each of its display channels is a console with the channel as its head.
``screendump device=gbrick1-pipe0-pipe head=1`` captures the third
pipe's second channel, and ``-vnc :1,display=io7,head=0`` shows the
Onyx2 rack's second pipe. Without a device, ``screendump`` takes console
0, the pipe that realized first, which is the first pipe given on the
command line.
``tests/qtest/sgi-graphics-pipes-test.c`` checks the catalogue
refusals.

.. _sgi-sn-firmware-supply:

Firmware supply
===============

``-bios`` accepts a raw PROM image or SGI's own distribution container,
decoded as :doc:`/system/mips/sgi/prom-image` describes. The machine uses
the decoded payload either way. Each node's boot flash is also a
writable store, bound by ``node<N>-flash`` (:ref:`sgi-sn-storage`). A
node whose flash is bound this way keeps that drive's own content and is
skipped when ``-bios`` is copied in. At least one of ``-bios`` or a bound
flash per node is required. The one exception is a qtest machine that
builds no flash-backed node.

The generations differ when no image is given. An SN0 node with no image
starts from a template the machine patches with the product's values
(:ref:`sgi-ip27-firmware`, :ref:`sgi-prom-image-ip27-values`). An SN1
node has no template: every node needs a real image or a bound flash
(:ref:`sgi-ip35-firmware`, :ref:`sgi-prom-image-ip35-views`).

``qemu-sgi-machine-init``, and ``-bios`` without a bound flash, make an
Origin 300 flash for one processor population. Two processors fit slots
A and C. PROM 6.210 treats the empty B and D as failed starts and
power-cycles the module three times for each before it records them as
``DisableB`` and ``DisableD`` environment records (*software
expectation*, from the PROM's own recovery output;
:re:`chips
software/firmware/ip35/boot-flash.md#empty-processor-positions-and-the-environment-records
@54384fb55f09; software expectation; software`).
A new flash has those two records, so the first power-up proceeds
directly. That is an *approximation*: no factory flash image exists to
compare. A four-processor flash has neither record. A flash made for two
processors and booted with four keeps the records, so the PROM would
disable two fitted processors. One made for four and booted with two has
no records and takes the power cycles. A flash belongs to the population
it was made for.

.. _sgi-sn-storage:

Writable storage
================

Every writable store the catalogue's ``storage`` list names for a
configuration is bound through the machine property of the same name,
which takes a ``-blockdev`` node name or a ``-drive`` id. The property
stands for the backing device's own ``drive`` property, as ``pflash0``
does on the PC machines, but is applied when the builder creates the
device, since ``-smp`` and ``nodes=`` decide which devices exist::

  -blockdev driver=raw,node-name=node0-flash,file.driver=file,file.filename=node0-flash.raw \
  -blockdev driver=raw,node-name=node1-flash,file.driver=file,file.filename=node1-flash.raw \
  -M origin2000-deskside,nodes=2,node0-flash=node0-flash,node1-flash=node1-flash

Before building anything the machine refuses a property the selected
configuration lists no item for, a name that is no block node or drive,
and a backing whose size is not the item's size.

.. list-table::
   :header-rows: 1

   * - Store
     - Machines
     - Contents
   * - ``node<N>-flash``
     - all Scalable Node machines
     - Node N's boot flash. A Bedrock node's 16 MiB store holds both of
       its 8 MiB flash positions (:re:`chips software/firmware/ip35/boot-flash.md#size-and-layout-of-the-flash
       @54384fb55f09; established; spec page`), lower first.
   * - ``io<N>-flash``
     - IP27 with a BaseIO card or GIGAchannel cabinet
     - The BASEIO PROM flash, N counting those boards in the topology's
       order.
   * - ``nvram<N>``, ``nvram<N>-clock``
     - all Scalable Node machines
     - The Timekeeper NVRAM of each base I/O board that carries one, and
       the clock record its model keeps beside it. A clock record needs
       its NVRAM bound too. An NVRAM bound alone restores its calendar
       with no time added. The part is M48T35-compatible on IP27 and on
       the Origin 300 and Fuel, and DS1744-compatible on the IO9 of the
       IP53 machines (:doc:`hardware/timekeepers`). The IP53 machines
       require both stores and accept neither deprecated form below.
   * - ``module<N>-nvram``
     - IP27
     - The 2048-byte configuration NVRAM of a module's system controller
       (:ref:`sgi-elsc-nvram`), N counting the modules that have one.
       Each Origin 200 module's embedded ELSC has one, and so does each
       Origin 2000 or Onyx2 module's MSC. A bound file's contents are
       used as they are. Only a store with no file starts from the
       controller's first power-up state.
   * - ``<module>-flash``
     - ``origin300`` with a PCI expansion module
     - The 16 MiB configuration storage of expansion module
       ``<module>`` (:ref:`sgi-pci-expansion-storage`). A new machine's
       starts blank.
   * - ``<slot>-kona-flash``
     - ``onyx2`` slots ``io3``, ``io4`` and ``io7``;
       ``onyx3400`` slots ``gbrick<G>-pipe<P>-pipe``
     - The 512 KiB flash EEPROM of the InfiniteReality pipe in that slot,
       flash offset n at file offset n (:doc:`hardware/kona`). The
       machine gives it to whichever ``sgi-kona`` sits in the slot, the
       default pipe or a ``-device``, unless that device names its own
       ``drive``. Every byte the pipe programs is written through, so a
       video combination stored there is kept for a later run. A new
       machine's is zero apart from the big-endian header state word 2 at
       ``0x7ff1c``, which the stock PROM requires before it accepts the
       pipe (:re:`kona
       devices/hip/README.md#identity-words-in-the-pipes-eeprom-area
       @bdc966718490; software expectation; software`).

The older forms still work but are deprecated, and giving both forms for
one store is refused. They are ``-drive if=pflash,unit=N`` for node N's
flash. For a BASEIO PROM flash, ``-drive if=none,id=sgi-baseio-flash<B>``
(B the BaseIO card's I/O board index) or
``id=sgi-gigachannel-flash<C>`` (C the cabinet). For a Timekeeper,
``-drive if=mtd,index=I`` or ``-drive if=none,id=sgi-nvram<I>`` with its
``sgi-nvram<I>-clock`` partner, I the I/O board index on IP27 and the
node on the Origin 300 and Fuel. For an expansion module's configuration
storage, ``expansion-storage=<module>=<drive>``
(:ref:`sgi-pci-expansion-storage`).

.. _sgi-sn-serial-order:

Serial line order
=================

IP27 machines assign serial backends node-major, in one fixed six-line
block per node. Within a node's block, :term:`IOC3` port A comes first (it is
also the firmware console when this is the console node), then port B,
then the system controller's AUX port, then the bring-up UART, then the
two write-only lines that record what each IOC3 port transmitted. The
topology's ``console`` field names which node's block comes first. Every
other node follows in its original index order.
``sgi_machine_compute_serial_line()`` implements this rule. The bring-up
UART has no shipped connector and exists only when the machine's
``junk-uart`` property is set (off by default). The two record lines
have no connector either. They exist to give a console consumer that
stops reading somewhere to send bytes without blocking the port they
mirror.

IP35 machines assign lines in a fixed block of five per Bedrock node, in
node order: the node's L1 UART first, which is the system console and
which the L1 forwards to and from the processor's serial channel once
boot hands off (:ref:`sgi-l1-console`), then
four lines of the node's I/O (``sgi_sn1_serial_line()`` in
``include/hw/mips/sgi/sn-machine.h``). On the Origin 300 and Fuel those
are IOC3 port A, port B and the two record lines. On the IP53 machines
they are the four :term:`IOC4` serial ports (:ref:`sgi-ip35-firmware`). A
one-chassis machine uses lines 0 to 4. ``junk-uart`` has no effect on
IP35.

An Origin 3000 topology with an I-brick on a later node lists that
I-brick's IOC3 serial port A as ``ioc3-a-nodeN`` (a ``second-port``,
line ``5N+1``) and ``ioc3-a-nodeN-record`` (a ``record``, line
``5N+3``). The I-brick's IOC3 has one serial port, so port B and its
record are not listed. With two I-bricks each ``scsi-buses`` entry
also says which node's I-brick carries it, with ``node``. These are
catalogue facts about how the machine numbers its lines, not hardware
facts. The catalogue-launch qtest checks that each listed chardev
reaches that I-brick's IOC3 as the port's console and record, and that
each adapter's bus is the one under that node's I-brick.

``debug-leds`` (shows the firmware's decoded boot-progress indicator, on by
default except on the Origin 200) and ``elsc-dip-switches`` (the eight
physical DIP switches a node's embedded system controller reports to firmware)
apply to IP27 machines. ``debug-leds`` stays inert on IP35, which has no
counterpart of the Hub's trace event. The identification records an L1 serves
come from ``chassis-eeprom``, ``board-eeprom`` and ``spd-eeprom``, each a list
of files holding one record per file (:doc:`hardware/l1`). Expansion module
controllers take their own inputs
(:ref:`sgi-pci-expansion-controller-inputs`).

.. _sgi-sn-board-devices:

Board devices
=============

Base I/O is one device, ``sgi-baseio`` (``hw/mips/sgi/baseio.c``), with
a preset per shipped board design rather than a separate class each:
``ip29``, ``io6``, ``io6g``, ``menet``, ``mscsi``, ``io8``, ``io7`` and
``fuel``. ``io7`` is the Origin 3000 I-brick's IOC3, Lucent OHCI
controller and TI TSB12LV22 IEEE 1394 link (:ref:`sgi-sn-family-ibrick`).
Any other preset name is refused. :doc:`hardware/baseio` describes the
presets. The Origin 200's IP29 onboard I/O is soldered to the System
Board rather than plugged into a slot, so the Origin 200 node builds its
``ip29`` instance directly on its own XIO port, with no board wrapper.
The Origin 300 node's ``io8`` instance is placed the same way, directly
on its XBridge head, not through a board class.

``sgi-xio-board`` (``hw/mips/sgi/xio-board.c``) is the abstract base for
a removable XIO board: the unit that plugs into one of a module's XIO
slots. Its concrete classes are ``sgi-xio-baseio`` (a Bridge-based card
built from a ``sgi-baseio`` preset: ``io6``, ``io6g``, ``menet`` or
``mscsi``), ``sgi-pci-expansion`` (a plain Bridge with an empty PCI
bus), ``sgi-pci-carrier`` (the Origin 2000 PCI Carrier Assembly, three
PCI slots and its own board record), ``sgi-pci-shoehorn`` (a Bridge
carrying one PCI card), ``sgi-gigachannel`` (the GIGAchannel cabinet's
own Bridge), ``sgi-kona`` (the InfiniteReality pipe), ``sgi-mgras`` (the
IMPACT graphics board, whose :term:`widget` answers XIO directly with no Bridge)
and ``sgi-odyssey`` (the VPro board). Realizing a board builds its own
widget-facing device, then re-parents the board under
``/machine/module<N>`` so ``info qom-tree`` shows it where the hardware
puts it.

A topology's catalogue places its own boards: the BaseIO in every Origin
2000 and Onyx2 and the GIGAchannel's cabinet Bridge. ``onyx2-deskside``
and ``onyx2-rack`` also record the KONA pipe's slot
(:ref:`sgi-onyx2-graphics-module`), but that slot starts empty and the
pipe is fitted as a graphics pipe (:ref:`sgi-sn-graphics-pipes`). Every
other XIO slot a topology names is empty, and a board is fitted
there at launch by name::

  -M origin2000 -device sgi-mgras,slot=io3
  -M origin2000 -device sgi-xio-baseio,preset=menet,slot=io5
  -M origin200,modules.0.type=origin200-gigachannel-module,modules.0.at=1 \
      -device sgi-xio-baseio,preset=mscsi,slot=io2

``slot=`` takes the slot's label (``io2`` to ``io12`` on an Origin 2000
module, ``io2`` to ``io6`` in a GIGAchannel cabinet), and the machine
supplies the module, the Crossbow widget and the fabric the board sends
through, the ``sgi-xio-slots`` interface in ``xio-board.h``. It refuses a
slot the topology does not have, one its own board fills, one another
board already holds, and a module the slot is not in. A BaseIO preset
fitted by name takes only ``io1``. ``slot=`` also still takes a Crossbow
widget number with an explicit ``module=`` and ``fabric=``, which the
builder and qtest fixtures use. When that fabric is a slot's own, the
board must name that slot's module and widget. A board fitted at launch
whose one-wire serials are left at the class's shared placeholder takes
serials offset by the slot's position among the machine's XIO slots, so
no two boards fitted this way read the same NIC. The widget alone would
not do, since a module's two Crossbows number their widgets alike (IO5
and IO7 are both widget 14). A board's id must be unique among the
machine's devices.

Every XIO board is named by its slot label. A catalogue board's QOM name
and qdev id, and a launch-fitted board's id unless it is given one, is
``io1``, ``io5`` and so on (``m<N>-io5`` where two modules share the
label; the GIGAchannel's cabinet Bridge is ``io7``, a board id that has
nothing to do with the ``io7`` preset above). Its PCI bus follows
QEMU's child-bus idiom, ``<id>.0``: a card goes into the carrier in IO2
with ``bus=io2.0``, and ``screendump device=io3`` names an SI board in
IO3.

A Crossbow needs every endpoint present at startup attached before its
own realize builds the routes between them, so the builder links the
topology's own boards before realizing each Crossbow. A board fitted at
launch by slot name realizes after that. Its realize claims the empty
slot from the machine, takes the link to that slot's Crossbow port, and
as its last step attaches its widget to the already realized Crossbow,
which brings the link alive. ``origin200`` and ``origin300`` have no
Crossbow on the node. The ``origin200`` node places its one Base I/O
instance directly on its XIO port, and the ``origin300`` node on its
XBridge head, as above.

An Origin 3000 C-brick has no XBridge of its own. How the builder joins
it to an I/O brick's XBridge, which XIO boards it builds at a cabled
port, and the memory-only node and module-owned L1 a CX-brick needs are
on :ref:`sgi-ip35-brick-composition`. The SN0 deskside's per-node slot
codes are on :ref:`sgi-onyx2-node-slot-codes`.

An XIO port is a QOM interface every chip at one end of an XIO link
implements: a Hub's or Bedrock's I/O interface, each Crossbow or XBridge
crossbar port, a Bridge, and a board's own widget
(``include/hw/misc/sgi-xio-port.h``). One link type
(``hw/misc/sgi-xio-link.c``) joins two ports and does nothing but hand
each end the other's faces: the processor face for programmed I/O and
the packet face for widget-originated requests, the latter presented at
every widget number when the peer is a leaf. What the far end does with
the destination widget is the peer's own business: a Crossbow routes by
it, a Bridge or a Hub accepts any. A Bridge sends into its link's
widget-addressed fabric, the destination widget in bits 51:48 and the
48-bit XIO address below.

Migration is supported only between identical builds.

Module power and reset
======================

Each module's system controller switches the module's power and reset.
On SN0 the machine connects each controller's outputs to the module's
parts. :ref:`sgi-ip27-power` describes the domains and what the model
does, and :ref:`sgi-ip27-power-implementation` how the model sequences
a module start, what an off module's peers see, and how power state
migrates. On SN1 the L1 owns power and reset (:doc:`hardware/l1`).

.. _sgi-sn-launch-metadata:

Console, boot disk and netboot
==============================

What a launcher needs to reach a guest. The description names the serial
lines, buses and networks; which of them to use is the launcher's choice.

.. list-table::
   :header-rows: 1

   * - Products
     - Console
     - Disk bus
     - Netboot
     - Default ``-cpu``
   * - ``origin200``, ``origin2000``, ``onyx2``
     - IOC3 serial port A
     - ``scsi.0``
     - IOC3 Ethernet
     - R10000, or R12000 with ``processor=r12000-270mhz-4mb`` on
       ``origin200``
   * - ``origin300`` and its variants, ``fuel``
     - L1
     - ``scsi.0``
     - IOC3 Ethernet
     - R14000
   * - ``octane``, ``octane2``
     - IOC3 serial port A
     - ``scsi``
     - IOC3 Ethernet
     - R10000, R12000
   * - ``origin350``, ``onyx350``, ``tezro``, ``onyx4``
     - L1
     - ``scsi.0``
     - BCM5701 (``onyx350``, ``tezro``), none recorded (``origin350``,
       ``onyx4``)
     - R16000

.. _sgi-sn-launch-console:

Console
-------

IOC3 serial port A is the first IOC3 UART on the console base I/O board. L1
is the L1 system controller's serial line, which the IP35 PROM's console sits
behind: the ``L1`` prompt comes first, and Ctrl-D passes
through it to the PROM. The description marks the line with kind
``console``. That is the port the stock PROM's own monitor uses on the
model; it does not claim which physical connector a user must use.
:ref:`sgi-sn-serial-order` gives the order of the lines.

The stock IP35 PROM keeps its console choice in the boot flash, and a new
machine's flash holds only the PROM image. On the model a Fuel's PROM 6.210
started from such a flash showed its maintenance menu on the L1, with both
IOC3 streams empty, and only ``console ioc3`` moved later boots to IOC3
serial port A. This is not a physical Fuel's factory setting. IOC3 ports A
and B are Serial 1 and 2 on the Fuel's rear panel.

.. _sgi-sn-launch-disk-bus:

Boot disk and netboot
---------------------

``scsi.0`` is the first onboard SCSI controller's bus on every Scalable Node
machine, and ``scsi`` is the Octane's. On the Origin 3200 it is the I-brick's
Fibre Channel loop, which ``scsi-buses`` lists as type ``fc-loop``. Each bus
gives the target the stock PROM boots from as ``boot-target``.

A CD-ROM on the bus reports a vendor and product text that the stock
PROMs and IRIX treat as set out in :ref:`sgi-cdrom-identity`.

The table's netboot column names the device the stock PROM netboots through
on the model. The PROM's "Install System Software"
from a remote directory boots the IRIX miniroot over it; the IRIX 6.5.30
``prom(1M)`` page documents that menu choice and its network source for SGI
PROMs generally.

The identity inputs of an Origin 300, raw chassis, board and SPD EEPROM
records, a brick serial and L1 debug switches, replace synthetic defaults.
The machine's own identity values are marked synthetic and are not taken
from any real machine.

.. _sgi-sn-devices:

Devices
=======

The node ASICs, bridges, controllers and I/O chips this family builds
from have their own pages: :doc:`/system/mips/sgi/hardware/hub`,
:doc:`/system/mips/sgi/hardware/bedrock`,
:doc:`/system/mips/sgi/hardware/bridge`,
:doc:`/system/mips/sgi/hardware/xbow`,
:doc:`/system/mips/sgi/hardware/xbridge`,
:doc:`/system/mips/sgi/hardware/pic`,
:doc:`/system/mips/sgi/hardware/elsc`,
:doc:`/system/mips/sgi/hardware/l1`,
:doc:`/system/mips/sgi/hardware/router`,
:doc:`/system/mips/sgi/hardware/sn1-router`,
:doc:`/system/mips/sgi/hardware/ioc3`,
:doc:`/system/mips/sgi/hardware/ioc4`,
:doc:`/system/mips/sgi/hardware/baseio`,
:doc:`/system/mips/sgi/hardware/qlogic-isp`,
:doc:`/system/mips/sgi/hardware/gigachannel` and
:doc:`/system/mips/sgi/hardware/bricks`.
