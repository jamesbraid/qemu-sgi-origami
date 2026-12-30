.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-gr2:

==========================================
GR2: Express graphics board of the Indigo
==========================================

Used in :ref:`sgi-ip20`, in the graphics slot of the R4000 Indigo, and in
:ref:`sgi-ip12`, the R3000 Indigo.

.. seealso::

   Platform pages: :ref:`sgi-ip20` and :ref:`sgi-ip12`. Related parts:
   :doc:`lg1`, the Entry board that shares the slot, :doc:`mc`, whose graphics
   DMA engine feeds the board and whose control register resets it,
   :doc:`pic1`, which does the same on the R3000 Indigo, and :doc:`int2`, which
   latches the board's two interrupt lines.

The GR2 is the Indigo's Express graphics board set: a command engine (the
HQ2) that takes a word FIFO from the host, one to four geometry engines
(GE7), a raster engine (RE3) that draws into a 1280 by 1024 frame buffer,
a video controller (VC1), five colour mappers (XMAP5) and three colour
DACs. Software reaches all of it through one 4 MiB window on the GIO bus.
QEMU models the board as ``sgi-gr2``, a sysbus device in
``hw/display/sgi-gr2.c`` that you plug with ``-device sgi-gr2``. The device
is a shell: it owns the window, the two interrupt lines, the retrace
timing, the memory controller's DMA target, reset, migration and the
console. Everything behind the window is the shared GR2 engine
(``sgi-gr2``, ``sgi_gr2.h``), which runs the HQ2's command
interpreter, the geometry arithmetic, the raster engine and the display
chips' arithmetic on threads of its own and composes the picture on the CPU.
The engine stores and reads back the HQ2 and GE7 microcode but does not
execute it: it interprets the command words the software sends directly
(*approximation*). The engine draws the console commands the :term:`PROM` and the
kernel's text port use, the X server's 2D commands and the GL commands the
shipped libraries send; the rest of the command set is not modelled
(:ref:`sgi-gr2-model-limits`).

Facts are rated as described in :ref:`sgi-ratings`.

.. warning::

   Nothing here was measured on a board. Every register fact is a static
   reading of shipped software or a public driver, so none of it is
   *established* except what a published document states. The stock PROMs
   4.0.5D and 4.0.5G have been run on the model (:ref:`sgi-gr2-prom`), and
   IRIX 5.3 has run a 2D desktop on it (:ref:`sgi-gr2-dma`).

.. _sgi-gr2-sources:

Sources
=======

The page follows the reverse-engineering notes in the gr2 repository, branch
``origami-re``, read at commit :src:`gr2 05dee34`:
``platforms/express/host-contract.md`` (what the host must provide, with the
boot sequence in its section 10), ``platforms/express/README.md`` (the board
family and the PROM probe), ``platforms/express/display.md`` (the display
chips) and the chip pages ``devices/hq2``, ``devices/ge7`` and
``devices/vc1-express``. The notes rest on the shipped IRIX 5.3 and 6.5 kernel driver objects
for the Indigo's graphics board and the graphics developer header on the
IRIX 5.3 and 6.2 install discs (a *software expectation*; they have no
firmware registry entry, so this page cites no function name or image
address from them), the stock PROMs 4.0.5D and 4.0.5G (:src:`ip20-prom-4.0.5`,
cited by image address), the IRIX diagnostic program for the Indigo, the X
server's driver and the GL library, the published Elan Graphics Technical
Report, NetBSD's public ``grtwo`` driver, and public listings of ``gfxinfo``
and ``hinv`` output from owners, from Usenet and mail archives. Each fact below keeps the rating the notes
give it, restated in this page's terms: a fact the notes grade *established*
from a shipped binary is a *software expectation* here, since a binary does
not measure the hardware. The GIO side, the probe address and the empty-slot
behaviour are on :ref:`sgi-ip20-gio`. The register and command names are
NetBSD's, from :src:`netbsd sys/arch/sgimips/gio/grtworeg.h`, in lower case
for the registers; ``status`` and the page's other plain words are its own.

.. _sgi-gr2-identity:

Identity and placement
======================

