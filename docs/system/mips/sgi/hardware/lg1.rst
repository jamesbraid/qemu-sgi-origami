.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-lg1:

=========================================
LG1: Entry graphics board of the Indigo
=========================================

Used in :ref:`sgi-ip20`, in the graphics slot of the R4000 Indigo.

.. seealso::

   Platform pages: :ref:`sgi-ip20`. Related parts: :doc:`hpc1`, which holds
   the interrupt lines the board would use, and :doc:`mc`, which reports
   GIO errors and drives the board's reset line.

The LG1 is the Indigo's Entry graphics board: a REX1 raster engine, a VC1
video controller with its SRAM, a colour map, a pixel clock generator and
a 1024 by 768 frame buffer of 8 bits a pixel. Software reaches all of it
through one 32-bit register window that the REX1 decodes, and the VC1,
the colour map and the clock sit behind two of its ports. QEMU models the
board as ``sgi-lg1``, a Rust sysbus device in ``rust/hw/misc/sgi-lg1`` that
you plug with ``-device sgi-lg1``. It wraps ``sgi-lg1-engine``
(``rust/sgi-lg1-engine``), a crate with no QEMU types that holds
the registers, the drawing, the colour map, the VC1 and the scan-out, and
runs its own unit tests. The board shows its frame buffer on a console of
its own through the shared scanout. The model draws what the stock
:term:`PROM`, the Indigo kernel's graphics driver and the X server issue:
fills, copies, points, glyph rows, spans, stipples, sloped points,
``PutImage``, ``GetImage`` and tiles; the rest of the chip's command set is
not modelled (:ref:`sgi-lg1-model-limits`).

Facts are rated as described in :ref:`sgi-ratings`.

.. _sgi-lg1-sources:

Sources
=======

No specification of the REX1, the VC1 or the colour map is held, and
nothing has been measured on a board. The page follows the reverse-engineering
notes in the newport repository, read at commit
``5622cb4bfb4eaeb8820930cc182ea1b9554f87c5``: ``platforms/lg1/README.md``,
``devices/rex1`` (the register list and the drawing model),
``devices/vc1`` and ``devices/bt479``. The notes rest on the shipped IRIX
5.3, 6.2 and 6.5 kernel and driver objects (no registry entry, so a *software
expectation*), the stock PROMs 4.0.5D and 4.0.5G (:src:`ip20-prom-4.0.5`, cited
by image address), the IRIX diagnostic for the Indigo, and a photograph of a
board; they record that NetBSD's public
``sgimips`` driver agrees with every offset and command it uses. Each fact
below keeps the rating the notes give it, restated in this page's terms: a
fact the notes grade *established* from a shipped binary is a *software
expectation* here, since a binary does not measure the hardware. The
notes' generated register file (``generated/rust/src/rex1.rs``) is not
imported: the engine keeps its own table, written from the same list.

The GIO side, the probe addresses and what the PROM does with no board come
from the chips repository at commit ``c9614ee17234e7b44cb5b707ed3f7e9c7243ea6f``
(``platforms/ip20/gio.md``) and are recorded on :ref:`sgi-ip20-gio`.

.. _sgi-lg1-identity:

Identity and placement
======================

.. list-table::
   :header-rows: 1

   * - Part
     - What is known
     - Rating
   * - REX1
     - A large LSI Logic gate array on the board, marked ``REX1.5`` and
       ``REV. A`` in a photograph; the digits of its part number are not
       legible. Software calls the chip REX.
     - *observed*
   * - VC1
     - An LSI Logic package marked ``L1A6654 VC1 REV B``.
     - *observed*
   * - Colour map
     - A Brooktree-marked package and a package marked ``L1A6651 LUT1 REV A``
       are both on the photographed board. The PROM and the kernel take a
       Bt479 below board revision 2 and a LUT1 from 2; which part a
       revision populates is not settled by the photograph.
     - *inferred*
   * - Pixel clock generator
     - Written with 17 bytes from a table, one table for each revision
       group. The part is unknown.
     - *unknown*
   * - Frame buffer
     - Eight identical memory parts beside the REX1; 1024 by 768 pixels at
       8 bits.
     - *observed* for the parts, *software expectation* for the size

