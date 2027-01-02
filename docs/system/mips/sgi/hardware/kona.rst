.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-kona:

===============================
InfiniteReality: graphics pipes
===============================

Used in :ref:`sgi-ip27` (Onyx2), :ref:`sgi-ip35` (the Onyx 3400 with
InfiniteReality3 on the ``origin3000`` machine) and :ref:`sgi-ip53` (the
Onyx 350, InfiniteReality3 or InfiniteReality4 at :term:`PIC` widget 10). The Onyx 3000 G-brick holds
InfiniteReality3 and InfiniteReality4 pipes (*established*,
:src:`007-4264-002 pp. 39-43`); it is described on :ref:`sgi-bricks`,
and the Onyx 3400 with InfiniteReality3 builds it
(:ref:`sgi-sn-onyx3400-ir`). The model covers the InfiniteReality2,
InfiniteReality2E and InfiniteReality3 products.

.. seealso::

   Platform pages: :ref:`sgi-ip27`, :ref:`sgi-ip35`, :ref:`sgi-ip53`.

InfiniteReality is the graphics pipe of the Onyx2 deskside and rack. A pipe
is a set of boards: a geometry board whose XIO-to-graphics ASIC (XG) ends
the host path (:src:`007-3454-005 p. 28`, *established*), one, two or four
raster managers each with its texture memory, and a display generator.
Linux and OpenBSD call the widget KONA.

QEMU models the pipe in two parts, both needing the Rust library: a build
without it (``HAVE_SGI_GPU``) has no ``sgi-kona``. The engine, ``subprojects/sgi-engines/crates/sgi-kona`` with its
call contract in ``subprojects/sgi-engines/crates/sgi-engine/include/iris_engine.h``, is the Iris engine
of the same name, built from the pinned iris export (``subprojects/sgi-engines.wrap``), and is the pipe: the register file, the
command framers and token layer, the one-wire chain, the flash, the pipe's
DMA, the raster, texture and pixel operations, and the display tables. The
shell, ``sgi-kona`` in ``hw/misc/sgi-kona.c``, is what the engine does not
have: the :term:`XIO` attach (the aperture, the interrupt packets and the DMA
the engine asks for, all through the fabric), the :term:`Hub` credits, the 60 Hz retrace
the engine's swaps wait on, quiescence at stop, reset and migration, and the
composed frame it hands to the console. An engine fault, a panic or a lost
GPU stops the machine with an error that names the cause. The ``onyx2``
machine fits one at its catalogue slot. On the Origin and Onyx2 machines
``-device sgi-kona`` fits one where the topology's catalogue allows a pipe;
``x-uncatalogued-graphics=on`` lifts the check, which the register-contract
qtests use. No chip revision is modelled: the widget answers revision 0.

No register specification, schematic or capture of the pipe's host
interface is public. The engine is built from what the IP27 :term:`PROM`, the
IO6 PROM, the IRIX 6.5.30 kernel, its X server and OpenGL library, and the
firmware IRIX loads into the pipe send and expect, read as binaries. Most
behaviour below is therefore a *software expectation* or an
*approximation*, and the board identities are *observed* in published
inventories. Facts are rated as described in :ref:`sgi-ratings`. The
engine's drawing is not restated here: its stages are covered by the
engine's own tests, and the evidence they follow is in the reverse-engineering
notes cited under :ref:`sgi-kona-sources`.

.. _sgi-kona-sources:

Sources
=======

- The Onyx2 deskside Owner's Guide, :src:`007-3454-005 p. 28`: the XG
  ASIC on the geometry board as the pipe's :term:`XIO` attachment.
- Published inventories of real pipes, cited as *observed*: an Onyx2
  deskside InfiniteReality2 with ``hinv``, board list and ``gfxinfo -v``
  (:src:`irixnet-post-32192`), the same class of deskside's PROM
  ``hinv -v`` (:src:`nekonomicon-16723250`), a deskside board list
  (:src:`sgistuff-collection-2200`), and an Onyx2 rack InfiniteReality3
  with ``hinv -v -m``, board list and ``gfxinfo -v``
  (:src:`nekonomicon-16285`). No cited capture shows a two-engine GE14-2
  pipe, so the GE14-2 and DG5-2 part numbers the model reports are an
  *approximation*.
- Montrym, Baum, Dignam and Migdal's InfiniteReality paper,
  :src:`montrym-infinitereality-1997`, for the board architecture and the
  colour-index map size.
- The Onyx2 Reality, InfiniteReality and InfiniteReality2 technical report,
  :src:`onyx2-ir2-technical-report-1998`, for the colour and depth widths,
  the depth formats and the 8x8 sub-pixel accuracy (:ref:`sgi-kona-drawing`).
- The kona reverse-engineering notes, :src:`kona 1b52fca6a49f`, for the raster
  stages, the host-interface reset, the register masks and the command table
  (:src:`kona 1b52fca6a49f formats/token/command-table.md`). They read the pipe's controller firmware
  (:src:`kona-arm1-6.5.30 address 0x0c01872c`), its geometry microcode
  (:src:`kona-ge-ucode-6.5.30 address 0x28ac`), the shipped diagnostic
  (:src:`kona-ir-diagnostic-6.5.30 address 0x1013c214`), the pipe driver
  (:src:`kona-pipe-driver-6.5.30 address +0x17b8`) and the textport
  (:src:`kona-textport-6.5.30 address +0x438`) of IRIX 6.5.30m as binaries.
  What a program sends or expects is a *software expectation*, never a
  statement of what the raster chips do. No raster chip has a program, and no
  pixel from a pipe is held.
- The kona notes on the display generator's option boards,
  :src:`kona 9d9f07de12ee devices/dg/gvo-option.md` and
  :src:`kona c0a865dd1090 devices/dg/combination-files.md`, for the GVO
  board: what the shipped X server, display firmware and diagnostic do with
  it. No hardware was used there, so each fact about the board is a
  *software expectation* at most.
- SGI's *InfiniteReality Graphics Upgrade for Onyx*,
  :src:`108-0132-002 p. A-4`, for the flash part's identification codes.
- The IP27 PROM, :src:`ip27-prom-6.156 graphics classifier`, and the IO6
  PROM shipped with IRIX 6.5.30, :src:`io6-prom-6.156 textport`, as
  software expectations: the widget classifier, the textport command
  grammar, the mailbox protocol and the flash header check.
- The IRIX 6.5.30 IP27 kernel, X server, OpenGL library, pipe firmware
  and flash utility, read as binaries, as software expectations: the
  register uses, the command tokens and their word counts, the DMA packet,
  the interrupt handlers and the flash operation.
- Linux ``arch/mips/include/asm/xtalk/xwidget.h`` and OpenBSD
  ``sys/arch/sgi/xbow/xbowdevs``, as software expectations: the widget
  manufacturer and part numbers.


.. _sgi-kona-identity:

Identity and placement
======================

The widget answers manufacturer ``0x2aa`` and part ``0xc102`` in the
generic XIO widget identification register. Linux and OpenBSD name those
numbers KONA, a *software expectation*, and a published PROM inventory of
a real deskside prints ``KONA Graphics Board`` for the pipe
(:src:`nekonomicon-16723250`), *observed*. The
IP27 PROM's classifier gives part ``0xc102`` board type ``0x51`` and the
name ``kona`` and requires bits 2:0 of widget register ``0x64`` to read
zero before it accepts the board
(:src:`ip27-prom-6.156 graphics classifier`), a *software expectation*.
Chassis wiring, widget numbers, board records and the catalogue defaults
are on :ref:`sgi-onyx2` (:ref:`sgi-onyx2-pipe-identity`,
:ref:`sgi-onyx2-one-wire`); the catalogue's pipe options are on
:ref:`sgi-sn-graphics-pipes`.

The one-wire chain carries the geometry board's record and, on a rack,
the Ktown host board's record. Serials and barcodes are marked synthetic
values (``EMUG00``, ``EMUG01``), an *approximation*, unless the machine
gives the geometry board a serial of its own; part numbers, names and
revisions follow the configured product. The chain answers at ``0x98`` and
at ``0x9c`` with one shared state: the PROM reads the first offset and the
kernel the second, a *software expectation*, and that both reach one chain
is *inferred*. The one-wire family code ``0x09`` is a model choice.

The IRIX 6.5.30 kernel classes the pipe at attach by two reads through the
indirect pair at ``0x8003c0`` and ``0x8003d0``: after selector ``0x8800``,
low bits 1 make it an InfiniteReality3 and 2 an InfiniteReality4; after
``0xb00``, bit 10 makes it a Reality. Otherwise ``GE16-`` in the geometry
board's one-wire name makes it an InfiniteReality2E, and its absence an
InfiniteReality2. That is a *software expectation*. The model answers
selector ``0x8800`` with 1 for ``ir3``, 2 for ``ir4`` and 0 otherwise, and
``0xb00`` with 0.


.. _sgi-kona-products:

Products and settings
=====================

The shell hands the engine one configuration: the ``product``, the boards
the machine names, the one-wire parts and serials, the flash and the widget
numbers. The engine builds the pipe whole and refuses what it cannot build
at construction; the shell reports the engine's reason at realize. Each
product is built from a published inventory, and a setting no source gives
is refused.

.. list-table::
   :header-rows: 1

   * - ``product``
     - ``hinv`` name
     - Geometry
     - Raster manager
     - Texture per RM
     - Board set
   * - ``ir2``
     - InfiniteReality2
     - ``ge14-4`` (default) or ``ge14-2``
     - ``rm7``
     - 64 MB
     - 1
   * - ``ir2e``
     - InfiniteReality2E
     - ``ge16-4``
     - ``rm9``
     - 64 MB
     - 4
   * - ``ir3``
     - InfiniteReality3
     - ``ge16-4``
     - ``rm9``
     - 256 MB
     - 5
   * - ``ir4``
     - InfiniteReality4
     - ``ge16-4``
     - ``rm10`` (the RM11 of ``gfxinfo``)
     - 1024 MB
     - 6

The product names follow what IRIX prints, *observed*: a GE14 and RM7
pipe prints InfiniteReality2 on an Onyx2 (:src:`irixnet-post-32192`), a
GE16-4 with 256 MB texture prints InfiniteReality3
(:src:`nekonomicon-16285`), and an Onyx 350 pipe with GE16-4, RM11
and 1024 MB texture prints InfiniteReality4 in the one capture held
(``hinv`` and ``gfxinfo -vv``, *observed*). The board-set numbers are the
classes the IRIX 6.5.30 kernel records for each name, a *software
expectation*.
``ir2e`` combines the rack capture's GE16-4 and
RM9 with 64 MB texture boards. The texture board's part is the RM7
pipe's, an *approximation*: no cited capture shows an RM9-64's boards.
``ir4`` presents the capture's words: the GE16-4 030-1398-002 rev B, RM
030-1651-004 (one-wire name ``RM10``, gfxinfo header ``RM11``), texture
board TM9-1024 030-1650-004, texture code 6 with the raster slot word
``0x03061c04``, the pixel and texture generator words at revisions 0, 3,
3 and 3, and ten image engines to each raster manager where ``ir3`` has
twenty (*observed*). The revision letters of the RM and TM follow the
capture's first boards, which differ between its serials, an
*approximation*. The capture reads Extra-Large, which the budget in
:ref:`sgi-kona-depth` allows for IR4. The capture's DG5-2 carried a TVO
option board, which ``display=dg5-2-tvo`` fits as its box control channel
only (:doc:`vbob-hd-options`). Two names are
refused: ``ir``, since IRIX names no Onyx2 pipe InfiniteReality, and
``reality``, since no capture gives its boards. An ``ir4`` is placed only
where a capture puts one, the Onyx 350, although the InfiniteReality4
addendum (007-4525-001, printed pages 1-4, *established*) covers the Onyx2
deskside and rack, the Onyx 3000 and the Onyx 300 too. With no ``product``
the shell takes ``ir2``, or ``ir2e`` when the geometry board is the GE16-4,
so a pipe is never unconfigured; the machine catalogue sets the product
itself.

