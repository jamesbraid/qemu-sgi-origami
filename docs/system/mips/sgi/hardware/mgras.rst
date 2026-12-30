.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-mgras:

=======================
IMPACT: graphics boards
=======================

Used in :ref:`sgi-ip30` (Octane, Octane2) and :ref:`sgi-ip27` (Origin 2000,
and the Origin 200 with its GIGAchannel cabinet). IMPACT is SGI's :term:`XIO`
graphics family for the Octane and the Origin 2000, Origin 200 and Onyx2, sold
as SI, SI with texture, SSI and MXI and later as the E-series ESI, ESI with
texture, ESSI and EMXI. Each board presents one XIO widget, built around the
HQ4 host interface, with one or two GE11 or GE12 geometry engines, one or two
RE4 raster engines, two PP1 pixel processors per raster engine, and on the
textured boards one TE1 texture engine and its TRAM per raster engine. The
``product`` property picks the board; the default is ``si``. The ``octane``,
``octane2``, ``origin2000-deskside`` and ``origin2000-rack`` machines, and
``origin200`` with a GIGAchannel cabinet, offer it in their graphics slots
(:ref:`sgi-ip30-graphics`, :ref:`sgi-sn-graphics-pipes`), and the overview of
all three graphics families is :ref:`sgi-graphics`.

.. seealso::

   Platform pages: :ref:`sgi-ip30`, :ref:`sgi-ip27`, :ref:`sgi-sn`.

QEMU models the family as ``sgi-mgras`` in two parts, both needing the Rust
library: a build without it (``HAVE_SGI_GPU``) has no ``sgi-mgras``. The engine,
``subprojects/sgi-engines/crates/sgi-mgras`` with its call contract in
``subprojects/sgi-engines/crates/sgi-engine/include/iris_engine.h``, is the Iris engine of the same name,
built from the pinned iris export (``subprojects/sgi-engines.wrap``), and is the board behind the host interface: the command FIFO and
its parser, the raster engines, texture, DMA through the mapping port, the
display control bus (colour maps, DAC, XMAP, VC3) and the picture composed
from the pixel memory. The C shell, ``hw/misc/sgi-mgras.c``, is the HQ4 front
and the widget around the engine, and owns what the engine does not have:

- the widget identity, the register window and its access widths, and the
  registers the HQ4 keeps (interrupt sources, enables and vectors, the
  context-switch handshake, the serial-number master, the GE program
  download ports and the plain storage words);
- the crosstalk interrupt packets, the processor interface's graphics
  credits and the widget error (:ref:`sgi-mgras-interrupts`);
- DMA through the system address space or the XIO fabric, for the addresses
  the engine asks for (:ref:`sgi-mgras-dma`);
- the scan-out hookup: the shell takes the finished picture from the engine,
  gives it to the console and paces the retrace
  (:ref:`sgi-mgras-display`);
- the option window of a video option board on the display control bus
  (:ref:`sgi-mgras-option-window`);
- reset, quiescence at stop and save, and migration.

Everything else behind the window, from the command port to the pixels, is
the engine's. Drawing is therefore covered by the engine's own tests in
``subprojects/sgi-engines/crates/sgi-mgras/tests`` and the shell's contract by qtests
(:ref:`sgi-mgras-tests`), and the page says what the engine does where a
hardware fact is rated, without restating its arithmetic. An engine fault, a
panic or an access that gets no progress from the engine for 30 seconds
stops the machine with an error that names the cause. ``x-engine-inline``
runs the engine inside each access instead of on its own thread, for tests
that need no waits.

Facts are rated as described in :ref:`sgi-ratings`. No IMPACT register
specification is public. The model is a functional profile: it gives the
stock IRIX 6.5.30 kernel, X server and OpenGL client and the stock IP30
:term:`PROM` the registers and command words they use, and draws what those
programs ask for. Most of the board's behaviour here is therefore an
*approximation* or a *software expectation*.

.. _sgi-mgras-sources:

Sources
=======

- SGI's *OCTANE Technical Report*, :src:`octane-technical-report section 4`:
  the chip counts per board (Table 4.1), RDRAM per board, the TE1 and its
  4 MB of TRAM per raster engine, and the even and odd line split between
  two RE4s. It gives no register values.
- The Higher Intellect wiki page on IMPACT, :src:`preterhuman-impact`, for
  the family's configurations and names.
- OpenBSD ``sys/arch/sgi/dev/impact.c``, ``impactreg.h`` and
  ``sys/arch/sgi/xbow/impact_xbow.c`` at ``2df91d80c104``, as software
  expectations: the widget identity, the window offsets, the 64-bit FIFO
  packet, the raster register numbers and names used below (``IR_ALIAS``,
  ``BLOCKXYSTARTI``, ``FILLMODE``, ``PP1SELECT`` and the rest), and the
  console fill and glyph sequences.
- Linux ``arch/mips/include/asm/xtalk/xwidget.h`` at ``2f9060b1db4a`` for
  the widget identity, and ``include/video/newport.h`` at ``db2ddb871435``
  for the VC2, the Newport sibling of the VC3, whose control register
  places its interrupt and video enables at the bits the VC3 uses.
- X.Org's IMPACT driver ``xf86-video-impact`` 0.2.0 at ``b1129f721baa``,
  ``src/impact_regs.h`` and its DMA wait, and Stanislaw Skowronek's Octane
  IMPACTSR framebuffer driver as posted to linux-mips,
  :src:`linux-mips-impactsr-2008`, as software expectations for the DMA
  page list on Octane.
- MAME's Newport model at ``b1da4a1b278c``,
  ``src/devices/bus/gio64/newport.cpp``, for the VC2 timing and
  display-ID table walk the engine applies to the VC3.
- Published ``hinv`` and ``gfxinfo`` output of real boards:
  :src:`mimgfx-origin2000-inventory` (SI with texture, GM10 board),
  :src:`usenet-1123184831` (SI with texture, MOT10 board, Origin 200),
  :src:`nekonomicon-17194` (ESI with texture, MOT10 board, Origin 2000),
  :src:`usenet-338549df` (MXI, Octane), :src:`usenet-8nbvii` (a two-GE
  GE12 board with texture, Octane), :src:`usenet-bqfo2p` (ESSI, Octane),
  and the Octane inventories :src:`nekonomicon-16972` (MXI, GM20),
  :src:`nekonomicon-12262` (EMXI, MOT20) and :src:`nekonomicon-16726610`
  (two ESI, MOT10).
- The IRIX 6.5.30 IP27 kernel, X server and IP27 OpenGL client library,
  the ``hinv`` and ``gfxinfo`` programs, and the stock IRIX 6.5.30 Octane
  IDE diagnostic, read as shipped binaries, as software expectations.
- The IP30 PROM, :src:`ip30-prom-4.17 graphics probe`, which names an
  IMPACT board from its serial-number record.
- The GE11 program IRIX 6.5.30 ships, examined as a file for its record
  format only. Where gr4's reading of its instructions is cited (the
  division, the span walk and the depth registers), the rating is *inferred*.
- The raster tests of the Octane IDE diagnostic in the IRIX 6.4 distribution,
  :src:`ip30-ide-6.4`, read by disassembly and by running its setup routines
  in an emulator with the board stubbed. It holds no model of the board, only
  stored tables to compare with; everything taken from it is a *software
  expectation*, and the tables themselves are not reproduced here. Every code
  address and register value on this page is from that build. The IRIX 6.5
  base build (:src:`ip30-ide-6.5`) and the IRIX 6.5.30 build
  (:src:`ip30-ide-6.5.30`), the program the other IDE statements on this page
  name, hold the same stored tables byte for byte at other file offsets, so the
  stored sums and shapes hold in all three, *software expectation*. Their code
  is recompiled and was not matched routine by routine, so what those builds
  write to the registers is *unknown*.