The first board is at physical ``0x1f3f0000`` and a second head at
``0x1f3f8000``, the two addresses the PROM and the kernel probe
(*software expectation*). The register file ends below ``0x5000``, the size
the kernel maps for a program, and NetBSD maps ``0x7fff`` bytes
(*software expectation*). The model gives each board a 32 KiB window
(*approximation*) and takes the head from the order of ``-device``: the
first at ``0x1f3f0000``, the second at ``0x1f3f8000``, no third. Every
shipped access to the board is a 32-bit load or store (*software
expectation*); the model refuses any other width with a bus error
(*approximation*).

.. _sgi-lg1-registers:

Register map
============

A write at ``x`` stores a value and does nothing else. The same register
at ``x + 0x800``, its GO alias, stores the value and then runs the command
that is latched in ``COMMAND``; a read of a GO alias runs the command
without a store and returns the register (*software expectation*). For the
three off-chip ports the GO alias is the transfer strobe instead
(:ref:`sgi-lg1-ports`). Offsets are bytes from the board's base.

.. list-table::
   :header-rows: 1

   * - Offset
     - Register
     - Model
     - Rating
   * - ``0x000``, ``0x004``, ``0x008``
     - ``COMMAND``, ``AUX1``, ``XSTATE``
     - 32 bits stored. ``COMMAND`` is the latched command.
     - *software expectation*
   * - ``0x00c``, ``0x010``, ``0x014``
     - ``XSTARTI``, ``XSTARTF``, ``XSTART``
     - One 27-bit start x. ``XSTARTI`` keeps 12 bits at bits 26:15 and
       clears the rest; ``XSTARTF`` keeps 23 bits at bits 26:4; ``XSTART``
       keeps 27. Each reads from the shared value.
     - *software expectation* for the offsets and for ``XSTART``;
       *approximation* for reading ``XSTARTI``, which nothing reads
   * - ``0x01c``, ``0x020``, ``0x024``
     - ``YSTARTI``, ``YSTARTF``, ``YSTART``
     - The same for the start y.
     - *software expectation*
   * - ``0x018``, ``0x084``
     - ``XENDF``, ``XENDI``
     - One end x with its integer at bits 22:11. ``XENDF`` keeps bits
       22:11; ``XENDI`` keeps 12 bits and shows them there, so ``XENDF``
       reads the value masked to 12 bits and shifted left by 11.
     - *software expectation*
   * - ``0x028``, ``0x088``
     - ``YENDF``, ``YENDI``
     - The same for the end y.
     - *software expectation*
   * - ``0x02c``, ``0x030``, ``0x034``
     - ``XSAVE``, ``MINORSLOPE``, ``XYMOVE``
     - 12 bits, 32 bits, and 11 bits in each half.
     - *software expectation*
   * - ``0x038``-``0x04c``
     - ``COLORREDI`` and ``COLORRED``, the green and blue pairs
     - The integer register keeps 8 bits at bits 18:11 of its 20-bit partner.
       The foreground colour is the red integer.
     - *software expectation*
   * - ``0x050``-``0x058``
     - ``SLOPERED``, ``SLOPEGREEN``, ``SLOPEBLUE``
     - 20 bits stored; bit 19 also reads in bit 20.
     - *software expectation*
   * - ``0x05c``-``0x078``
     - ``COLORBACK``, ``ZPATTERN``, ``LSPATTERN``, ``LSMODE``, ``AWEIGHT``,
       ``RWAUX1``, ``RWAUX2``, ``RWMASK``
     - 8, 32, 32, 20, 32, 32, 32 and 16 bits stored. ``ZPATTERN`` is the
       pattern a GO write draws.
     - *software expectation*
   * - ``0x07c``, ``0x080``, ``0x4790``-``0x47a4``
     - ``SMASK1X`` to ``SMASK4Y``
     - 10 bits in each half. They clip nothing in the model.
     - *software expectation* for the registers, *approximation* for the
       missing clip
   * - ``0x47a8``
     - ``AUX2``
     - 31 bits stored. The plane group they select is not modelled.
     - *software expectation*
   * - ``0x47d8``, ``0x47f4``
     - ``DIAGVRAM``, ``TOGGLECTXT``
     - 32 bits stored.
     - *inferred*
   * - ``0x47e4``, ``0x47e8``, ``0x47f0``
     - ``WCLOCK``, ``RWDAC``, ``RWVC1``
     - The three ports (:ref:`sgi-lg1-ports`).
     - *software expectation*
   * - ``0x47ec``
     - ``CONFIGSEL``
     - 3 bits stored, so a value above 7 reads back its low three bits.
     - *software expectation*
   * - ``0x47f8``
     - ``CONFIGMODE``
     - 32 bits stored. A read returns the stored word with bit 31 inverted
       and bit 0 and bits 28:24 clear, so the engine is never busy.
     - bit 0 *software expectation*; bit 31 inverted *inferred*
   * - ``0x47fc``
     - ``XYWIN``
     - 12 bits in each half. The window origin it holds is not applied to
       any drawing.
     - *software expectation* for the register, *approximation* for the
       origin