.. list-table::
   :header-rows: 1

   * - Setting
     - Values
     - Notes
   * - ``geometry``
     - ``ge14-4`` 030-1129-002 rev F, four engines; ``ge14-2``
       030-1051-002 rev K, two engines; ``ge16-4`` 030-1398-001 rev E,
       four engines; behind a Ktown2 (the IP35 hosts) the part is 030-1398-002
       rev B, as the Onyx 3000 and Onyx 350 captures print it
     - The GE14-4 and GE16-4 parts are *observed*. The GE14-2 part is an
       *approximation*, since no cited capture shows one, and it presents
       the GE14-4's chip words, also an *approximation*. The -002
       variant keeps the rack's trailing board word, where the Onyx 3000
       capture prints a different one on each pipe (*approximation*).
       ``board-part`` names the geometry board by its part number and stands
       for this setting.
   * - ``rm-type``
     - ``rm7`` 030-1054-001 rev G; ``rm9`` 030-1402-001 rev E
     - Fixed by the product; another value is refused. ``ir2e`` presents the
       RM9 and TM7 parts with blank revisions and the InfiniteReality2's chip
       words, an *approximation*.
   * - ``rm-count``
     - 1 (default), 2, 4
     - Four needs a Ktown record: a deskside pipe holds at most two. The
       machine option ``rm-count`` sets the default pipe's count. The Onyx
       3400's default is 2, *inferred*: the one captured Onyx 3000
       inventory (:src:`nekonomicon-16719632`) prints two RM10 boards on
       each IR3 pipe, a different configuration, and no source we hold
       gives an Onyx 3400's shipped count. A pipe ``-device`` takes
       ``rm-count=`` itself.
   * - ``texture-mb``
     - 64 (TM7 030-1053-001 rev F), 256 (030-1588-001), 1024 (TM9-1024
       030-1650-004)
     - Fixed by the product (64 for ``ir2`` and ``ir2e``, 256 for
       ``ir3``, 1024 for ``ir4``); another value is refused. The 256 MB board's name, TM8,
       is *inferred* from the board report's pairing and its revision is
       unknown and left blank.
   * - ``display``
     - ``dg5-8`` 030-1087-001, eight channels; ``dg5-2`` 030-1055-001,
       two channels
     - Default ``dg5-2`` with a Ktown, ``dg5-8`` without. ``dg5-2-gvo``
       is the DG5-2 with the GVO option, 030-1242-001 rev D, and makes the
       pipe's option board (:ref:`the GVO option <sgi-kona-gvo>`).
       ``dg5-2-tvo`` is the DG5-2 with the TVO option, 030-1242-001 rev K,
       and makes the option's box control channel (:doc:`vbob-hd-options`);
       it needs an ``ir3`` or ``ir4`` pipe and has no video out. The
       catalogue offers the values as the ``display`` property of each
       machine that fits a pipe, passed as ``-global sgi-kona.display=``;
       it applies to every pipe fitted, the default pipe included, and a
       pipe slot that does not offer the value refuses it.
   * - ``channels``
     - 0 or the display board's count
     - Any other count is refused.
   * - ``video-sink``
     - the id of a video sink device, such as ``sgi-video-file-sink``
     - The GVO's video out goes to it (:ref:`sgi-video-io`), looked up once
       when the machine is ready. Refused without ``display=dg5-2-gvo``,
       the only pipe with a video out.
   * - ``pixel-depth``
     - unset (the power-up depth), ``small``, ``medium``,
       ``large``, ``extra-large``
     - Refused when the pixel memory at the store's capacity cannot hold it
       (:ref:`sgi-kona-depth`). The catalogue lists ``small`` and ``medium``
       as the ``pixel-depth`` property of each topology that takes a pipe,
       passed as ``-global sgi-kona.pixel-depth=``; it applies to every
       pipe fitted.

The pixel-depth check uses the budget in :ref:`sgi-kona-depth`, at the
store's capacity rather than the live area.

The one-wire chain is configured by three more inputs. ``other-identity-parts``
lists the parts fitted besides the geometry board's by part number. The chain
holds the Ktown of a rack, 030-1067-001 rev F, and no other part: a list of
more than one part, a part the engine does not know, and a repeated part are
each refused. ``ktown2`` marks the Onyx 3400's Ktown2, which allows four raster
managers, and ``geometry-serial`` gives the geometry board's ROM serial in
place of the synthetic one. ``identity-index`` and ``shared-identity-index``
number the pipe's slot and the slot whose Ktown serial a second pipe shares.

Other properties: ``fabric`` and ``fabric-hub-widget`` name the address
space and the one :term:`Hub` widget the pipe's DMA and host writes go to;
the engine follows the widget control register afterwards and tells the
shell each change. ``pi`` names the node whose processor interface counts the
pipe's credits when a store carries no sender (:ref:`sgi-kona-credits`).
``probe-value`` is register ``0x64``. ``drive`` is the 512 KiB flash image
(:ref:`sgi-kona-flash`). ``x-pool-threads`` (default 2, at most 256) is the
tile workers the engine draws on, 0 drawing on the thread of the access, and
``x-pool-tile`` the tile size in pixels (default 32), each a model choice
with no hardware counterpart. ``x-engine-inline`` (default off) runs the
command stream inside each access instead of on the worker, so a test reads
what a store did; it has no hardware counterpart either. The shell turns it
on for an Origin 3000 pipe. ``managed-width`` and
``managed-height`` set the store's capacity, at most 4096 a side and 1280 by
1024 by default. A frame-buffer set-up sets the live area
(:ref:`sgi-kona-depth`).

``-global sgi-kona.x-gpu=on`` turns on host GPU drawing (off by default) on
every fitted pipe. The catalogue names it as the family's ``gpu-property``
but lists no setting for it, since it is rated *model capability, not
hardware*.

With ``x-gpu`` the shared engine draws and composes on the host GPU, built on
the device that exports the shared-memory display's GPU images. A viewer that
accepts them is lent the pipe's picture by the engine's own scan-out drawing
straight into the image, made at the engine's size, with no readback; the
CPU frame (a readback) is made only for a viewer on shared memory, a
screendump or a console. A loss of the shared device from display work also
faults the engine and stops the machine. Setting ``SGI_GPU_SCANOUT_VERIFY``
in the environment makes both frames and compares them when the pipe is
freed.

The ``record`` property is refused: the stream recorder went with the old
device, and the engine's replay tool takes its place.

.. _sgi-kona-register-map:

Register map
============

Offsets are from the widget's 16 MiB XIO window. Registers are 32 bits,
big-endian. Accesses must be 4 or 8 bytes. All offsets come from the IO6
PROM and the IRIX 6.5.30 kernel, X server and firmware loader, each a *software
expectation*; reset values are model choices unless stated, since no
pipe has been read. The interrupt-enable mask and the effect of the reset
strobe are described after the table.

.. sgi-registers: base=0x2000b000000 width=32
   skip=0x24:host-widget,0x64:probe-value,0x8003c0:write-only,0xc00108:write-only
   skiprow="XG map RAM:bulk"
   qemu="-M origin2000,nodes=1,x-uncatalogued-graphics=on -smp 1 -m 64M -device sgi-kona,id=kona0,slot=io4"

.. list-table::
   :header-rows: 1

   * - Offset
     - Name
     - Reset
     - Access
     - Engine behaviour
   * - ``0x000004``
     - Widget identification
     - ``0x0c102555``
     - R
     - Revision 31:28, part 27:12, manufacturer 11:1; bit 0 reads one, a
       model choice.
   * - ``0x000024``
     - Widget control
     - Host widget
     - R/W
     - Stored. Bits 25:22 name the widget the pipe's DMA and interrupt
       packets go to; the reset value is the host widget the machine names.
   * - ``0x000034``, ``0x00003c``
     - Interrupt destination, upper and lower
     - 0
     - R/W
     - Upper bits 19:16 target widget, 15:0 address 47:32; lower is
       address 31:0. See :ref:`sgi-kona-interrupts`.
   * - ``0x00005c``
     - Interrupt vectors
     - 0
     - R/W
     - General vector 7:0, geometry-engine vector 16:9.
   * - ``0x000064``
     - Classification
     - ``probe-value``
     - R
     - Bits 2:0 must be zero to attach; bits 5:3 size the map RAM.
   * - ``0x00007c``
     - Low window word
     - 0
     - R/W
     - Stored. Bit 0 parks returned credits.
   * - ``0x000098``, ``0x00009c``
     - One-wire slot
     - 0
     - R/W
     - Bridge-style bit slot, completes in the write.
   * - ``0x100000``-``0x1fffff``
     - XG map RAM
     - 0
     - R/W
     - 262,144 32-bit entries, all bits stored.
   * - ``0x80007c``
     - DMA FIFO push
     - none
     - W
     - Words for the kernel command framer. Placement is a model choice.
   * - ``0x800208``
     - Command FIFO fill level
     - 0
     - R
     - Words the framers hold and queued packets not yet consumed, shifted
       left one, mask ``0x7fe``.
   * - ``0x800210``
     - Command FIFO high-water mark
     - 0
     - R/W
     - Stored; the kernel writes ``0x700``. No effect.
   * - ``0x800220``
     - Interrupt information
     - 0
     - R/W
     - Stored; the kernel sets bit 15, the global interrupt enable.
   * - ``0x800230``
     - Interrupt enable
     - 0
     - R/W
     - Stored under mask ``0xfff`` and read back. Enables the video and
       low-water causes.
   * - ``0x800238``
     - Interrupt cause
     - 0
     - R/W1C
     - Low-water bit 1, video 3, mailbox 4, geometry engine 5, fatal 8.
   * - ``0x800240``
     - Mailbox
     - 0
     - R/W
     - Head of a five-word reply queue; any write advances it.
   * - ``0x800248``
     - Retrace tag
     - 0
     - R
     - Payload of the last ``0x1e7`` token the pipe performed (the retrace
       sequence register).
   * - ``0x800300``
     - Reset strobe
     - 0
     - R/W
     - Stored. Bit 0 set resets four registers; see :ref:`sgi-kona-reset`.
   * - ``0x800308``
     - Internal port enable
     - 0
     - R/W
     - Stored.
   * - ``0x800328``, ``0x8003b0``
     - Loader words
     - 0
     - R/W
     - Stored and traced; the loader writes 1 and 5.
   * - ``0x800228``
     - Interrupt acknowledge
     - n/a
     - W
     - Accepted and dropped; reads log ``LOG_UNIMP``.
   * - ``0x8003a8``
     - Pipe status
     - 0
     - R/W
     - Bit 2 (active) reads set while work waits or runs, and stays set
       after a consumed command word until a write with bit 2 clears it.
       Bits 0, 1 and 3 read zero.
   * - ``0x8003c0``, ``0x8003d0``
     - Indirect selector and data
     - 0
     - W, R/W
     - Cursor selectors ``0x100``-``0x103``; class reads ``0x8800``,
       ``0xb00``.
   * - ``0x8003e8``
     - Internal address
     - 0
     - R/W
     - Selects a word of the pipe's internal address space.
   * - ``0x8003f0``
     - Internal data
     - none
     - R/W
     - Reads or writes the selected word; does not advance.
   * - ``0x8003f8``
     - Internal write and advance
     - none
     - W
     - Writes the selected word and adds 4 to the address.
   * - ``0xc00108``
     - Bracket
     - 0
     - W
     - Bit 17 force, bit 16 privileged. See :ref:`sgi-kona-commands`.
   * - ``0xc10000``-``0xc13fff``
     - Command page
     - none
     - W
     - Every command word. See :ref:`sgi-kona-commands`.

Any other offset reads zero and drops writes; the engine's dropped and
refused accesses reach the QEMU log under ``-d unimp,guest_errors``.
Accessing the interrupt-cause register drains queued completion reasons: when
the worker has run every store the access posts the next waiting reason before
it answers, waiting for the worker to end its run if it must, and otherwise the
worker posts it a moment after, an *approximation* of the timing, which no
source gives.