- gr4, the reverse-engineering notes on IMPACT, branch ``re`` at commit
  ``c86de263648f1cedb1b91a669b5e612380ba4017``
  (https://github.com/jamesbraid/gr4/commit/c86de263648f1cedb1b91a669b5e612380ba4017),
  :src:`gr4 c86de263648f`: the raster arithmetic reference, the readings of
  the diagnostic's raster tests, the board facts, the captured board
  identities, the display control bus word layout and the register names the
  raster arithmetic section uses. Its ratings are restated here, and where it
  says a fact is fitted to stored tables this page says *inferred*.
- Iris's MGRAS engine, built from ``subprojects/sgi-engines/crates/sgi-mgras`` with its tests. It is
  the model, not a source for the hardware: a value that only the engine
  holds is rated *approximation* or left unrated as the model's own, and an
  expectation derived only from its implementation is not evidence.

No IMPACT board has been measured for this model.

.. _sgi-mgras-products:

Products and population
=======================

The table gives each ``product`` value, the chips it carries, and the
board record the model fits on Octane. Counts for SI, SI with texture,
SSI and MXI are *established* by
:src:`octane-technical-report Table 4.1`, which also gives 12 MB of RDRAM
to SI and 24 MB to SSI. The E-series boards carry the same counts with
later parts; that is *inferred* from the first-generation pattern and the
E-series captures, since no E-series datasheet is public. Board names and
part numbers come from published inventories: GM10 ``030-0938`` on an SI
with texture (:src:`mimgfx-origin2000-inventory`), GM20 ``030-0957`` on
MXI (:src:`nekonomicon-16972`), MOT10 ``030-1241`` on ESI
(:src:`nekonomicon-16726610`) and MOT20 ``030-1240`` on EMXI
(:src:`nekonomicon-12262`), all *observed*. That plain SI uses GM10, SSI
GM20 and ESSI MOT20 is *inferred*. Each revision letter is one a capture
shows; GM10 revision U for plain SI is an *approximation*.

.. list-table::
   :header-rows: 1

   * - ``product``
     - ``hinv`` name
     - GE
     - RE4
     - PP1
     - TE1 and TRAM
     - Board record
   * - ``si``
     - SI
     - 1 GE11
     - 1
     - 2
     - none
     - GM10 ``030-0938-003`` U
   * - ``si-t``
     - SI with texture option
     - 1 GE11
     - 1
     - 2
     - 1, 4 MB
     - GM10 ``030-0938-003`` U
   * - ``ssi``
     - SSI
     - 2 GE11
     - 2
     - 4
     - none
     - GM20 ``030-0957-003`` N
   * - ``mxi``
     - MXI
     - 2 GE11
     - 2
     - 4
     - 2, 4 MB each
     - GM20 ``030-0957-003`` N
   * - ``esi``
     - ESI
     - 1 GE12
     - 1
     - 2
     - none
     - MOT10 ``030-1241-002`` J
   * - ``esi-t``
     - ESI with texture option
     - 1 GE12
     - 1
     - 2
     - 1, 4 MB
     - MOT10 ``030-1241-002`` J
   * - ``essi``
     - ESSI
     - 2 GE12
     - 2
     - 4
     - none
     - MOT20 ``030-1240-003`` G
   * - ``emxi``
     - EMXI
     - 2 GE12
     - 2
     - 4
     - 2, 4 MB each
     - MOT20 ``030-1240-003`` G

The model gives an E-series board the engine of its first-generation
counterpart, an *approximation*: no capture shows GE12, the later PP1 or
MGRAS revision 4 behaving differently to software, so only the identity
words and the PP1 revision differ (:ref:`sgi-mgras-identity`). The engine
has three boards, chosen by the counts: Solid IMPACT (one RE4, no TRAM, for
SI and ESI), High IMPACT (one RE4 with TRAM, for the textured boards) and
Maximum IMPACT (two RE4s with TRAM, for MXI and EMXI and also for SSI and
ESSI). The SSI and ESSI therefore have texture the board does not report,
an *approximation*. Every board shows 1280x1024 until the guest loads its
video tables, the screen the stock IRIX timing sets up; the engine then
takes the size from them (:ref:`sgi-mgras-display`). Which boards also
drive 1600x1200 is *unknown*: the report's feature list gives it to MXI
alone while its Table 4.3 lists SI and SSI visuals at that size.

Published Octane inventories give each IMPACT board, single- or
double-width, one widget and one serial-number record, *observed*
(:src:`nekonomicon-16972`, :src:`nekonomicon-12262`). The model presents
one widget per board.

.. _sgi-mgras-identity:

Identity
========

Widget identity
---------------

The HQ4's widget identity is manufacturer ``0x2aa`` and part ``0xc003``,
the pair OpenBSD's ``impact_xbow.c`` matches and Linux's ``xwidget.h``
names, a *software expectation*
(:ref:`sgi-graphics-widget-identities`). The ``manufacturer``, ``part``
and ``revision`` properties set the word at ``0x000004``, read as
``revision << 28 | part << 12 | manufacturer << 1 | 1``: ``0x0c003555``
with the defaults. Revision 0 there is a placeholder; the production
revision is *unknown*.

The IRIX 6.5.30 kernel takes the HQ revision from bits 31:28 of a 32-bit
read at ``0x000000``, and the stock Octane IDE diagnostic accepts the
board only when that same word carries the part in bits 27:12 and the
manufacturer in bits 11:1, warning that a revision below 2 is a
prototype, *software expectation*. The model answers ``0x000000`` with a
full identification word holding the board's HQ revision, 2 on every
board (``0x2c003555``). Bit 0 set there copies ``0x000004``, an
*approximation*. A 64-bit read of ``0x000000`` returns the word in the
upper half and zero below. Why the two offsets carry different revisions
is *unknown*.

How IRIX tells the boards apart
-------------------------------

The IRIX 6.5.30 kernel builds its board record from these reads, and
``hinv`` names the board from the counts and one E-series marker. All of
this is *software expectation* from the kernel and ``hinv`` binaries:

- ``0x072488``, top byte of a 32-bit read: GE count in bits 1:0, MGRAS
  revision in bits 4:2, product ID in bits 6:5. Bit 7 is not read.
- ``0x072408``, top byte: TRAM per raster path. For product 2 or 3 the RE
  count equals the GE count, and each path reports four TRAMs unless its
  two-bit field (bits 1:0 for path 0, bits 3:2 for path 1) is 3. Product 1
  is a one-RE board with no texture.
- ``0x071308``, byte: the attached monitor's ID in bits 7:4.
- ``0x071708``, byte: CMAP revision in bits 2:0, RA revision in bits 6:4;
  bit 7 clear means a video option is fitted (*inferred*: the kernel's
  board-information path reports a video option from it, and the IRIX
  ``impact.so`` video library module takes a board only when that report is
  set). The model clears it while an option board, in practice the
  :doc:`galileo` board, is attached to the option window
  (:ref:`sgi-mgras-option-window`) and reads it set otherwise. The
  mapping from "video option fitted" is *inferred*, so any other board attached
  to the window would also clear the bit, and the Octane's other video options
  are *unknown*. A capture of a fitted board's byte, or a disassembly of the
  kernel's option probes, would settle it.
- ``0x071d00`` under XMAP index byte 4: the PP1 revision in bits 2:0.
- ``0x02c578``: the RE4 revision in bits 7:4.
- ``0x028004``: after the GE program verifies, the low byte is the GE
  revision; 3 or more marks an E-series board. ``0x028000`` is read first
  and discarded.
- VC3 register ``0x1f``: the VC3 revision in bits 7:6.

``hinv`` then prints SI, SSI, MXI or "SI with texture option" for
one or two GEs with or without TRAM, with an ``E`` prefix when the marker
is set. A GE program that fails verification makes the kernel record GE
revision ``0xff``, so the board prints as E-series, *inferred* from the
kernel and ``hinv``.

The stock IP30 PROM takes its E-series mark from the board's
serial-number record instead: a record named ``MOT`` sets it, one named
``GM`` clears it, and a board with no readable record prints as
E-series (:src:`ip30-prom-4.17 graphics probe`), *software expectation*.

Per-board answers
-----------------

The model answers those reads from a per-board descriptor. "Basis" says
where each board's values come from.

.. list-table::
   :header-rows: 1

   * - ``product``
     - ``0x072488`` byte
     - ``0x072408`` byte
     - GE rev
     - PP1 rev
     - CMAP rev
     - Basis
   * - ``si``
     - ``0x45``
     - ``0x0f``
     - 2
     - 0
     - 3
     - *inferred* from the SI with texture captures with the TRAM taken
       away; no textureless SI has been captured.
   * - ``si-t``
     - ``0x45``
     - ``0x0c``
     - 2
     - 0
     - 3
     - *observed* (:src:`mimgfx-origin2000-inventory`,
       :src:`usenet-1123184831`): product 2, MGRAS revision 1, one GE,
       ``GE11 rev B``, four TRAMs.
   * - ``ssi``
     - ``0x46``
     - ``0x0f``
     - 2
     - 0
     - 3
     - *approximation*: no capture. Product 2 and SI's revisions, though
       every captured two-GE board prints product 3.
   * - ``mxi``
     - ``0x66``
     - ``0x00``
     - 2
     - 0
     - 3
     - *observed* (:src:`usenet-338549df`): product 3, MGRAS revision 1,
       the SI with texture's ASIC revisions.
   * - ``esi``
     - ``0x51``
     - ``0x0f``
     - 3
     - 4
     - 3
     - *inferred* from the ESI with texture capture.
   * - ``esi-t``
     - ``0x51``
     - ``0x0c``
     - 3
     - 4
     - 3
     - *observed* (:src:`nekonomicon-17194`): MGRAS revision 4,
       ``GE12 rev A``, ``PP1 rev E``.
   * - ``essi``
     - ``0x72``
     - ``0x0f``
     - 3
     - 7
     - 4
     - *observed* (:src:`usenet-bqfo2p`): product 3, MGRAS revision 4,
       ``PP1 rev H``, ``CMAP rev F``.
   * - ``emxi``
     - ``0x72``
     - ``0x00``
     - 3
     - 7
     - 4
     - *observed* (:src:`usenet-8nbvii`). That this two-GE GE12 board
       with texture is an EMXI is *inferred* from IRIX's naming rule.

Every board answers HQ revision 2, RE4 revision 2, VC3 revision 0 and RA
revision 0, with ``0x071708`` bit 7 set (no video option), as every capture
prints; no capture has a video option fitted. The model clears that bit
while an option board is attached, which is the Octane Digital Video board
(:doc:`galileo`). The VC3 revision field, bits 7:6 of VC3
register ``0x1f``, is read-only, so a guest's write to it does not change the
answer, an *approximation*. Bit 7 of ``0x072488``, never read by IRIX, is 0,
and the ``0x072408`` bytes beyond "path present" or "path absent" are an
*approximation*: IRIX maps fields 0, 1 and 2 alike to four TRAMs. Writes to
``0x072408`` and ``0x072488`` do not change these answers.

``0x071308`` answers monitor ID ``0xf`` in bits 7:4 on every board, what
every decoded Origin capture prints and what selects the kernel's stock
1280x1024 60 Hz timing, *observed* for those captures. The ID belongs to
the monitor, not the board. Bits 2:0 carry the board's CMAP revision
because the stock IDE diagnostic reads them beside ``0x071708``. It fails
a value below 2 and warns at 5 or above, so only 2 and 3 pass silently.
It never compares the two bytes with each other (:re:`gr4
devices/mgras/video-sync.md#6-dac-access-screen-blanking-and-the-identity-checks
@430f284cd624; software expectation; software`). Bit 3 is 0, an
*approximation*. A 32-bit read returns the
byte in bits 31:24.

``0x028004`` holds the board's GE revision, which the shell gives the engine
in its configuration, from reset until the first HQ query
(:ref:`sgi-mgras-hq-commands`), then that query's answer. When a real board
replaces its revision is *unknown*. ``0x028000`` answers 0, an
*approximation*, kept distinct so a guest that took its revision there
would see the difference.

The shell gives the engine each board's PP1 revision, the captured one: A
(0) on the GE11 boards, E (4) on the ESI boards and H (7) on the two-GE
E-series boards, and the XMAP answers it at configuration index 4
(:src:`gr4 c86de263648f devices/mgras/board-identity.md section "Captured values"`,
*inferred*). The stock IDE diagnostic reads the same register as the XMAP
revision and passes only 0 or 1, so it would fail every E-series board as
described here; gr4 records the conflict as open
(:src:`gr4 c86de263648f devices/mgras/board-identity.md section "Open questions"`).
Which side is right is *unknown*; ``gfxinfo -v`` and the IDE tests from one
E-series board would settle it.

.. _sgi-mgras-board-record:

Serial-number record
--------------------

The stock IP30 PROM and IDE diagnostic read the board's serial-number
chip through a MicroLAN master at ``0x011098``: one 32-bit store per bit
slot carries the low-drive time in bits 19:10 and the sample offset in
bits 9:2, and the reader waits for bit 1 (done) and takes the wire level
from bit 0, *software expectation*. With ``board-record=on`` the model
fits a DS2505-class record carrying the board name, part and revision
from the table above and completes each slot inside the store, an
*approximation* of the timing. The Octane machines set it, with the
marked synthetic barcode and serial ``EMUG00`` unless
``board-record-barcode`` and ``board-record-serial`` give others. Without
a record, which is the default and the Origin machines' choice, the
register reads ``0x2``: done, wire low. Real Origin boards carry a record
(:src:`mimgfx-origin2000-inventory`), so this is a known gap.

.. _sgi-mgras-registers:

Register map
============

The board decodes a 2 MiB window, big-endian. Offsets below are from its
start. Registers are 32 bits unless the width column says otherwise. The
shell keeps the HQ4 front's registers itself: an aligned 64-bit read of one
returns it zero-extended, and a 64-bit write to it is ignored, logged and latches the widget error. It
passes the rest to the engine, which answers them at its own host window
(``0x020000`` status, the flag ports, the command FIFO, the GE read-back,
the raster window at ``0x02c000``, the HQ program memory and the whole
display control bus, ``0x070000`` to ``0x077fff``); the notes name those
registers, and the engine's width and data-position rules apply to them
(:ref:`sgi-mgras-dcb`). Reset is a cold reset of the device. Window offsets
``0x020000`` to ``0x020400``, ``0x040000`` to ``0x040030``, ``0x071c00``
and ``0x072000`` match OpenBSD ``impactreg.h``, *software expectation*.
Every other placement, value and side effect is what the IRIX 6.5.30
kernel, X server, OpenGL client or the stock IDE diagnostic uses, and
what the model answers is an *approximation* unless the notes say
otherwise.

.. sgi-registers: base=0x2000f000000
   skip=0x0:see-notes,0x28004:ge-revision,0x2c578:see-notes,0x71308:see-notes,0x71708:see-notes,0x71910:see-notes,0x72408:per-board,0x72488:per-board
   qemu="-M origin2000 -device sgi-mgras,slot=io3"

.. list-table::
   :header-rows: 1
   :widths: 14 22 10 10 10 34

   * - Offset
     - Name
     - Width
     - Reset
     - Access
     - Notes
   * - ``0x000000``
     - HQ identification
     - 32, 64
     - see notes
     - R
     - Full identity word with the HQ revision; writes ignored.
   * - ``0x000004``
     - Widget identification
     - 32
     - ``0x0c003555``
     - R
     - From the properties.
   * - ``0x000020``
     - Reserved half
     - 32
     - 0
     - R0, WI
     -
   * - ``0x000024``
     - Widget control
     - 32
     - 0
     - RW
     - Stored, no effect.
   * - ``0x000030``-``0x00003c``
     - Interrupt destination
     - 32
     - 0
     - RW
     - Upper at ``0x30``/``0x34``, lower at ``0x38``/``0x3c``; each pair
       aliases one register. Carries the widget-error interrupt.
   * - ``0x008000``
     - Pre-selection status
     - 32
     - 0
     - R
     - The kernel polls ``& 0x1eff`` for zero before a context selection.
   * - ``0x011000``
     - Context control
     - 32
     - 0
     - RW
     - Stored. A write must precede a context selection.
   * - ``0x011008``
     - Context word
     - 32
     - 0
     - RW
     - Stored.
   * - ``0x011020``
     - Interrupt status
     - 32
     - 0
     - RW
     - Pending sources; written bits are kept apart and read back ORed in.
   * - ``0x011028``
     - Pending clear
     - 32
     - none
     - W1C
     - Also acknowledges the context handshake.
   * - ``0x011030``, ``0x011038``
     - Context words
     - 32
     - 0
     - RW
     - Stored.
   * - ``0x011040``
     - Interrupt enable set
     - 32
     - 0
     - RW, W1S
     - Reads the enable word.
   * - ``0x011048``
     - Interrupt enable clear
     - 32
     - none
     - W1C
     - Clears enables and the model's error latch.
   * - ``0x011050``
     - Second-level enable
     - 32
     - 0
     - RW
     - Setting bit 4 raises the low-water source at once.
   * - ``0x011058``
     - Second-level enable clear
     - 32
     - 0
     - RW
     - A 1 clears that bit of ``0x011050``; clearing bit 4 drops the
       low-water source. Reads the last value written.
   * - ``0x011060``, ``0x011068``
     - HQ interrupt destination
     - 32
     - 0
     - RW
     - Widget in bits 27:24 and address bits 47:32 in bits 15:0 of the
       upper word; address bits 31:0 in the lower.
   * - ``0x011070``
     - HQ interrupt vectors
     - 32
     - 0
     - RW
     - Low-water vector bits 7:0, general 15:8, retrace 23:16.
   * - ``0x011088``
     - Bring-up word
     - 32
     - 0
     - RW
     - Stored.
   * - ``0x011098``
     - MicroLAN master
     - 32
     - ``0x2``
     - RW
     - :ref:`sgi-mgras-board-record`.
   * - ``0x020000``
     - HQ status
     - 32
     - ``0x53``
     - R
     - Engine. Bits 0 (HQ idle) and 1 (board idle) read set while the engine
       has no queued work and clear while it has, and bits 4 and 6 read set.
       Bit 6 has no source (:ref:`sgi-mgras-hq-commands`). Writes ignored.
       *approximation*.
   * - ``0x020008``
     - FIFO status
     - 32
     - 0
     - R
     - Always empty.
   * - ``0x020010``
     - HQ flags set
     - 32
     - 0
     - RW, W1S
     - Reads the flag word.
       Engine; bits 6, 10 and 19, which the engine uses itself, read as
       written. *software expectation*.
   * - ``0x020018``
     - HQ flags clear
     - 32
     - 0
     - RW, W1C
     - Reads the flag word.
   * - ``0x020028``
     - Retrace acknowledge
     - 32
     - none
     - W
     - Ignored.
   * - ``0x020038``, ``0x020044``
     - Retrace status
     - 32
     - 0
     - R
     - Read zero.
   * - ``0x020100``
     - Bus status
     - 32
     - 0
     - R
     - Engine. Reads 0. *approximation*.
   * - ``0x020200``
     - DMA status
     - 32
     - 0
     - R
     - Engine. Reads 0. *approximation*.
   * - ``0x020400``
     - Command FIFO
     - 64
     - none
     - W
     - Engine. The command FIFO takes OpenBSD's raster packet
       (:ref:`sgi-mgras-normal-fifo`). *software expectation*.
   * - ``0x028000``
     - GE word 0
     - 32
     - 0
     - R
     - Engine. *approximation*.
   * - ``0x028004``
     - GE revision and query answer
     - 32
     - GE rev
     - R
     - Engine. The board's GE revision until the first query, then the
       query's answer (:ref:`sgi-mgras-identity`). *approximation*.
   * - ``0x02c1c4``, ``0x02d1c0``
     - Raster data port
     - 32
     - none
     - R
     - Engine. :ref:`sgi-mgras-raster`. *software expectation*.
   * - ``0x02c574``
     - RDRAM data
     - 32
     - ``0x8``
     - R
     - 8 for an RE the board has, 0 otherwise.
   * - ``0x02c578``
     - RE4 status
     - 32
     - see notes
     - R
     - ``0x100``, RE4 revision in 7:4, selected RE in 3:2, RE count less
       one in 1:0. The selected RE is raster register ``0x112`` bits 1:0 as the
       engine holds it. A write reaches the raster window at the same offset.
   * - ``0x040000``-``0x040030``
     - FIFO thresholds
     - 32
     - 0
     - RW
     - Thirteen words, stored; ``0x040000`` and ``0x040008`` also set the
       engine's command FIFO high and low marks.
   * - ``0x040068``-``0x040088``
     - Scheduler words
     - 32
     - 0
     - RW
     - ``0x040068``, ``0x040070``, ``0x040078``, ``0x040088``; stored.
   * - ``0x040918``-``0x040928``
     - DMA set-up words
     - 32
     - 0
     - RW
     - Three words, stored.
   * - ``0x050000``-``0x054ffc``
     - HQ program memory
     - 32
     - 0
     - RW
     - Engine. 5,120 words; reads return bits 23:0. *approximation*.
   * - ``0x058040``-``0x05804c``
     - GE program ports
     - 32
     - none
     - W
     - :ref:`sgi-mgras-ge`.
   * - ``0x05822c``, ``0x058230``
     - GE read-back
     - 32
     - none
     - R
     - :ref:`sgi-mgras-ge`.
   * - ``0x060008``
     - Bring-up flag
     - 32
     - 0
     - RW
     - Stored.
   * - ``0x061000``-``0x0610fc``
     - Configuration table
     - 32
     - 0
     - RW
     - 64 words, stored; ``0x061038`` is a separate stored word.
   * - ``0x070008``
     - Option board ID
     - 8
     - ``0xff``
     - R
     - Reads ``0xff`` with no option board attached
       (:ref:`sgi-mgras-option-window`). *software expectation*.
   * - ``0x070c30``
     - CMAP selector
     - 16
     - 0
     - RW
     - Engine. The register select and device of the address are gr4's
       decode of the display control bus
       (:src:`gr4 c86de263648f devices/mgras/registers.md section "Word DCB_ADDR"`,
       *inferred*; :ref:`sgi-mgras-dcb`).
   * - ``0x070d18``
     - CMAP data
     - 32
     - 0
     - RW
     - Engine. Auto-increments; the entry's colour is bits 31:8 of the
       word. *approximation*.
   * - ``0x070d88``
     - Colour map command
     - 8 (write), 32
     - 0
     - RW
     - Engine. Stored in both colour maps' command register, which
       the picture does not use. *approximation*.
   * - ``0x071208``
     - Colour map status
     - 8, 32
     - ``0x08``
     - R
     - Engine. Fixed: ready for writes. *approximation*.
   * - ``0x071308``
     - Monitor ID, CMAP 0 revision
     - 8, 32
     - see notes
     - R
     - :ref:`sgi-mgras-identity`.
   * - ``0x071708``
     - CMAP and RA revision
     - 8, 32
     - see notes
     - R
     - :ref:`sgi-mgras-identity`. Bit 7 reads clear while an option board is attached.
   * - ``0x071810``
     - DAC address
     - 16
     - 0
     - RW
     - Engine. Register number in bits 15:8, read back as written.
       *software expectation*.
   * - ``0x071811``
     - DAC register number
     - 8
     - 0
     - W
     - Sets bits 15:8 of ``0x071810``.
   * - ``0x071890``
     - Gamma table data
     - 16 (write), 32
     - 0
     - RW
     - Engine. The 16-bit store loads the next gamma component, red,
       green, blue, then the next row: bits 9:2 from the high byte and bits 1:0 from
       the low byte's low two bits. Reads 0. *approximation*.
   * - ``0x071910``
     - DAC register data
     - 8
     - see notes
     - RW
     - Engine. One byte of the addressed DAC register. *software expectation*.
   * - ``0x071988``
     - DAC mode
     - 8, 32
     - 0
     - RW
     - Engine. Stored. *approximation*.
   * - ``0x071c08``
     - ``PP1SELECT``
     - 8 (write), 32
     - 0
     - RW
     - Stored and read back as written, whatever the XMAP index. The engine
       keeps one XMAP register file and does not route by it
       (:ref:`sgi-mgras-dual-re`). *approximation*.
   * - ``0x071c88``
     - XMAP index
     - 8
     - 0
     - RW
     - The index as written, which the registers from ``0x071d00`` on use:
       the kernel writes 4 here before it reads the PP1 revision
       (:src:`gr4 c86de263648f devices/mgras/board-identity.md section "The identity reads, in the order IRIX makes them"`,
       *software expectation*).
   * - ``0x071d00``, ``0x071d08``
     - XMAP configuration
     - 32
     - 0
     - RW
     - One configuration word, which a byte or word write reaches from
       index 0 to 3. ``0x071d08`` also takes byte writes. ``0x071d00`` reads
       the PP1 revision under index 4 (:src:`gr4 c86de263648f
       devices/mgras/registers.md section "Word PP1_REVISION"`, *inferred*) and
       1 under index 8, an *approximation*.
   * - ``0x071d80``
     - XMAP buffer select
     - 32
     - 0
     - RW
     - One word for each index; the scan-out uses index 0. *approximation*.
   * - ``0x071e00``
     - XMAP main mode
     - 32
     - 0
     - RW
     - One mode word for each window ID, at index 4 times the ID. *approximation*.
   * - ``0x071e80``
     - XMAP overlay mode
     - 32
     - 0
     - RW
     - One mode word for each window ID, at index 4 times the ID. *approximation*.
   * - ``0x071f00``
     - XMAP buffer pointers
     - 32
     - 0
     - RW
     - The word at the current index, read back as written. Index 0 holds
       the scan-out page pointers; the engine shows the stock 1280x1024
       pointers until it is written. *approximation*.
   * - ``0x071f80``
     - XMAP raster link
     - 32
     - ``0x10101``
     - R
     - Fixed: the engine's answer for the register gr4 names ``RE_RAC``,
       writes ignored. *approximation*.
   * - ``0x072008``
     - VC3 index
     - 8, 32
     - 0
     - W
     - Engine. The kernel writes the register number here before it reads
       VC3 register ``0x1f``
       (:src:`gr4 c86de263648f devices/mgras/board-identity.md section "The identity reads, in the order IRIX makes them"`,
       *software expectation*).
   * - ``0x072038``
     - VC3 index and data
     - 32
     - none
     - W
     - Index in bits 31:24, data in 23:8.
   * - ``0x0720b0``
     - VC3 data
     - 16, 32
     - 0
     - R
     - The indexed register; a 32-bit read puts it in bits 31:16. Register
       ``0x0b`` reads the beam's line (:ref:`sgi-mgras-dcb`). *inferred*.
   * - ``0x072190``
     - VC3 SRAM data
     - 16, 32
     - 0
     - RW
     - 32K halfwords; the address auto-increments.
   * - ``0x072408``
     - Board version 0
     - 32
     - per board
     - R
     - Reads the TRAM byte (:ref:`sgi-mgras-identity`); writes ignored,
       an *approximation*.
   * - ``0x072488``
     - Board version 1
     - 8, 32
     - per board
     - R
     - A byte read returns the byte itself; writes ignored. *approximation*.
   * - ``0x073c08``, ``0x073c88``
     - Probe data and strobe
     - 8, 32
     - 0
     - RW
     - Slot 15's registers for register selects 0 and 1, each read back as
       written (:ref:`sgi-mgras-dcb`). *approximation*.
   * - ``0x120400``
     - Command port
     - 32, 64
     - none
     - RW
     - :ref:`sgi-mgras-hq-commands`. Reads ``0xf400`` once ready.
   * - ``0x130400``
     - DMA mapping port
     - 32, 64
     - 0
     - RW
     - :ref:`sgi-mgras-dma`. Reads back the last write.
   * - ``0x130500``
     - Context selection
     - 32
     - 0
     - RW
     - :ref:`sgi-mgras-context`.

The widths are the ones the model accepts. Byte reads are accepted only
at ``0x071208``, ``0x071308``, ``0x071708``, ``0x071910``, ``0x071988``,
``0x071c88``, ``0x072488``, ``0x073c08`` and ``0x073c88``, in the option
window (:ref:`sgi-mgras-option-window`) and in slot 11 at ``0x072c00``; halfword reads only at
``0x071810``, ``0x0720b0`` and ``0x072190``. Any other width at a register
raises the widget error (:ref:`sgi-mgras-interrupts`).

.. _sgi-mgras-dcb:

Display control bus
-------------------

The window from ``0x070000`` to ``0x077fff`` is the display control bus, the
board's side bus to its video chips, and the engine decodes all of it. gr4
reads each 1 KB of the window as one device and the rest of the address as
the transaction: bits 9:7 choose the device's register, bits 4:3 the width
in bytes (0 meaning 4), bit 5 asks the chip to advance its register select
and bit 6 packs data
(:src:`gr4 c86de263648f devices/mgras/registers.md section "Word DCB_ADDR"`),
*inferred*. The engine models device 3 (``0x070c00``, both colour maps at
once), 4 and 5 (colour map 0 and 1), 6 (the DAC), 7 (the XMAP), 8 (the VC3)
and 9 (the board-version bytes), and device 11, which reads 0 and ignores
word writes, an *approximation*. That the same assignment holds on the
hardware is *inferred*: it is the placement of every register the kernel and
X server use. Any other slot has one scratch register for each register
select that reads back what was written, an *approximation*, unless an option
board answers it first (:ref:`sgi-mgras-option-window`).

IRIX probes slot 15. The kernel's I2C probe routine writes the strobe byte
``0x40`` to ``0x073c88``, writes a test byte ``0x55`` and, if that fails,
``0xaa`` to ``0x073c08``, strobes again and reads ``0x073c08`` back, taking a
match as a device present, *software expectation* from a live trace; no kernel
image or routine address is given for it. The model reads both registers back
as written, an *approximation* that satisfies the loopback, and accepts byte
accesses to them. gr4 places the
Corona I2C controller and the multi-channel option's registers in device 11,
at ``0x072c08`` and following
(:src:`gr4 c86de263648f devices/mgras/MGRAS.h`), and records the kernel's
probe of that option as a byte write of ``0xff`` to ``0x072c08`` and a read of
``0x070008`` (:src:`gr4 c86de263648f devices/mgras/registers.md section "Word MCO_ID"`),
*inferred*. The two placements are not reconciled: which slot hosts the I2C
controller is *unknown*. The shell lets byte accesses to slot 11 through
the width check: a byte write there is accepted and ignored and a byte read
returns 0, with no widget error, an *approximation* that may be wrong for the
option's probe.

The data of a register rides in the most significant bytes of a word access:
a register one byte wide is bits 31:24 of a 32-bit load, a three-byte one
bits 31:8, and on a 64-bit access the same in the upper word. The kernel
loads the board-version bytes as words and takes the top byte (it reads the
monitor ID as a byte), and the VC3 data register's 32-bit read puts it in
bits 31:16, both *software expectation* from the kernel binary. The engine applies the same
rule to every register of the bus, an *approximation* for the registers no
software reads at that width.

The XMAP's registers follow the select in bits 9:7: 0 is ``PP1SELECT``, 1 the
index, 2 the configuration word, 3 the buffer select, 4 and 5 the main and
overlay modes, 6 the display buffer pointers and 7 the register gr4 names ``RE_RAC`` (:src:`gr4 c86de263648f devices/cmap/CMAP.h`,
*inferred*). Index 4 of the configuration select is the PP1 revision
(:src:`gr4 c86de263648f devices/mgras/board-identity.md section "The identity reads, in the order IRIX makes them"`).
gr4's constants ``XMAP_REG_REV`` (``0x24``) and ``XMAP_REG_FIFO_CAP``
(``0x28``) name index 4 and index 8 only if the ``0x20`` is a flag on the
index, an assumption. The engine answers 1 at index 8. That the stock IDE
diagnostic's XMAP test wants a low nibble of 1 and the kernel polls the value
nonzero before each display-mode write is the engine's own comment, with no
image address behind it, so the answer is *inferred*; the real value is
*unknown*. The mode registers reset to 0 and the display buffer
pointers read 0 until written, and gr4 gives no reset value for either, so each
is an *approximation*. The link register reads ``0x00010101`` and ignores
writes, which the engine reads as a signature for a link in sync, an
*approximation* whose hardware value is *unknown*.

The VC3's register ``0x0b``, the current scan line (:src:`gr4 c86de263648f
devices/vc3/VC3.h`, ``VC3_VERT_LINE_COUNT``, *inferred*), reads the line the
beam is on: 0 at the start of each frame up to the frame's last line, wrapping
once a frame of the timing the guest loaded (:ref:`sgi-mgras-display`). The
beam starts at line 0 at the shell time of the display enable that loaded a
new timing and moves with the shell's time. Each read also moves it 1 µs, so a
loop that only polls the register still sweeps the frame, an *approximation*:
a bus read's duration is *unknown*. That it counts from 0 and wraps each frame
is *inferred* from the stock IDE diagnostic's waits, which wait for 0, then
for at least 200, then for 0 again, *software expectation*. Before a timing
is loaded the register advances by one on every read and wraps at 1066, an
*approximation*. A write to it holds the value written until the
display is next enabled by a write of register ``0x1e`` with bit 2 set: the
stock IDE diagnostic's VC3 register test stops the timing, writes patterns to
registers 0 to ``0x13`` and reads each back whole, *software expectation*,
and the held value is the engine's way to give that read, an *approximation*.

Registers 2 and 3 position the cursor at its top-left
pixel plus 31, and register ``0x1d`` bits 0 and 1 enable it and bit 3 selects a
64x64 glyph in place of a 32x32 one, *inferred* from the X server's writes and
gr4's register names. Register ``0x1e`` bit 2 enables the display and bit 0
the retrace interrupt, as the VC2's matching bits do in Linux ``newport.h``,
*inferred*. Register ``0x1f``'s revision field, bits 7:6, is read-only
(:ref:`sgi-mgras-identity`).

.. _sgi-mgras-option-window:

Option window
-------------

An option board that adds video to the IMPACT, the Octane Digital Video
board (:doc:`galileo`), answers inside the display control bus. The kernel's option probe
reads one byte at ``0x070008``, after a byte write of ``0xff`` to
``0x072c08``, and takes ``0xff`` as no board
(:src:`gr4 c86de263648f devices/mgras/registers.md section "Word MCO_ID"`,
*established* there for the multi-channel option; that the Digital Video board
answers the same probe is *inferred*). Its video driver, shipped with IRIX 6.5,
uses four register blocks of ``0x400`` bytes at ``0x072800``, ``0x073000``,
``0x073400`` and ``0x073800``, bytes only, *software expectation*; no
registry id or address for that driver is recorded here. What the window is
on the hardware is *unknown*. The probe's byte write to ``0x072c08`` is in
slot 11, not in the window the board answers, so the model accepts and ignores
it and the probe byte reads ``0xff`` with no board
(:ref:`sgi-mgras-dcb`).

The engine offers the shell every access to a slot it has no device for, with
its display lock held. The shell answers the option window's addresses only:
a byte at ``0x070008`` or in a block goes to the board attached with
``sgi_mgras_attach_option_window``, which one board at a time may hold, and
the shell lets those bytes past the width check that every other register
has. With no board the probe byte reads ``0xff``, *software expectation*, and
a block is a scratch register of the engine like any other free slot,
an *approximation*. While a board is attached the shell reads bit 7 of
``0x071708`` clear (:ref:`sgi-mgras-identity`). The engine keeps the shell's
device across a reset and a state load, so a board is not detached by them.
``x-test-option-window`` attaches a stand-in that keeps one byte for each
slot, for the qtests.

.. _sgi-mgras-interrupts:

Interrupts
==========

The board sends XIO interrupt packets: a raise or lower carrying an
interrupt number, at the widget and address its destination register
names. The IRIX 6.5.30 kernel allocates four interrupts for the board,
packs the low-water, general and retrace vectors into ``0x011070`` and
programs one destination at ``0x011060``/``0x011068``, *software
expectation*. The model follows that packing, an *approximation* for the
routing:

- *Low-water*: raised while pending bit 2 is set, which the model sets as
  soon as ``0x011050`` bit 4 is enabled, since its FIFO is always empty.
  ``0x011040`` does not gate it; the real top-level gate is *unknown*.
- *General*: raised while any of pending bits 19 (context selection), 28
  (context image complete), 16 (DMA write fence, :ref:`sgi-mgras-flags`)
  and 10 (swap reached) is set and enabled in
  ``0x011040``, and lowered when none is. The kernel's handler serves one
  source per call and writes the bit it served to ``0x011028``, so a level
  held while any source is pending is *inferred*.
- *Retrace*: one raise packet per retrace while VC3 register ``0x1e`` bits
  0 and 2 are set, and none to lower it. The IRIX kernel sets bit 0 to
  enable the retrace interrupt, never enables it in ``0x011040`` and never
  acknowledges it on the board, *software expectation*; that bit 0 gates a
  per-frame message is *inferred* from that and the VC2's matching enable
  bit in Linux ``newport.h``. The shell reads the register from the engine
  at each retrace and paces the retrace (:ref:`sgi-mgras-display`).
- *Widget error*: the model's own error latch, pending bit 1, set by any
  access the shell rejects (a width or an offset it does not decode), sends a
  packet to the destination at ``0x000030``/``0x000038`` when bit 1 is
  enabled in ``0x011040``, and ``0x011048`` clears it. IRIX's default enable word ``0x3008a200`` leaves
  bit 1 clear.

``0x011040`` sets the enable bits written and ``0x011048`` clears them.
The kernel writes ``0x400`` to ``0x011040`` before a swap and must keep
bit 19 enabled for its next context switch, so a plain store there would
strand the switch; set-and-clear is *inferred* from that, and the stock
IDE diagnostic's register test pairs the two offsets the same way. A
source raised with no destination programmed sends nothing and logs
``LOG_GUEST_ERROR``, once per reset for the retrace. Error sources the
kernel names (FIFO overflow, HQ program error, DMA address error,
privilege violation, DMA access error) are never raised by the model.

The engine's own interrupt cause is one line, which the shell reads after
each pump of the engine: a buffer swap that reaches the HQ sets general
source 10. The shell acknowledges it in the engine when the guest writes
that bit to ``0x011028``. The engine raises the swap interrupt once the draws
ahead of the swap word are finished, an *approximation*: when a real board
raises it is *unknown*.

Every processor store that the processor interface counts into the board's
command-port page returns one credit to the node that sent it as soon as the
engine has taken the store, an
*approximation*: when a real board returns it is *unknown*. A store the
engine cannot yet queue waits with the big lock released, and if the engine
makes no progress for 30 seconds the shell stops the machine with an error
that names the cause. On :term:`SN0` machines the credits go to the :term:`Hub`
the store came through (:ref:`sgi-hub`).

.. _sgi-mgras-hq-commands:

HQ4 command port
================

Command words
-------------

Once a context has been loaded (:ref:`sgi-mgras-context`), 32-bit stores
to ``0x120400`` are command words, and the shell hands each to the engine's
command FIFO, whose parser decodes them. A header carries a class in bits
31:16, a register or opcode in bits 15:8 and a payload length in bytes in
bits 7:0; the payload follows as whole words, so a 3-byte payload takes
one word. A header with bit 31 set opens an inline data block whose byte
length is bits 19:0, with the first byte's offset in its first word in
bits 23:22. This framing is a *software expectation*: it is what the IRIX
6.5.30 kernel and OpenGL client write and what the stock IDE diagnostic
builds. A 64-bit store goes to the engine whole, and between packets it
carries the same numeric packet as ``0x020400`` (:ref:`sgi-mgras-normal-fifo`):
the recordings send their execute writes this way, as ``0x001c450400000018``
for the ``IR_ALIAS`` execute.

The classes IRIX sends, which the engine decodes, are:

- ``0x0018``/``0x0019`` write raster register ``(class & 1) << 8 | reg``,
  and ``0x001c``/``0x001d`` write and execute it
  (:ref:`sgi-mgras-raster`). The kernel's own literals pair the header
  ``0x00180004 | reg << 8`` with a value, *software expectation*.
- ``0x0008``, ``0x000a`` and ``0x000c`` store DMA descriptor registers
  (:ref:`sgi-mgras-dma`).
- Class 0 opcodes the HQ answers itself: ``0xa2`` (state query), ``0xa1``
  (attribute query) and ``0x8b`` (histogram query) put an answer at
  ``0x028004`` and set HQ flag 17; ``0x37`` (swap) raises general source 10
  once the draws ahead of it are finished, without waiting for a retrace.
- ``0x000e0400`` sets HQ flag 16, the fence the DMA writers poll. IRIX also
  sends a sync request, opcode ``0xf2``, and a read fence, ``0x000e0100``,
  *software expectation* from the kernel and client; what the board does with
  them is *unknown*.
- The OpenGL client's packets, which the engine executes itself
  (:ref:`sgi-mgras-ge`).

The IRIX 6.5.30 client clears flag 17, writes a query and polls the flag
with no bound before reading ``0x028004``; the kernel enables source 10,
writes ``0x00003700`` and sleeps until its handler sees source 10,
*software expectation*. The engine sets flag 17 when the worker has run the
query and answers from the GL state its parser keeps or with zero, so a read
of the flag taken before the queued work ran lacks it; the board's true
answers, and when it raises source 10 against its pipe, are *unknown*. Each
is an *approximation*. The engine logs a word it does not support through
QEMU's log (guest errors and unimplemented).

.. _sgi-mgras-flags:

HQ flags
--------

``0x020010`` sets the bits written, ``0x020018`` clears them, and both
read the flag word, *software expectation* from every kernel and client
site. Flag 16 is set by the fence word, flag 17 by a query; the engine sets
neither on its own otherwise. Flag 20 is set and cleared by software only. The
model sets flags when the engine's worker has run the word, an
*approximation*: fence completion order is *unknown*.

For a large DMA write the IRIX 6.5.30 IP30 kernel (request ``0x6d67002b``)
enables source 16 in ``0x011040`` and sleeps unless ``0x011020`` bit 16 is
already set, *software expectation*. The model latches that bit when flag 16
goes from clear to set. ``0x011028`` clears the bit and leaves the flag,
which the client still polls. Clearing flag 16 at ``0x020018`` also clears
the bit, so that a new transfer does not find the last one's. That the two
words share latches this way is *inferred*.

Status
------

The IRIX kernel and client wait for ``0x020000`` bit 0 to be set before a
pixel read (about 2 s in the kernel, unbounded in the client) and for bit
1 to be set as raster idle (3 s in the kernel, unbounded in ``glFinish``);
no IRIX code waits for either to clear, *software expectation*. X.Org's
driver waits for bit 0 after its DMA without a request, so the bit is
*inferred* to read set whenever the board is idle. The engine reads bit 6 set
whatever the board is doing, and its meaning is *unknown*: gr4 defines bits
0, 1, 3, 4, 7, 8 and 12 of the status word and none for bit 6
(:src:`gr4 c86de263648f devices/hq3/registers.md`, *inferred*), so the model's
answer ``0x53`` for an idle engine has no source, an *approximation*. While the
engine has queued work both idle bits read clear and the model's status is
``0x50``; when the board clears either bit is *unknown*.

.. _sgi-mgras-normal-fifo:

Normal FIFO
-----------

``0x020400`` takes OpenBSD's raster packet: a 64-bit write of
``0x0018000400000000`` with the register in bits 48:40, bit 50 for execute
and the value in bits 31:0, *software expectation* from ``impactreg.h``
(:src:`gr4 c86de263648f devices/mgras/registers.md section "Word HQ4_NUMERIC_PACKET"`:
the layout is the driver's, what the board does with each field is not
*established*). The engine's command FIFO decodes it, and OpenBSD's console
fill and glyph rows draw through it. A write of 8 or 16 bits is the shell's
guest error.

.. _sgi-mgras-context:

Context switch
==============

The IRIX 6.5.30 kernel hands the pipe to a graphics process in one
transaction, *software expectation* from the kernel binary: it writes
``0x011000``, polls ``0x008000``, writes ``0x4fc`` to ``0x130500``, sleeps
until general source 19, writes 63 32-bit words of the incoming context
to ``0x120400`` with no header or trailer, and sleeps until source 28.
What the board does with the 63 words is *unknown*.

The shell's rule, an *approximation* of that expectation:

- A write to ``0x130500`` other than a 32-bit ``0x4fc`` after a
  ``0x011000`` write is a guest error. A valid one starts a transaction,
  starts the engine's context switch and raises source 19.
- Writing bit 19 to ``0x011028`` acknowledges it. 32-bit words to
  ``0x120400`` before that acknowledgement are guest errors; after it,
  the next 63 are the context image, which the shell passes to the
  engine's command FIFO.
- The 63rd word completes the transaction, raises source 28 and makes the
  port a command port. No closing word is needed.
- 64-bit writes to ``0x120400`` before any selection are dropped unless they
  are one whole packet with a four-byte payload, which the engine takes: the
  IP30 PROM's console draws that way.

The engine reads the image to find the context's window, buffers and GL
state. When other windows cover part of a GL window, the traced images
(IRIX 6.5 window validation, a *software expectation* seen in a model run)
hold the whole window in screen mask 0 and each covered part in one of masks 1
to 3, with word 3 at ``0x13`` or ``0x17``. The engine loads the masks into the
RE4, keeps mask 0's inside and the other masks' outside, so GL leaves the
covered parts alone. That the board reads word 3's bits 7:4 that way is
*inferred*; overlapping masks and the mask 3 layout (``0x1f``) have not been
traced. A cold reset discards any handshake in progress, including both
acknowledgements. The board's reset retention is *unknown*.

.. _sgi-mgras-dma:

DMA
===

The shell passes the mapping port and the DMA descriptor registers to the
engine, which reads and writes guest memory itself. What it asks of the shell
is a read or write of an address that carries a widget, which the shell
completes in the system address space for widget 0 and through the XIO
fabric for any other; an address that reaches no memory is reported to the
guest-error log.

Mapping port
------------

``0x130400`` takes the same 16:8:8 headers as the command port, and the shell
hands each word to the engine's privileged command FIFO. Class ``0x48``
writes its payload words into a register file starting at the header's
register, *software expectation* from the kernel. Mapping slots ``k`` = 0 to
4 sit there: base high at ``0x20 + 2k``, base low at ``0x21 + 2k``, index
width at ``0x2b + k``, page count at ``0x30 + k`` and control at ``0x4b + k``.
``0x000e0100`` closes a kernel sequence and is ignored. Classes ``0x58`` to
``0x5f`` carry raster registers, because the stock IDE diagnostic writes them
this way, *inferred*; what bit 22 of the header selects is *unknown*. 64-bit
writes are two words, high first. The port reads back the last word written.

Page lists
----------

A slot's page list starts at ``(base_hi & 0xff) << 32 | base_lo`` with the
bits below the entry size cleared, so the low byte of the high word is the
SN0 node, and holds big-endian page-frame numbers of 4 KiB, one for each
page of the transfer. The IP27 kernel writes 64-bit entries starting 24 bytes
into a page; the IP30 kernel and X server write 32-bit entries starting 12
bytes in, and the Octane IMPACTSR driver also keeps a 32-bit table
(:src:`linux-mips-impactsr-2008`), *software expectation*. What the board
keys the entry size on is *unknown*, so the machine states it with the
``page-list-entry-bytes`` property, which the shell gives the engine: 4 on
Octane, 8 elsewhere, an *approximation* that does not model a guest writing
the other layout. An 8-byte entry's frame number is masked to 28 bits, so it
carries the SN0 node in bits 27:20, *inferred* from node addressing; a
4-byte entry names a frame below 4 GiB and the node byte of the base is not
used. A transfer through a slot whose base is parked at a small value, which
the kernel leaves there between transfers, is dropped and logged. The
kernel maps a large buffer a window of pages at a time and the board asks for
the next window on a graphics TLB miss; the engine stops a transfer at the end
of the window the kernel has mapped, an *approximation* that leaves the
refill unmodelled.

The widget of a transfer is in bits 19:16 of the slot's base-high word
(the word the engine reads them from; the control register at ``0x4b + k``
above is a different register, and which of the two carries the widget is
*inferred* from the kernel's slot programming). It is HEART's widget 8 on
Octane and the Hub's on SN0. The engine puts
it in bits 51:48 of every address it hands the shell for the transfer, the
page-table fetch and the data, and leaves widget 0 bare. The shell completes
a bare address in the system address space and any other through the XIO
fabric, as the widget would route it, an *approximation* of the board's
crosstalk master. Inline, a transfer runs inside the access that started it
and goes through the shell's bus callbacks, so it reaches whatever the fabric
routes to the widget; on the worker thread it goes through the engine's RAM
callbacks, which the shell redirects to the fabric for a nonzero widget and
which resolve the address to RAM only, so a threaded transfer to anything
else, a device's registers for instance, fails and is reported as a bus
fault, an *approximation*. An address that reaches no memory fails as a bus
fault and is reported to the guest-error log. How a transfer reaches another SN0
node's memory is *unknown* for the model: no guest has been booted on a
machine with more than one node with an image transfer, and the only node-N
test is the engine's own, against its test memory.

The engine keeps one set of slot registers and keeps them until the next
mapping-port write. In a model run of Discreet Flame 7.0 on IRIX 6.5.13f with
an MXI: the X server programs slot 0 when it starts and copies through it
with kicks ``0xb9`` and ``0xb1``; Flame's OpenGL client reprograms slot 0
for its pixel reads; after Flame exits no write reinstalls the server's
base, and the desktop backdrop the server then copies stays grey or
black. That those copies read Flame's freed page list, and that a board
behaves the same, are *inferred* from analysis of the graphics software
shipped with IRIX 6.5.13f and the IRIX 6.5.30m maintenance release.
Restarting the X server would reprogram slot 0, *inferred* and not
observed.

Image transfers
---------------

Descriptor class ``0x0008`` holds the transfer: pitch at register 4, a
source offset split between registers 5 and 6 that the engine adds, the
row count at 7, bytes per row at 8 and the kick at 11; the destination
box is raster registers ``0x046`` and ``0x047``. A store that reaches
register 11 starts the transfer. The kick byte's bit 0 starts it, bits 2:1
name the mapping slot and bit 3 the direction: clear moves host memory to the
screen, set reads the screen back to host memory, *software expectation* of
what the X server and client send. Each byte offset ``row * pitch + byte``
plus the source offset walks the slot's page list, 4 KiB to an entry.

The X server follows a write-direction kick with the fence word and polls HQ
flag 16 before reusing its buffer, *software expectation*; the engine raises
the flag for that word and not at the end of the DMA. Bit 4 of the kick byte
is set in every X server kick and clear in the OpenGL client's and the
kernel's, *software expectation*.

The OpenGL client's ``glReadPixels`` reads arrive inside its read bracket
with a signature in descriptor class ``0x000a`` and the transfer mode in
raster register ``0x159``: bits 3:0 the context type, bits 7:4 the
format, 8 for RGBA, bits 10:8 the destination address's low three bits
and bits 16:14 a stride skip, *software expectation* from the client
library, with bits 10:8 *inferred*. The client splits a wide row into a
part starting on an 8-byte boundary and a remainder, each its own read
with one descriptor row per image row and the whole row's pitch. Discreet
Flame 7.0 on IRIX 6.5.13f reads its screen and message line this way.

Display lists
-------------

Descriptor class ``0x0008`` register ``0x0c`` with two words, a byte
offset and a size, executes a display list from the page list in slot 4,
which the IRIX kernel installs for the client's list pool just before,
*software expectation*. The engine reads the list through the page list and
follows its chain of ranges and calls with its own parser, *software
expectation* for the client's list format and *inferred* for the board's
order. One list may call lists 64 deep and run up to 2^20 segments, the
engine's bounds, an *approximation*; a list past either, or outside the pool,
stops.

A list runs on the engine's worker, so the store that started it returns
while the board still has work, and status reads busy meanwhile
(:ref:`sgi-mgras-hq-commands`). Status, flag, enable and display-bus accesses
act at once. Words written to ``0x020400``, ``0x120400`` and ``0x130400``
queue behind the work, up to 65,536 operations, after which the store waits
with the big lock released. Every other access waits until the work has
finished. That a board runs a list after the store that started it is
*inferred* from the drivers' waits. Work still running is finished before the
machine stops, so it never migrates. The shell's identity words and the
registers that only hold what is written, such as ``0x040068`` and
``0x040070``, are answered with the big lock released and without waiting
for the engine: no work changes them. The 4 KiB page at ``0x120000``, which
holds the command port, is a region of its own whose stores are posted by
default (``x-posted-command``): TCG then does not end a translation block at
each command word. A store there changes no address space a processor uses,
reads and writes no processor state and never leaves the processor's loop.
What it raises, an error or a crosstalk interrupt packet, reaches the
processor as an interrupt, and a store that must wait for the engine still
waits in the handler. Reads, and the credit a counted store returns, are
unchanged. A register access from inside a graphics head's own work, such as
one board's DMA aimed at another's registers, is refused with a bus error and
logged.

.. _sgi-mgras-ge:

Geometry engines
================

The IRIX 6.5.30 kernel loads GE 0 through data ``0x058040`` and control
``0x058044``, and GE 1 through ``0x058048`` and ``0x05804c``, setting
``0x011000`` bits 5:4 to 2 or 3 around each, then verifies each through
``0x05822c`` and ``0x058230``, *software expectation*. In the model a
control write of ``0x200000`` or ``0x200001`` starts a load into that
slot, bit 0 choosing which half of a read pair comes first; any other
control write ends it, and bit 31 rewinds the read pointer. Data writes
append while loading, up to 178,176 words, past which they are guest
errors. Reads of ``0x05822c`` and ``0x058230`` return the stored words in
pairs, ``0x05822c`` advancing the pair, an *approximation* that satisfies
the kernel's check. The shell keeps the program and migrates it.

The GE11 program IRIX 6.5.30 ships is a flat image of 712,704 bytes:
59,392 records of 12 bytes. A program record holds one 72-bit
instruction as bits 31:0, then bits 63:32, then three zero bytes and bits
71:64; 54,472 of the records are program words in that layout,
a property of the shipped file, a *software expectation*. The upload length the
model accepts is the record count times three words. The instruction set
is *unknown*.

The model never executes the program. The engine reads the OpenGL client's
command words at the port and draws what OpenGL 1.2.1 says they produce,
an *approximation* of the geometry engines' function and not of their
program; it logs a command it does not support, through QEMU's log, and
consumes it by length. The engine answers a query from the GL state its
parser keeps (:ref:`sgi-mgras-hq-commands`). The client's vertex, colour,
normal and index entry points carry a data conversion in bits 29:23 of the
control word: bit 5 converts to float, bit 4 marks signed, bit 3 normalises,
bits 2:0 give the source size (0 for 32 bits, 1 a byte, 2 a short, 4 a
double) and bit 6 appends a fourth component of 1.0, *software expectation*
from the client library's emitters. The engine applies the conversion before
decoding the command. The short vertex forms ``0x59000004``, ``0x39000006``
and ``0x19000008`` carry two components a word from bit 31 down, read signed
and unscaled, *software expectation*, and Discreet Flame 7.0 on IRIX 6.5.13f
draws its panels and outlines with ``glVertex2s``. Load balancing between two
GEs is not modelled: the HQ4 "performs load balancing based on the
filling of the GE11 command FIFOs"
(:src:`octane-technical-report section 4`) and its rule is *unknown*. The
shell does not give the engine a fingerprint of the downloaded program, which
Iris's own board does; whether any engine behaviour depends on it is
*unknown*.

.. _sgi-mgras-gpu:

Host GPU drawing
================

``x-gpu=on`` gives the engine a GPU unit: it draws on a host Vulkan, D3D12 or
Metal adapter and composes the scan-out there. It is off by default and the
``x-`` prefix marks it experimental. A software adapter (lavapipe, WARP) is
refused, because the host CPU would do the drawing: ``SGI_GPU=software`` in the
environment opens only that adapter instead. ``SGI_GPU=off`` makes ``x-gpu=on``
fail at realize, as does an adapter that does not open or is refused, with the
reason in the error. Without it every board draws on
the CPU, on the engine's worker thread or, under ``x-engine-inline``, inside
the access that queues the work.

``-global sgi-mgras.x-gpu=on`` turns it on for every fitted board. The
catalogue names it as the family's ``gpu-property`` but lists no setting for
it, since it is rated *model capability, not hardware*.

The engine is built on the host device that exports the shared-memory
display's GPU images, so a viewer that imports them (:ref:`display-shm`) is
lent the picture: the engine composes straight into an image made at the
picture's size, with no readback and no CPU scan-out. The CPU frame is made
only for a viewer on shared memory, a screendump or a console, by reading the
whole picture back (the CPU path's compose of only the marked rows does not
apply). The wait for the GPU and the copy run on another thread, so the main
loop goes on and the console update, screendump or sample that asked finishes
when the frame has arrived. The compose is still submitted under the big lock
and the device lock. On an RTX 4090 with draws streaming that held the big lock
5.6 ms per readback on average and 8.8 to 19.8 ms at most before the change,
and 1.0 to 1.3 ms and 4.9 to 14.6 ms after (the submit plus the completion
work). The submit is not bounded: it waits for the engine's current batch.
A software adapter compiles a kernel when it first runs, not when its pipeline
is made. On lavapipe with a cold shader cache the raster kernel takes 54 to
81 s, and the submit that follows the first draw waits for it. Mesa's disk
cache keeps the compiled kernel, so only the first process after the cache is
cleared pays. Running the kernel at start-up moves the wait there, since
creating the scan-out pipeline blocks behind the compile, and does not shorten
it. A tap's per-retrace update waits for a read in flight, under the big
lock, and then reads back under it as well. If the adapter cannot export its
images the viewer gets shared memory, as for every board. A video option
board's overlay windows are drawn into the lent frame
(:ref:`sgi-mgras-video-overlay`).

A lent frame shows what the board has submitted to the GPU and waits for none
of its queued work, as the CPU frame does not either. A draw that spans two
batches can show half of itself for one frame. Each batch ends with the
engine's damage marks, which wake the viewer, so the next frame has the rest.
The marks are the same ones the CPU frame composes by; the lent compose is
always the whole picture, whatever rows they name. A loss of the GPU device
stops the machine, and because the engine shares the display's device, a loss
from display work also faults the engine.

.. _sgi-mgras-raster:

Raster engine
=============

The engine keeps the raster registers, numbered 0 to ``0x3ff``, written by
command-port and normal-FIFO records, and a write that carries the execute
mark runs the primitive the instruction register holds. OpenBSD's driver
paints a block with a fixed sequence: the fill mode, the colour and the two
corners, which only set the operation up, and then ``IR_ALIAS`` (``0x045``)
with the execute mark, the one write that paints, a *software expectation*
for the order and *inferred* for what each write does
(:src:`gr4 c86de263648f devices/re4/2d-transactions.md`). The engine
paints a fill on that write only. For a glyph row the same write arms the
rectangle and the ``CHAR_H`` and ``CHAR_L`` executes that follow supply the
row's bits, *inferred* from the driver's use. What the engine does not support
it logs through QEMU's log.

Register ``0x16d`` (``DRBPOINTERS``) names the draw buffer as two page
fields, page A in bits 9:0, the page drawn and read, and page B in bits
19:10, which the X driver sets equal to A for a single-buffered window,
*software expectation*; how the board decodes the fields is *unknown*. The
X server loads whole words from its video-format files: a board with one
raster engine gets main ``0x90240`` and overlay ``0x101c0``, a board with
two, the MXI and EMXI, main ``0xc8240`` and overlay ``0x380e0``, *software
expectation*. The engine takes what a draw writes to from the page pointer
and the PP1 fill mode's draw-buffer field, which says whether the buffer is
an overlay or a 36-bit one; how the board decodes other page values is
*unknown*. The IRIX 6.5.30 desktop on one-engine boards and the IRIX 6.5.13f
4Dwm menus on an MXI draw through this.

The X server reads small boxes through the data port: after an
``IR_ALIAS`` execute with ``0x102`` = ``0xa``, each 8-byte unit is read as
``0x02d1c0`` then ``0x02c1c4``, two 4-byte pixels a unit, rows from the
top, *software expectation* for the server's reads and *inferred* for the
layout. No capture holds the words the data port returns for a one-byte
colour-index read, so what a board answers there is *unknown*; the engine
returns the bytes in the high end of the first word and then zero, an
*approximation*.

The engine's pixel memory is its own layout, an *approximation*: the report
builds the frame buffer from 36-bit buffers and 9-bit overlay buffers
(:src:`octane-technical-report section 4.4.14`), and the engine keeps them as
pages of 192 by 16 pixels of a 36-bit buffer or 768 by 16 of the overlay
buffer, a buffer being a run of pages from a page pointer, each page in
plain row order. How a real page spreads over the RDRAM chips, the plane
packing, the interleave and the clear values are *unknown*
(:src:`gr4 c86de263648f devices/mgras/visual-buffers.md`).

Deep double-buffered visuals
----------------------------

A deep double-buffered visual keeps 8 bits per component in both buffers.
Two-RE boards offer one in their ordinary video formats. On an SI under
IRIX 6.5.13f, Discreet Flint 7.7.2SE finds none in the default format, and
``1280x1024_60_32db``, which ``setmon -x`` selects, offers an RGBA 8/8/8/8
double-buffered visual with no depth buffer beside the 12-bit
double-buffered ones with depth, *software expectation*. The one-RE
``1280x1024`` ``32db`` format files give main draw-buffer word ``0x240``,
pages ``0x240`` and 0, against ``0x90240``, both pages ``0x240``, in the
plain files, and list two visible banks where the plain files list one
of the same two, *software expectation*. So the second colour buffer is
page 0, the bank the plain format does not display, and the format has
no third bank for depth, *software expectation*.

The OpenGL client takes its draw-buffer and read-buffer words for such a
visual from the visual, not the board, *software expectation*. Discreet
Flint 7.7.2SE on an SI in ``1280x1024_60_32db`` sends draw-buffer word 4
for its back buffer and the read tuples ``(0, 2, 0x404)`` and
``(2, 0, 0x405)``, the words the SSI client sends, *software expectation*.
The IRIX kernel's swap path takes no account of the RE count, *software
expectation*.

A real one-RE board in a ``32db`` format most likely keeps the deep
visual's second buffer in the planes that hold depth and stencil in the
plain format, *inferred* from page 0 being that bank. The engine places each
buffer by the page pointers the guest writes, so whether the second buffer
shares planes with depth follows from those pointers, and a window whose XMAP
buffer-select bit is set shows the second DIB page (:ref:`sgi-mgras-display`).
A test that would settle the hardware question: under ``32db``, overlap a
deep double-buffered window and a 12-bit window with 24-bit depth and 8-bit
stencil, clear depth in the second window, swap the first, and read back the
first window's back buffer. Shared planes show the depth clear there.

.. _sgi-mgras-raster-arithmetic:

Raster arithmetic
=================

This section gives the register-level arithmetic of the raster path: what
reaches the RE4 and the PP1 and what ends up stored. It says what the board
is expected to do, not what the model does; what the engine does with it is
under :ref:`sgi-mgras-raster-model`. No IMPACT board has been measured, so no rule
here rests on a hardware measurement. Most of it is a *software expectation*
from the Octane IDE diagnostic, which draws primitives, reads them back and
compares them with stored tables, or is *inferred* by fitting those tables.
The addresses and register values are those of its IRIX 6.4 build; the
stored tables are the same in later builds (:ref:`sgi-mgras-sources`). The tables are SGI data and are not
reproduced: this page gives their shapes, image addresses and stored sums.

Positions and edges
-------------------

The RE4 keeps 8 bits of subpixel precision, *established*
(:src:`octane-technical-report sections 4.2.3 and 4.4.1, pp. 4-8 and 4-13`). The diagnostic's
host setup adds 49151.5 to each window x and y in double precision, converts
the sum to single precision and sends the float's bit pattern
(:src:`ip30-ide-6.4 0x208673a0-0x208673c8`), *software expectation*. Sums
from 32768 up to 65536 have single-precision steps of 1/256, so the 23-bit
mantissa holds the position as 24.8 fixed point: x = 0 goes out as
``0x473fff80`` and x = 23 as ``0x47401680``. That the board reads the mantissa
as the position, and that the 0.5 in the bias is a pixel-centre offset, not a
rounding offset, is *inferred*: no read of the board shows how it takes the
word
(:src:`gr4 c86de263648f devices/mgras/raster-reference.md section 1`). How the
geometry engine's add rounds to the 1/256 grid is *unknown*: the diagnostic's
add runs on the host.

The diagnostic's triangle setup routine and its register-write helper
(:src:`ip30-ide-6.4 0x208671f4, 0x2082ae2c`; worked values in
:src:`gr4 c86de263648f devices/mgras/ide-raster-tests.md section "Triangle setup"`)
write these registers:

.. list-table::
   :header-rows: 1

   * - Registers
     - gr4 names
     - Written by the diagnostic
     - Rating
   * - ``0x003``, ``0x004``, ``0x005``
     - ``tri_y_top``, ``tri_y_mid``, ``tri_y_bottom``
     - the biased float of the top, middle and bottom vertex's y
     - *software expectation*
   * - ``0x000``, ``0x001``, ``0x002``
     - ``tri_x_major``, ``tri_x_upper``, ``tri_x_lower``
     - the biased float of x plus the edge's slope times the fraction of y:
       the long edge and the top-to-middle edge at the top vertex, the
       bottom-to-middle edge at the middle vertex
     - *software expectation*
   * - ``0x006`` to ``0x00b``
     - ``tri_slope_major_hi`` to ``tri_slope_lower_lo``
     - each edge's slope, -dx/dy times 2^24 as a signed 64-bit value, high
       word then low word: the long edge, then top-to-middle, then
       bottom-to-middle
     - *software expectation*

The diagnostic's setup routine expects the vertices listed top, middle,
bottom, with the middle vertex right of the long edge, as every test lists
them; the other orders take branches nobody decoded, *unknown*
(:src:`ip30-ide-6.4 0x208671f4`). The slope formula is fitted to logged
register values, *inferred*, and the low bits of a slope carry
single-precision error from the host's arithmetic, so the formula does not
give them, *unknown*
(:src:`gr4 c86de263648f devices/mgras/ide-raster-tests.md section "Triangle setup"`).
That the geometry engine divides in float from a reciprocal seed is *inferred*
from gr4's reading of a shipped geometry-engine program, the reading the span
walk and the depth registers below also rest on; the seed's accuracy is *unknown*
(:src:`gr4 c86de263648f devices/mgras/raster-reference.md section 1`).

A span walk then covers the triangle. Spans run down in -Y from the top
vertex, starting at ``x = x0 + slope * (y0 - floor(y0))`` on the top
scanline, with the first pixel ``ceil(x0)`` for a left-to-right span and
``floor(x0)`` for a right-to-left one, *inferred* from the same reading
(:src:`gr4 c86de263648f devices/mgras/raster-reference.md section 2`). The stored red, green and blue triangles of the diagnostic (16 rows
by 24 columns, 172 covered pixels each) fit one rule on all sixteen rows. A
pixel is covered when its centre ``col + 0.5`` lies left of the right edge
evaluated at the integer scanline ``y = row + 1``, the left vertical edge at
x = 0 covering the centre at 0.5 and the apex row staying empty, *inferred*;
which table row is screen row 0 is not pinned. A centre exactly on the right
edge is not lit: the row where that edge sits at x = 11.5 holds 11 pixels, not
12, *software expectation* from the stored image. Which of a left, top or
bottom edge owns an exact-centre sample is *unknown*, because no stored row
puts a centre on one
(:src:`gr4 c86de263648f devices/mgras/ide-raster-tests.md section "What the stored images show"`;
the red table at :src:`ip30-ide-6.4 0x20953380`).

Colour, alpha and dither
------------------------

Colour and alpha are iterated in 12 bits, *established*
(:src:`octane-technical-report section 4.2.3, p. 4-8`). A colour register holds a
12.12 value: the start is the colour times ``0xFFF000``, from the constants
``16773120.0`` and 2^24 in the diagnostic's setup pool
(:src:`ip30-ide-6.4 0x209321a0-0x209321b0`), *software expectation*. The
colour is a plane in screen space, with no per-pixel 1/w, *inferred*
(:src:`gr4 c86de263648f devices/mgras/raster-reference.md section 3`). The
registers are ``0x05c`` to ``0x05f`` (``color_red`` to ``color_alpha``) for the
start, then an edge and a span delta for each channel in ``0x060`` to ``0x067``
(``color_red_edge``, ``color_red_span`` and so on). The deltas are
``-trunc(dC/dy * 0xFFF000)`` and ``trunc(dC/dx * 0xFFF000)``, fitted to logged
values, *inferred*
(:src:`gr4 c86de263648f devices/mgras/ide-raster-tests.md section "Triangle setup"`).
The stored triangles fit the plane evaluated exactly at ``x = col`` and
``y = row + 1``, with no half-pixel centring, to within 0.05 of a level on
average and one level at worst, *inferred*
(:src:`gr4 c86de263648f devices/mgras/ide-raster-tests.md section "What the stored images show"`).

The colour store is an ordered dither, *inferred* by fitting the three stored
colour triangles
(:src:`gr4 c86de263648f devices/mgras/ide-raster-tests.md section "What the stored images show"`);
the dither's enable state is not decoded. From the 24-bit
register sum at the pixel:

1. round to 12 bits (add ``0x800``, drop 12 bits) to get x;
2. scale as the diagnostic's own constant-colour routine does
   (:src:`ip30-ide-6.4 0x20835714`), ``y = x - (x >> 8)``;
3. keep ``y >> 4`` as the level and ``y & 15`` as the fraction;
4. store the level plus one when the fraction is greater than the threshold
   at (row mod 4, column mod 4), rows and columns counted from the table's
   origin.

The thresholds that fit are the classic 4 by 4 Bayer matrix, unshifted and
untransposed, *inferred*:

.. code-block:: text

    0  8  2 10
   12  4 14  6
    3 11  1  9
   15  7 13  5

All 516 channel samples of the three triangles reproduce with it. The samples
bound some cells to a few values, so this is the canonical member of a small
family, not the only matrix that fits, and an offset of minus half a 12-bit
step with the compare changed to "not less than" fits as well, so the split
between bias and compare is not pinned. A constant 0.5 colour alternates
between its two neighbouring levels by row, as the matrix predicts. Whether
dither applies to the 12-bit and 4-4-4-4 pixel types is *unknown*: only 8-8-8-8
tables were fitted
(:src:`gr4 c86de263648f devices/mgras/raster-reference.md section 13`).

Depth
-----

Depth is iterated in 24 bits, *established*
(:src:`octane-technical-report section 4.2.3, p. 4-8`). The depth registers
(``depth_hi`` and ``depth_lo`` at ``0x068`` and ``0x069``, with span and edge
steps at ``0x06a`` to ``0x06d``) hold the value times ``0x1000`` as a 64-bit
pair and step like a colour plane, *inferred* from a microcode reading
(:src:`gr4 c86de263648f devices/mgras/raster-reference.md section 4`). The
rounding of the float-derived start and slopes to 24 bits, and of the per-pixel
accumulation, is *unknown*: the diagnostic's depth-triangle tables are not
decoded, so no stored image says anything about depth.

Lines and points
----------------

An integer line takes its two end points in ``0x040`` (``line_xy_start``) and
``0x041`` (``line_xy_end``), packed with x in the high half and y in the low
half, *software expectation* from the diagnostic's line routine
(:src:`ip30-ide-6.4 0x20897638`). The diagnostic starts the line with a
separate trigger write, not by the register writes themselves, *software
expectation*. The line is Bresenham with a rounding option in the master
configuration (bit 4) and a skip-last-pixel option in fill mode (bit 10) that
the X server sets for cap style, *software expectation*
(:src:`gr4 c86de263648f devices/mgras/raster-reference.md section 12`). So an
integer line draws both end pixels unless fill mode bit 10 is set, *inferred*:
the diagnostic's integer line, from (12, 0) to (12, 10) with that bit clear,
stores 11 pixels
(:src:`gr4 c86de263648f devices/mgras/ide-raster-tests.md section "Line draw"`).

A float-endpoint line takes its first vertex as biased floats in ``0x00c`` and
``0x00d`` and its second in ``0x00e`` and ``0x00f``, *software expectation*
from the line routine (:src:`ip30-ide-6.4 0x20897638`;
:src:`gr4 c86de263648f devices/mgras/ide-raster-tests.md section "Line draw"`);
the public driver's name for ``0x00c`` is the line's x start
(:src:`openbsd-sgi 2df91d80c104 sys/arch/sgi/dev/impactreg.h`, ``GLINE_XSTARTF``),
which agrees, *software expectation*. The step registers ``0x010`` and ``0x011`` hold the
second vertex minus the first, normalised to 1.0 on the major axis, as s.24
values, *software expectation*. All five diagnostic lines run toward larger
coordinates, so no negative step was seen: that the values are signed is
*inferred*, and the convention for a line toward smaller coordinates is
*unknown*. A float line stops one pixel short of the vertex in ``0x00e`` and
``0x00f``: the red and green lines leave the last row of their table empty, and
the blue lines stop one pixel before their second vertex, *inferred* from the
stored lines
(:src:`gr4 c86de263648f devices/mgras/ide-raster-tests.md section "Line draw"`).

A smooth line writes a weight table through ``0x15c`` (``device_addr``) and
``0x15d`` (``device_data``): the address ``0xb0000000``, then 64 weights
counting down from 255 in steps of 4, the sequence twice, and a second block
address with 32 further writes, *software expectation* from the diagnostic's
table loader (:src:`ip30-ide-6.4 0x2083bccc`). Reading the first 64 weights as a cross-section filter indexed by
distance in 1/64 pixel, ``k = 64 d``, gives the weight ``a = 255 - 4 k``, and
a pixel then stores the line's colour blended over a zero destination with
source alpha ``a``. In 12 bits, with ``a' = a + (a >> 7)``, colour is
``4095 * a' >> 8`` and alpha ``4095 * a' * a' >> 16``, each reduced with
``y = x - (x >> 8)`` and dithered as above, *inferred*: it reproduces all 27
pixels of the stored smooth line
(:src:`gr4 c86de263648f devices/mgras/ide-raster-tests.md section "Line draw"`).
How the loader's index rounds between whole
1/64 steps, what the second 64-entry block does, and the slope correction and
end fade the report describes
(:src:`octane-technical-report sections 4.4.4.1 and 4.4.4.2, p. 4-14`) are
*unknown*. The blend is source alpha over one minus destination alpha, from factor register
``0x165`` (``blend_factor``) written ``0x80000074`` then ``0x7880c8c4`` with
fill mode ``0x161`` bits 3 and 1:0 set, and it stays on for the stippled lines
that follow, *inferred* from one stored pixel and the alpha triangle
(:src:`ip30-ide-6.4 0x20897638`;
:src:`gr4 c86de263648f devices/mgras/ide-raster-tests.md section "The alpha triangle, resolved"`);
the encoding of the destination nibble is not defined by any source. Antialiased
points cover a 2 by 2 block of pixels and antialiased lines two pixels,
*established* (:src:`octane-technical-report sections 4.4.3 and 4.4.4, pp. 4-13 and 4-14`); the
diagnostic's point table is not located, so the direction of the point weights
and the aliased point footprint are *unknown*.

Line stipple keeps its 32-bit pattern in ``0x15a`` (``line_stipple_pattern``)
and a repeat and control word in ``0x15b`` (``line_stipple_repeat``), written
only when the line is stippled, *software expectation* from the diagnostic's
line routine (:src:`ip30-ide-6.4 0x20897638`), which stores ``0x15b`` first.
Stock IRIX 6.5.30 software writes the same two registers, ``0x15a`` first with
a solid 32-bit pattern, then ``0x000f0000`` in ``0x15b``, in the recorded
session ``tests/data/mgras/gl-deep-swap-clock-ssi.replay``, *software
expectation*. Bits 19:16 of the repeat word are ``0xf`` in both. Reading the
field as the repeat count less one fits neither: it would give 0 for the
replay's solid pattern, and the diagnostic's dots change every pixel, so the
field and the other bits are *unknown*. Counted from each stippled line's first
vertex, the diagnostic's dots are on, off, on, off, on: the lines from (0, 5)
to (5, 5) and from (5, 5) to (10, 5) light x = 0, 2, 4 and x = 5, 7, 9, *inferred*
from the stored lines, and an index by absolute x fails. The stored lines show
five dots each, since a line stops one pixel short of its second vertex, and the
diagnostic's pattern holds that run from four starts: bit 31 read down, bit 10
read down, bit 6 read up and bit 27 read up, of which gr4 lists the first and
third. None is excluded, so the dot order is *inferred* with these open
(:src:`gr4 c86de263648f devices/mgras/ide-raster-tests.md section "Line draw"`).

The IDE diagnostic as the acceptance standard
---------------------------------------------

The diagnostic draws a primitive, reads the region back by DMA or PIO and
compares it with a table stored in the program: ``(read & mask) == (expected &
mask)`` for each 32-bit pixel word, the mask all ones for the 8-8-8-8 scenes
(:src:`ip30-ide-6.4 0x2081bd5c, 0x20831254`), *software expectation*. With the signature option it also compares a value read from the
board with a stored sum (:src:`ip30-ide-6.4 0x2084b994`). That sum is the plain
wrapping 32-bit sum of the table's words, not a CRC, for every table checked;
whether the board's signature register accumulates the same sum is *unknown*.
The stored sums, all *software expectation*
(:src:`ip30-ide-6.4 0x20953380`, the data base of the tables;
:src:`gr4 c86de263648f devices/mgras/ide-raster-tests.md section "How a test passes or fails"`):

.. list-table::
   :header-rows: 1

   * - Scene
     - Table, rows by columns
     - Image address
     - Stored sum
     - What a model needs that is not specified
   * - red triangle
     - 16 by 24
     - ``0x20953380``
     - ``0x54005595``
     - memory starting zeroed and the pixel-processor initialisation run
       first, both *inferred*
   * - green triangle
     - 16 by 24
     - ``0x20953980``
     - ``0x5455be00``
     - the pixel-processor initialisation run first and the clears covering
       the area, both *inferred*
   * - blue triangle
     - 16 by 24
     - ``0x20953f80``
     - ``0xa7180000``
     - the same two conditions as the green triangle
   * - alpha triangle
     - 16 by 24
     - ``0x20954580``
     - ``0xf1563e81``
     - the destination blend factor the image implies against the factor
       written, and the blend enable bit
   * - five lines
     - 17 by 14
     - ``0x20954b80``
     - ``0xc584ed6b``
     - the repeat word's fields, the fill mode's pixel type bits and the dot
       order's two readings
   * - stipple triangle
     - 16 by 24
     - ``0x20954f38``
     - ``0xaa0055aa``
     - the primitive, the pattern and the state

The three colour triangles are specified by the register values in
:src:`gr4 c86de263648f devices/mgras/ide-raster-tests.md section "Replay readiness"`,
on the conditions the table lists.
The depth, point, block, logic-operation, dither, character and texture scenes
have stored sums but no decoded draw sequence or no located table, so they
bound none of the arithmetic above.

A wrapping sum cannot see permuted pixels or errors that cancel, so the sums
are a smoke check. The standard is a word-for-word comparison of every compared
word against the table read in place from the image, under the diagnostic's
mask. The tables are not in this tree. A model meets the standard for a scene
only when no word differs; the engine's own test reads the tables in place
from the diagnostic image (:ref:`sgi-mgras-raster-model`). The dither's
thresholds were fitted to the three colour tables together, so matching those
three after choosing a matrix is not independent evidence; the lines and later
scenes are the held-out checks.

Maximum IMPACT and High IMPACT
------------------------------

The Octane SI, with or without the texture option, carries one RE4 and two
PP1; the SSI and the MXI carry two RE4 and four PP1, *established*
(:src:`octane-technical-report Table 4.1`). The family sold the textured one-RE4 boards
as High IMPACT, the one-RE4 board without texture as Solid IMPACT and the
two-RE4 boards as Maximum IMPACT
(gr4's note, :src:`gr4 c86de263648f devices/mgras/board-facts.md facts 1 and 4`). With two
RE4 one processes the even lines and the other the odd lines, *established*
(:src:`octane-technical-report sections 4.2.3 and 4.3, pp. 4-8 and 4-12`), and
column ``x`` goes to PP1 ``x & 1``, *inferred* from the diagnostic's pixel
mapping
(:src:`gr4 c86de263648f devices/mgras/two-re.md section "Which engine draws which rows"`),
which gr4 read from the 6.5.30 build. The facts above describe one RE4 and one
set of stored tables, and no table or fit separates a one-engine board from a
two-engine one. Carrying them to Maximum IMPACT is *inferred* from the shared
RE4 and PP1 parts. Whether the row split changes edge ties, the dither's row
phase or span ownership is *unknown*; a readback of the diagnostic's scenes
from a two-RE4 board would settle it.

.. _sgi-mgras-raster-model:

What the engine does
--------------------

The engine draws a primitive from the raster registers by arithmetic fitted
to the stored tables above, on its CPU raster unit. Its test replays the
diagnostic's register streams for the red, green and blue triangles and the
five lines and compares every word against the stored tables, read in place
from the diagnostic image: 0 of 384 words differ for each triangle and 0 of
238 for the lines, on every engine path the test covers. The stored tables are
a *software expectation*, and the engine matching them is a statement about
the engine, not the board. The test skips when no image is given, so a build
without the image checks the scenes' stored sums and row counts only, a smoke
check. The dither's thresholds were fitted to the three colour tables
together, so those three words-for-word matches are not independent
evidence; the lines are the held-out check.

The alpha and stipple triangles and the depth, point, block, logic-operation,
dither, character and texture scenes have no decoded draw sequence or no
located table, so no claim is made about them. Wherever the engine's
arithmetic is not fitted to a stored table, as for depth, points, smooth line
weights beyond the stored smooth line, antialiasing and the effects of blends
and logic operations, its rules are each an *approximation* of the
arithmetic above. The engine implements them for the GL commands and the
raster registers the IRIX software sends; its other cargo tests (the
stored-state, parity, conformance and quiesce tests, and the replays of
captured register streams) pin the engine and are no evidence of the
hardware.

.. _sgi-mgras-tram:

Texture memory
==============

The textured boards add one TE1 and 4 MB of TRAM per raster engine
(:src:`octane-technical-report Table 4.1, sections 4.2.4-4.2.5`),
*established*. A board without TRAM textures in software: the OpenGL
library uses hardware texturing on an Octane SI only with the texture option
(:src:`gr4 c86de263648f devices/mgras/board-facts.md fact 7`, *established*).
No texture window exists in the aperture: texture registers travel as raster
register records on the command port, *software expectation* from the kernel
and client. The IRIX kernel manages each TRAM path as 256 blocks of 16 KiB,
gives each GL context a run of blocks, and saves and restores another
context's blocks as 64 rows of 64 32-bit words through the mapping port,
*software expectation*.

The engine keeps the board's TRAM in that block shape. How the board lays
texels into TRAM is *unknown*, so the layout inside a block is the engine's
own, an *approximation*; what it guarantees is that a save and a restore
invert each other. Its filtering, wrap, detail-texture and texture-environment
arithmetic is its own as well, each an *approximation*.

.. _sgi-mgras-display:

Display and timing
==================

The engine composes the picture from its pixel memory and the state of the
display control bus: the window IDs, the XMAP modes, the colour maps, the DAC
and the cursor. The shell asks it for the finished frame, 8 bits per
component, when the engine has drawn or a bus store changed the picture and
the console next updates, and gives it to the scan-out unchanged. A store that
leaves every stored value the picture reads as it was, such as an index or an
entry written over itself, changes nothing. The size of the frame is the
display's: the shell sets the console's mode again when the engine reports
another.

Display path
------------

Each pixel's window ID comes from the VC3's display-ID tables in its
SRAM: register 4 points at the main planes' frame table and register 5
at the overlay's; a frame table holds one word per line pointing at a run
list of 16-bit entries, starting column in bits 15:5 and window ID in
bits 4:0. A run list ends at column ``0x7ff`` and the frame table at
``0xffff``. The layout follows MAME's Newport VC2 model and matches every
table the IRIX X server builds, *inferred*.

The window ID indexes the XMAP main mode. Bits 4:0 are a format and bits 9:5
a block of 256 colour map entries. Format 1 shows the pixel as an 8-bit
colour index, format 3 as a 12-bit one, formats 5 and 7 as pairs of 12-bit
and 15-bit RGB pixels whose buffer-select bit chooses the half to show, and
the RGB formats ``0x15`` and ``0x19`` as 24 and 36 bits of RGB, *inferred*
from the 6.5.22 X server's mode words on an IP28 HighImpact board, not an
Octane or an Origin, so that the same words hold here is a carry-over of
components
(:src:`gr4 c86de263648f devices/cmap/CMAP.h`). Format 3 as a 12-bit index is
gr4's own reading, and ``0x19`` comes from a trace and not from a board
capture; 4, 8, 19 and 23 are seen there with their role not decoded. The engine shows every format from 4 up as
RGB through the low 24 bits of the pixel, which leaves the top bits of a 36-bit
pixel unshown, and formats 0 and 2 as a 12-bit index, each an
*approximation*. A nonzero
overlay mode word covers the main planes where the overlay index is nonzero,
through the map in bits 7:3, *inferred* from the X server's visuals. A window
ID whose bit is set in the XMAP buffer select, index 0, shows its second
buffer: the second DIB page, or the other half of a pixel pair, or for a
colour index the high 12 bits of the word. The hardware rule is *unknown*.

The colour maps hold 8 bits per component: the engine takes the low 24 bits
of an entry, red in the top byte, and the X server's writes have a zero low
byte. The CMAP selector at ``0x070c30`` names a map in bits 4:0 and a first
entry in bits 15:8, and each 32-bit write to ``0x070d18`` stores the next
entry. The engine advances the entry address through all 8,192 entries and
wraps at the end, an *approximation*. The 8,192 entries are what the server
addresses; the physical capacity, and the hardware's use of an entry's low
byte, are *unknown*.

The DAC is addressed by the halfword at ``0x071810`` with the register
number in its high byte, and its data moves a byte at a time through
``0x071910``; a byte write to ``0x071811`` sets the number, *software
expectation* from the stock IDE diagnostic and the X server. That diagnostic
reads the halfword at ``0x071810`` back as written, *software expectation*,
and the engine does the same. The model answers ID ``0x79`` at register
``0x0300`` and revision 1 at ``0x0b00``, the pair the diagnostic accepts
without warning, and stores every other
register; the part is unidentified, and gr4's header names ``0x79`` the newer
of two IDs, ``0x76`` being the older
(:src:`gr4 c86de263648f devices/cmap/CMAP.h`). Each write to ``0x071890``
loads one gamma component of 10 bits, red, green, blue, then the next row,
and an address write restarts the load; after row ``0xff`` the address
returns to 0, not ``0x100``, *inferred* from the ADV7160/7162 family's data
sheet (:src:`adv7160-7162-rev0 p. 24`), whose register map the board's
software expects (:ref:`sgi-mgras-display`). A guest that loads all 256 rows
and then names a register by a byte at ``0x071811``, which sets only the
address's low byte, reaches that register only through this wrap. A read of
``0x071890`` returns 0,
an *approximation*. The X server blanks the screen by
writing 0 to DAC register ``0x0400``, the pixel mask, and unblanks with
``0xff``; the engine blanks the picture while the mask reads 0 and takes no
other value into account, so a partial mask has no effect, an *approximation*
of a common RAMDAC's mask. Reset loads an identity gamma ramp and a mask of
``0xff``, each an *approximation*. The console's picture is 8 bits per
component: the shell takes the top 8 bits of each gamma entry. The engine keeps
all ten and can give them as wide pixels, which this shell does not ask for
yet; that the DAC takes ten bits is *inferred* from the table's ten-bit
entries, and whether the board's output path carries all ten is *unknown*.

VC3 registers 2 and 3 position the cursor at its top-left pixel plus 31, and
register ``0x1d`` bits 0 and 1 enable it, *inferred* from the X server's
writes and gr4's names (:ref:`sgi-mgras-dcb`). The glyph is two bit planes in
the VC3 SRAM at the address in register 1, 32x32 or, with bit 3, 64x64, and
its colours 1 to 3 are colour map entries at the XMAP configuration's cursor
base. The engine draws the cursor into the picture, so a console that shows
the shell's frame shows it. The engine also reports the glyph's top-left
pixel (the registers less 31, signed) and whether it is shown; the shell reads
it at each retrace and, while it is shown, reports it to the shared-memory
display (:ref:`display-shm`), once for a position, because the two coordinates
are separate writes. While it is not shown the display is told there is no
cursor. It reports even while the display is off, an *approximation*.

The size of the picture follows the VC3's tables: its height is the number of
lines in the main window-ID frame table, and its width is chosen by that
height from a table in the engine (480 lines 640 wide, 576 768, 600 800, 768
1024, 864 1152, 492, 960 and 1024 1280, 1200 1600 and 1035 1920), and for
another height from the timing tables, snapped to a standard width. That
mapping is the engine's, an *approximation*, and its decode of the timing
tables is loose for the blanking bits. Before the guest loads its tables, the
picture is 1280x1024. Which video formats a given board supports
is *unknown* (:ref:`sgi-mgras-products`).

Retrace period
--------------

When the guest enables the display, the engine derives the retrace period from
VC3 register 0's frame table and the DAC PLL: one frame is the sum of each line
sequence's durations (bits 14:8 of each first halfword) times its repeat count,
in VC3 clocks at half the pixel clock. A line sequence is a run of entries: bit
15 of an entry's first halfword ends the line, bits 14:8 are the duration, and
bit 7 set marks a one-halfword entry. With bit 7 clear the entry has a second
halfword, which the walk always takes, and the line ends only when both
halfwords have bit 15 set. Each part is *inferred* from the timing tables IRIX
ships; the Iris emulator walks the same format and corroborates it, though it
is not independent evidence of the hardware. The data sheet of the
ADV7160/7162 family gives the PLL as ``PLLREF * (1 + VSEL) * (4 * (v + 2) +
S) / ((1 + RSEL) * (r + 2))``, divided by ``2^PSEL`` for the pixel clock,
with ``r`` and ``v`` DAC registers ``0x0c`` and ``0x0f`` and the control
register ``0x09`` holding RSEL in bit 1, VSEL in bit 2, PSEL in bits 5:4 and S
in bits 7:6 (:src:`adv7160-7162-rev0 p. 18, 30`). The board's software
expects that family's register map: the ID and revision the stock diagnostic
accepts, ``0x79`` at register 3 and 1 at ``0x0b``, are the ADV7162's ID
(:src:`adv7160-7162-rev0 p. 27`) and the revision Figure 34 gives
(:src:`adv7160-7162-rev0 p. 23`), and the pixel mask at 4 and the PLL
registers at ``0x09``, ``0x0c`` and ``0x0f`` sit where Figure 34 puts them.
The model also answers the family's signature registers at ``0x10`` to
``0x13``; what the board does there is *unknown*. The part itself is
unidentified, so the relation is *inferred* for this board. The engine computes
``33 MHz * (4 * (v + 2) + cntl[7:6]) / ((r + 2) * 2^cntl[5:4] * 2^cntl[2])``
and ignores RSEL, which no shipped timing file sets. For the stock 1280x1024 60 Hz timing this
gives 894,600 clocks at 53.625 MHz, about 59.943 Hz. The 33 MHz reference and
the VC3 clock at half the pixel clock are *inferred* from the rates SGI's
timing files record (:src:`gr4 5a20f9219306
software/kernel/display-timing.md`), and so is the rate. With bit 2 set, as
the 72 Hz formats have, the pixel clock is *unknown*. The data sheet's VSEL
doubles the VCO, and the timing files disagree with each other: of the 19
bit-2 files on an IRIX 6.5.30 disk, 15 record a rate that fits bit 2 halving
the clock from a 33 MHz reference, while the four ``640x486_30i`` and
``768x576_25i`` files fit a 32 MHz reference with no halving. The engine
halves it, an *approximation* under which the period of those video formats
is likely about twice too long, and posts a note when it derives such a
timing. A retrace rate measured on a board running one of those formats, such
as the kernel's retrace count over a timed interval, or a data sheet that
defines bit 2 otherwise, would settle it. The walk is *inferred* from every
timing table IRIX ships and MAME's VC2 model. ``0x072408`` bit 24
selects another PLL reference that no shipped table uses; its frequency is
*unknown* and the engine does not model it.

The ``1280x1024_60_2f`` timing, a field-sequential stereo format, ships on the
IRIX 6.5.30 media: a frame table of 2133 lines, 1,791,720 clocks, with the PLL
at ``r`` 2, ``v`` 4 and ``cntl`` ``0x91``, *inferred*. The shipped file (``1280x1024_60_2f.sdb``, SHA-256 prefix
``86b511ee8c39``) records a nominal pixel clock of 107.248776 MHz, which gives
29.929 Hz, *software expectation*. The programmed PLL gives 107.25 MHz and
29.9293 Hz, *inferred*. The model's period is that rate, not NTSC's 30000/1001
Hz. The shell retraces once per pass of the table, for this table, stereo
formats and one-field tables alike, *inferred*: in every decoded IRIX timing
file the line tables drive the VC3's vertical interrupt output once a frame,
at the end of the last field (line 2127 of 2133, counting from 1, clock 824
for this one), and the
kernel's retrace handler reads no field parity
(:src:`gr4 5a20f9219306 questions/mgras-retrace-field.md`). That this output
is what reaches the host as the retrace interrupt is not shown by any source
held. Discreet Smoke 5.0 on IRIX 6.5.13f loads this table, counts retraces as
video frames and plays at the right rate with one per pass, *software
expectation*.

The frame's line count, the sum of the entries' repeat counts, goes to the
scan-out beside the period (1065 for the stock table), for the beam's line
counter, *inferred* as the period is. The scan-out pulses the device's
``sgi-vsync`` output at every retrace. Fields stay at one (*approximation*):
nothing read says a VC3 table describes an interlaced frame.

The engine reads the tables when the display-enable bit is written and when a
state loads, and gives no frame before that, for a table that gives none or
for one under 1 ms. The shell then runs the stock 1280x1024 period, and it
restarts the retrace phase only when the period changes. Deriving the period
only at the enable write and running the stock period in those cases are each
an *approximation*. A real SI's retrace rate under the stock timing would
settle the period.

.. _sgi-mgras-video-overlay:

Video overlay
-------------

The Octane's video board composites up to three preview windows over the
graphics screen on the video board itself, *inferred*. Each is a rectangle in
the screen's 1280x1024 pixels and lines, top-left origin, *inferred*, holding
the video input's frame, zoomed 2x to 7x or decimated 1/2 to 1/8 with signed
offsets and a start line that choose the part shown, *inferred*. Its enable
bit and the register encodings are *unknown*, so a model of the board supplies
the rectangle, the enable, the source offset, the fraction and the frame
through the scan-out's overlay interface (:ref:`sgi-video-io`) and the engine
and this shell are not involved. The scan-out composites on the CPU, and a
lent frame gets the same windows drawn over it on the GPU, with the same
integer arithmetic, after the engine's compose. Both sample the nearest video
pixel, an *approximation* since the board's filter is *unknown*. A head with no
video board attached resolves exactly as before.

.. _sgi-mgras-dual-re:

Boards with two raster engines
==============================

SSI, ESSI, MXI and EMXI carry two GEs, two RE4s and four PP1s
(:src:`octane-technical-report Table 4.1`). The report says one RE4
processes even lines and the other odd lines
(:src:`octane-technical-report section 4.2.3`), *established*, and the
stock IDE diagnostic's pixel-to-memory mapping puts row ``y`` on RE
``y % 2`` and column ``x`` on PP1 ``x & 1``, *software expectation*.
The engine keeps each raster engine's memory apart and stores row ``y`` in
RE ``y % 2``, so the same page pointers name one buffer on both, an
*approximation* of the memory's layout.

``PP1SELECT`` at ``0x071c08`` routes the XMAP registers: bit 0 set
reaches every PP1, otherwise bits 2:1 name one, RE 0's two first. The
IRIX kernel writes ``((re << 1) | pp) << 1`` before a per-PP1 sequence
and 1 before writes every PP1 must take, *software expectation*. The engine
stores the value and keeps one XMAP register file for all four PP1s, which
every selection reaches alike and which the scan-out reads, an
*approximation* that differs from the hardware only for software that gives
two PP1s different values; the kernel keeps them alike.

The kernel selects one RE for direct reads through raster register
``0x112`` bits 1:0, *software expectation*. The shell reports that
selection in ``0x02c578`` and answers ``0x02c574`` with 8 for a selected RE
the board has. IRIX draws and reads pixels through one stream and never
addresses one RE. The second GE takes its program through the second slot and
is never executed, like the first.

.. _sgi-mgras-reset:

Reset
=====

A cold reset clears the shell's registers, interrupt state, flags, the
context handshake, the GE program stores, the plain storage words and the
mapping port, and returns the engine to power-on after quiescing it: its pixel
memory, raster registers, GL contexts, TRAM, command queue, HQ registers, and
the display control bus (the VC3 registers and SRAM, the colour maps, the XMAP
registers and the DAC registers). It then sets the DAC pixel mask to ``0xff``
and an identity gamma ramp, the XMAP main modes to 0, ``0x028004`` to the
board's GE revision and ``0x011098`` to done, and the first retrace falls one
stock period later. The display's timing generation moves on when a period was
running, so the shell takes the stock period again. What a real board keeps
across its cold, warm, link and HQ resets is *unknown*; these values are
each an *approximation*. A reset leaves an attached option board attached.

A pulse on the :term:`Crossbow` link the board sits on is a cold reset of
the board too. In a model run of an Octane MXI with IRIX 6.5.13f, a guest
reboot (``init 6``) restarts the stock PROM without a machine reset, and the
only reset the board sees is that pulse. The pulse comes from the IRIX
graphics driver, which link-resets the board's Crossbow port as part of
resetting the board at start-up; the stock PROM sends this board no link
reset. Both are *inferred* from analysis of the shipped IRIX kernels and
PROMs. Without the reset input the board kept
whatever the earlier boot left in it (which register made the difference
was not isolated), and the next OpenGL client (``gr_osview``, Discreet
Flame 7.0) failed to start with ``MGRAS GL : Cannot open
/usr/gfx/ucode/MGRAS/hq3.u``, a file the release does not install. That
a link pulse resets the board at all is *inferred* from the :term:`Bridge`'s
behaviour on the same link (:ref:`sgi-bridge-reset`), not from a source
on this board. Which registers a real board keeps through it is
*unknown*: the board's link-interface registers are *inferred* to be
lost, since the driver rewrites them after the reset, and whether its
internals reset is *unknown*. The model's full cold reset is an
*approximation*; the driver re-initialises the board's registers after
the reset either way.

Residual risk, the same as the Bridge's: reset clears the interrupt flags
without sending a deassert packet, so an interrupt already latched at its
destination stays latched.

.. _sgi-mgras-migration:

Migration
=========

The device state is version 38 and loads only between identical builds; a
stream of an older version is refused. It
carries the shell's fields (the identity properties, the HQ4 registers and
the context handshake, the GE program stores, the frame in use for the retrace and the retrace phase as the timer's
expiry) and the engine's state as one blob, with the engine's state version. A
stream whose engine state version differs from the build's is refused. The
shell quiesces the engine before it saves or loads, so no work is in flight;
the engine's blob carries its pixel memory, raster registers, GL contexts,
TRAM and the display bus registers. After a load the
engine derives its own frame from the loaded tables and the shell keeps the
frame the stream carried as the one running, so a period the guest changed
after its last display enable survives. The attached option board's own
state is its device's.

.. _sgi-mgras-measurements:

Measurements
============

No IMPACT board has been read for this model. The values above come from
the published captures listed under :ref:`sgi-mgras-sources` and from
IRIX's own decoding.

.. _sgi-mgras-limits:

Model limits
============

- The GE program is stored and read back, never run. The engine draws the
  OpenGL client's words by its own rules and logs what it does not support.
  The shell gives it no fingerprint of the downloaded program.
- The engine matches the diagnostic's stored scenes word for word for the
  three triangles and the five lines only; the rest of its arithmetic is an
  *approximation* (:ref:`sgi-mgras-raster-model`).
- A video option board has the option window's byte interface and no more;
  the shell models no video data path.
- A video board's preview windows are composited by the scan-out on the CPU and
  drawn into a lent frame by the lending code (:ref:`sgi-mgras-video-overlay`).
- Block copy has no known payload grammar and no engine test exercises one,
  so whether the engine runs it is *unknown*.
- FIFO occupancy, bus status and DMA status always read 0. HQ status reads
  busy while the engine has queued work.
- Interrupts the kernel names for FIFO overflow, HQ program errors, DMA
  address errors, privilege violations and DMA access errors are never
  raised.
- The E-series boards run the engine of the first-generation boards.
  The SSI and ESSI run the Maximum engine, which has texture the board does
  not report.
- DMA stops at the end of the window of pages the kernel mapped. Whether a
  transfer reaches another node's memory on a machine with more than one SN0
  node is *unknown*; only single-node guests have run it
  (:ref:`sgi-mgras-dma`).
- The XMAP has one register file for all PP1s; ``PP1SELECT`` stores and does
  not route (:ref:`sgi-mgras-dual-re`).
- The pixel mask blanks the picture at 0 and does nothing else; the picture
  is 8 bits per component whatever the gamma RAM holds.
- The engine's pixel memory, TRAM layout and display-size table are its own
  (:ref:`sgi-mgras-raster`, :ref:`sgi-mgras-tram`, :ref:`sgi-mgras-display`).
- Without ``board-record=on`` the serial-number master reads done with no
  chip, unlike a real board.
- An access at a width the shell does not accept, or at an offset it does
  not decode, logs ``LOG_GUEST_ERROR``, reads zero, latches pending bit 1
  and sends a widget-error packet if bit 1 is enabled. What the engine does
  not support is logged through QEMU's log (``LOG_UNIMP``).
- Migration works only between identical builds.

.. _sgi-mgras-tests:

Tests
=====

The shell's register-contract qtests run on the default four-node
``origin2000`` with the board in IO3, with the engine inline so that a store
has run by the next read, and need a build with the Rust library:

- ``tests/qtest/sgi-mgras-board-test.c``: identity, version bytes and the
  ``hinv`` decode for all eight boards (``board-identity/*``), the
  serial-number record, the DAC (address and byte port, the ID and revision,
  the pixel mask that blanks the scan-out, the gamma ramp and curve, the
  cursor in the scan-out), the XMAP revision per board and its capacity,
  the VC3 register file and SRAM, the option window (the probe byte with
  no board and a board that keeps a byte for each slot), status bits,
  bring-up storage, the VC3 registers read back after the IDE register test's
  patterns, the DAC gamma load, the GE upload read-back, a threaded engine
  store and poll, and reset of the context handshake.
- ``sgi-mgras-irq-test.c``: pending, enable set and clear, the general,
  retrace and widget-error packets, the swap source, the retrace period and
  phase, the VC3 tables, a short frame, a pair entry and graphics credit
  return.
- ``sgi-mgras-migration-test.c``: the retrace phase, a programmed and a
  running period and the GE upload across a migration.
- ``tests/qtest/octane-mgras-test.c``: the board in each Octane port on
  ``octane`` and ``octane2``, link reset, the board's reset by a link
  reset, the mapping set-up of local DMA with 32-bit page lists and
  interrupt transport.
- ``tests/qtest/sgi-replay-test.c`` replays recorded MMIO sessions from
  ``tests/data/mgras/`` through the engine and checks the values read back,
  polling the flag register as a guest does, the displayed colour of an
  engine-drawn pixel, and an image transfer whose page table names an XIO
  widget, inline and on the worker thread.

The engine's own tests are in ``subprojects/sgi-engines/crates/sgi-mgras``: its unit tests (raster,
parser, texture and GPU equivalence); and the ``diagnostic`` test, which
replays the IDE diagnostic's register streams and compares the stored tables
word for word when ``IRIS_MGRAS_IDE`` names the diagnostic image;
``conformance``, ``consumer``, ``parity``, ``state`` and ``quiesce``;
``scanout`` and ``display_bus`` for the composed picture and the option call-out;
``dma``, ``identity``, ``recordings`` and ``old_pixels`` for the DMA path, the
identity bytes, the captured register streams and their pixel lines; and
``ffi``, ``fuzz``, ``guest_input``, ``panics`` and ``jit_fallback`` for the call
contract and the fallbacks.

The functional tests ``tests/functional/mips64/test_mgras_desktop.py``
and ``test_mgras_matrix_<product>.py``, one per board, boot IRIX 6.5.30 on
an Origin 2000 to the greeter and desktop and check ``hinv`` and drawing
against colour-statistics references. They need local IRIX assets.

The model never executes the geometry program, and the Windows OpenGL
driver's frames are still drawn by the CPU, so no guest run reaches the
board's token path. Only host tests in the shoji repository (commit
``d88cb5673547``) cover it. Each rating is for the fact and the source
beside it: the tests check the code against its authors' reading and are
no measurement of hardware.

.. list-table::
   :header-rows: 1
   :widths: 40 35 25

   * - What the guest software relies on
     - Host tests
     - Rating and source
   * - The GL command headers and operands are the words IRIX's client
       library stores, and a command's length follows from its header.
     - ``headers_match_the_words_the_page_lists``,
       ``framing_counts_a_commands_words_from_its_header`` in
       ``crates/mgras/src/token_tests.rs``
     - :re:`gr4 software/opengl/gl-commands.md#word-framing
       @f17754b138bb; software expectation; software`;
       :re:`gr4 software/opengl/gl-commands.md#commands
       @f17754b138bb; software expectation; software`
   * - A context is opened and given its tables and state, then sent vertex
       runs, clears and flushes in the client's order.
     - ``a_context_opens_with_the_openers_the_client_sends_before_anything_else``,
       ``a_whole_scene_walks_by_its_framing_to_exactly_its_end`` in
       ``drivers/mgras-gl/src/board_tests.rs``;
       ``five_loads_follow_in_the_clients_order_with_the_listings_destinations``
       in ``drivers/mgras-gl/src/tables.rs``
     - :re:`gr4 software/opengl/icd-sequences.md#22-first-make-current
       @f17754b138bb; software expectation; software`;
       :re:`gr4 software/opengl/icd-sequences.md#4-the-primitive
       @f17754b138bb; software expectation; software`;
       :re:`gr4 software/opengl/icd-sequences.md#5-clear
       @f17754b138bb; software expectation; software`;
       :re:`gr4 software/opengl/icd-sequences.md#6-swap
       @f17754b138bb; software expectation; software`
   * - The context image is zero except word 0, which is minus one, and the
       flags in word 1.
     - ``the_context_image_is_all_zero_but_word_0_minus_one_and_the_flags_in_word_1``
       in ``crates/mgras/src/tests.rs``
     - :re:`gr4
       software/opengl/gl-commands.md#kernel-context-image-and-eviction
       @f17754b138bb; software expectation; software`