Every register resets to zero in the model (*approximation*: no source
gives a reset value, and a value read after the PROM initialised the board
is not one). A read of any other offset returns zero and is logged with
``LOG_UNIMP`` once; the kernel's SRAM loader reads ``0x7fc`` after each
byte it loads, and the model returns zero there without a log
(*software expectation*). Nothing reads ``XSTARTI`` at ``0x00c``
(*unknown*, unverified).

.. _sgi-lg1-probe:

The probe
---------

The PROM stores ``0x12345678`` at ``+0xc``, zero at ``+0``, reads ``+0x800``
and then reads ``+0x14``; it takes the board as present when that read is
``0x033c0000`` (*software expectation*, PROM 4.0.5D ``0xbfc0f9a8`` and
4.0.5G ``0xbfc12858``). ``XSTARTI`` keeps 12 bits, ``0x678``, and
``XSTART`` shows them from bit 15, which is ``0x033c0000``. A flat register
at ``+0x14`` fails the probe, so ``XSTART`` is derived (*established* by the
diagnostic that writes ``+0xc`` and reads ``+0x14``, restated here as a
*software expectation*). The kernel's probe first waits up to 300000
microseconds for ``CONFIGMODE`` bit 0 to clear and treats a board that stays
busy as absent; the model's bit is always clear (*software expectation*).

.. _sgi-lg1-drawing:

Drawing
=======

A pixel is one byte, an index into the colour map. The frame buffer row
that a command's y selects is the display line scanned from the top: y 0 is
the top line (*approximation*). The reviewed notes put the origin at the
bottom left, so that the PROM's ``YSTARTI`` is ``767 - y`` of a top-left
coordinate; the model takes the stored value as the display line, so every
y a program stores or reads back, and the y of ``XYMOVE``, is the mirror of
the notes' value, and a copy upward is a lower y. Only the product of the
signs is pinned: the PROM's console is upright on the model, and a mirrored
line with a mirrored glyph step and a mirrored ``XYMOVE`` would draw the
same picture. Which sign each has is open and the RE
owner has to answer it, so the model is not flipped to ``767 - y``
meanwhile; ``test_scroll`` and the glyph and fill tests of
``tests/qtest/sgi-lg1-test.c`` document the present behaviour. x and y are 12-bit integers, and a pixel with x of 1024 or more, or y of 768
or more, is not drawn (*approximation*). The command word is stored in
``COMMAND``; bits 31:28 are the logic operation, and the model runs 3,
replace, and 0, clear (*software expectation*; the others are refused with
a log).