.. list-table::
   :header-rows: 1

   * - Part
     - What is known
     - Rating
   * - Board family
     - Five daughterboards on a base board: 25 custom chips of seven designs
       (GE7, RE3, HQ2, VC1, ZRB1, RB1, XMAP5), five-way interleaved frame
       buffer, 1280 by 1024 at 60 or 72 Hz, GIO-32 host connection, and a
       graphics FIFO inside the HQ2.
     - *established* (the Elan Graphics Technical Report, as the notes read it)
   * - Elan
     - Four geometry engines, one RE3, 24-bit colour, four auxiliary and four
       window-ID planes, a Z buffer.
     - *observed* (owners' ``gfxinfo`` listings)
   * - XZ
     - Two geometry engines, otherwise as the Elan.
     - *observed*
   * - XS24
     - One geometry engine, otherwise as the Elan.
     - *observed*
   * - XS
     - One geometry engine and an 8-bit frame buffer, the report's
       Virtual24 board, with a Z buffer optional. ``hinv`` listings of
       ``GR2-XS`` and ``GR2-XS with Z-buffer`` come to eight messages from
       seven machines (IRIX 4.0.5f, 4.0.5IOP and 5.3 on R4000 Indigos, and
       one R3000 Indigo on 5.1.1.2); no ``gfxinfo`` capture of one is held.
       It differs from the XS24 in the memory boards fitted, which the
       probe reads (:ref:`sgi-gr2-probe`).
     - *observed* for the engine count (the listings, and the inventory
       name the kernel's one-engine flag gives), *established* for the
       8-bit board (the Elan Graphics Technical Report), *inferred* for the
       rest
   * - Chip revisions in the listings
     - Board revision 2, VB1.1 back end, HQ2 revision A, GE7 revision B,
       RE3 revision D (revision C on one IP12 listing, and unknown on some
       XZ listings), VC1 revision B. The XS24 and XZ captures held agree.
     - *observed*

The board takes the whole graphics window, the 4 MiB at ``0x1f000000``
(*established*, :ref:`sgi-ip20-gio`). It has no product identification word:
the PROM and the kernel probe the HQ2's ``0xdeadbeef`` word at ``0x1f06a07c``
and the board configuration port at ``0x1f06c000`` (*software expectation*,
PROM 4.0.5D ``0xbfc0e6f0`` and the kernel driver). An Entry board's probe
addresses, ``0x1f3f0000`` and ``0x1f3f8000``, are inside the Express's window,
so the two cannot be fitted together (*inferred*: no source says so, and the
Express decodes the whole window). The catalogue lists the Express in graphics
slot ``head-0``, where it takes the whole window, and refuses it in ``head-1``;
``slot=`` names the slot, and ``product=`` takes ``xs24``, ``xz``, ``elan``
or ``xs`` (*approximation*: the slot names are the Entry's, and no source
names the graphics slot's position among the GIO slots; the name ``xs`` is
provisional). A second Express, or an Express beside an Entry board, is
refused when it is plugged. The XS24, XZ and Elan differ in the geometry
engines they present, 1, 2 and 4, and in nothing else the model has evidence
for (*inferred*). The XS presents one engine and the memory board port of an
8-bit board, and nothing else: the engine's frame buffer stays 24-bit, so
only the probe reports the difference (*approximation*).

Every shipped access to the board is a byte load (the probe's port reads) or
a 32-bit load or store (everything else); NetBSD's driver uses 32-bit
accesses (*software expectation*). The model accepts 8, 16, 32 and 64 bit
accesses and gives the engine the register's value whatever the byte lane
(*approximation*: the probe's byte loads read the first byte of a port's word
and the engine answers them with the register's value, and what the hardware
does for the other lanes is *unknown*). A 64-bit store is taken as two words
(*approximation*).

.. _sgi-gr2-registers:

Register map
============

Offsets are bytes from the window's base. The shell forwards every access
in the window to the engine; this page lists the regions the model decodes,
and a read of any other offset answers zero and a write is dropped
(*approximation*, and the hardware's answer is *unknown*: the developer header
lays out padding between the named regions, no shipped program reads it or
anything above the highest register page they use, and the only accesses into unnamed space are the
geometry-engine probe's, which do not fault (*software expectation*), and the Entry board's
probes, so whether a present board's decode answers the gaps or lets the GIO bus time out
is not shown). The offsets an Entry board's probe touches are answered as the
last row of the table says, and the first one after a reset is logged once; any
other unnamed offset is counted and logged as undecoded, once at each power of
two.

.. list-table::
   :header-rows: 1

   * - Offset
     - Region
     - Rating
   * - ``0x00000``-``0x1ffff``
     - Shared RAM, 128 KiB of words. The last word, ``0x1fffc``, is the
       microcode-ready flag, which the 4.0.5G PROM and the kernel's driver set
       and the driver tests (:ref:`sgi-gr2-boot`). The microcode publishes
       the context buffer sizes at ``0xc08`` to ``0xc10`` and, in the low
       byte of the word at ``0x1ffe0``, the RE3 revision that ``gfxinfo``
       prints.
     - *software expectation* for the use, *inferred* for what writes the
       words
   * - ``0x40000``-``0x5ffff``
     - The command FIFO window. The command is in address bits 10:2, and
       the modifier bits above are the attribute-jump index and operand
       forms. A store joins the FIFO; a read answers zero.
     - *software expectation* for the use, *inferred* for the modifier bits
   * - ``0x60000``-``0x67fff``
     - HQ2 microstore, loaded and read back by the kernel and the PROM.
     - *software expectation*
   * - ``0x68000``-``0x69fff``
     - GE7 windows, one 1 KiB slot for each engine at ``0x68000 + 0x400 * n``,
       with the microstore load ports at ``0x683e0``-``0x683ec`` and the
       revision read at ``0x683f4`` (:ref:`sgi-gr2-probe`).
     - *software expectation*
   * - ``0x6a000``-``0x6a103``
     - HQ2 registers (:ref:`sgi-gr2-hq2`). The host-cleared finish flag
       ``fin3`` is read and written at ``0x6b000``, the address the shipped
       kernel and X server use; NetBSD's header puts it at ``0x6a100``, which
       the model decodes as the same flag.
     - *software expectation*
   * - ``0x6c000``-``0x6c00c``
     - Board configuration ports: board revision, monitor code, Z and memory
       boards (:ref:`sgi-gr2-probe`).
     - *software expectation*
   * - ``0x6c020``
     - Pixel clock programming port. The model accepts the bytes and does not
       decode them.
     - *software expectation*; the decode is *unknown*
   * - ``0x6c040``-``0x6c058``
     - VC1: command, SRAM and register ports, the revision read, and
       ``sysctl``.
     - *software expectation*
   * - ``0x6c0a0``-``0x6c0e4``
     - Three Bt457 colour DACs, 0x20 bytes apart.
     - *software expectation*
   * - ``0x6c100``-``0x6c1b4``
     - Five XMAP5 chips, 0x20 bytes apart, and a broadcast window at
       ``0x6c1a0``.
     - *software expectation*
   * - ``0x6c200``-``0x6c2ff``, ``0x6c600``
     - RE3 registers and its data port, written by the HQ2's command
       interpreter and by nothing in the kernel.
     - *inferred* (NetBSD's map; the kernel does not touch them)
   * - ``0x3e0000``, ``0x3e8000``, ``0x3f0000`` and ``0x3f8000``, each plus
       ``0``, ``0xc``, ``0x14`` and ``0x800``
     - The offsets an Entry board's probe touches in each head's window
       (:ref:`sgi-lg1-probe`). Software looks for an Entry board here even
       with an Express fitted: the 4.0.5D PROM probes ``0x3f0000`` and
       ``0x3f8000``, and the IRIX 6.2 kernel reads ``0x3e0000`` through a
       helper that reports a failed access, and takes a board as present when
       the word is ``0x61`` (the IRIX 6.2 kernel's function at
       ``0x88012e64``). Nothing answers: a read gives zero, which fails both
       probes, and a store is dropped. The first such access after a reset
       logs one line naming the offset and whether it was a read or a store;
       later ones are not logged, and none is counted as undecoded.
     - *software expectation* for the probes (shipped-binary analysis and a
       PROM-only run), *inferred* for the offsets no run showed (the
       ``0x3e8000`` head, and ``0xc`` and ``0x800`` on the others; the
       reports are rate limited), *approximation* for the answer, which the
       hardware's decode leaves *unknown*

The board ports, the VC1, the DACs and the XMAP5 chips are described by the
engine's own tests; this page rates the host-visible facts the shell's tests
pin.

.. _sgi-gr2-hq2:

HQ2 registers
-------------

The registers the kernel and the PROMs use, and one more that NetBSD names, at
``0x6a000 +``:

.. list-table::
   :header-rows: 1

   * - Offset
     - Name
     - What software does with it
     - Rating
   * - ``0x40``
     - ``status``
     - Bit 0 finish flag 3, bit 1 finish flag 2, bit 2 finish flag 1, bits 4:3
       the ``dmasync`` read-back (0 vertical interrupt, 1 video sync, 2
       clear, 3 set), bit 5 FIFO overflow (a word arriving with 63 queued,
       *inferred*; fatal to the kernel, and nothing clears it but,
       *inferred*, a graphics reset), bits 12:6 the FIFO count (the field is
       seven bits wide, but the FIFO holds at most 63 words,
       :ref:`sgi-gr2-interrupts`), bit 13 the low-water
       flag, bits 31:23 the HQ2 revision. A store to ``fin1``, ``fin2`` or
       the ``fin3`` port sets its flag to the stored bit 0, and every driver
       stores 0 first and then queues the command that must raise it. The
       finish flags are set when the command that raises them retires, and
       stay set until the host clears them. The model counts the words
       stored to the FIFO window in bits 12:6 and drains one every 121 ns
       of machine time (:ref:`sgi-gr2-interrupts`). It reads bit 13 set from
       reset on, whatever the count.
     - *software expectation* (shipped-binary analysis) for the fields,
       *approximation* for bit 13
       (no shipped software reads it, and its rule is *unknown*)
   * - ``0x44``
     - ``numge``
     - The kernel stores the geometry-engine count, with bit 4 also set for
       eight.
     - *software expectation*
   * - ``0x48``, ``0x4c``
     - ``fin1``, ``fin2``
     - A store sets or clears the finish flag from bit 0. The kernel stores 0
       to ``fin2`` before it starts the microcode and every DMA, then polls
       ``status`` bit 1.
     - *software expectation*
   * - ``0x50``
     - ``dmasync``
     - Stored 2 before each DMA, 0 after the console setup.
     - *software expectation*
   * - ``0x54``, ``0x58``
     - FIFO timeouts
     - The kernel stores ``0x64`` and ``0xff``.
     - *software expectation*
   * - ``0x5c``, ``0x60``
     - ``fifo_full``, ``fifo_empty``
     - The kernel stores 40 and 1; ``fifo_full`` is the threshold the FIFO
       line follows (:ref:`sgi-gr2-interrupts`).
     - *software expectation* for the stores, *unknown* for ``fifo_empty``
   * - ``0x64``
     - ``ge7_load_ucode``
     - Last of the five stores that load one GE7 microcode word.
     - *software expectation*
   * - ``0x68``
     - ``gedma``
     - The graphics DMA port: the MC's lines go here, and context saves and
       pixel reads come back from it (:ref:`sgi-gr2-dma`).
     - *software expectation*
   * - ``0x6c``
     - ``hq_gepc``
     - The kernel reads the HQ2 revision from bits 23:16 and logs the low half
       as the GE program counter after an error.
     - *software expectation*
   * - ``0x70``, ``0x78``
     - ``gepc``, ``unstall``
     - The GE program counter, and the store that starts the microcode.
     - *software expectation*
   * - ``0x74``
     - ``intr``
     - A host-cleared bit no driver touches.
     - *software expectation* for the absence, *unknown* for the line
   * - ``0x7c``
     - probe word
     - Reads ``0xdeadbeef``.
     - *software expectation*
   * - ``0x80``
     - ``refresh``
     - The kernel stores ``0x10``; the meaning is *unknown*.
     - *software expectation* for the store
   * - ``0x100``
     - ``fin3``
     - NetBSD's header names this as the third finish flag. No shipped binary
       touches it: the kernel and the X server clear and restore the flag
       through the port at ``0x6b000`` and poll ``status`` bit 0. The model
       reads and writes the same flag here, without the port's wait for a
       queued finish. Whether the hardware has a register at this offset is
       *unknown*.
     - *software expectation* for the name (a public driver that never uses
       it), *approximation* for the model's alias

The HQ2 revision field is bits 31:23 of ``status`` for the PROMs and the
diagnostic program, and bits 23:16 of ``hq_gepc`` for the kernel, and the two
fields agree only at 0. The kernel's is the one ``gfxinfo`` prints (0 is
``HQ2 rev A``, 1 is ``HQ2.1 rev A``), and every Indigo listing prints rev A
(*observed*). Which register is the revision is *unknown*; the model reports
0 in both, which every shipped reader accepts (*inferred*, and 0 stands for
the listings' revision A).

.. _sgi-gr2-probe:

The probe
=========

Before it touches the board the software resets it (:ref:`sgi-gr2-reset`),
then reads the configuration ports with byte loads (*software expectation*,
the kernel driver, both PROMs and the diagnostic program):

- ``0x6c000`` bits 3:0 hold the board revision inverted; zero fails the
  probe, and bit 5 says the number of RE3s (clear is one). The model reads
  ``0xdd``: revision 2 with one RE3 (*inferred*, from the revision the
  listings give).
- ``0x6c004`` bit 0 is monitor code bit 0, bit 1 the Z DRAM type (only the
  diagnostic program reads it) and bits 3:2 the Z board: 1 or 2 present, 3
  absent. The kernel, the PROM library and the diagnostic program agree on
  this (*software expectation*). The model reads ``0x04`` with
  ``monitor-type`` bit 0 ORed in: a Z board present (*inferred*).
- ``0x6c008`` bits 1:0 are monitor code bits 2:1, bits 3:2 the back-end
  version inverted (zero after inversion fails the probe; the listings'
  VB1.1 is 1) and bits 5:4 the video board version inverted (a field that
  is not 3 makes ``gfxinfo`` print a ``Video board revision`` line, which no
  listing has). The model reads ``0x34`` with ``monitor-type`` bits 2:1
  ORed in: VB1.1 and no super video board (*inferred*: the decode is a
  *software expectation*, and no source lists the values a variant reads).
- ``0x6c00c`` holds the memory board versions, two bits for each of three
  slots A, B and C, a slot present unless its field is 3 (*software
  expectation*). Three boards make a 24-bit board, ``0x15``, which the model
  reads for the XS24, XZ and Elan; slot A alone makes an 8-bit board,
  ``0x3d``, which the ``xs`` product reads; slots A and B, ``0x35``, are 16
  bits, which the shipped kernel driver marks unsupported (*inferred*: the
  values are the decode's, and no source lists a product's).

The monitor code is ``monitor-type`` (0 to 7), as on the Entry board; the
default 0 is 1280 by 1024 at 60 Hz and 1 picks 72 Hz, while 6 loads no
built-in timing and waits for a timing file (*software expectation* for the
kernel's tables, *inferred* for the codes' meaning; which cable or monitor each
code names is *unknown*). ``gfxinfo`` prints a name for the code from a table
of its own: 0 ``unidentified``, 1 and 4 a 19 inch monitor, 2 and 5 a 16 inch,
3 a 20 inch, 6 a 14 inch and 7 ``unknown, assuming 19"`` (*software
expectation*, IRIX 5.3's graphics initialisation program). The model reads each of the other codes
as a monitor and boots IRIX 5.3 with it; the kernel refuses code 6. Code 1 is
the 72 Hz timing, so code 4 is plausibly a 60 Hz 19 inch (*inferred*); no
source says why 2 and 5 pair. The kernel's probe records 1024 by 768 for code 6
and 1280 by 1024 for the others (*software expectation*), and then returns
failure for code 6, so the kernel never resets or starts the board
(:ref:`sgi-gr2-model-limits`). The model shows 1024 by 768 as the console, a
size no source says the board shows (*unknown*). Each geometry-engine slot
answers the kernel's five-word write and read-back, the count being the highest
slot that answers plus one: a one-engine board answers in slot 0, an XZ in 0
and 1, an Elan in 0 to 3. The probe's stores and loads in slots 1 to 7 are
plain accesses with no guard, on boards of every size (*software expectation*:
the kernel, the PROM library and the diagnostic program), so an absent slot
cannot raise a bus error on a one-engine board that runs IRIX (*inferred*).
What it reads is fixed by no shipped code, since any value that is not the
written pattern passes as absent; the model's absent slots drop the stores and
read zero, and never echo a stored word, which would make every slot present
(*inferred*). Slots must be filled from 0 without a gap.

The GE7 revision read at ``0x683f4`` is bits 7:5 of the word after a store of
0 there; ``gfxinfo`` decodes 1 as revision A and 2 as revision B, and every
capture held prints B, so the board reads ``0x40`` in the low byte
(*software expectation* for the decode, *observed* for revision B; that the
three bits are a revision number is *inferred*, :re:`gr2
devices/ge7/registers.md#register-revision
@8a238b82d7f0; inferred; software`). The
model's engine reads 1, revision A (*approximation*: its revision constant
predates the decode). The kernel and the 4.0.5D PROM store 0 there and read
it back, keeping bits 7:5 (*software expectation*, :src:`ip20-prom-4.0.5`
address ``0xbfc0ed14``). NetBSD's header reads the revision at ``0x680fc``
instead, bits 7:4: that is word 63 of slot 0 where ``0x683f4`` is word 253,
and no shipped binary reads it. The page takes the shipped readers' address,
since two independent binaries agree on it and NetBSD's stands alone
(*software expectation* for ``0x683f4``, *unknown* for ``0x680fc``); the
model keeps ordinary storage at ``0x680fc``.

The other two revisions ``gfxinfo`` prints come from the VC1 and the RE3.
The kernel reads the VC1's from ``testreg`` after it sets the VC1 address to
5, bits 2:0, where 2 is revision B, *inferred* from the decode and the
captures with no direct read; the model's engine returns 1
(*approximation*, as for the GE7). The RE3's is the low byte of the shared RAM
word at ``0x1ffe0`` (4 for revision D), which the full microcode image
writes in answer to the class word (*inferred*, from the start call's
failure message); the model does not write it, so ``gfxinfo`` would print
an unknown RE3 revision (*approximation*).

.. _sgi-gr2-boot:

The kernel's boot sequence
==========================

The IRIX 5.3 kernel driver's start-up, which the engine must accept as
written, is (*software expectation*, 5.3 objects, the 6.5 objects agreeing
at the register-initialisation stores, the start stores and the early-init
order):

#. The board is reset, the pixel clock is started and the six HQ2 stores
   follow, in this order: ``numge``, ``refresh`` (``0x10``), the two FIFO
   timeouts (``0x64``, ``0xff``), ``fifo_full`` (40) and ``fifo_empty`` (1).
   Software writes them before use, so a model's reset values need not match.
#. The text port downloads the built-in HQ2 console image, then the built-in
   GE7 console image, each read back. It stores 0 to ``gepc`` and ``unstall``,
   sends the ``INIT`` command with the board class, colour 0 and a full-screen
   box, unblanks the screen through the DACs and sets the microcode-ready flag
   to 1. The class comes from the board revision by a table: 0 for revisions
   1 to 3, so always 0 on the Indigo's revision 2 (*software expectation*,
   the kernel and both PROMs); what the class selects is *inferred* (the
   back end the microcode drives).
#. The graphics initialisation program hands the HQ2 image, then the GE7 image, to the kernel in
   one request each. The kernel accepts a second HQ2 and GE7 load over the
   running console images, with the same register sequence.
#. The initialise call repeats the reset, the clock and the six stores. The
   start call stores 0 to ``gepc``, ``unstall`` and ``fin2``, then sends the
   class word to the data port at ``0x4077c`` with no command before it, and
   polls ``status`` bit 1 for up to a second. It then sets the
   microcode-ready flag to 2.

The model raises ``status`` bit 1 once ``unstall`` has been written and the
data word that follows has been consumed, which is what lets the start call
finish (*inferred*: the start call's failure message says the full image's
first routine reads the RE3's revision, so that routine consumes the class
word, writes the revision to the word at ``0x1ffe0`` and raises the flag;
the image is not decoded, and the model does not write the revision,
:ref:`sgi-gr2-probe`).

The microcode-ready flag is a plain word of shared RAM in the model, 0 after
reset. At its first early initialisation the kernel keeps the board's
console state and skips the reset and the downloads if the word reads 1, and
otherwise resets and re-initialises the board. The 4.0.5G PROM ends its
text-port setup with a store of 1 to the word (:src:`ip20-prom-4.0.5`
address ``0xbfc1237c``), and stores 0 on a failed download; the 4.0.5D PROM does not write it, so a kernel started from 4.0.5D
or directly finds whatever the word held, normally 0 (*software expectation*
for 4.0.5G, *inferred* for 4.0.5D, from a search of the image for a store to
that word). The model needs no help from either: 4.0.5G's own store makes
the word 1, and 0 is the value that has the kernel reset the board.

The text port uses ``COLOR``, ``PNT2I``, ``RECTI2D``, ``CMOV2I`` and
``DRAWCHAR`` and reads nothing back; the 5.3 host never sends ``LINE2I`` or
``RECTCOPY`` (*software expectation*).

.. _sgi-gr2-pixel-xfer:

The R3000 PROM's pixel transfer
-------------------------------

The 4.0.1 Rev C PROM's graphics power-on check ends with a "CPU to bitplanes
DMA test" built on HQ2 command ``0x1a1`` (``0x40684``). The routine at
``0xbfc06efc`` (:src:`ip12-prom-4.0.1c`) clears ``fin1``, stores a direction
word (1 to write the bitplanes, 0 to read them) at the command, sends ``x0``,
``y0``, ``x1`` and ``y1`` to the data port, runs a PIC1 chain to ``gedma`` and
polls ``status`` bit 2 twenty times at one millisecond. The test writes a
256-word ramp to row 0 and row 1023, reads each row back and counts the words
whose low byte differs (*software expectation*). No other program was found
sending the command: the IP20 PROMs and the IRIX 5.3 R3000 kernel and
graphics objects have no store to it (*software expectation*, a search of the
images). The command's microcode takes those five words and writes a
rectangle to the raster engine's registers (*inferred*: from a step of the
routine in the PROM's image, not from a run).

The model takes the five words and raises ``fin1`` with the fifth, for either
direction. A write then takes the next width times height words from
``gedma`` as pixels, the low byte a colour index, the rows going up from
``y0``, and ends at the last word or the next command. A read hands the same
rectangle back through ``gedma`` in that order, and also raises ``fin2``. The
write uses the raster engine's colour registers that the text port's
``COLOR`` sets, so a rectangle drawn afterwards without a new ``COLOR`` takes
the last pixel's index. This is an *approximation*. Where the pixels land,
the word layout, which way the rows run, whether the word's other bits reach a
plane and what the transfer does to the text port's colour are *unknown*. So
is when ``fin1`` rises: the routine's last words come after its register
writes and before its stall, and nothing there shows whether they wait for the
pixels. Raising it early passes the test because the PROM clears ``fin1``
first and reads it only after the DMA ends.

.. _sgi-gr2-interrupts:

Interrupts
==========

The kernel's driver installs two handlers (*software expectation*). The
retrace handler is on GIO line 2, which reaches INT2 local 1 bit 7. The line
is unmasked by the kernel's registration of the handler, and no driver code
writes the local 1 mask. The handler clears the latch by pulsing bit 3 of the
INT2 port register low and high, then polls bit 0 of the VME status byte
(:ref:`sgi-gr2-retrace-status`). The pulse comes from the VC1, and the VC1's
``sysctl`` bit 0 gates it: the kernel writes 1 at the start of its
initialisation, 3 while a monitor's tables load and ``0x0c`` at the end, the
PROM ends at ``0x3c``, and source comments name the bit a disable of the
vertical interrupt (*software expectation* for the values, *inferred* for the
polarity, which rests on the comments). The PROM leaves the INT2 line masked,
so the latch sets every frame and nothing is taken. The model pulses the
board's retrace output once a frame, from the first moment it exists, whatever
``sysctl`` holds (*approximation*): the period is the engine's own once the
software has programmed the VC1 for one of the kernel's built-in timings,
1/60 s or 1/72 s by the monitor code, and 1/60 s before that. The engine does
not decode a loaded timing file or an interlaced mode, which keep the last
period (*approximation*).

The FIFO holds at most 63 words: the developer header on the IRIX 5.3 and 6.2
discs gives 63 as the hardware limit, 40 as the high-water depth and 35 as the
low-water depth, which agree with the kernel's ``fifo_full`` of 40, its 35 and
its clamp of a raised threshold to 63 (*software expectation*; the
count field's seven bits could hold more). The FIFO handler is on GIO line 0,
INT2 local 0 bit 0. It is a level that follows the FIFO's fill count against
``fifo_full``. The model raises the line at a count at or above ``fifo_full``
(*inferred*: the handler silences the line by raising the threshold to one more
than the count, which is what an at-or-above compare needs), and keeps it low
while ``fifo_full`` is 0, its power-on value. The handler masks
the line's bit in the local 0 mask (``0xbfb801c7``) on entry and sets it
again on exit, which is the same GIO line and not a second source; it never
writes the local 1 mask (*software expectation*).

The model counts each word stored to the FIFO window (a 64-bit store is two)
and drains one every 121 ns of machine time, down to 0, with the count held at
63 (*approximation*, for scale: it is one word per four clocks of a 33 MHz
chip, and nothing shipped or published states the drain rate). The count is in
``status`` bits 12:6, and a read of ``status`` brings the engine up to the
present time first. The command words themselves still reach the interpreter
as they arrive, so a store never waits for the count. The count is not saved
in a snapshot, so a restored board starts with an empty FIFO. The shell
connects the engine's FIFO level, bit 0 of its interrupt levels
(``IRIS_GR2_IRQ_FIFO`` in the engine's header), to this line, and runs a timer
to the engine's deadline so that the line falls when the count drains below
``fifo_full`` with no other access. That pairing is the shell's own assumption
(*approximation*, and the hardware's behaviour is *unknown*). INT2's local 0
status does not show the level (:ref:`sgi-int2-status`), so a test watches the
line to the processor.

The board has three sysbus interrupt outputs, 0 the FIFO line, 1 the
retrace pulse and 2 the retrace status. The Indigo machine connects the first
two to the GIO line gates of :ref:`sgi-ip20-gio`, on the gate input of the
first slot, and the third to INT2's VME status bit 0.

.. _sgi-gr2-retrace-status:

Retrace status
--------------

Bit 0 of INT2's VME status byte, ``0xbfb801d3``, is the board's live vertical
status. The 5.3 retrace handler polls it up to ten times, a microsecond
apart, and the 4.0.5G PROM's graphics diagnostic (:src:`ip20-prom-4.0.5`
address ``0xbfc0687c``, after it waits for XMAP5 chip 0's status bit 0 to
clear) spins until it reads 0 and then until it reads 1, with no bound
(*software expectation*). So the bit must change, and without a driver the
INT2 model's idle value of 1 (:ref:`sgi-int2`) stalls that PROM. It reads 1
during vertical blanking and 0 during scan-out (*software expectation*,
:ref:`sgi-int2-status`; gr2 ``ca882da``), and for how long it stays high is
*inferred* to be under 1 ms at 60 Hz. The shell holds the line
low, raises it with each retrace pulse and lowers it again 40/1065 of a frame
period later, from a virtual-time timer that migration carries
(*approximation*: the share is the model's own, about 0.6 ms at 60 Hz, and it
is the same whatever timing the VC1 is programmed for, and whatever ``sysctl``
holds: whether the bit still toggles while ``sysctl`` bit 0 is set is *unknown*,
the waits not having been traced for the value they run under). A reset lowers it.
The Entry board does not drive this line.

.. _sgi-gr2-dma:

Graphics DMA
============

The kernel's pixel and context DMA is the memory controller's graphics DMA
engine (:ref:`sgi-mc-dma`), programmed with mode ``0x54`` for host to board
and ``0x56`` for board to host, and with the physical address of ``gedma``,
``0x1f06a068``, as the GIO address of every transfer. The host starts every
transfer through the controller and the HQ2 answers as a slave: no shipped
program, PROM or diagnostic sets a host-visible address or length in the
HQ2 (*software expectation*). Whether the silicon could master the bus is
*unknown*, and the model never starts a cycle from the board. Before each
transfer the kernel stores 2 to ``dmasync`` and 0 to ``fin2``, queues the
board command, starts the transfer and polls ``status`` bit 1; the 4.0.5G
PROM's pixel transfer does the same with ``fin1`` and bit 2
(*software expectation*).

The board registers its window with the controller as a target: with the
PIC1 on the R3000 Indigo (:ref:`sgi-pic1-gdma`), which hands the board one run
for each descriptor where the MC hands it one line, and the callback takes
either. A line at
``0x6a068`` whose length is a multiple of four is a run of words for the
engine: host to board pushes them into the data port, and board to host pulls
what the engine has produced, waiting for queued work that will produce more.
A line at another offset, a length that is not a multiple of four, or a run the
engine will not take is refused and logged, and the controller ends the
transfer (*approximation*: what the board does is *unknown*). Waiting for the
words follows the GIO bus, where a slave holds a read until it drives valid
data (*inferred*); the arbiter's time-out of a slave that holds it too long is
not modelled. A read from an empty port with nothing queued is refused only so
that the model cannot wait for ever (*approximation*). The shell waits
for the engine to take or produce the words with the big lock held, because
the controller's slice keeps its state across the call, and refuses a line
that has waited a second of host time (*approximation*). An IRIX 5.3 2D
desktop session (window drags, menus, logging out and in, a shell) issued 196
DMA lines: none entered the wait, the longest held the lock for 9
microseconds and none was refused (a measurement of the model: one disk, one X
server, no GL). A GL or textured workload has not been measured. The words are
big-endian in memory (*inferred*: the host's memory and the engine's words
agree and nothing else is known). The engine raises finish flag 2 when it has
consumed the last word of a command that waits for DMA data, and raises flag 1
or 3 for the commands that use them (*inferred*: the shipped callers wait for
exactly these flags).

.. _sgi-gr2-scanout:

Scan-out
========

The board owns a console. The engine composes the picture from the frame
buffer, the VC1's display-ID tables, the XMAP5 mode tables and the DACs; it is
1280 by 1024, or 1024 by 768 for monitor code 6 (*unknown*), until the
software programs the VC1 with another size (*software expectation* for the
sizes). Where a mode smaller than 1280 by 1024 sits in the frame is
*unknown*: the kernel moves the display-ID table to end where a 1024-line
one does, and adds a term for the screen's height to the cursor's y
register, whose place in the sum is not settled. The model shows a smaller
mode from the top left (*approximation*). When the console updates, the
shell asks the engine for the rows it drew into, composes them on a pool
thread that holds neither the big lock nor the engine's call guard, and
marks the lines that changed; a size change, a reset or a load shows the
whole picture. A :doc:`shared-memory display <../display-shm>` asks for an
update only when lines are marked, so each retrace marks the rows drawn into
since the last compose when the machine has one.
A register access or an interrupt never waits for a compose,
nor does the retrace unless a video tap is attached: the tap's frame is an
update that waits. A reset, a stop, a save and a load wait too. The
hardware cursor is the VC1's; the engine draws it into the picture and
reports the position of its glyph's top-left pixel, which the shell gives
viewers that steer the pointer while it is shown, and tells them there is none
otherwise. The VC1 has no hot spot: it is software's,
which the X server hands the kernel through an ioctl and the kernel and the
PROM subtract before they write the VC1's position registers (*software
expectation*). The board cannot report it, so a viewer lands the glyph's
top-left and not the pointer's hot spot on its target (*approximation*). A
mode with no timing the engine knows leaves the console at 60 Hz
(*approximation*).

.. _sgi-gr2-reset:

Reset and migration
===================

The kernel resets the board by clearing bit 10 of the memory controller's
control register 0, waiting 10 microseconds and setting it
(:ref:`sgi-mc-graphics-reset`); the PROM does the same. Every register the
reset clears is written again afterwards, in the order of
:ref:`sgi-gr2-boot`, and no shipped code reads anything to see what a reset
cleared (*software expectation*). The model clears the whole board when the
line is asserted, and nothing when it is released, and a machine reset does the
same (*inferred*: what a real board keeps through a reset is *unknown*). A
reset empties the frame buffer, the microstores, the shared RAM and the
configuration, and the console shows black.

Migration carries the engine's own state, which includes the frame buffer, the
microstores and the display chips, as one block in the device's version 1. The
configuration properties come from the command line on both sides. The engine's
state version is checked on load, and a load that fails resets the board and
fails the migration.

.. _sgi-gr2-prom:

The PROM and the stock images
=============================

The stock 4.0.5D PROM probes for this board first, reading ``0x1f06a07c``
(:ref:`sgi-ip20-gio`). On the model it draws its menu and its
:term:`Command Monitor` on the Express screen, and the keyboard and the mouse
work. ``hinv`` prints
``GR2-Elan`` for the ``elan`` and ``xz`` products, ``GR2-XS24 with
Z-buffer`` for ``xs24`` and ``GR2-XS with Z-buffer`` for ``xs`` (what the model
prints with PROM 4.0.5D; the names come from the PROM's naming function at
``0xbfc0f764``, described below, a *software expectation*). It cannot tell an
XZ from an Elan: its engine probe stores the five-word pattern of
:ref:`sgi-gr2-probe` in geometry-engine slot 1 only and records 4 engines if
all five words read back, else 1, and slot 1 answers on an XZ as well as on an
Elan (*software expectation*, :src:`ip20-prom-4.0.5` addresses ``0xbfc0eb90``
to ``0xbfc0ec9c``). The naming function starts at ``0xbfc0f764``, with its
plane, engine and Z tests at ``0xbfc0f838`` to ``0xbfc0f8d8``: 24 planes and 4
engines is ``-Elan``, 24 planes and 1 engine ``-XS24``, fewer planes and 4
engines ``-XSM``, fewer planes and 1 engine ``-XS``, and ``" with Z-buffer"``
follows when the Z flag is set and the count is not 4; the image holds no XZ
string (*software expectation*). The PROM then probes the two Entry heads in the
Express window too, which the model answers as no board
(:ref:`sgi-gr2-registers`).

PROM 4.0.5G Rev B runs its graphics diagnostic, draws its menu and
Command Monitor on the Express screen and names the board in ``hinv``
(``GR2-XZ``, ``GR2-XS24Z`` and ``GR2-XSZ`` for the ``xz``, ``xs24`` and
``xs`` products). The names and the choice among them are the PROM's own
(*software expectation*: PROM 4.0.5G Rev B, part 070-8116-005, image sha256
``ae35c097...39bd``, the jump table at ``0xbfc454f0`` and the code from
``0xbfc12604`` described below). The model's output is those three names in
the model's runs with that image; no qtest pins it, because the image is not
in the repository. Its diagnostic waits for
bit 0 of the INT2 VME status byte at ``0xbfb801d3`` to fall and then rise,
which the board's retrace status provides (:ref:`sgi-gr2-retrace-status`).
Unlike 4.0.5D it tells an XZ from an Elan (*software expectation*, from the code
below): it runs the
same five-word test on slots 1 to 7 and keeps the highest slot that answers plus
one (*software expectation*, ``0xbfc1190c`` to ``0xbfc11a10``), so an XZ
must leave slots 2 and 3 unanswering, as the model's absent slots do. It names
the board by that count (*software expectation*: a jump table at ``0xbfc454f0``
and code from ``0xbfc12604``; the model's runs print only the three names
above): 8 ``-8GE24Z``; 4 ``-Elan`` with 24 planes, else ``-XSM``; 2 ``-XZ``,
with ``" missing bitplanes"`` or ``" missing Z"`` added when the planes or the
Z board are absent; 1 ``-XS24`` with 24 planes, else ``-XS``, with ``Z``
appended when the Z board is present; and 3, 5, 6 or 7
``" unknown GE configuration"``. Only the planes, the Z board and which slots
answer matter, not the monitor code. The 5.3 kernel's text port and microcode
load are the sequence of :ref:`sgi-gr2-boot`, and the model accepts them as the
tests in :ref:`sgi-gr2-tests` send them.

.. _sgi-gr2-model-limits:

Model limits
============

- The microcode is stored, read back and not executed. The command words are
  interpreted. A command the interpreter does not know collects the data words
  that follow it (*approximation*), except the ten whose word counts the
  engine knows (1, 22, 23, 24, 32, 33, 34, 228, 230 and 246): they take
  that many words, have no modelled effect, and a data word past the count is
  reported as a stray. The raster-position command (261) takes four words
  under IRIX 6.5 and one under 6.2; the engine takes the short form when the
  next command starts with no data after it, and the next command start or an
  unstall ends it (*approximation*: a stream cannot tell the forms apart
  sooner).
- Slot 354, the X server's stippled line, is taken and not drawn. Its token
  word is dropped and every five words after it are one segment (pattern, x1,
  y1, x2, y2), up to the next command. The closing group ``0xffff``, 0, 0, 0,
  0 that every list ends with is one more segment. The five-word segments and
  the operand layout are a *software expectation*: the HQ2 words and the X
  driver's stores, ``platforms/express/pipeline.md``, "Slots 303 and 354", in
  the gr2 repository at :src:`gr2 05dee34`. That the X driver is the only
  sender, and that no HQ2 routine for the slot reaches a finish word, so the
  slot raises no finish flag and no sender polls after it, are *inferred*: the
  notes found no other store to the slot and no finish word in the objects
  they searched, which shows an absence there and nothing more. Where the HQ2
  cuts a token's words into segments is not decoded, so ending the list at the
  next command is an *approximation*. Its discriminating tests are
  ``test_fast_line_list`` in ``tests/qtest/sgi-gr2-test.c``, which sends two
  lists and a following command that must run, with no finish flag from the
  lists and one log line, and the engine's own test, which feeds the words
  and reads the segments and the command that follows: an engine that kept
  reading past the next command would swallow that command and fail both. The first segment after a reset
  logs that pixel output is unimplemented, and nothing reaches the RE3. What
  each pass of the routine writes to the RE3, the pass count and the
  coordinate format are *unknown* in the notes, so a line is not drawn.
- A migration with a non-empty FIFO drops the queued words: the saved state
  holds no FIFO count, so the destination's count is 0 and GIO line 0 is low
  even if the source's was high. The threshold and the INT2 mask do cross, and
  the count starts again from 0 (:ref:`sgi-gr2-interrupts`). A qtest pins this.
- A guest can stop the machine: an access or one DMA line that waits more
  than 30 s of host time for the engine, an engine fault or the loss of the
  host GPU prints an error and stops the machine in the internal-error run
  state, which is how the failure shows (*approximation*: the hardware has no
  such stop).
- Not modelled: the genlock and NTSC and PAL adjust files, interlaced modes,
  a loaded timing file's rate, a second board, the eight-engine variant, an
  8-bit frame buffer (the ``xs`` product only reports one) and a board in a
  slot other than the graphics slot.
- Every reset value and the properties' defaults are approximations
  (*approximation*); the values the ports return are *inferred*
  (:ref:`sgi-gr2-probe`).
- Under the X server of IRIX 5.3 the last display row, 1023, gets a VC1 line
  table with four zero words after its real entries (a count of 5 or 7, the
  entries ``0001`` and ``0003``; a frame table entry is ``(x << 5) | DID``).
  Every shipped writer (the kernel, the PROM library, the diagnostic and the X
  server) gives the last line, and only that line, four extra zero entries and
  counts them, a vendor comment blaming a VC1 bug (*software expectation*).
  What the chip does with them is *unknown*, but the kernel's own table
  builder ends a line's real runs at the first entry whose x does not rise, and
  a decoder that applied the zeros as runs would blank the line from pixel 0,
  which no shipped software intends. The model ends a line's runs at the
  first entry whose x is not greater than the one before, or is at or past the
  1280-pixel line, and lets the last real run's display ID continue to the end
  of the line, so that ``[5, 0x0003, 0, 0, 0, 0]`` reads as ID 3 across the
  line (*inferred*, an approximation of the chip). Row 1023 therefore shows
  the desktop's display ID, and the engine's own test pins that table.
- Monitor code 6 gives a 1024 by 768 console: that is the size the kernel's
  probe records for the code (*software expectation*), and no source says the
  board shows it (*unknown*). The kernel refuses the board with this code on
  purpose: its probe reads the ports, runs the geometry-engine slot probe,
  reads the HQ2 and GE revision words and then returns failure, and the
  early initialisation skips a board whose probe failed, before it resets the
  board, starts the pixel clock or registers it; the graphics initialisation program
  reports no graphics boards and ``hinv`` shows no graphics line (*software expectation*
  for IRIX 5.3, and for 6.5 by the same structure, its addresses not rechecked
  for this page). The model's boot of IRIX 5.3 with code 6 does that. The PROMs
  do not refuse: 4.0.5D
  sets 1024 by 768 and carries on (*software expectation*, :src:`ip20-prom-4.0.5`
  addresses ``0xbfc0e8dc`` to ``0xbfc0e90c``). Neither the kernel nor the PROM
  library has a timing or a clock program for code 6, which fits a monitor the
  driver ships no timing for (*inferred*; the vendor's reason is not stated),
  so the model's code 6 is a refusal case for the kernel and not a working
  1024 by 768 mode. Codes 0 to 5 and 7 boot IRIX 5.3 to the
  desktop at 1280 by 1024 with the ``xs24``, ``xz`` and ``elan`` products
  in the model's runs.
- The window around the board and the option slots are on
  :ref:`sgi-ip20-gio`.

.. _sgi-gr2-tests:

Tests
=====

The engine's own tests, in ``subprojects/sgi-engines/crates/sgi-gr2``, run as
``meson test rust-sgi-gr2-tests``: the HQ2 interpreter, the RE3 raster, the
display chips (a line table with four zero entries ending on the last real
display ID), the HQ2 word counts, the FIFO count, the saved state and the C
interface. ``tests/qtest/sgi-gr2-test.c``
starts the ``indigo`` machine with ``-device sgi-gr2`` and checks the
probe word, the board ports and the geometry-engine slots of each product,
the monitor code in the ports (and the video board version they carry),
the finish flags in ``status``, the six HQ2
stores of the boot sequence taken twice, the console commands of the text
port, the start sequence's ``status`` bit 1 taken twice, accesses of each
width and the zero read of an offset no region decodes, that the option
slots still time out beside the board, the retrace latching in INT2, INT2's
retrace status bit rising and falling with each retrace, the
retrace period before and after the VC1 is programmed for each monitor code,
the FIFO count in ``status`` and GIO line 0 staying low at the power-on
threshold, rising when the count reaches ``fifo_full``, falling as time drains
it or the threshold is raised, and holding at 63 words, the graphics reset, the memory controller's DMA in
both directions through a context save and restore and its refusals, the
console's size for each monitor code, the catalogue slot, the refusal of a
second Express board, of one in ``head-1`` and of an Entry board beside it
in either order, a list of slot 354 segments followed by another command (the
log line, no finish flag, the next command run), and a migration, including one
with 41 words queued.
The same test also runs the context save and restore and the read that waits
through the PIC1 of ``indigo`` with ``-cpu R3000A``, and the R3000 PROM's
pixel transfer (the ramp written to two rows and read back, ``fin1`` held
down until the fifth word). ``tests/qtest/sgi-indigo-r4000-test.c`` checks
the GIO windows, and ``tests/qtest/sgi-indigo-r3000-test.c`` the probe, the
reset and the catalogue slot on that machine.

The model stores microcode and does not execute it, so no guest run
shows that the Indigo2 Express driver's load leaves a working board.
Only host tests in the shoji repository (commit ``d88cb5673547``) cover
them. Each rating is for the fact and the source beside it: the tests
check the code against its authors' reading and are no measurement of
hardware.

.. list-table::
   :header-rows: 1
   :widths: 40 35 25

   * - What the guest software relies on
     - Host tests
     - Rating and source
   * - The HQ2 jump table and records, and separately the GE7 constants and
       records, are loaded in the shipped loaders' order and read back (GE7
       columns under their masks); a mismatch fails the load.
     - ``hq2_loads_the_table_then_each_record_and_reads_each_word_back``,
       ``ge7_stores_columns_in_order_and_verifies_under_the_masks``,
       ``a_read_back_that_differs_fails_the_load`` in
       ``crates/gr2/src/load.rs``
     - :re:`gr2
       platforms/express/README.md#what-the-shipped-software-gives-and-where
       @4ce69fde3e67; software expectation; software`
   * - The start stores zero to three registers, sends the class word and
       records that the full microcode runs.
     - ``the_start_zeroes_three_registers_then_sends_the_class_and_marks_the_full_microcode``
       in ``crates/gr2/src/start.rs``
     - :re:`gr2 platforms/express/ip22-startup.md#the-init-class
       @4ce69fde3e67; software expectation; software`
   * - The monitor code picks the timing tables and clock bytes of its
       refresh rate.
     - ``a_60_hz_monitor_gets_the_60_hz_set_and_its_clock_bytes``,
       ``a_72_hz_monitor_takes_the_72_hz_file_and_needs_no_other`` in
       ``crates/gr2/src/handover.rs``
     - :re:`gr2
       platforms/express/ip22-startup.md#clock-and-timing-tables-per-monitor-code
       @4ce69fde3e67; software expectation; software`

.. _sgi-gr2-unknowns:

Open questions
==============

- Whether the VC1's ``sysctl`` bit 0 set masks the retrace pulse (the source
  comments say so; the model ignores it), and what the part's reset value is.
- How long bit 0 of the INT2 VME status byte at ``0xbfb801d3`` stays high:
  the notes' under 1 ms rests on an assumed frame total.
- Whether anything else raises the FIFO line.
- Which register holds the HQ2 revision, and the revision a board reports.
- The port values each product reads: the decode is known, and no source lists
  a variant's values.
- What the class word at the start call selects.
- What a refused DMA line does, and whether the silicon could master the bus.
- Which byte lane a probe's narrow read comes from, and what the other lanes
  read.
- Where a mode smaller than 1280 by 1024 sits, and where the screen-height term
  belongs in the cursor's y register.
- What the chip does with the zero words after the last line table's entries
  (the shipped writers count them; the chip's own rule is not shown).
- The size a board with monitor code 6 shows, and the vendor's reason for the
  kernel's refusal of it.
- Whether a present board's decode answers the offsets between its named
  regions, or lets the GIO bus time out into a bus error.
- The HQ2's drain rate.
- What a slot 354 line writes to the RE3 on each pass, how many passes it
  makes, its coordinate format, and how the HQ2 splits one token's words into
  segments (:ref:`sgi-gr2-model-limits`).
- What the R3000 PROM's pixel transfer does with the pixel words, and when
  ``fin1`` rises for it (:ref:`sgi-gr2-pixel-xfer`).