The widget control register's bits 25:22 give the widget a pipe's DMA and
interrupt packets go to (*software expectation*, from the pipe-manager
tool's field table, :src:`kona 1b52fca6a49f devices/xg/README.md`); its
reset value is a model choice.

The host-interface register table of the IRIX 6.5.30 pipe-manager tool
gives the interrupt-enable register the mask ``0xfff`` and the tool reads it
into its dump, so a shipped program reads a 12-bit enable field (*software
expectation*, :src:`kona 1b52fca6a49f software/diags/kpm/hip_registers.tsv`
and ``devices/hip/HIP.h``). The kernel only writes it, and nothing shows that
the value read is the value written, so that it reads back what was written
is *inferred*. The model stores the masked value and reads it back, an
*approximation*.

8-byte accesses
---------------

An 8-byte store at the command page's offset 0 carries two data words,
high word first, which is how the X server's bulk data helpers store
pairs, a *software expectation*; that the pipe takes them as two words is
*inferred*. The shell passes the access width through to the engine, which
takes a doubleword at the command page whole and splits one to any other
register into two words at the offset and four above it, high word first, an
*approximation*.

Internal address space
----------------------

The selector, data and advancing-write registers reach a 32-bit address
space inside the pipe. The PROM and the kernel read the flash header
through it, and the IRIX firmware loader writes the pipe's controller
firmware through it, a *software expectation*. The engine backs three
ranges, an *approximation* for each:

- ``0x800000``-``0x87ffff``: the 512 KiB flash (:ref:`sgi-kona-flash`),
  read big-endian. Host writes are dropped.
- ``0x0``-``0x2b`` and ``0x4000000``-``0x414e62f``: the controller's reset
  code, image and geometry microcode as the loader writes them. Stored,
  never executed.
- ``0x200050``: the load control word. The loader writes 1 before its
  first data word and 0 after its last.

Other internal addresses read zero and drop writes.
Whether the data register advances on hardware is *unknown*: every reader
selects a new address first. The advancing write is what the loader relies on, a
*software expectation*.

XG map RAM
----------

The kernel fills the map RAM with one entry per 16 KiB device page and at
attach writes ``0x10000000 | i`` to each entry and requires the read-back
to match, a *software expectation*. Bits 5:3 of register ``0x64`` give the
entry count, ``N << 15`` with 0 meaning 8; the default ``probe-value`` of 0
selects the full 262,144. An entry the kernel's page mapper writes has
bits 31:28 = 2 and a 4 KiB frame number in 27:0; the model translates
device addresses only through entries of that form. Entry width and reset
contents are *unknown*; storing 32 bits and clearing to zero are
each an *approximation*. An access past the selected count is dropped.


.. _sgi-kona-commands:

Command page and grammars
=========================

Every command reaches the pipe as 32-bit words on the command page at
``0xc10000``. Four senders share the page, each with its own grammar, each
a *software expectation* read from the senders:

- The IO6 PROM's textport: a sync word 1, then a command and its
  arguments (:ref:`sgi-kona-textport`).
- The kernel: a 9-bit token and a fixed word count, bracketed by the
  bracket register.
- The X server: tokens ``0x128``-``0x161`` and ``0x1a6``, written as
  plain words without a bracket.
- The OpenGL library: 16-bit GL selectors with their arguments, written
  through its user mapping without a bracket.

A store at page offset 0 or ``0xc`` is a plain word: the next argument of
an open command, or else a new token. A store at ``0xc + 0x20 * t`` opens
token ``t`` with the stored value as its first argument, the form an
alternative X server module uses. These decode rules are *inferred* from
the stores the senders make; what the low address bits do on hardware is
*unknown*. The engine frames a command by its word count, and a command left
part-way is carried through a migration (:ref:`sgi-kona-migration`).

The kernel writes ``0x30000`` to the bracket register before a packet's
token, ``0x10000`` before its arguments and 0 after, a *software
expectation*. The engine reads bit 17 as force: an open kernel command is
abandoned, and an open user command is set aside until the kernel packet
ends. Bit 16 marks the following words as a kernel command's. Both readings
are *inferred* from the register table in the IRIX 6.5.30 pipe-manager
tool, read as a binary.

How the pipe tells the textport and GL grammars apart is *unknown*: GL
selectors 1 to ``0xa`` and ``0xc`` share the textport's numbers. The
engine decides by whether a GL context is active, an *approximation* that
misreads a buffer configuration whose first word is a textport command
number. Words that fit no grammar are dropped.

.. _sgi-kona-textport:

Textport commands
-----------------

Each command follows sync word 1. Counts and meanings are the IO6 PROM's
(:src:`io6-prom-6.156 textport`), each a *software expectation*, except where
noted.

.. list-table::
   :header-rows: 1

   * - Command
     - Words
     - Meaning
   * - 1
     - 1
     - Mode value
   * - 2
     - 1
     - Select colour-map entry
   * - 3
     - 4
     - Load colour-map entry: index, then red, green and blue times 4
   * - 4
     - 2
     - Raster position
   * - 5
     - 4
     - Filled rectangle, inclusive
   * - 6
     - 2
     - Point
   * - 7
     - 2
     - Pointer position
   * - 8
     - 2
     - Screen size
   * - 9
     - 1
     - Sync probe: the pipe answers on the mailbox with ``0x1234abcd``
   * - ``0xa``
     - 6 halfwords, then bits
     - Bitmap: width, height, x and y origin, x and y advance, then
       1 bit per pixel
   * - ``0xc``
     - 1
     - Graphics information: the pipe answers on the mailbox with five
       words, 0, 0, 0, 1280, 1024

That commands 2 and 3 carry an index and pre-scaled components, and the
bitmap header's field order, are the engine's reading of the IO6 PROM's
command sends, an *approximation*: no specification states them. The PROM
reads graphics-information words 3 and 4 as width and height, and falls
back to 1280x1024 when they are negative, a *software expectation*; the
other three words are zero, an *approximation*. The PROM waits for the
credit register to read zero before each command, up to 5,000 reads, a
*software expectation*. The engine draws commands 2 to 6 and ``0xa`` into
the colour plane. The PROM menu replay checks the frame pixel for pixel
against a recording of the old model's menu, so it pins the engine and is no
evidence of the hardware.

Kernel commands
---------------

The tokens the IRIX 6.5.30 kernel and its graphics initialiser send, with
the words after the token, are each a *software expectation*. What the pipe
does with each is *unknown*; the engine's reading is listed.

.. list-table::
   :header-rows: 1

   * - Token
     - Words
     - Engine reading
   * - ``0x1f1``
     - 3
     - Registers the reason page (:ref:`sgi-kona-interrupts`).
   * - ``0x1f2``
     - 3
     - Registers the return page answers go to.
   * - ``0x1f8``, ``0x1dd``
     - 1
     - Posts the word as a completion reason.
   * - ``0x1e9``
     - 1
     - Answers the configuration request (:ref:`sgi-kona-config`).
   * - ``0x1ec``
     - 1, then the operation's words
     - Flash operation (:ref:`sgi-kona-flash`).
   * - ``0x1fd``, ``0x1f9``
     - 3, 4
     - Make a context current, fresh or restored.
   * - ``0x1fc``
     - 1
     - Switch the current context out: write its save area, then post
       reason ``0x101``.
   * - ``0x1f3``, ``0x1ee``
     - 11, 3
     - Place the current context's GL window.
   * - ``0x1e7``
     - 1
     - Retrace sequence number: the pipe sets the retrace tag to the payload
       when it performs the token. Privileged.
   * - ``0x1e6``
     - 3
     - Buffer swap; with window 0, load a display ID's mode byte.
   * - ``0x1eb``, ``0x1c8``, ``0x1ed``
     - 6, 2, 3
     - DMA packet, list-write record, DMA pool (:ref:`sgi-kona-dma`).
   * - ``0x1f5``, ``0x1f6``
     - 6, 2
     - Read-DMA bracket for pixel and select-mode returns.
   * - ``0x1e4``, ``0x1e1``, ``0x172``
     - 4, 4, 1
     - Pipe-memory pool packets.
   * - ``0x1e3``, ``0x1e2``
     - 8, 6 and data
     - Pool swap-out and swap-in. Swap-out posts reason ``0x102``.
   * - ``0x1df``, ``0x1de``
     - 1, 0
     - Suspend, posting reason ``0x104`` with no reply words; resume.

The save area a deactivate writes is in guest memory, at the page the
``0x1fd`` that made the context current named, either a host physical page
(bit 28 of the page word) or a device address translated through the map
RAM. The engine writes it through the shell's bus before it posts reason
``0x101``, and a deactivate with no context current writes nothing but
still posts the reason, since the kernel's context switch sleeps until it
arrives, an *approximation*: the words' layout is the engine's own, and no
capture shows the pipe's.

X server and GL commands
------------------------

The X server's tokens cover graphics-context and clip loads, colour-map,
gamma and cursor loads, display-ID maps, pixel setup, write, read, copy
and finish, stipples, points, lines, segments, spans, boxes and
rectangles. The OpenGL library's selectors cover state, vertices,
textures, images, bitmaps, display lists and queries. Word counts come from
the senders' send sites, each a *software expectation*. The engine draws
both with its own rules, each an *approximation*: how a real pipe renders is
out of scope of this page and *unknown*, and the evidence the rules follow
is in the reverse-engineering notes cited under :ref:`sgi-kona-sources`.

.. _sgi-kona-queries:

Queries
~~~~~~~

A query asks the pipe a question and waits on the return page. The firmware
maps a query name onto its row, opens a read-back, sends the reply and closes
the read-back (*software expectation*, :src:`kona-arm1-6.5.30 address 0x0c038058`).
Whether an unanswered query hangs the client is *unknown*. The engine answers
every query token it frames. Where it keeps no value for what is asked, it
replies with an empty reply or with zeros and counts the answer, an
*approximation* that keeps the client from waiting for ever. The engine
answers a pixel-map read of any range, up to 512 entries and zeros past the
table's end, an *approximation*.

The generic state query ``0x4c`` takes one word, the parameter name. The
firmware maps the name onto a row of a query table at 0x0404ebe4, one
descriptor per GL query enum, each giving a value count and a kind
(*software expectation*, :src:`kona-arm1-6.5.30 address 0x0404ebe4`). How
many names a reply covers and each name's reply length in words are
*unknown*.

A name with no row, such as ``0xb14``, gets an invalid-enumerant error
(*software expectation*, :src:`kona-arm1-6.5.30 address 0x0c038058`). Whether
the current colour, ``0xb00``, has a row is *unknown*. For a name the engine
keeps state for, it replies from the context in the type the client reads.
For any other name it replies with zeros, an *approximation* whose length the
page does not give.

The current-value query ``0x3b`` is answered by the firmware's handler, which
reads the current attributes back from the engines and writes the code 0xd
(*software expectation*, :src:`kona-arm1-6.5.30 address 0x0c038460`). The field
layout of that reply, including its edge flag, is *unknown*. The engine
writes 1.0 and 0.0 for the edge flag, an *approximation*.

The raster-position query ``0x3d`` is answered by the firmware's raster-state
handler, which writes the count 0xf, fifteen words (*software expectation*,
:src:`kona-arm1-6.5.30 address 0x0c0384c4`). The field layout of that reply,
and whether its valid flag is an integer or a float, is *unknown*. The engine
writes the integer 1 or 0 for the valid flag, an *approximation*.

The light-attribute query ``0x10b`` has no handler entry in the firmware notes
that I could locate, so whether the pipe answers it, and what it sends, is
*unknown*. The engine's selector table gives the token no word count, so the
engine neither frames it nor posts a reply, an *approximation*. A captured
context-copy exchange would settle it.

The push-attributes token ``0xc9`` takes one payload word, the attribute mask
(*software expectation*, :src:`kona-arm1-6.5.30 address 0x0c039c80`). The
handler copies the attribute groups the mask selects onto a stack of depth 16
and sends the read-back start and finish around that work. It copies 19
groups; which mask bits select them is *unknown*, so whether bits ``0x10000``
and ``0x20000`` do anything is *unknown*. A push onto a full stack calls the
stack-overflow error setter and does not grow the stack (same address,
*software expectation*).

The pop-attributes token ``0xc8`` discards its payload word. For each group in
the saved mask the firmware copies the values back and calls that group's
restore routine, which resends them to the engines; a pop of an empty stack
calls the stack-underflow error setter (:re:`kona
software/ucode/arm1_functions.md#state-shadow-initialisation-push-and-pop
@efbb0c01aba0; software expectation; software`).

The engine completes every push with a count of 0 and no reply words, even for
a mask whose groups the pipe would read back, and counts those pushes, an
*approximation*. The engine's stack holds 16 entries, the least OpenGL allows,
and a pop posts nothing. It reads the mask with OpenGL's attribute bits, which
is *inferred*. Under ``GL_LINE_BIT`` a pop restores the line stipple enable,
pattern and repeat, the line width and the line smooth enable, and under
``GL_ENABLE_BIT`` the stipple and smooth enables only. It restores no other
attribute group, an *approximation*. A pop of an empty stack sets the GL error
to stack underflow, 0x504 (*software expectation*, :src:`kona-arm1-6.5.30
address 0x0c03a8dc`), unless an earlier error is still held.

The restart token ``0x1bc`` takes a payload word whose meaning is *unknown*. If
the select-feedback flag is set, the firmware reloads the five words saved by
the start token and rewrites the pixel read-back registers 0x450 to 0x456 from
them; otherwise it writes nothing (*software expectation*,
:src:`kona-arm1-6.5.30 address 0x0c022b8c`). The engine frames the word and
changes nothing, because its select and feedback passes have no output channel
to reprogram, an *approximation*.

.. _sgi-kona-window-id:

Window-id ownership
~~~~~~~~~~~~~~~~~~~

The window and clip set-up request ``0x1f3`` carries eleven payload words,
among them the window id (*software expectation*, :src:`kona-arm1-6.5.30 address 0x0c018168`).
The handler reads the window id and programs three raster registers.
Whether another of the words is an obscured flag is *unknown*, and so is how
the id and the other words are packed into those registers, including the
test enable, the reference and mask fields and the popup and overlay id ranges.

The compared value, the bit positions it is tested at and the polarity of the
test all follow from that packing, so they are *unknown* too. The engine tests
only when that flag word is nonzero, an *approximation*.

The engine sets bit 11 of the compared value for a pixel whose group field is
all ones, so a popup window and an overlay window of group 31 own the same
pixels, an *approximation*. How the pipe compares popups is *unknown*. A
capture of a popup validated through the clip path would settle it.

.. _sgi-kona-setup-rounding:

Set-up rounding
~~~~~~~~~~~~~~~

The geometry engine places window coordinates on a 12.8 fixed-point grid
by a single-precision subtract of 49152.0 (*inferred*, the constant staged by
the viewport routine, :src:`kona-ge-ucode-6.5.30 address 0xf423`). Within 16384 pixels of the origin the result lies where one
single-precision step is 1/256, so the subtract puts the position on the
1/256 grid (*inferred*). Whether that subtract rounds a tie to even or
truncates is *unknown*. The engine rounds each vertex the GL path builds to
the nearest 1/256, ties to even, an *approximation*. Set-up
then snaps each vertex to the 1/8-pixel grid, nearest with ties up, on the
published 8 x 8 sub-pixel accuracy (:src:`onyx2-ir2-technical-report-1998`);
the tie direction is an *approximation*. The tie rule for pixel centres on
an edge, and the sample point, are an *approximation* too. A capture of a
triangle with a vertex half way between two grid steps would settle the
first.

.. _sgi-kona-reads:

Pixel and texel reads
~~~~~~~~~~~~~~~~~~~~~

The OpenGL library's ReadPixels is a seven-word command: the window
position, the width and height, the format, the type and the low bits that
give the destination's byte offset in a word. The answer goes to the return
page: the pixels from offset 8, then a nonzero word 0, which the client
polls with no timeout, so an unanswered read hangs the client (*software
expectation*, :src:`kona 1b52fca6a49f formats/token/command-table.md`). A
texel read, ``0x52``, answers the same way, bare when the answer fits 16368
bytes and bracketed by ``0x1f5`` and ``0x1f6`` when it does not (*software
expectation*, same table); a bracketed read completes by output DMA.

The engine answers a pixel read it will not build with the return page zeroed
from offset 8 to its end, a texel read with 16368 bytes zeroed, and then the
ready word, word 1 keeping what it held, so the client draws black rather than hanging, an *approximation*: what the
pipe does with such a read is *unknown*. The refused reads are a format or
type outside the tables, a reply longer than the page, an empty, negative or
oversized rectangle, a colour-index read in a window of colours, which has
no indices to read, and low bits above 3. A read with no return page registered posts nothing.
A read that crosses the window's edge is answered, not refused: it returns
the pixels inside the window and zeros outside it, an *approximation* that
follows the engine's documented capture; no recording shows what the pipe
does past the edge. A DrawPixels or bitmap header whose size cannot be held is
refused before the engine reserves anything from it, so no header the guest
sends makes the emulator allocate from its size (a qtest sends a height of
``0xffffffff``).

Histogram and minmax
~~~~~~~~~~~~~~~~~~~~

Histogram sizes are 256, 1024 and 4096, with 16-byte bins (*established*). A
reply of 4093 words or more goes through the driver's own request
(*established*). The minmax seeds are 1.0 and 0.0 (*established*). The reply
order, bins in turn with the channels interleaved, and which minmax group
holds the minima are *inferred*. The counts read zero, since pixel transfers
do not tally (*approximation*).

.. _sgi-kona-config:

Configuration answer
====================

The graphics initialiser sends ``0x1e9`` and reads ``0x778`` bytes from
return page offset 8, which the kernel keeps as the pipe's board
information; every later process reads it from there, a *software
expectation*. The engine writes the block, then a nonzero word 0, which is
the only thing the waiting process polls. Every field is a 32-bit
big-endian word, an *approximation*: the readers' widths do not settle it.

For a configured pipe the block carries the board set, engine and
raster-manager counts, ``4MB external`` FIFO memory, the display channel count
at ``0x14`` and ``0x44``, the video option code, external gamma, a presence
word and texture size code per raster manager, the active engine mask, 1280 and
1024 at ``0x84`` and ``0x88``, the pixel depth at ``0x8c``. For a configured
pipe the block also carries the chip identity words ``gfxinfo -v`` prints, and
a ``0x4c``-byte identity record for each raster manager, texture board, display
board and option. The chip identity words are those of the captured pipes
(:src:`irixnet-post-32192`, :src:`nekonomicon-16285`), *observed*; the words
that differ between captures follow the geometry board, one *inferred* and one
an *approximation*. Record serials are synthetic. The geometry and Ktown
records stay zero: the kernel keeps its own one-wire reading of them.

The video option code at ``0x18`` is bits 21 to 19 of the display identity word
(3 for a TVO, 6 for a GVO, 7 for none), ``0x4c`` is the option kind the
display firmware derives from it (2, 3 or 0) and ``0x48`` holds the identity
word's bits 4 to 1; the graphics information tool prints its option line from
``0x00`` and ``0x18``. These are a *software expectation* of the shipped
display firmware and tool. What reads ``0x48`` is *unknown*.

Four pipe-memory pool descriptors follow at ``0x90 + 0x1c * class``:
co-processor, display lists (15 MiB), geometry engines and texture. Their
words are model choices within the kernel's checks, an *approximation*;
the texture class follows ``texture-mb`` and the geometry class's copy
count the engine count.


.. _sgi-kona-depth:

Pixel depth and colour
======================

An area's width rounds up to a multiple of 160 and its height up to a
multiple of 8, with 16-bit fields and no upper clamp (*established*).

Pixel memory is a budget in words a pixel: the raster managers times
5 times 2^22, over the allocated area, on IR2 and IR3 (*established*). The
per-manager constant is driver arithmetic, a *software expectation*. The
budget counts 32-bit words (*inferred*). IR4 divides first: the managers
times 2^23 over the area, times 80 (*inferred*). Small, Medium, Large and
Extra-Large need 8, 16, 32 and 64 words (*established*).

The IR3 budget at each area, by raster managers:

.. list-table::
   :header-rows: 1

   * - Area
     - One manager
     - Two managers
     - Four managers
   * - 1280x1024
     - Medium
     - Large
     - Extra-Large
   * - 1920x1200
     - Small
     - Medium
     - Large
   * - 2048x1120 (allocated 2080x1120)
     - Small
     - Medium
     - Large

On IR4, Extra-Large at every one of these areas.

The frame-buffer set-up is display request 8. It sets the live area and the
depth. The area is rounded as above and must lie within the store,
``managed-width`` by ``managed-height``; an area the store does not hold is
refused with the error flag.

The pipe powers up at 1280 by 1024. Channel 0 showing that area at reset is
*established*; taking it as the power-up area is *inferred*.

The depth word of request 8 is a code from 0 to 3, which names a depth; a
depth the budget does not hold raises the error flag. The value -1 takes
Medium where the budget holds it and Small otherwise (*inferred*, from the
deskside capture, which reads Medium at one and two raster managers at 1280
by 1024). Any other value takes the deepest depth that fits (*inferred*).

The configuration block's depth word (``0x8c``) holds the depth the last
set-up left. Before any set-up it holds the -1 result (*inferred*) or the
``pixel-depth`` property when one is given; the property must fit the store.

Colour and visuals
------------------

A 12-bit buffer takes 48 bits, 1.5 words (*established*). The bit order is
big-endian with red first and the buffers end to end (*inferred*). A 13-bit
component converts to 12 bits by rounding to nearest (*approximation*).

A window with 12-bit colour is drawn and shown at 12 bits on the CPU arm. X
sees the top 8 bits of each component on these visuals (*established*; why
is *unknown*).

The visuals come in three tables, of 105, 133 and 126 visuals, and Large and
Extra-Large share one table (*established*). The 12/12/12/12 double-buffered
visual with accumulation and stencil (depth 32, stencil 8, accumulation 32)
first appears at Medium. Small has only the single-buffered visual
(*established*).

A buffer configuration lays a window's planes out in a pixel's words in this
order: colour buffers, depth, stencil, multisample colour, accumulation,
auxiliary (*software expectation*: :src:`kona-arm1-6.5.30 address 0x0c0131a0`
lists them so and gives auxiliary no base field). The firmware also uses
auxiliary banks for reads, copies and draw-buffer selection (*software
expectation*, same source), so the limit below matters to a guest that reads
or copies one. The size of an auxiliary buffer is *unknown*. The model gives
each auxiliary buffer the words of one more colour buffer at the window's
colour size: one word, or at 12-bit colour one and a half rounded up
(*approximation*). The model never reads or writes those words. They count
against the words a pixel gets, so a configuration that does not fit is
refused as over budget.

To check the size, take the words the model gives each Medium row, add one
auxiliary buffer's words for that row's colour size (two at 12 bits, one
otherwise), and confirm that no row the X server offers exceeds 16 words.
This only tests that the size does not push an offered row over budget; it
does not establish the size. This check has not been run.


.. _sgi-kona-flash:

Flash EEPROM operation
======================

The pipe keeps a 512 KiB flash: the controller's boot image from offset 0,
a video format combination at ``0x20000`` behind the marker
``0xfacefeed`` and its word count, and a twelve-word header at
``0x7ff00``. The PROM and the kernel read the header through the internal
port at ``0x87ff00`` and accept header word 7 only as 2, a *software
expectation*. The size is *inferred* from the erase length and the
header's place.

The IRIX flash utility sends ``0x1ec`` and an operation number, and the
pipe's firmware answers. The operations are read from that firmware, a
*software expectation*:

.. list-table::
   :header-rows: 1

   * - Op
     - Words after the number
     - Effect
     - Reply
   * - 1, write
     - type; offset if type 0; count; at least one data word
     - Type 0 at the offset, type 1 at ``0x20000`` with marker and count,
       type 2 at the header
     - 1 on success, 0 on failure
   * - 2, read
     - byte offset, byte length
     - Copies whole words from the offset rounded down
     - The words
   * - 3, reply buffer
     - page word, offset word, length
     - Sets the reply buffer, the same place ``0x1f2`` sets
     - None
   * - 4, check
     - one unused word
     - Transaction-bus loopback
     - 1
   * - 5, identify
     - one unused word
     - Reads the part's identification
     - ``0x1fc40000``
   * - 6, erase combination
     - none
     - Zeroes the four marker bytes
     - None

A reply writes the word count at reply-buffer word 1 and the words after
it, then 1 in word 0. A write longer than ``0x7ffb`` words fails before its
data, and an unknown type takes its data and stores nothing; both
answer 0. A read whose length is not whole
words or does not fit the 16 KiB buffer answers nothing.
Bytes past 512 KiB are dropped on write and read as zero.

The identification word's first two bytes are the manufacturer and device
codes printed in :src:`108-0132-002 p. A-4`, an example rather than a
capture; the other two bytes are *unknown* and answer zero. The check
always passes and every reply is posted at once, each an *approximation*. No
factory image has been captured, so the flash starts zero with header
word 7 set to 2, an *approximation*. The flash keeps its contents across
reset and migration. With a ``drive`` property, or the machine's
``<slot>-kona-flash`` store (:ref:`sgi-sn-firmware-supply`), the shell
reads a 512 KiB image at realize, hands it to the engine as the flash and
writes every range the pipe programs through to it. The worker only queues
a range: the shell writes it at its next pump, at a save, and when the
device goes away, so a stored video combination is kept for a later run; at the
next graphics initialization the pipe runs the combination stored at
``0x20000``.


.. _sgi-kona-credits:

Credits and flow control
========================

The IRIX kernel charges one graphics credit in the storing processor's
interface for each uncached store into the pipe's graphics page, and waits
for the count to return to its total before it attaches the next process,
a *software expectation*. The pipe returns the credits as responses to the
stores, *inferred*: the XG holds a response transaction number that every
attach writes, and the credits return through the crosstalk link
(:src:`kona 1b52fca6a49f devices/xg/README.md`). Each credit goes to the
Hub whose store earned it, a *software expectation*: a processor's count
returns to its total only if the credits of its stores reach the Hub that
sent them, whose map names that processor's slot (:ref:`sgi-hub-graphics`).
The shell names the Hub of each store to the engine by a number it assigns
in order of first use, and the engine returns the credits tagged with that
number, which the shell turns back into the Hub; a store with no sender, a
qtest's, is not charged and settles to the ``pi`` link. The shell tells
that Hub the credit is owed when it is charged and repays it when the
engine returns it, so a Hub that has its map entry rewritten meanwhile
settles it, an *approximation* rated on the Hub page
(:ref:`sgi-hub-graphics`); a board reset cancels what is owed.

The engine keeps the credits it holds per Hub and returns one per charged
store once the words the store carried are taken: at once for a word a framer
consumed, and with the packet's last word for one a framer still holds, each
to the Hub of the store that earned it even when a store of another Hub
completes the packet. An 8-byte store earns one credit. Words a display list
fetches from memory earn none. The driver's count is satisfied by returning
a credit per word or per packet, so the timing is the model's choice, an
*approximation*.

While bit 0 of the low window word is set, returned credits are held and
go back when the kernel clears it, to the Hub that earned each, not to the
Hub of the store that clears it. The kernel parks the target this way
when it switches a graphics thread out, a *software expectation*. Which
Hub the pipe gives a parked credit is *unknown*; the model's rule, the Hub
that earned it, is *inferred* from the driver's count.

The register at ``0x800208`` is the command FIFO's fill level in the
pipe-manager tool's table, in bits 10:1 (:src:`kona 1b52fca6a49f
software/diags/kpm/hip_registers.tsv`, *software expectation*). The engine
reads it as the words the framers hold and the words of framed packets not
yet consumed, shifted left one and saturating at ``0x7fe``. The PROM waits for
it to read zero before each textport command, and the kernel's flow control
acts when it finds the level above ``0x300`` entries (*software
expectation*); that the field counts held words is *inferred*. While
display-list work is pending the register reads ``0x7fe``, full, an
*approximation*: the kernel's flow-control handler then enables the
low-water cause and sleeps.

A display list a processor invokes runs on the engine's worker thread (inside
the access with ``x-engine-inline``), so the store returns while the pipe
still has work. The worker's DMA reaches RAM only, so a pipe whose host
memory the fabric reaches through device callbacks, the Origin 3000's
:term:`Bedrock` inbound window, runs its stream inside the access and reads
``x-engine-inline`` as on, a model choice. The shell takes the credits and
interrupts the worker raises
at its next access or at its bottom half, whichever is first. Command-stream
stores queue behind the work, up to 65,536 stores, after which the next
waits. A charged store also waits while the worker holds 32 stores not yet
run: their credits go back only as the stores run, and more could take
IRIX's count of 101 credits past zero (a *software expectation*, with its
bias of 68). The pipe's FIFO depth, and when it returns a credit, are
*unknown*; the model's 32 is an *approximation*. While the worker has
work, the interrupt cause, interrupt enable, mailbox, retrace tag,
identification, low window word and activity reads act at once, and so
does a credit read that finds nothing queued (see below);
every other access waits for the work to finish. Which registers a busy
pipe serves is *inferred* from the kernel's use. An access that waits sleeps in
the engine for 100 microseconds at a time with the big lock held, then lets it
go for up to 2 milliseconds before it looks again, and if the engine raises no
event for 30 seconds the shell stops the machine with an error that names the
cause. How long the worker takes to run a store is the model's, not the
pipe's, so the time the credit level takes to fall to zero is an *approximation*.
The PROM gives up on a level that stays up for 5,000 reads (*software
expectation*), so a credit read that finds stores queued runs up to 16 of them
on the reading thread before it answers, when the pipe is free. A full queue of
65,536 stores is then down in 4,096 reads, as long as each read finds the pipe
free. The count of 16 is a model choice, an *approximation*. This covers a
worker the host has not yet scheduled, not one it has descheduled while it
holds the pipe. ``x-engine-inline`` is exempt: its stream runs in the shell's
pump. A 64-bit read over the level waits for the stream like a read of any
register the stream owns, and runs nothing.

.. _sgi-kona-interrupts:

Interrupts and completions
==========================

The kernel programs one destination and three vectors, writing the vector
register as ``0x20000 | xg << 18 | ge << 9 | general``, a *software
expectation*. The engine builds a vector's packet and the shell sends it
as an assert-only XIO interrupt write to the programmed destination, in the
generic widget layout taken from the IMPACT model, *inferred*. With no
destination programmed nothing is sent. The XG vector is stored and never
sent.

The general vector carries the cause bits:

- Mailbox, bit 4: set when a reply or completion word is queued. A
  write-1-to-clear that leaves another word queued sets it again at once.
  Clearing it also consumes an unread completion word at the queue's head,
  since the kernel's DMA wait reads the mailbox once and writes nothing
  back, a *software expectation*.
- Video, bit 3: set at every retrace, whether or not a ``0x1e7`` token was
  performed in it; the vector is sent only while the enable register has
  bit 3 set; the kernel's mask, ``0xf7c``, has it, and it relies on the
  interrupt arriving every retrace (*software expectation*; the 60 Hz rate
  is an *approximation*, below).
  That a real pipe raises it at every field of an interlaced format is
  *inferred*: the video-sync counter in the OpenGL manual increments on
  each vertical retrace, and at the field rate on an interlaced monitor
  (:src:`007-2392-003 p. 288`).
  On head 0 the model raises it once a frame, not a field, for a
  field-sequential format (head 0's retrace, below), an *approximation*.
  The kernel reads the retrace tag inside this interrupt, compares it with
  each waiting swap's tag as unsigned numbers and retires every swap at or
  below it, several per interrupt (*software expectation*). The retrace is
  the only thing that raises the cause: a ``0x1e7`` raises no interrupt of
  its own, and no interrupt says a swap is done (*established*; the model
  adds none; :src:`kona bdf9bc6d`).
- Fatal, bit 8: the model never sets it. On a failed host DMA it sets no
  cause bit and sends no vector, and only withholds the completion and logs
  the failure, an *approximation*. No named host-interface cause bit is a
  response error, and whether the chip has one of its own for a failed DMA
  is *unknown* (:re:`kona devices/hip/README.md#where-a-failed-host-dma-is-reported
  @665c6c47ee41; unknown; software`).
- Low water, bit 1: raised, with the vector, when display-list work and
  every word behind it are done, if the enable register has bit 1 set, and
  at once when bit 1 is enabled on an idle pipe, so that a thread waiting
  for a drain that already happened wakes. The kernel enables it only while
  a thread waits for the pipe to drain, a *software expectation*; when a
  real pipe raises it is *unknown*, and the model's rule is an
  *approximation*.

The mailbox at ``0x800240`` holds at most five words. Any write advances
it without touching the cause register, as the PROM's reply protocol
expects, a *software expectation*. A completion that finds the queue full
is lost.

The geometry-engine vector carries completion reasons. The engine writes a
reason, big-endian, from word 0 of the page ``0x1f1`` registered, sets
cause bit 5 and sends the vector. The kernel's handler reads word 0 once
per interrupt and writes it back ORed with ``0xbad00000``, a *software
expectation*. So the engine posts one reason at a time: a later reason
waits until the page shows that rewrite, in a queue of 16 whose 17th is
lost. A reason with no page registered is dropped. Posting at once rather than after queued work is an
*approximation*.

The return page ``0x1f2`` registers takes configuration, flash, video and
read answers: data first, then a nonzero word 0. Page words with bit 28
set are host physical pages; otherwise the address is a device address
translated through the map RAM. Both readings are *inferred* from the
kernel's two uses.


.. _sgi-kona-dma:

DMA
===

The kernel's DMA packet is token ``0x1eb`` and six words: the device
address shifted right 12; its low 12 bits ORed with the tag ``0x9000``;
the total byte count; the per-line byte count; the gap between lines; and
``0x100`` when the sender waits for completion. This is a *software
expectation*. A completion posts mailbox word ``0x100`` under cause bit 4
and sends the general vector; that the pipe posts the packet's last word
is *inferred*.

What the packet's bytes feed depends on what precedes it, an
*approximation* resting on the senders:

- After a ``0x1c8`` record (pipe-memory address, byte count), one line of
  exactly that count goes into list memory at that address.
- After an X pixel write opened with its DMA mode bit, or a GL image,
  bitmap, texture or filter load waiting for its rows, the bytes feed that
  command, read through the map RAM.
- Otherwise the packet moves nothing.

A packet whose tag is wrong, whose lines are not whole words dividing the
total, or whose span exceeds 64 MiB completes as failed. A word 6 other
than 0 or ``0x100`` posts nothing.

``0x1ed`` registers the DMA pool the GL client's list calls read: a page
word, a tagged offset and a length, both multiples of 16 KiB and at most
256 MiB, the bound being the engine's. ``0x16d``, ``0x16e``, ``0x170`` and
``0x171`` run lists from list memory or the pool, ``0x167`` pulls a block
from the pool and ``0x16f`` moves one in list memory. Pool pages are
translated through the map RAM at each read.

The packet names no destination widget. Every DMA and host write goes to
the one widget ``fabric-hub-widget`` names, an *approximation* that cannot
express a pipe mastering several Hubs. Guest words are big-endian and
stored whole. A DMA the fabric cannot complete reaches no RAM and is
reported to the guest-error log, and the engine withholds the completion.
A real pipe whose host read gets no reply is *inferred* to raise bit 8
(``0x100``) of the XG error register at XG+0x6c, not the host-interface
cause bit above; the model sets no XG error, an *approximation*
(:re:`kona devices/hip/README.md#where-a-failed-host-dma-is-reported
@665c6c47ee41; inferred; software`).


.. _sgi-kona-drawing:

Drawing
=======

The engine draws the textport, X and GL commands into the pipe's pixel
memory with its own arithmetic, rated *approximation* wherever it differs
from the evidence. No capture gives the pipe's framebuffer organisation, no
raster chip has a program and no pixel from a pipe is held, so the layout of
board memory, the raster rules and the texture and detail-texture
arithmetic are the engine's own and *unknown* for the hardware. What the
senders send, the formats and the firmware's readings of texture binds and
loads are, each, a *software expectation* recorded in the reverse-engineering
notes (:src:`kona 1b52fca6a49f`); they are not restated here. What QEMU checks of
the drawing is the shell's own contract and the engine's cargo tests: the PROM
menu's recorded register stream through the engine, the textport commands,
pixel reads (:ref:`sgi-kona-reads`) and pixel writes by DMA, and a recorded
IRIX workload's register stream and final frame, which pin the engine and are
no evidence of the hardware.

.. _sgi-kona-display:

Display
=======

Channel 0 shows the whole 1280x1024 managed area at reset; the other
channels, up to the display board's count, start off. That is the format
the PROM falls back to, and a real display generator would start the
combination in its flash, so the start-up state is an *approximation*.

The X server drives the display generator with token ``0x1a6``: a
command number from 0 to ``0x5c``, its data words and a checksum equal to
the number plus the data words modulo 2^32, a *software expectation*.
Lengths come from the X server's send sites; where none is known, the
engine searches for the checksum for up to 1,024 words, *inferred*, and
otherwise gives up. The engine answers the board and channel
configuration queries the X server waits for on the return page, and acts
on format loads, channel enable and disable, resize, blanking, gamma map
selection, cursor priority and channel source. Other commands are framed
and consumed.

.. _sgi-kona-heads:

Heads
-----

Each channel of the display board has a scan-out head and a console of its
own: two for a DG5-2 (three with the GVO), eight for a DG5-8, the count the
engine reports. Head ``i`` shows the engine's ``i``-th running channel (the
display channels in order, then the GVO's), so a head's channel moves when an
earlier one starts or stops: with channel 0 and the GVO running and channel 1
not, head 0 is channel 0, head 1 is the GVO and head 2 is idle. A head shows
its channel's input rectangle of the managed area at 1:1, or the whole area
for a channel that has not been resized, and runs its own retrace at the
channel's own format timing, pulsing ``sgi-vsync-N`` (``sgi-vsync`` for head
0). A head the engine does not run shows the "No display mode" placeholder.
A channel the engine runs but has blanked scans out black, so the GVO head is
black until a video format runs on it.
Head 0's retrace is also the pipe's frame boundary for buffer swaps, an
*approximation*: which channel's retrace the display generator completes a
swap at is *unknown*. A swap the pipe reaches after a retrace has begun
shows at the next one: the retrace does not wait for the drawing in front of
a swap (*inferred*). The consoles are made when the pipe is realized, not as
channels start, because a console made later queues behind the text consoles
and QEMU's lookup of a console by device and head aborts on a text console.

The engine draws channel 0's cursor into the picture, the XMAP glyph cursor
that the IRIX X server uses or else the DAC cursor, and gives the origin of
the glyph's box, else of the DAC's image when that is enabled in X11 mode; it
has no other channel's, an *approximation*. Head 0, which shows channel 0 when
that runs, reports the origin less its window as the guest cursor, tells a
viewer there is none while neither cursor shows, and is the one head that
offers pointer steering. The origin stands for the pointer's position, an
*approximation*: the image's hot spot is not known. The kernel writes the XMAP
position relative to the owning channel's rectangle (:re:`kona
devices/dg/README.md#cursor @4f777effef39; software expectation; software`) and
the engine draws that number as a coordinate of the managed area. Less the
window, it is where the glyph shows on head 0; it equals the hardware's place
only where channel 0's window starts at the managed area's origin, an
*approximation*.

.. _sgi-kona-gvo:

The GVO option board
--------------------

The DG5-2 with the GVO option board (030-1184; the DG5-2 itself
030-1242-001 rev D, :src:`nekonomicon-16285`) is ``display=dg5-2-gvo``. The
pipe makes the board as a child device, ``sgi-kona-gvo``. The engine plays
the display generator's firmware, so the board's side is the display-bus
accesses that firmware makes for it, which the device answers. Every fact
about the board's registers and behaviour is a *software expectation* from
the shipped X server, display firmware and diagnostic, read without
hardware (:src:`kona 9d9f07de12ee devices/dg/gvo-option.md`); where a fact
has another rating the text says so.

Identity and channel. The display board's identity word carries option type 6
in bits 21-19 (``f9311002`` for a DG5-2 with GVO, ``f9391002`` for a plain
one, *observed* in a published capture), and the board configuration answer's
fourth word is the option mask, ``0x10`` for the GVO and 0 without (*software
expectation*). The captured rack's ``DGOPT`` record is the GVO board,
030-1184-002 rev B (*observed*, :src:`nekonomicon-16285`); the pipe's one-wire
chain carries that record with ``display=dg5-2-gvo``. The X server adds a channel for the
mask's bit, with physical id ``0xc6`` and ``0xc7`` its video output chip's
pair, puts a combination's slot 11, the GVO's, on it, and numbers it after the
display channels, 2 on a DG5-2 (*software expectation*).

The channel exists from the firmware's own start, before the pipe takes its
first request: the start-up code runs the option-board probe before it sets
up the display board unless a start-up mode bit is set (*software
expectation*,
:src:`kona-arm1-6.5.30 address 0x0c0041a4`). A channel is made if the
identity word names the board or if the chip answers the probe. A chip that
does not answer on a pipe with the board costs only the chip's own set-up,
not the channel (*software expectation*,
:src:`kona-arm1-6.5.30 address 0x0c0090a8-0x0c0091e8`,
:src:`kona-arm1-6.5.30 address 0x0c009210-0x0c00921c`). A request may
therefore name 0xc6 or 0xc7 at any time on a pipe with the board. No host
request has to come first. The firmware's probe table holds 0xc6, 0xc7 and 0xe6 in that
order and gives 0xe6 a channel of its own (*software expectation*,
:src:`kona-arm1-6.5.30 address 0x040415b0`). On a pipe without the board the
three ids have no channel unless a chip answers the probe.

The model makes the GVO's channel only once request 17 or 83 has probed the
board and found both chips, an *approximation*: a command that names it
before then, or on a pipe without the board, names nothing and is logged.
Without the board slot 11 lands on channel 0 and replaces the desktop format
there (*inferred* from the loader).

Probe. The probe runs at the firmware's start and again on requests 17 and 83
(*software expectation*, :src:`kona-arm1-6.5.30 address 0x0c0041a4`,
:src:`kona-arm1-6.5.30 address 0x0c008cb0`,
:src:`kona-arm1-6.5.30 address 0x0c009724`). It also runs when the stored
display combination has a good header but fails to load; a missing or bad
header skips it (*software expectation*,
:src:`kona-arm1-6.5.30 address 0x0c0046c8-0x0c0046d4`,
:src:`kona-arm1-6.5.30 address 0x0c004724`). Request 17 is the routine the
start-up code calls, and it makes the channels again. Request 83 makes no
channel: it looks for the chips and sets up those that answer. On a pipe with
the board it first writes 1 and then 0 to 0xc000 (*software expectation*,
:src:`kona-arm1-6.5.30 address 0x0c00969c`,
:src:`kona-arm1-6.5.30 address 0x0c0096f4`). It ends by loading the stored
combination again for the three GVO ids alone, and runs request 17's routine
if that fails (*software expectation*,
:src:`kona-arm1-6.5.30 address 0x0c0097cc`,
:src:`kona-arm1-6.5.30 address 0x0c00459c-0x0c0045d4`). That 0xc000 is a soft
reset is *inferred*; what it does to the other registers is *unknown*.

For each id the probe writes ``id + 0x3e8`` to the chip's register 0x31,
writes 0 to register 0x32, and reads 0x31 back. The chip is present if the
whole word is unchanged (*software expectation*,
:src:`kona-arm1-6.5.30 address 0x0c010fbc`,
:src:`kona-arm1-6.5.30 address 0x0c011004`,
:src:`kona-arm1-6.5.30 address 0x0c011028`). So:

- probing 0xc6 writes 0x4ae to 0xc831, and probing 0xc7 writes 0x4af to
  0xc931 (*software expectation*,
  :src:`kona-arm1-6.5.30 address 0x0c010fbc`,
  :src:`kona-arm1-6.5.30 address 0x0c011004`,
  :src:`kona-arm1-6.5.30 address 0x0c011028`);
- probing 0xe6 writes 0x4ce to 0xe831 (*software expectation*,
  :src:`kona-arm1-6.5.30 address 0x0c010fbc`,
  :src:`kona-arm1-6.5.30 address 0x0c011004`,
  :src:`kona-arm1-6.5.30 address 0x0c011028`). If a write there reaches both
  chips, and 0xe6 is probed after the other two, both registers hold 0x4ce
  when the probe ends (*inferred*);
- what a read of 0xe831 returns, and so whether the hardware passes the probe
  for 0xe6, is *unknown*.

The probe's value does not have to last: loading a channel's genlock
parameters writes register 0x31 again (*software expectation*,
:src:`kona-arm1-6.5.30 address 0x0c005198`). Nothing found reads the probe's
value later; the search was for the register's address constant, so code
that computes the address another way would not show.

The model probes on requests 17 and 83 alone, writes and reads back only
register 0x31 of 0xc6 and 0xc7, pulses 0xc000 on request 83 only when both
answered, and does not load the stored combination again. Each is an
*approximation*.

Logic download. Request 82 writes 1 to 0x8900 for a count of -1, and
otherwise up to 16 bytes, packed four to a word, each to 0x8a02 and polled
for bit 7 set for up to 999 reads, answering code 27 with status 1 on
success (*software expectation*; the bytes' order in the word is *inferred*).
The engine answers it whenever the board's device is attached, before or
after the probe, since the X server sends it first. The model sets bit 7 as
soon as a byte is written, an *approximation*: the firmware and the
diagnostic poll only that bit, and whether it can stay clear is *unknown*.
The option board's logic image is not run, since its logic family and what
it implements are *unknown*; the device counts the bytes and their sum
(``logic-bytes`` and ``logic-sum``). A count past 16 is refused with
status 0.

Data format. Request 88 takes a channel id, a format number and a flag. For
0xc6, 0xc7 and 0xe6 it makes these writes, in this order (*software
expectation*, at the address given):

.. list-table::
   :header-rows: 1

   * - Bus address
     - Value
     - Address in the image
   * - 0xc006
     - read, then written with bits 2 and 10 set, bits 0, 1, 3, 5, 8 and 9
       clear, bit 7 = b and bit 4 = not b (below); other bits kept
     - :src:`kona-arm1-6.5.30 address 0x0c00c490`
   * - 0x8400
     - bits 12-11 = 1; other bits from the firmware's own copy
     - :src:`kona-arm1-6.5.30 address 0x0c00c4f0`
   * - 0xc400, 0xc401
     - the genlock chip's image, one bit at a time: bits 46 to 1 to 0xc400,
       then bit 0, which is 1, to 0xc401
     - :src:`kona-arm1-6.5.30 address 0x0c00c1f4`,
       :src:`kona-arm1-6.5.30 address 0x0c00c254`
   * - 0xc104
     - read, then written with bits 4-0 = 2 if b is 1 and 0 if not, bit 6
       set if the flag is 0 and clear otherwise, bits 5 and 7 clear; other
       bits kept
     - :src:`kona-arm1-6.5.30 address 0x0c00c628`
   * - 0xc214
     - 0x31 for formats 2 and 3, otherwise 0x10
     - :src:`kona-arm1-6.5.30 address 0x0c00c6b4`
   * - 0xc215
     - 0xa7 for format 3, otherwise 0xa3
     - :src:`kona-arm1-6.5.30 address 0x0c00c718`
   * - 0xc216
     - 0
     - :src:`kona-arm1-6.5.30 address 0x0c00c768`
   * - 0xc200 to 0xc213
     - the converter matrix: ten coefficients of 13 bits, each in two
       registers
     - :src:`kona-arm1-6.5.30 address 0x0c00c9ac`,
       :src:`kona-arm1-6.5.30 address 0x0c00ca04`

The value b is a flag in the channel's record. The probe sets it for the three
ids (*software expectation*, :src:`kona-arm1-6.5.30 address 0x0c00920c`), and
each format load, request 22, sets it again: for 0xc6 and 0xc7 it is 1 when
word 275 of the request is not 0, and for 0xe6 it is always 0 (*software
expectation*, :src:`kona-arm1-6.5.30 address 0x0c00b074-0x0c00b098`,
:src:`kona-arm1-6.5.30 address 0x0c00b0c4-0x0c00b0d8`,
:src:`kona-arm1-6.5.30 address 0x0c00b384-0x0c00b38c`). The X server sets that
word for a GVO channel only when the channel copies another one (*software
expectation*, :src:`kona efbb0c01aba0 devices/dg/gvo-option.md`). When its
bit 6 and the bits above 10 were 0 before, 0xc006 is therefore 0x484 for a
channel that copies another and 0x414 for one that is its own source. What the
register holds after power-on or the soft reset is *unknown*.

In the matrix, an even register takes a coefficient's bits 4-0 in its bits
7-3, and the odd register after it takes bits 12-5 (*software expectation*,
:src:`kona-arm1-6.5.30 address 0x0c00c9ac`,
:src:`kona-arm1-6.5.30 address 0x0c00ca04`). Formats 0, 1 and 2 use the
coefficients at :src:`kona-arm1-6.5.30 address 0x0c00d1b0`, the others those
at :src:`kona-arm1-6.5.30 address 0x0c00d1d8`. This page does not give the
coefficients.

The firmware leaves some bits of the genlock image unset before it sends it,
so its exact value is not fixed (*software expectation*,
:src:`kona-arm1-6.5.30 address 0x0c00c510`).

The model answers request 88 for 0xc6 alone, once its probe has found the
chips. It writes 0x800 to 0x8400, 0x484 to 0xc006 whatever the register held,
and 0xc214 to 0xc216, treating a format above 9 as 3. It writes neither
0xc104, the converter matrix nor the genlock image. Each is an
*approximation*: it does not follow b, so a channel that is its own source
gets 0x484 where the firmware writes 0x414. A diagnostic request may write
the matrix and the image, and the device stores and logs the write
(``LOG_UNIMP``).

.. list-table::
   :header-rows: 1

   * - Bus address
     - Register
     - Model
   * - 0x8000
     - power register of the display board
     - not answered: whether the option board shares it is *unknown*
   * - 0x8400
     - option mode word
     - storage
   * - 0x8900, 0x8a02
     - logic load control and data
     - above
   * - 0xc000, 0xc001, 0xc003, 0xc006, 0xc007
     - soft reset and the control registers
     - storage, not interpreted (*unknown*)
   * - 0xc008
     - write-only delay register
     - written, not read
   * - 0xc100 to 0xc104
     - output window and frame-buffer control
     - storage; the letterbox is not applied (*approximation*)
   * - 0xc200 to 0xc216
     - converter matrix, key and control
     - storage; the output uses BT.601 (*approximation*)
   * - 0xc400, 0xc401
     - genlock chip serial port and strobe
     - written, stored and logged; a read is not answered, since the
       status stream's layout is *inferred* only
   * - 0xc600
     - frame-buffer readback port
     - one word of storage, *approximation*: the board's frame buffer is
       *unknown*
   * - 0xc800 to 0xc89f, 0xc900 to 0xc99f, 0xe800 to 0xe89f
     - the video output chips' register files; a write to 0xe8xx goes to
       both
     - storage; a read of 0xe8xx is not answered
   * - 0xcf00
     - status
     - reads 0x0c, a healthy output: TRS present, both serializer PLLs
       locked (*software expectation*, from the diagnostic's own decode)
   * - 0xf000 to 0xf3ff
     - colour look-up table, 1,024 words
     - storage; the table is not applied

Every register is a full 32-bit word of storage, an *approximation*: the
diagnostic's register tests exercise 1 to 13 bits. It is answered whether or
not the logic has been downloaded; whether the board's own registers answer
before that is *unknown*. An address the board does not have answers 0 and
is logged. The board's own state is saved and loaded with the pipe's, and a
reset of the pipe clears it, with the probe in the engine's state.

The board's mode and pixel path are those of the frame-buffer mode the
firmware selects: the two chips fetch the channel's window from the main
frame buffer and the board reads it out at the 601 timing (*inferred* from
the register and mode names; the board's frame buffer and its depth are
*unknown*). The model has no second clock: the GVO head shows the channel's
input rectangle, 1:1 and nearest-pixel as a display channel does, at the
channel's own timing, and the picture the board outputs is that head's. A
combination reads the top-left 720x486 of the managed area for the
525-line CCIR 601 format (*software expectation*, from the combination
file :src:`kona c0a865dd1090 devices/dg/combination-files.md`). The hardware
cursor is not drawn on it, an *approximation*.

Video out. The board needs no sink: with ``video-sink`` unset its output is
discarded, and the GVO head's console still shows the picture. With it set,
the pipe looks the id up once, when the machine is ready and every
``-device`` exists, and puts a tap on the GVO head only if it found a sink
(:ref:`sgi-video-io` shows the ``-device`` pair that attaches one). A name
that matches no sink, or several, is reported once with ``error_report`` and
the board's frames are not made; a sink created after that is not found.
The sink gets one frame for each frame period of the format, at the
channel's frame rate (the first field's retrace of an interlaced format).
Each frame is read from board memory as drawing leaves it, without waiting
for drawing in flight, so one can show a primitive part drawn or lack queued
work until the next frame repairs it. Whether the board's video output can
tear this way is *unknown*; the model's behaviour is an *approximation*.
A real board reads its output at the video rate and does not depend on the
host's speed. In the model, when a frame is not composed by the next frame
period, the sink gets the previous picture again and the composed one a period
later (*approximation*).
The picture is 10-bit planar 4:2:2, limited range, from the head's wide
pixels, which carry ten of the gamma RAM's twelve bits for the GVO head. The
matrix is
BT.601 scaled to 10 bits with chroma the mean of each pixel pair, an
*approximation*: the firmware loads a studio-range
RGB-to-colour-difference matrix into the board's converter for formats 0 to 2
and a diagonal scaling matrix for the others (*software expectation*), but
this page does not give their values, and the board's output filtering is
*unknown*.
Bits 10-9 of 0xc006, which
select how the output's low two bits are formed, are not applied. An
interlaced format's frame is marked top-field-first, an *approximation*:
the picture is progressive, so both fields carry the same lines and the
order does not show. No genlock is modelled: the output runs at the
channel's own rate whatever the combination's sync source, and the board's
lock state and error bits are *unknown* (nothing shipped reads them at run
time, :src:`kona 9d9f07de12ee devices/dg/gvo-option.md`).

The board configuration answer, the per-channel configuration reply and the
other display requests are answered for the GVO channel as for a display
channel. The option's other id (``0xe6``), the other option boards (HDGVO,
DVP, DPLEX, Sirius) and the HD GVO's video are not modelled. The TVO is
``display=dg5-2-tvo``, and its control channel to the video breakout box is on
:doc:`vbob-hd-options`.

The gamma load ``0x12f`` fills three components of 4,096 entries;
channels select a linear ramp or the loaded table. The cursor is 64x64 at
two bits per pixel with three colours, up to 64 images loaded with
``0x130``; the kernel selects channel, image, position and mode through
the indirect pair with selectors ``0x100``-``0x103``, a *software
expectation*.

Each head's retrace follows the timing a format load gave its channel: word
19 of the load is the frame rate times 65,536, word 20 the fields in a frame
and words 21 and 22 the total lines and pixels (*software expectation*: the
display generator's firmware reads them from the host's
request, :src:`kona e01766393df0 devices/dg/README.md`, "The LoadFormat
request"). A format with its own rate retraces at that rate once per field
when it is interlaced, and once per frame when it is field-sequential, each
field a full picture (*inferred*): the published swap rate of a combined
format is the field rate for interlaced NTSC and the frame rate for stereo
and field-sequential colour (:src:`onyx2-ir2-technical-report-1998
7.13.3.1`, p. 46), and the video sync counter follows the field rate on an
interlaced monitor (:src:`007-2392-003 p. 288`). That the display
generator's video interrupt follows the swap rate is itself *inferred*; its
real behaviour for a field-sequential format is *unknown*. The model applies
the frame rate to head 0 only, an *approximation*, when the format's total
lines are at least its fields times the head's height. A head windowed
smaller than one field of an interlaced format would pass that test and
retrace once a frame, a known gap. Inferno 6.2.5 loads such a format on
channel 0, 2,130 lines in two fields (*software expectation*). Every other head and every other format retraces once per
field (:src:`kona e01766393df0 devices/dg/README.md`, "Retrace sequence").
Until a load gives a line count, which the built-in combination and a reset
do not, the retrace is 60 Hz, an *approximation*:
``0x1e6`` names a timing-table index the model does not decode. The timing
is not saved in a snapshot (the next load sends it again), and a new timing
restarts the retrace phase at the moment the model sees it, an
*approximation*. Each head pulses its ``sgi-vsync`` output (``sgi-vsync-N``
for head N) at each retrace whether or not anything looks at the picture.

A ``0x1e6`` with a nonzero window word is the
buffer swap and with window 0 loads a display ID's mode byte, which picks the
window kind the scan-out uses; ``0x132`` loads the display-ID table entry
(*software expectation*, from the senders). A buffer swap waits for the
retrace, and a swap still waiting when the machine stops is saved with the
engine. The engine composes the frame; the shell converts it to the
console's pixels and gives it to the scan-out when the picture changed.

A ``0x1e7`` token carries a tag payload. When the pipe performs the token it
sets the retrace tag (``0x800248``) to the payload, in stream order: the
drawing sent before it has been performed first, and a token behind a buffer
swap that is still waiting for its retrace waits too. There is one update per
token and any number of tokens per frame; no counter, no maximum, no
clamping, no monotonic check and no retrace gating, and the register's only
other write is 0 at init (*inferred*). The firmware's store of the payload
to raster register ``0x420`` is *established* (:src:`kona bdf9bc6d`), the
only other write being the 0 at init (*inferred*); that the retrace tag mirrors
that register is *inferred*. Tokens can reach the pipe out of tag order, so the tag
can go backwards; the model stores it as given (*inferred*). That the
host-visible value changes when the pipe performs the token, not at the next
retrace, is *inferred*, an *approximation*: the kernel reads the tag only
inside the per-retrace video interrupt, so the two are not told apart.

The token is privileged: it needs the privileged bit of the bracket register
(:ref:`sgi-kona-commands`). The kernel sends bracket ``0x30000`` (privileged and
force) at the token and ``0x10000`` before the payload, in all 3,360 tokens of a
recorded GL demo run (*software expectation*); the model judges the bit over the
whole command, so a bracket cleared between token and payload still passes. A
data word that is not a token but equals ``0x1e7`` and is misframed as one now
halts the pipe until reset. Without the bit the firmware reports a command
privilege violation and spins (*inferred*); how it reports is *unknown*, so the
model stops the pipe and the engine faults, an *approximation*.

A tap that asks for wide pixels gets, for the GVO channel, ten of the gamma
RAM's twelve bits (bits 10-9 of the option board's ``0xc006`` choose how the
two low bits are formed). Any other channel's are the 8-bit frame with its top
bits repeated, except for the DAC cursor's colours, which keep ten bits: the
display chain cuts every other colour to 8 bits before the DAC (*software
expectation*, :src:`kona 9f9c6ab2860d devices/dg/README.md`, "The far side
of the video-controller port"; the shipped diagnostics' netlists).

A format loads into a channel that shows a window of the managed area, at
its input origin and size, with the channel's own timing
(:src:`kona 9f9c6ab2860d devices/dg/README.md`, "Loading a format: per
channel or as a combination"); a channel smaller than the area shows that
rectangle of it, one to one, and whether the board crops or scales when the
output size differs from the input's is *unknown*.

.. _sgi-kona-reset:

Reset
=====

A machine reset clears every register above to zero, the map RAM, the mailbox, the reason queue, the framers and their open
commands, all contexts and textures, the colour maps, gamma, cursor images,
board memory and the credits the engine owed, and returns the channels to
their start-up state. The shell quiesces the engine first, so a store queued
before the reset has run, and its effects are cleared with the rest, when the
worker stops. The flash keeps its contents. After reset the textport expects a sync word. How the pipe's
reset domains behave is *unknown*; these are model choices.

Two pulses reach the pipe without a machine reset. The first is a write of
the reset strobe with bit 0 set, the host-interface reset the driver pulses in
its graphics initialisation and when it recovers credit. Every kernel pulse
is 1, a read, 0 and a read, so it never sets the start bit (*software
expectation*). The graphics initialisation then rewrites the interrupt enable
(``0x100``), the global interrupt enable, the map RAM, the flow-control state
and the low window register, and the recovery path rewrites the flow-control
state and the same window register; neither rewrites the DMA registers, the
command FIFO's low mark or any register of the controller (*software
expectation*, from the kernel's reset paths,
:src:`kona 1b52fca6a49f devices/xg/README.md`). The model's pulse resets the
interrupt enable, the interrupt information word, the command FIFO high-water
mark and the low window word to zero; that it resets these is *inferred* from
the driver rewriting them afterwards, and what it does to the rest is
*unknown*.

The pulse leaves the map RAM alone. The credit-stall recovery pulses the
strobe and runs its own reset path without running the map RAM
initialisation again, so it expects the map RAM and the I/O-space mappings
already handed out to survive both the pulse and the link reset below
(*software expectation*, from the kernel); the graphics initialisation does
run the initialisation, so no shipped program reads the map RAM across a pulse
there. That the pulse empties the map RAM's valid state is *inferred* from
that rewrite alone, and the recovery path's expectation outweighs it, so the
model keeps the entries, an *approximation*.

The second is a pulse on the :term:`Crossbow` link the pipe sits on. An
in-guest reboot (``init 6``) restarts the PROM without a machine reset, and
the Onyx2 kernel's InfiniteReality reset path link-resets the pipe's port and
rewrites the widget's registers afterwards. The strobe above is a separate
path, and the order of the two is not established. The PROM sends the pipe no
link reset. Both are *inferred* from analysis of the shipped IRIX kernels and
PROMs. That a link pulse resets the pipe's internals at all is *unknown*; the
driver's rewrite of the widget control, interrupt destination, vector,
time-out, error and water-mark registers after it only shows that the
:term:`Crosstalk` interface registers are lost (*inferred*). The shell takes
a link pulse as a full cold reset of the pipe, an *approximation* that departs
from the recovery path's expectation above: it clears the map RAM and the
firmware load too, because the engine has no entry that resets the interface
registers alone.

.. _sgi-kona-migration:

Migration
=========

The shell saves the engine's state as one blob, quiescing the engine first
(the worker finishes the stores queued and stops) so no work in progress is
saved, together with the engine's state version
and the Hubs behind the credit numbers, as their object paths in number
order. Loading refuses a stream whose engine state version differs or that
names a Hub the machine does not have, and checks the flash size. A
command left part-way and a buffer swap still waiting for its retrace are
saved with the rest. Migration works only between identical builds: the engine state version
is 10, and a snapshot loads only into the build that saved it.

Measurements
============

No InfiniteReality pipe has been read for this model. Every register
value above comes from software or a model choice. A recorded register
trace of a real pipe through the IRIX kernel, or a read of a pipe's flash
and map RAM after power-on, would settle the reset values and the open
questions below.

.. _sgi-kona-limits:

Model limits
============

- No geometry engine, raster manager or display generator is emulated.
  The engine decodes the host command grammars and draws with its own
  rules; the controller firmware and geometry microcode the loader writes
  are stored and never run.
- The engine keeps at most 64 logical contexts; a 65th stops the pipe and
  the shell stops the machine with an error that names the command. X clip
  lists hold 64 rectangles. The cursor is drawn on channel 0 only.
- The pipe powers up at 1280 by 1024 (:ref:`sgi-kona-depth`). A frame-buffer
  set-up sets the live area to any area the store holds after the rounding
  there, and a larger request is refused with the error flag. The store is
  ``managed-width`` by ``managed-height``, at most 4096 a side. The live area
  is drawn whatever mode or combination the guest loads. Display-ID
  configuration ``0x133`` and ``0x1ff`` are framed and consumed without
  effect.
- The large-reply request for histogram replies of 4093 words or more is not
  modelled.
- The low-water and activity rules are the model's readings. The interrupt
  acknowledge at ``0x800228`` is write-only and its data is ignored by every
  shipped caller (*software expectation*); whether the hardware needs the
  write, or it clears a cause, is *unknown*, and the model drops it.
- The pipe status at ``0x8003a8`` is read with mask ``0xf``, and the
  driver's watchdog tests bit 2 (active) and writes 4 back (*software
  expectation*). The names draw 0, load 1, active 2 and stall 3 are
  *inferred*, as is write-1-to-clear and so the bits being sticky. What
  sets each bit and the reset value are *unknown*. The model sets active
  when it consumes a command-port, DMA FIFO or load word and clears it by
  a write with bit 2, an *approximation*.
- The DMA FIFO push register's placement at ``0x80007c`` is a model
  choice; the kernel's own offset is ambiguous.
- The pipe's DMA goes to one widget, and its interrupt packets are sent to
  the widget the destination register names. The worker's DMA reaches guest
  RAM only: a target that is not RAM fails like one the fabric cannot complete.
  With ``x-engine-inline``, which an Origin 3000 pipe always has, the DMA
  goes through the bus and may reach device space. Both are model choices.
- The GVO board's logic, converter, genlock, look-up table and frame
  buffer are not modelled (:ref:`the GVO option <sgi-kona-gvo>`); no other
  option board is. Genlock, stereo, swap groups and multiple pipes are not
  modelled. ``reality`` and ``ir`` are refused. The texture store takes
  pages as the guest fills them, so 1024 MB a raster manager is address
  space, not allocation (read from the store's code, not measured).
- A channel that copies another's pixels (the display request that names a
  source channel; a *software expectation* that only the GVO, the encoder and
  Sirius channels can) shows its source's picture and timing for one hop, a
  source that is itself dependent shows its own, and a dependent channel
  whose source is off keeps its own: an *approximation*, since what it shows
  then is not in the sources. A gamma map other than 0 is not held: what map
  1 of a two-channel board is, is *unknown*.
- ``x-gpu`` is refused when ``SGI_GPU=off`` is set in the environment, and when
  the only adapter is a software one (lavapipe, WARP) unless
  ``SGI_GPU=software`` is set. On the
  GPU arm a 12-bit window stops the machine with a device fault, a limitation
  with no hardware counterpart. ``record`` is refused, and the command stream
  is not recorded.
- The Hub credit table holds 64 Hubs; a Hub past it is reported once and
  its credits go to the ``pi`` link.
- The engine's raster, texture and pixel arithmetic is its own
  (:ref:`sgi-kona-drawing`); each stage where it differs from the
  evidence is an *approximation*.

Tests
=====

The qtests fit the pipe with ``-device sgi-kona`` on
``-M origin2000,nodes=1,x-uncatalogued-graphics=on`` unless noted. They
cover the shell's contract through the registers and guest memory; the
engine's drawing is covered by its cargo tests in ``subprojects/sgi-engines/crates/sgi-kona/tests``.

- ``tests/qtest/sn0-origin2000-kona-test.c``: identity and aperture,
  one-wire records, plain-storage registers, reset, the pipe's reset by a
  link reset, credit register, textport commands and mailbox protocol, map
  RAM, engine faults and migration. It lists what the qtests no longer
  cover.
- ``tests/qtest/sn0-origin2000-kona-config-test.c``: each product's
  ``0x1e9`` answer byte for byte against the captures, the class reads and
  every refusal, including every display value the catalogue marks
  unmodelled.
- ``tests/qtest/sn0-origin2000-kona-bringup-test.c``: the internal port,
  firmware load record, the reset strobe and its effect on the map RAM and
  the interrupt enable, reason posting and its interrupt, the X initialise
  echo, address decode and the activity latch.
- ``tests/qtest/sn0-origin2000-kona-eeprom-test.c``: the flash operation
  and header reads.
- ``tests/qtest/sn0-origin2000-kona-pi-credit-test.c``: credits returned
  to the Hub from processor stores, held across a migration and by the Hub
  that earned them.
- ``tests/qtest/sn0-origin2000-kona-scanout-test.c`` and
  ``sn0-origin2000-kona-video-test.c``: board memory, scanout, retrace
  period, the video command, its replies and the gamma load.
- ``tests/qtest/sn0-origin2000-kona-worker-test.c``: the stream on the
  worker: an answer that reaches guest memory after the store returns, the
  credit level falling to zero, a display list read from guest memory, a DMA
  to a target that is not RAM, a flash write reaching the drive, and a reset and a
  migration with stores still queued. The other KONA qtests run on the worker
  and settle it (``x-test-device-fence``) before they read what a store did;
  the recorded-register replays run with ``x-engine-inline``, since a replay's
  expected read values cannot follow a worker.
- ``tests/qtest/sn0-origin2000-kona-heads-test.c``: a head for each channel
  of the display board, with its own size and retrace.
- ``tests/qtest/sn0-origin2000-kona-gvo-test.c``: the GVO's option mask,
  probe, logic download and registers, its channel and head, the video the
  sink receives and migration.
- ``tests/qtest/sn0-origin2000-kona-context-test.c``: context swap, the
  save area, buffer swaps and migration with a swap latched.
- ``tests/qtest/sn0-origin2000-kona-pixel-test.c`` and
  ``sn0-origin2000-kona-3d-test.c``: X pixel writes and reads, pixel reads
  refused and clipped, and a DrawPixels header of any size.
- ``tests/qtest/sn0-onyx2-test.c``, ``sgi-graphics-pipes-test.c``,
  ``sn0-display-heads-test.c``, ``sgi-replay-test.c``,
  ``sgi-migration-roundtrip-test.c`` and
  ``sgi-synthetic-serial-test.c``: the pipe in the Onyx2, the
  catalogue's products, screendump, recorded command replays, migration
  and synthetic serials.
- ``tests/functional/mips64/test_onyx2_deskside_prom.py`` and
  ``test_onyx2_rack_prom.py``: the stock IP27 PROM's ``hinv -v`` names
  the pipe in each chassis.

The model runs no controller firmware or geometry microcode and draws
from power-up, so no guest run reaches the firmware-on start-up that the
Windows driver follows. Only host tests in the shoji repository (commit
``d88cb5673547``) cover it. Each rating is for the fact and the source
beside it: the tests check the code against its authors' reading and are
no measurement of hardware.

.. list-table::
   :header-rows: 1
   :widths: 40 35 25

   * - What the guest software relies on
     - Host tests
     - Rating and source
   * - The firmware and microcode are stored with their directory in IRIX's
       order, the unstall last.
     - ``load_writes_the_irix_order_and_the_unstall_last``,
       ``load_stores_every_section_and_the_directory_word_for_word`` in
       ``crates/kona/src/fwtests.rs``
     - :re:`kona
       platforms/ir/microcode-load.md#3-the-host-sequence-store-by-store
       @e7372f14537c; software expectation; software`
   * - The start-up packets are sent in order and take the board set from
       the configuration answer.
     - ``the_start_up_runs_in_order_and_reports_what_the_configuration_says``
       in ``crates/kona/src/startup.rs``
     - :re:`kona platforms/ir/desktop-startup-packets.md#the-packets
       @e7372f14537c; software expectation; software`;
       :re:`kona platforms/ir/non-irix-driver.md#7-reading-the-board-configuration
       @e7372f14537c; software expectation; software`
   * - A new context is initialised with its return page, a switch
       deactivates the running one first, and a context switched back is
       read from its save area.
     - ``a_new_context_is_initialised_and_given_its_return_page``,
       ``a_second_context_deactivates_the_first_and_waits_for_the_pipe``,
       ``a_context_switched_back_reads_its_length_and_token_from_its_save_area``
       in ``crates/kona/src/gltests.rs``
     - :re:`kona
       platforms/ir/context-tokens.md#what-the-kernel-sends-and-waits-for
       @e7372f14537c; software expectation; software`
   * - A swap sends the kernel's four packets and alternates the bank.
     - ``the_swap_is_the_four_packets_in_the_kernels_order``,
       ``the_bank_alternates_with_each_swap`` in
       ``crates/kona/src/window.rs``;
       ``a_swap_flips_the_bank_and_sends_the_four_packets_in_order`` in
       ``crates/kona/src/gltests.rs``
     - :re:`kona platforms/ir/window-packets.md#the-swap-path
       @e7372f14537c; software expectation; software`