.. list-table::
   :header-rows: 1

   * - Command
     - Meaning in the model
     - Rating
   * - ``0x30000329``
     - Fill the inclusive rectangle ``XSTARTI``-``XENDI`` by
       ``YSTARTI``-``YENDI`` with the foreground colour, corners in either
       order. Issued by the PROM's fill (``0xbfc2d5c0``).
     - *software expectation*
   * - ``0x00000329``
     - The same with logic operation 0: the pixels become 0. The PROM's
       clear of the whole board uses it.
     - *software expectation* for the command, *inferred* that it clears
   * - ``0x30080329``
     - Copy: the destination is the rectangle, and the source is the
       destination moved by ``XYMOVE``, x in the high half and y in the low,
       each an 11-bit signed offset of the source from the destination. The
       model reads every source pixel before it writes, so a scroll in
       either direction is safe. A source outside the screen leaves its
       pixel alone. Issued by the PROM's scroll (``0xbfc2d9f8``).
     - *software expectation*; *approximation* for the overlap
   * - ``0x30000001``
     - One pixel at ``XSTARTI``, ``YSTARTI``. The PROM stores the command
       and then reads its GO alias (``0xbfc2d620``).
     - *software expectation*
   * - ``0x300005b9``, ``0x300005a1``, ``0x300005a9``
     - Pattern rows (glyphs), below.
     - *software expectation*
   * - ``0x30200021``, ``0x30210021``, ``0x30200023``
     - The pixel-memory probe: not modelled, logged. ``RWAUX1`` reads back
       what was stored, which is neither of the two values the probe
       checks for.
     - *software expectation* for the sequence, *unknown* for the effect

A no-op command (``COMMAND`` with the draw bit clear, which the PROM runs
through the GO alias before a glyph) latches the start x and y as the
position the following pattern rows continue from (*software expectation*).
A pattern command does nothing when ``COMMAND`` runs; each write to the GO
alias of ``ZPATTERN`` then draws one row from the latched position: pattern
bit 31 is the first pixel, a one paints the foreground colour and a zero
leaves the pixel alone, for as many pixels as reach ``XENDI`` inclusive, at
most 16 for the commands the PROM and kernel use and 32 with the length
bit (*software expectation*; the zero bits take ``COLORBACK`` when the
opaque bit, ``0x800000``, is set, *inferred* from NetBSD's use against the
shipped commands). With the block bit set, as in ``0x300005b9`` and
``0x300005a9``, the row ends: y goes one lower and x returns to the start
of the row, so rows follow each other up the display. Without it, as in
``0x300005a1``, the next row piece starts where the last ended. A glyph
wider than 16 pixels is sent as a piece for each 16 pixels, the last under
the block bit, with ``XENDI`` set to each piece's last pixel (*software
expectation*, as the PROM issues them); that ``XENDI`` bounds the piece is
*inferred*. The PROM sends a glyph's rows from the bottom up (*software
expectation*, read from the rows it stores).

.. _sgi-lg1-ports:

Ports and the selector
======================

``WCLOCK``, ``RWDAC`` and ``RWVC1`` share ``CONFIGSEL``, which names the
register of the chip behind the port that the next access to any of them
addresses (*software expectation*). A write stores the byte at the
plain offset and again at the GO alias, and the second store makes the
transfer. A read of the GO alias makes the transfer and returns the byte,
and a read of the plain offset returns the byte the last transfer left
(*software expectation*: the PROM reads the GO alias, waits, then reads the
plain offset; the kernel uses the GO read's value). A selector with no
register behind it reads zero and is logged.

The clock port, selector 2, takes the 17 clock bytes and the model discards
them. With selector 4 a read returns the board's configuration byte: bits
2:0 the board revision, bits 5:3 the monitor type and bit 6 set when no video
board is present (*software expectation*). The model takes the three from
the properties ``board-rev`` (default 1), ``monitor-type`` (default 0) and
``video-board`` (default on). The values a real board reports are *unknown*,
so every default is an *approximation*; revision 1 takes the Bt479 path the
PROM needs and no other value was run.

.. _sgi-lg1-colour-map:

Colour map
----------

The colour map holds 256 entries of 8-bit red, green and blue and a pixel
mask, and is a Bt479 below board revision 2 and a LUT1 from 2
(*inferred*: the revision rule is the software's, not a hardware fact). Its
selectors, with ``RWDAC`` (*software expectation* for each):

.. list-table::
   :header-rows: 1

   * - Selector
     - Bt479
     - LUT1
   * - 0
     - Write address. Writing ``0x82`` makes the next selector-6 write a
       command byte.
     - Write address.
   * - 1
     - Data: red, green and blue in turn, the address stepping after the
       third.
     - The same.
   * - 2
     - Pixel mask, applied to the index at scan-out.
     - The same.
   * - 3
     - Read address, for reads through selector 1.
     - The same.
   * - 6
     - After ``0x82``, bits 5:4 of the byte pick which of four banks
       selectors 0 and 1 address.
     - Bits 7:6 of the byte pick the bank, and the byte reads back.

The model keeps four banks and shows bank 0 (*approximation*: what the
other banks and the other command bits do is *unknown*). The PROM writes the
mask before the palette and the entries as three bytes through selector 1
(*software expectation*); the mask is zero until it is written, so a pixel
shows entry 0 until then (*approximation*). The PROM's colour write is the
command byte ``0x0f`` (*software expectation*).

.. _sgi-lg1-vc1:

Video controller
----------------

The VC1 has windows picked by the selector (*software expectation*):
0 its register file, 1 the display-mode table of two-byte entries, 2 the
SRAM, 3 a test window whose read gives the revision, 4 and 5 the low and
high byte of a 16-bit address counter, and 6 the ``SYS_CTL`` byte. Selectors
0, 1 and 2 are data ports that step the shared counter after each byte; the
step is *inferred* from the loaders that write hundreds of bytes without
reloading it. The model holds a 256-byte register file, a 256-byte mode
table and 32 KiB of SRAM, wrapped by the counter (*approximation*), and
reads the counter back through selectors 4 and 5 (*approximation*).

Software reads the revision through selector 3 after setting the counter to
5 and takes ``(value & 7) - 1``; a result of zero skips the controller's
initialisation (*software expectation*). The ``vc1-rev`` property
(default 2, so software sees 1) must be 2 to 7; what a real part returns
is *unknown*.

``SYS_CTL`` bit 2 turns the video output on and the PROM's blank clears it
(*software expectation*); bits 5:4 are named for the cursor in NetBSD and
the rest are unknown. The timing and display-identifier tables the PROM
loads are held and not interpreted: their entry format is *unknown*, so the
model scans out 1024 by 768 whatever they say (*approximation*), draws no
cursor and raises no retrace interrupt.

.. _sgi-lg1-scanout:

Scan-out
========

The board owns a console of 1024 by 768. A display line is the frame buffer
row of that number; each pixel is looked up in bank 0 of the colour map
through the pixel mask, and the whole picture is black while ``SYS_CTL``
bit 2 is clear. Lines are resolved when the console updates, so drawing
and colour-map changes show on the next update. The retrace interrupt on
GIO line 2 and the FIFO interrupt on line 0 that IRIX uses are not raised
(*approximation*): nothing drives the machine's ``gio-irq0`` or ``gio-irq2``
gates (:ref:`sgi-ip20-gio`).

.. _sgi-lg1-prom-console:

The PROM's console on the model
-------------------------------

With ``sgi-lg1`` fitted the stock 4.0.5D PROM finds the board, loads the
colour map and the VC1, and draws its text console: a bordered window on a
shaded background that carries the power-on diagnostic text. It does so
with the PROM's ``console`` variable at ``d`` as well as at ``g``. The model's screendump shows a window interior of 726 by 406
pixels with a line pitch of 20 pixels and a 9-pixel advance, which is 80
columns by 20 rows of 9 by 20 pixels and a 3-pixel margin (*inferred*:
the rows are counted from the window's height, not from scrolling). The
notes left open whether a 1024 by 768 console uses the 9 by 17 cells with 36
rows or the variant with 20 rows. This is a result of the model, not a
statement about the hardware. The PROM waits for a keyboard or the mouse
for its Continue button after its diagnostics fail; no keyboard or mouse
model exists, so the model goes no further.

.. _sgi-lg1-reset:

Reset and migration
===================

Reset clears the registers, the colour map, the VC1 and the frame buffer.
The memory controller's graphics reset line (:ref:`sgi-mc-graphics-reset`)
does the same when it is asserted, and nothing when it is released
(*inferred*: the PROM clears the bit and sets it again before it probes for a
board, and what a real board keeps through it is *unknown*). Migration carries the frame buffer and the rest of the board's state in
version 1; the configuration properties come from the command line on both
sides, and the console is repainted on load.

.. _sgi-lg1-model-limits:

Model limits
============

- Not modelled: the drawing commands beyond those in
  :ref:`sgi-lg1-drawing`, lines and shaded draws, the pixel-memory commands,
  the screen masks as clips, the write mask and plane groups, ``XYWIN`` as
  an origin, the FIFO and its interrupt, the retrace interrupt, the cursor,
  the VC1's timing, display-identifier and mode tables as anything but
  stored bytes, the colour map's other three banks as anything but storage,
  the pixel DMA and the X server's path through the register page.
- A second head is a second ``-device``; it is not tied to the first in
  any way.
- Every reset value, the values the board returns for its revision, monitor
  and VC1 revision, and the two properties' defaults are approximations
  (*approximation*).
- The GIO window around the board and the option slots are on
  :ref:`sgi-ip20-gio`.

.. _sgi-lg1-tests:

Tests
=====

``rust/sgi-lg1-engine`` carries unit tests for the register
read-back, the GO alias, each command with exact pixels, the colour map and
VC1 sequences and the saved state; ``meson test rust-sgi-lg1-engine-tests``
runs them. ``tests/qtest/sgi-lg1-test.c`` starts the ``indigo-r4000`` machine with
``-device sgi-lg1`` and checks the probe sequence and the second head, the
shifted read-backs, the configuration byte and the VC1 revision and counter,
every command through the console's screendump so that the frame buffer,
the colour map and the scan-out agree, the pixel mask and the banks of both
colour-map variants, the refusal of a bad ``vc1-rev`` and a migration of the
drawn board. ``tests/qtest/sgi-indigo-r4000-test.c`` checks the GIO windows.

.. _sgi-lg1-unknowns:

Open questions
==============

- Every reset value, and what a real board returns for its revision, monitor
  type and VC1 revision.
- What the command bits 21 and 16 and bits 27:24 do, and the format of the
  pixel-memory probe's result.
- ``CONFIGMODE`` bits 31 and 22:13 and what raises the FIFO interrupt.
- The VC1's table entry format, its register fields and its SRAM size.
- The REX1's part number, and which colour-map part a board below revision 2
  carries.
- Whether the frame buffer row of a command's y is scanned from the top, as
  the model has it, or the bottom-up origin of the notes holds with ``YSTARTI``
  of ``767 - y``, a mirrored ``XYMOVE`` and a different glyph step; only the
  product of the signs is pinned by the PROM's upright console.
- The console geometry of the 1024 by 768 board, which the model's output
  suggests is 80 by 20 and no scroll has confirmed.
- The X server's path to the board.
