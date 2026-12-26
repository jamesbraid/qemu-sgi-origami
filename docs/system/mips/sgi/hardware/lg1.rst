.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-lg1:

=========================================
LG1: Entry graphics board of the Indigo
=========================================

Used in :ref:`sgi-ip20`, in the graphics slot of the R4000 Indigo, and in
:ref:`sgi-ip12`, in the graphics slot of the R3000 Indigo.

.. seealso::

   Platform pages: :ref:`sgi-ip20` and :ref:`sgi-ip12`. Related parts:
   :doc:`hpc1`, which holds the interrupt lines the board would use, :doc:`mc`,
   which reports GIO errors and drives the board's reset line on the R4000
   Indigo, and :doc:`pic1`, which drives it on the R3000 Indigo.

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
``PutImage``, ``GetImage`` and tiles, and what the IRIX 6.2 OpenGL library
sends: RGB and shaded spans and polygon rows, dithered clears, double-buffered
windows, screen-mask clipping and sloped lines (:ref:`sgi-lg1-gl`); the rest
of the chip's command set is not modelled (:ref:`sgi-lg1-model-limits`).

Facts are rated as described in :ref:`sgi-ratings`.

.. warning::

   The per-window colour-map banks (:ref:`sgi-lg1-banks`), the cursor, the
   ``GetImage`` read-back and the stippled rectangle rest on notes
   (newport ``cc0e334``) that are a static
   reading of the IRIX 5.3 kernel and X server objects; no Bt479 or VC1
   data sheet is held and nothing was measured on a board, so none of it is
   *established*.

.. _sgi-lg1-sources:

Sources
=======

No specification of the REX1, the VC1 or the colour map is held, and
nothing has been measured on a board. The page follows the reverse-engineering
notes in the newport repository, read at commit
``cc0e334396c39e831ee32cd1813f68b4571ca8c3``: ``platforms/lg1/README.md``,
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

The GL drawing section (:ref:`sgi-lg1-gl`) follows three later pages of the
same repository, ``devices/rex1/shaded-drawing.md``,
``devices/rex1/gl-context-state.md`` and ``devices/rex1/true-lines.md``, at
commit ``cd06ff3``. They read the IRIX 6.2 Entry board's graphics
library as disassembly, so what the library stores is a *software
expectation* here and what the chip does with it is *inferred*; no register
was measured. Where the pages leave a question open the model says so below
and does not guess.

The VC1's register widths, the line stipple's length and repeat count and
the X server's window move follow ``devices/vc1/README.md``,
``devices/rex1/true-lines.md`` and ``platforms/lg1/window-move.md`` at
commit ``a4e0391``. They are the same kind of reading, of the IRIX 6.2 X
server and the 4.0.5G PROM's own tests, so what the software stores and
expects is a *software expectation* and what the chip keeps is *inferred*.

The stipple's byte roles, the repeat rule, the stipple-save opcode and
``LSADVLAST``, and the PROM's colour-map test, follow
``devices/rex1/true-lines.md``, ``devices/rex1/README.md`` and
``devices/bt479/README.md`` at commit ``f77affc``; the command opcode field
follows commit ``2cdbc03``. They read the 6.2 OpenGL and IRIS GL libraries, the X server and the 4.0.5G image and compared
the byte layout with the published REX3 specification, a different chip. The
roles are *inferred* from that sibling and from the writers; no source
describes this chip's stipple unit.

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
(*approximation*). The catalogue lists the heads as the graphics slots
``head-0`` at ``0x1f3f0000`` and ``head-1`` at ``0x1f3f8000``, no third, on
both Indigo boards (the R3000 board's PROM probes the same two addresses,
:src:`ip12-prom-4.0.1c` address ``0xbfc37250``; *software expectation*), and
``slot=`` names one; without it a board takes the first free head, in the
order of ``-device``. ``product=`` takes the one product, ``entry``. Every
shipped access to the board is a 32-bit load or store (*software
expectation*); the model refuses any other width with a bus error
(*approximation*).

The kernel maps the first ``0x5000`` bytes of the window into each process
that attaches a head, five pages with the uncached and dirty bits, and the
X server reaches the registers and every GO alias up to the ``RWVC1`` one
(``0x4ff0``) with ordinary loads and stores (*software expectation*). The
model's accesses do not depend on the privilege of the access: a register
and its alias answer the same from user mode as from kernel mode
(*approximation*, in that nothing says the chip never distinguishes them).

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
   * - ``0x000``, ``0x004``
     - ``COMMAND``, ``AUX1``
     - ``COMMAND`` stores 32 bits and is the latched command. ``AUX1`` stores
       bits 9:0 and reads them back, so a pattern of ``0x55555555`` reads
       ``0x155``; bit 5 makes a window double-buffered
       (:ref:`sgi-lg1-gl-buffers`). Bits 1 and 9 are set by every GL context
       and have no effect (*unknown*).
     - *software expectation* for the ten bits: the diagnostic's register
       test and the register test of the 4.0.5G PROM both expect that
       read-back (newport ``507ae84``, ``devices/rex1/README.md``); ten bits
       as the hardware's width is *inferred*
   * - ``0x008``
     - ``XSTATE``
     - 32 bits stored: the colour in bits 7:0, the plane mask in 23:16 and
       the X raster operation in 27:24, which a command with an empty
       logic-operation nibble takes. Bit 29 is set by the copy words and
       is stored and ignored. The colour byte is ``COLORREDI``'s, one
       store read through both. Resets to ``0x00ff0000``, all planes
       writable, so a program that never stores it (the PROM) draws.
     - *software expectation* for the packing, *inferred* that the colour
       is shared and that the empty nibble defers to it, *approximation*
       for the reset value and for bit 29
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
     - 12 bits, 32 bits, and 11 bits in each half. A line reads ``MINORSLOPE``
       as 17 bits, bit 31 the sign (:ref:`sgi-lg1-gl-lines`); ``XSAVE`` has no
       effect.
     - *software expectation*; *inferred* for the line slope
   * - ``0x038``-``0x04c``
     - ``COLORREDI`` and ``COLORRED``, the green and blue pairs
     - The integer register keeps 8 bits at bits 18:11 of its 20-bit partner
       (9 integer and 11 fraction bits; bit 31 of a write is dropped). The
       foreground colour index is the red integer; RGB commands use all three
       (:ref:`sgi-lg1-gl-colour`).
     - *software expectation*
   * - ``0x050``-``0x058``
     - ``SLOPERED``, ``SLOPEGREEN``, ``SLOPEBLUE``
     - A write keeps bit 31 and bits 20:0. With bit 31 set the register
       stores the 21-bit two's complement of the magnitude in bits 19:0 (bit
       20 of the write is ignored); bits 30:21 are ignored. A read shows bit
       20 as bit 19. Context-swap read-back and write-back keeps the value.
     - *software expectation* for the writes the library makes; *inferred*
       for the rule, which rests on four patterns of the diagnostic
   * - ``0x05c``-``0x078``
     - ``COLORBACK``, ``ZPATTERN``, ``LSPATTERN``, ``LSMODE``, ``AWEIGHT``,
       ``RWAUX1``, ``RWAUX2``, ``RWMASK``
     - 8, 32, 32, 20, 32, 32, 32 and 16 bits stored. ``ZPATTERN`` is the
       pattern a GO write draws. ``RWAUX1`` is the data port of the
       pixel-memory commands (:ref:`sgi-lg1-probe-board-info`). ``RWMASK`` is a
       plane mask that is ORed with ``XSTATE``'s on every draw
       (:ref:`sgi-lg1-gl-clip`).
     - *software expectation*
   * - ``0x07c``, ``0x080``, ``0x4790``-``0x47a4``
     - ``SMASK1X`` to ``SMASK4Y``
     - 10 bits in each half, the maximum in bits 25:16 and the minimum in
       9:0. The four pairs are the four screen masks, which ``AUX2`` enables
       (:ref:`sgi-lg1-gl-clip`).
     - *software expectation* for the registers, *inferred* for the clip,
       *approximation* for how several combine
   * - ``0x47a8``
     - ``AUX2``
     - 31 bits stored. Bits 31:29 are one plane-group code (0 none, 1 pixel
       planes, 2 overlay planes, 3 window-id planes); code 1 changes the
       frame buffer, code 2 the overlay planes (:ref:`sgi-lg1-overlay`),
       code 3 the CID plane, and a draw to any other group is dropped.
       Resets to ``0x20000000``, which both initialisations store.
       Bits 3:0 enable the four screen masks, 7:4 are their polarity and
       23:8 their CID match nibbles (:ref:`sgi-lg1-gl-clip`).
     - *software expectation* for the group code; *unknown* for the
       other low bits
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
     - 32 bits stored. A read returns the stored word with bit 31 inverted,
       bit 0 (busy) and bits 28:24 (the kernel's wait) clear, and bits 12:8
       replaced by a FIFO fill count. The X server writes
       ``0xc0180000`` plus its level in bits 17:13 (7, 9 or 11; 31 around
       glyph and arc runs) and waits for the count to fall to 21 minus the
       level before a burst of stores. The model counts one entry for each
       drawing command run, to a depth of 31, and drains one every 200 ns
       of virtual time, so every wait ends. Bit 30 is stored and does
       nothing.
     - bit 0 and the waits *software expectation*; bit 31 inverted and the
       count *inferred*; the depth, the drain rate and the count's unit
       *approximation*
   * - ``0x47fc``
     - ``XYWIN``
     - 12 bits in each half, x in bits 27:16 and y in 11:0. Every drawn
       coordinate, copies included, moves by the origin it holds minus
       ``0x800`` in each half, so ``0x08000800`` is no offset and the X
       server's ``0x07fc0800`` puts a run four pixels to the left of the
       coordinates it loads. It resets to ``0x08000800``, which both
       initialisations store.
     - *software expectation* for the register and the two values, *inferred*
       for the offset's direction (from the X server's pairing of origin and
       coordinates), *approximation* for the reset value

Every register resets to zero in the model except ``XSTATE``, ``AUX2`` and
``XYWIN``, whose values are given above (*approximation*: no source gives a
reset value, and a value read after the PROM initialised the board is not
one). A read of any other offset returns zero and is logged with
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

A pixel is one byte, an index into the colour map. The y a program stores
is the display line counted from the top: the model draws it on the frame
buffer row of that number, so y 0 is the top line (*inferred*). Every fact
that leads there is a *software expectation*: the PROM's console counts its
own y up from the bottom and stores ``YSTARTI`` as ``767`` minus that,
sending a glyph's rows bottom first; NetBSD stores unflipped rows, top
first. No manual states the hardware's origin. The X server's copy routine
passes ``XYMOVE`` as the source minus the destination in these same
stored coordinates, with no flip, which agrees with NetBSD
(*software expectation*). x and y are 12-bit integers, and a pixel with x of 1024 or
more, or y of 768 or more, is not drawn (*approximation*).

Rows of a pattern command advance from ``YSTARTI`` toward ``YENDI``: the
PROM's glyphs step to lower y and NetBSD's to higher, so the direction is
not fixed (*software expectation* for what each driver does, *inferred* for
the hardware). The command word is stored in ``COMMAND``; bits 31:28 are the
logic operation. A command with a nonzero nibble uses it; an empty nibble
takes the operation from ``XSTATE`` (*inferred*, from the X server's fills
and the kernel's clear, which store ``0x329`` with ``XSTATE``). The model
runs all sixteen X raster operations (0 clear, 3 copy, 6 xor, 15 set, and
the rest in X's numbering) on the 8-bit pixels, writing only the planes of
the ``XSTATE`` mask (*software expectation* that every operation is
issued, *approximation* for the arithmetic: no source gives the chip's).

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
     - The same with an empty nibble: ``XSTATE`` gives the operation and
       the colour. The PROM's clear of the whole board uses it with
       ``XSTATE`` at reset, which clears; the kernel's clear and the X
       server's fills store ``XSTATE`` first.
     - *software expectation* for the command, *inferred* for ``XSTATE``'s
       part
   * - ``0x30080329``, ``0x80329``
     - Copy: the destination is the rectangle, and the source is the
       destination moved by ``XYMOVE``, x in the high half and y in the low,
       each an 11-bit signed offset of the source from the destination, so a
       positive y reads from lower on the screen. The corners may be in
       either order: the X server runs from start to end toward lower or
       higher coordinates by the sign of the offset, and the model, which
       reads before it writes, gives the same picture as a memmove of the
       screen taken before the command, which the unit tests check for the
       box sequences of newport ``a4e0391`` (``platforms/lg1/window-move.md``):
       a drag down and right, one up and left, and one at the left edge,
       where the server brackets the boxes that start below x 4 with ``XYWIN``
       four lower. The ``XYWIN`` origin applies to the destination. The model reads every
       source pixel before it writes, so a scroll in either direction is
       safe. A source outside the screen leaves its pixel alone. Issued by
       the PROM's scroll (``0xbfc2d9f8``).
     - *software expectation* for the command and for the sign of
       ``XYMOVE``; *inferred* that the destination is the rectangle (the
       X server's direction logic is right only if so); *approximation* for
       the overlap
   * - ``0x30000001``
     - One pixel at ``XSTARTI``, ``YSTARTI``. The PROM stores the command
       and then reads its GO alias (``0xbfc2d620``).
     - *software expectation*
   * - ``0x300005b9``, ``0x300005a1``, ``0x300005a9``
     - Pattern rows (glyphs), below.
     - *software expectation*
   * - ``0x3000c329``, ``0x30008329``, ``0x30004121``, ``0x30024121``,
       ``0x3212c5b1`` and the like
     - The GL's RGB, dither and shaded forms of the clear, point, span and
       pattern row (:ref:`sgi-lg1-gl`).
     - *software expectation* for the words; see that section for the rest
   * - ``0x30000141``, ``0x30000201`` and the like
     - Sloped lines, x-major and y-major (:ref:`sgi-lg1-gl-lines`).
     - *software expectation* for the words, *inferred* for the drawing
   * - ``0x30200021``, ``0x30210021``, ``0x30200023``
     - The board-info probe, run through the ``RWAUX1`` GO alias
       (:ref:`sgi-lg1-probe-board-info`).
     - *software expectation* for the words and the sequence, *inferred*
       for the data flow, *approximation* for the outcome
   * - ``0x30000001``, with a GO store to ``XSTARTI`` or ``YSTARTI``
     - The X server's sloped segments store the point command once and
       step by GO stores to ``0x80c`` and ``0x81c``; each runs the point
       at the new start.
     - *software expectation* for the stores, *inferred* for what each
       draws
   * - ``0x121``, ``0x921``
     - A span: the row ``YSTARTI`` from ``XSTARTI`` to ``XENDI``, with the
       operation in bits 31:28 (the X server's horizontal runs). ``0x921``
       adds the line pattern: ``LSPATTERN`` bit 31 is the first pixel, the
       pattern is ``LSMODE``'s length (:ref:`sgi-lg1-gl-lines`) and each bit
       is one pixel, whatever the repeat byte, a one paints the foreground.
     - *software expectation* for the words; *inferred* for the span and
       the pattern
   * - ``0x9a9``, ``0x4009a9``
     - A stippled rectangle (newport ``cc0e334``). The X server latches the
       start and the end, runs the no-op command, stores this word and then stores one
       word for each row to the GO alias of ``LSPATTERN``. Each such store
       draws one row from the latched start to ``XENDI``: bit 31 of the word is the
       first pixel, a set bit paints the foreground colour, and a clear bit
       leaves the pixel alone or, with ``0x400000`` in the command, paints
       the background colour in ``XSTATE`` bits 15:8. y then steps toward
       ``YENDI`` and x returns to the start. No other GO alias draws. The
       operation is the command's bits 31:28.
     - *software expectation* for the words and the sequence; *inferred*
       for the bit order, the clear bits and the background field;
       the pattern's width is ``LSMODE`` bits 19:16 plus 17, *inferred* from
       what the X server stores (:ref:`sgi-lg1-gl-lines`)
   * - ``0x2000a9``, ``0x2000a1`` (operation in 31:28)
     - PutImage. Each write to the ``RWAUX1`` GO alias stores four pixels
       at the latched position, the first in the high byte, and moves it
       four on. Pixels past ``XENDI`` are dropped. With the block bit the
       position returns to the start of the row and y steps toward
       ``YENDI`` once ``XENDI`` is passed; ``0x2000a1`` has no block bit,
       so the run ends. The PROM's and the kernel's probe store ``0xff`` to
       ``RWMASK``, the X server never writes it, and the kernel's load of a
       rendering node that was never saved stores 0, which the X server's
       draws reach (*software expectation*, newport ``cc0e334``), so the
       shipped desktop draws with ``RWMASK`` 0. That the hardware does not
       gate PutImage or GetImage with it alone is *inferred* (a board that did
       would show a blank desktop). The model's mask is ``RWMASK`` or
       ``XSTATE``'s, as for every draw (:ref:`sgi-lg1-gl-clip`;
       *approximation*), so the X server's PutImage draws with ``RWMASK`` 0.
     - *software expectation* for the words and the word layout;
       *inferred* for the rest; the handling of a first word that starts
       mid-word is *unknown*
   * - ``0x2000ab``
     - GetImage (newport ``cc0e334``). The X server stores the command at
       the plain address, so the first read of the ``RWAUX1`` GO alias after it is thrown away. Each
       later read returns four pixels, the leftmost in the high byte, from the
       latched start on; a row takes ``ceil(width / 4)`` words, the pixels
       past ``XENDI`` in the last read zero, and the next row starts on a
       fresh word with y stepping toward ``YENDI``, as for a PutImage with the
       block bit. It reads the overlay planes with plane group 2 in ``AUX2``
       and the pixel planes with any other.
     - *software expectation* for the word and the sequence; *inferred* that
       plane group 2 reads the overlay planes, and an *approximation* that any
       other group reads the pixel planes; *inferred* that
       the board pads rows to a word and for the pixels past ``XENDI``,
       which the server drops; *unknown* whether a real chip pads or runs on
   * - ``0x200121``
     - A tile fill (the X server's, newport ``cc0e334``). Each store to the
       ``RWAUX1`` GO alias draws one row, ``YSTARTI``, from ``XSTARTI`` to
       ``XENDI`` inclusive. The word repeats along the row: pixel *k* is byte
       *k* mod 4 counting from the high byte, from ``XSTARTI`` and not from
       absolute x. The x registers are left alone, so the next row is a new
       ``YSTARTI`` and another store. The operation is ``XSTATE`` 27:24 when
       the command's own is empty, and the planes are ``XSTATE`` 23:16. The
       same holds for the plain span ``0x121`` and the rectangle: a zero
       command operation takes ``XSTATE``'s. A tile takes the same write mask as
       any draw.
     - *inferred* (the repeat, the phase and the unchanged x registers from
       the server's store pattern); the ``AUX1`` double-buffer bits are not
       applied to host data

A no-op command (``COMMAND`` with the draw bit clear, which the PROM runs
through the GO alias before a glyph) latches the start x and y as the
position the following pattern rows continue from (*software expectation*).
A pattern command does nothing when ``COMMAND`` runs; each write to the GO
alias of ``ZPATTERN`` then draws one row from the latched position: pattern
bit 31 is the first pixel, a one paints the foreground colour and a zero
leaves the pixel alone, for as many pixels as reach ``XENDI`` inclusive
(the zero bits take ``COLORBACK`` when the opaque bit, ``0x800000``, is set,
*inferred* from NetBSD's use against the shipped commands). A piece that a
later write continues, with ``XYCONTINUE`` and without the block bit, is at
most 16 pixels for the commands the PROM and kernel use and 32 with the
length bit (*software expectation*). A row that nothing continues, with the
block bit or without ``XYCONTINUE``, and without the length bit, runs to
``XENDI`` whatever its width, the 32-bit word repeating every 32 pixels from
the pixel it starts at (*inferred*: the IRIS GL library's polygon and box
routines store one word a row, rotated by the row's start x, and an IRIX 6.2
demo's black fade stores one word to each of 100 rows of 100 pixels. That
the chip repeats the word, and that the repeat starts at ``XSTARTI`` and not
on a fixed 32-pixel grid, rest on that use and nothing measured). A board
test would settle it: ``XSTARTI`` 5, ``XENDI`` 100, command ``0x30000521``
and pattern ``0x80000000`` light pixels 5, 37 and 69 if the repeat starts at
the start, pixel 5 alone if the word does not repeat, and pixels 32, 64 and
96 on a fixed grid; repeat it with a non-zero ``XYWIN``. With the block bit
set, as in ``0x300005b9`` and ``0x300005a9``, the row ends: y goes one toward
``YENDI`` and x returns to the start of the row. The PROM's ``YENDI`` is 0,
below every ``YSTARTI`` it stores, so its rows climb the display; a ``YENDI``
above ``YSTARTI`` makes them descend. A row sent once y has reached ``YENDI``
redraws that row (*approximation*: no shipped code sends one). Without the
block bit, as in ``0x300005a1``, the next row piece starts where the last
ended. A glyph wider than 16 pixels is sent as a piece for each 16 pixels,
the last under the block bit, with ``XENDI`` set to each piece's last pixel
(*software expectation*, as the PROM issues them); that ``XENDI`` bounds the
piece is *inferred*. The PROM sends a glyph's rows from the bottom up and
NetBSD from the top down (*software expectation*, read from the rows they
store).

The IRIS GL ``clear`` is affected by the current polygon fill pattern, and
pattern 0 is the solid default (``clear(3G)`` and ``defpattern(3G)`` in the
IRIX 6.5 manual pages; *established*). The 6.5 Entry board's graphics library
does this: it stores the solid block fill (``0x3004c329`` in RGB mode) only
when the context has no pattern, which is pattern 0, an undefined index or
a pattern of all ones. Otherwise it writes 0 to the GO alias to latch the
rectangle, stores ``0x3004c5a9`` and writes one word to ``ZPATTERN`` for each
row, entry ``y & 31`` of the pattern's 32-word table rotated left by the start
x. It orders both x values and both y values first, so the rows step toward
higher y (*software expectation*, newport ``dbe08b8``; the IRIX 6.2 library
stores the same command words in a model trace).

The IRIX ``bongo`` demo defines 16 patterns, each with one set pixel in every
4 by 4 cell, which together cover every pixel. It counts frames
(*software expectation*, from the 6.5 binary; the 6.2 demo was not compared,
and the frame numbers are *inferred* from a model trace of 1024 solid clears
before the first patterned one). Before frame 1024 it clears solid and
double-buffered. At 1024 it clears, then goes single-buffered
(``AUX1`` ``0x2c2``) and selects pattern 1, so the first patterned clear is
frame 1025 and the 1024th is still solid. Frames 1025 to 3583 select pattern
``(n & 15) + 1`` before each clear. Frame 3584 goes double-buffered and
selects pattern 0 again, and the counter drops back to 1022 when it reaches
4096. A patterned clear of its 100 by 100 window is 100 rows of ``0x3004c5a9``,
every fourth row's word ``0x11111111``, ``0x22222222``, ``0x44444444`` or
``0x88888888`` and the rows between zero: one pixel in sixteen is cleared, and
the lattice takes a new one of 16 positions each frame.

The demo means this as a fade, since each frame erases a different sixteenth of
the pixels and older frames pile up meanwhile (*inferred*; nothing documents
the intent). The model leaves the other fifteen pixels as they were, as the
command says (*inferred* for the chip), so a solid clear in that phase would be
a fault in the model. The phase is *unknown*: the library computes the row
and the rotation from window-relative coordinates, while ``defpattern(3G)``
aligns the tiles to the left and bottom edges of the screen. The two agree
for a window whose origin is a multiple of 32 in both axes, or if the chip
adds the window origin to the phase. The demo's window is at (25, 25) in the
model trace and the library never writes ``XYWIN``. The model starts the word
at ``XSTARTI`` and ``XYWIN`` only moves the row, so a pattern follows its
window (*approximation*, pinned by a test with a non-zero origin). A board
test would settle it, and which screen row table entry 0 lands on: draw one
patterned row with ``XYWIN`` at 0 and then at a non-zero origin, with start x
0 and 5, and read back where the set pixels fall.

.. _sgi-lg1-probe-board-info:

The board-info probe
--------------------

The PROM runs this before it initialises the board, the kernel only when
``CONFIGMODE`` bits 7:4 read 0, and the IP20 diagnostic always (PROM 4.0.5D
``0xbfc0fa00``, 4.0.5G ``0xbfc12940``; *software expectation*). With
``RWMASK`` ``0xff``, ``XSTARTI`` 0, ``YSTARTI`` 0, ``XENDI`` 3 and
``YENDI`` 0, it:

#. stores ``0x30200021`` and writes ``0x01081020`` to the ``RWAUX1`` GO
   alias (``0x870``) (*software expectation*);
#. stores ``0x30210021``, sets ``AUX1`` to ``0x100`` and writes
   ``0x09090909`` to ``0x870`` (*software expectation*);
#. stores ``0x30200023`` and reads ``0x870`` twice. ``0x01080909`` records
   outcome 0 in the board's info byte, ``0x09091020`` outcome 1 and
   anything else ``0xff`` (*software expectation*). Nothing reads the byte
   afterwards.

All three words carry bit 21, which is *inferred* to take the data through
``RWAUX1``; ``0x30210021`` adds bit 16, whose role is *unknown*; and
``0x30200023`` has opcode 3, the pixel read (*software expectation*, see :ref:`sgi-lg1-gl-lines`). The model draws four
pixels from ``XSTARTI`` on row ``YSTARTI``, the first in the high byte of
``RWAUX1``, and writes each through the write mask. The first write sets all four;
the second, with bit 16 and ``AUX1`` bit 8 both set, sets only the last two;
the read returns the four pixels in ``RWAUX1`` (*inferred*). That yields
outcome 0. Outcome 1 would satisfy every reader as well, and no source says
which a real board gives, so the pick is an *approximation*; any other
combination of bit 16 and ``AUX1`` is not seen and writes all four. The
probe reads no ``AUX1``, ``AUX2``, ``XYWIN`` or ``CONFIGMODE`` value, so it
works with them at reset. Its four pixels stay until the PROM's full-screen
clear (*inferred*). Any GO alias runs the latched command, so the PROM's
next store, to the ``CONFIGSEL`` alias, runs the read again; the model runs
a pixel-memory command from any alias, taking write data from the stored
``RWAUX1`` (*approximation*).

.. _sgi-lg1-gl:

GL drawing
==========

The IRIX 6.2 OpenGL library for the Entry draws with the commands above, five more command bits and the
colour, slope, buffer and mask registers. What it stores is a *software
expectation*; what the chip does with the values is *inferred* unless a
rating says otherwise, and the unit tests in ``sgi-lg1-engine`` pin each
rule. Source: newport ``cc0e334`` and ``cd06ff3`` (:ref:`sgi-lg1-sources`).

.. _sgi-lg1-gl-colour:

Colour, dither and shading
--------------------------

.. list-table::
   :header-rows: 1

   * - Bit
     - Name
     - Model
   * - 14, ``0x4000``
     - ``RGBMODE``
     - The pixel is built from ``COLORRED``, ``COLORGREEN`` and ``COLORBLUE``
       instead of the red integer being the colour index (*software
       expectation* for the use, *inferred* for the effect).
   * - 15, ``0x8000``
     - ``DITHER``
     - Dithers an RGB colour; nothing to a colour index, since no source
       gives an index dither (*inferred*).
   * - 17, ``0x20000``
     - ``SHADE``
     - The slope registers step the colour a pixel. Spans set it, and polygon rows
       reach it through the span path.
   * - 18, ``0x40000``
     - ``INITFRAC``
     - Set in all seven base command words the IRIS GL library's initialisation
       stores (``0x30040001``, ``0x30040801``, ``0x32040121``, ``0x300405a1``,
       ``0x30040129``, ``0x0004008b`` and ``0x30240089``); the OpenGL library,
       the kernel, the PROM and the X server never set it (*software
       expectation*). Its effect is *unknown*. The library writes the
       fraction registers while setting it, so it probably does not replace
       them with a default (*inferred*, weak); the model draws the command as
       if it were clear and keeps the stored fractions (*approximation*). A
       board test: a shaded row that leaves non-zero fractions, then a draw that
       rewrites only the integer start and the colour, with and without the bit.
   * - 20, ``0x100000``
     - ``SHADECONTINUE``
     - Carries the colour into the next 32-pixel piece of a row (*inferred*
       from where the library sets it).
   * - 25, ``0x2000000``
     - ``LRQPOLY``
     - Set on every polygon row. Its effect is *unknown* and no shipped
       software depends on it (newport ``507ae84``); the row is drawn as if it
       were clear, without a log line.

The pixel of an 8-bit window is red in bits 7:5, blue in 4:3 and green in
2:0 (*software expectation*, from the diagnostic's block-fill test); in a
double-buffered window, which is 4 bits deep, red is bit 3, green 2:1 and blue
bit 0 (the colour map the X server loads for it). Each channel is the top
bits of the 8-bit integer part of its colour register with no rounding
(*inferred*). A diagnostic loads red and green 180 and blue 170 and expects
the byte ``0xb5``, levels 5, 5 and 2: rounding to the nearest level would give
6, 6 and 3, so it is ruled out, while truncation and a proportional rescale
both pass.
With dither off the library adds its own rounding offsets before it stores a
colour; the model leaves them to the guest.

The sibling chip's dither is published. REX3 picks an entry of a 4 by 4
Bayer matrix, rows by y, ``0 8 2 10``, ``12 4 14 6``, ``3 11 1 9`` and
``15 7 13 5``, with the low two bits of the window-relative x and y. It scales a
1-, 2- or 3-bit RGB field's 8-bit colour by 1/2, 3/4 or 7/8, so that the lift
cannot brighten the image or clamp, and lifts the pixel one level when the
four bits below the field, in the scaled value, exceed the entry. A 24-bit
colour is not dithered, and with dither off the chip rounds to the nearest
level (REX3 specification sections 3.8.2, 3.8.3 and 5.4.3.2, pages 72 to 74
and 144; *established* for REX3 only).

With ``DITHER`` set the model does the same for an RGB colour in the 8-bit
and 4-bit windows, indexed by the window's coordinates, so a window moved by
``XYWIN`` carries its pattern with it (*approximation*). That REX1's matrix
is REX3's is *inferred*, and weakly: the shared register shapes and command
bit names support it, and the library rounding by itself and the ``AUX1`` bits
REX3 has no counterpart for weaken it (newport ``edd0f76``).
Whether the phase is the window's or the screen's, the compare, the
amplitude, and what ``FRACTION1:0`` and ``DITHERRANGE`` do (the model stores
them and ignores them) are *unknown*. A colour at full scale has no fraction
below its field, so the lift saturates and never wraps. The library's own
software dither table is the REX3 matrix too, but the Entry board never
selects it, so it is no evidence. A flat-colour block fill with dither on,
read back over a 4 by 4 area while stepping the fraction and shifting
``XYWIN``, on a real Entry board, would settle the matrix and its phase; no
machine the project can reach has a related chip.

With ``SHADE`` the colour of pixel *i* of a row is the start colour plus *i*
times the slope, for each channel, counted from ``XSTARTI`` and stepping on
the pixels a ``ZPATTERN`` mask leaves out as well, because the library loads
the colour of the row's left edge before it knows the mask (*inferred* from
the arithmetic that makes those rows come out right). The sum is the colour
register's 9 integer and 11 fraction bits and wraps at 512. The pixel takes
the integer part as 0 to 255 when it is that, as 255 from 256 to 383 and as 0
from 384 to 511, which read as the negatives minus 128 to minus 1, so a colour
of minus 3 draws 0 and one of 300 draws 255, and a dithered colour does not
wrap visibly (*inferred*; internal scaling or a compare that cannot carry
would also draw full scale). This is *inferred* by analogy with the sibling
chip, whose colour register REX3 clamps at each step to minus one half to plus
one and a half with an overflow bit (REX3 specification section 3.8, PDF
page 70; the red register is 24 bits, also carrying a 12-bit colour index,
and green, blue and alpha are 20 bits, each with 11 fraction bits), and an
*approximation*: the specification states only that range, and nothing states
it for REX1, whose own behaviour for a colour out of range is *unknown*. The
library overshoots in both directions, and this is the one reading of the
nine bits that draws both right (newport ``edd0f76``,
``devices/rex1/shaded-drawing.md``). A colour index is clamped the same way
here as an *approximation*: the rule that its fraction is clamped first is
stated for REX3 only, and nothing read for REX1 depends on it. A draw leaves the colour and slope
registers as they were (*approximation*: nothing says the chip does not advance them).

.. _sgi-lg1-gl-buffers:

Double-buffered windows
-----------------------

A GL window's ``AUX1`` is ``0x202`` single-buffered and ``0x222`` double-buffered
plus destination bits (*software expectation*): ``DBLDST0`` (``0x4``) for
``GL_FRONT`` before a buffer swap, ``DBLDST1`` and ``DBLSRC`` (``0x8`` and
``0x10``) for ``GL_BACK``, both destinations (``0x22e``) for both, swapped after
every swap. A draw that is not host data and has ``AUX1`` bit 5 set writes
the low four bits of its pixel into the nibble each destination bit names,
operation and the 4-bit plane mask applying to that nibble alone; no
destination bit writes nothing. The mode word of the window's display ID has
bit 1 set while buffer 1 is shown; the swap in the trace toggles it with the
destination bits (*inferred*, one swap). Scan-out takes the nibble that bit 1
names from each pixel of a display ID whose mode word has bit 0 set, then
looks it up as usual.

Which nibble is buffer 0 is *unknown* and nothing shipped depends on it;
the model takes the low one (*approximation*). That bit 0 marks a
double-buffered window is an *approximation*: the only mode word seen to change in a
swap, ``0x030f`` and ``0x030d``, has it set, and the display-ID page gives it
no role. Host-data commands (``PutImage``, ``GetImage``, tiles) are not steered.

.. _sgi-lg1-gl-clip:

Screen mask and write mask
--------------------------

``AUX2`` bits 3:0 enable four screen masks, bits 7:4 give each a polarity and
bits 23:8 hold a CID match nibble for each (names from the shipped header, so
*inferred*). The first mask's rectangle is in ``SMASK1X`` and ``SMASK1Y``, the
others in the three register pairs after ``0x4790``: maximum x in bits 25:16,
minimum in 9:0, inclusive, in screen coordinates and so not moved by the
``XYWIN`` origin. A draw, clears and host data included, changes only the
pixels that pass the enabled masks. A set polarity bit means inside the
rectangle and a clear one outside (*software expectation*: the X server's
clip routine sends the table entry for its rectangle count ANDed with
``0x00ffff1f`` over the obscured rectangles, which makes masks 1 to 3 outside
masks next to mask 0, the window's box; newport ``507ae84``,
``devices/rex1/gl-context-state.md``). How the masks combine is *unknown*. The
model takes the one rule that fits both of the X server's ways of building the
word (*approximation*): a pixel is inside the first mask's rectangle, and
inside any enabled inside mask among the other three when there is one, and
outside every enabled outside mask. Its check is ``AUX2`` low bits
``0xff13`` with an 8 by 8 first rectangle and a 2 by 2 second one inside it:
a larger fill changes the 8 by 8 pixels except the 2 by 2 ones.

The CID nibble of the first mask is tested against the CID plane
(*inferred*): the pixel passes only if the bit of the nibble numbered by its
two-bit plane value is set. The kernel builds ``0xf1 | (1 << cid) << 8`` for a window
that clips by CID, and 0xf, which every other word carries, passes every pixel.
A nibble of 0 is taken as 0xf (*approximation*: no shipped word has it, and
the page's own check with low bits ``0x11`` expects the rectangle to clip).
The CID plane is plane group 3 of ``AUX2`` bits 31:29: a draw into it keeps
two bits a pixel and shows nothing. A nibble other than 0xf on a later mask
is not applied and is logged once with ``LOG_UNIMP``.

Every draw, ``COLORAUX`` host data included, writes only the planes in
``RWMASK`` or in ``XSTATE`` bits 23:16 (*approximation*: the hardware rule is
*unknown*). Shipped software is satisfied by this and by "``XSTATE``'s mask
when it is not zero, else ``RWMASK``", which differ only when both are
non-zero and unequal, and no writer does that (newport ``507ae84``,
``devices/rex1/gl-context-state.md``; *software expectation*). The writers:
the X server takes its plane mask from ``XSTATE`` before every draw and
leaves ``RWMASK`` 0, so its lines, dashes and fills must not be gated by
``RWMASK``; the kernel and the PROM draw with ``RWMASK`` 0xff; the GL stores
``RWMASK`` as the window's full mask, or 0 for ``glDrawBuffer(GL_NONE)``, and
never stores ``XSTATE``, so a GL draw sees whatever mask the X server last
left. The library is expected to rely on ``RWMASK`` only for ``GL_NONE``
(*inferred*), and after any X draw has left a mask that draw goes through;
no shipped software shows the chip's answer. The model resets ``XSTATE`` with
every plane writable so that a program that never stores it draws
(*approximation*). A four-bit window takes the low four bits of the mask.

.. _sgi-lg1-gl-lines:

Sloped lines
------------

A command with the draw bit and the stop bit of one axis (``0x141`` x-major,
``0x201`` y-major, plus the colour and stipple bits) is a line (*software
expectation*). It runs on any GO store; the GL stores the command at its plain
address and then a colour or slope register at its GO alias. The model
steps one pixel along the major axis from ``XSTARTI`` (``YSTARTI``) to
``XENDI`` (``YENDI``), inclusive, in either direction. The minor coordinate is the
12.15 start loaded through ``YSTARTF`` (``XSTARTF``) plus the 17-bit ``MINORSLOPE``
(bit 31 the sign) for each step, and the pixel is its integer part with no
rounding (*inferred*; the library has moved the start to the pixel centre).
Colour follows the span rule, a step for each major pixel.

The stipple is a pattern at the top of ``LSPATTERN``, bit 31 first (*inferred*,
from three software users: the GL reverses the GL stipple into the top of each
half, the X server's dash code rotates the bit to draw first into bit 31, and the
glyph path starts at bit 31; newport ``507ae84``, ``devices/rex1/true-lines.md``).
The chip keeps a working stipple apart from ``LSPATTERN`` and ``LSMODE``
(*inferred*, from the two clients: the GL starts a run without ``LSCONTINUE``
and continues each later segment with it, and the X server stores ``LSPATTERN``
and then a no-op ``COMMAND`` GO store before each piece of a dash). The model
follows that. A no-op GO store, or a stippled line or span without
``LSCONTINUE``, loads the working stipple from ``LSPATTERN`` and ``LSMODE``. A
draw with ``LSCONTINUE`` carries on from where the last draw left it. The
stipple steps once for each pixel the draw writes, in the direction it runs,
whatever the clip or the mask then does to the pixel; that count is the
model's reading.

``LSMODE`` sets the pattern's length and how long each bit is held. Every
shipped writer is known (newport ``f77affc``): the X server stores
``(length - 17) << 16`` and, for dashes, ``0x0101``; the IRIX 6.2 GL stores
``0xf0000 | n << 8 | n`` with *n* the low 8 bits of the repeat factor
(*software expectation*). The model reads the length as bits 19:16 plus 17,
from 17 to 32 (*inferred*: every writer agrees and none writes 16 or less).
Bits 7:0 are the live down counter and bits 15:8 the value it reloads from
(*inferred*, by analogy with the same two bytes of the published REX3
specification; every shipped writer stores them equal). On a line, the first
bit is held for the live count, then each bit for the reload byte, and a
count of 0 is 256 (*approximation*: the GL stores a factor of 256 as 0 and
the X server's fills store 0, so only one of the two readings of 0 can hold,
and this one keeps every shipped writer working; it is wrong only if a GL
line with factor 256 draws one pixel a bit on a real board). Fills, the
``0x921`` spans and the ``0x9a9`` rows, take one pixel a bit and ignore both
bytes (*approximation*, the same reason). Bits below the length are never used.

``LSADVLAST`` (command bit 12) makes the stipple take one more step after the
last pixel of a draw; without it that step is not taken, so a following
``LSCONTINUE`` draw starts on the same bit again (*inferred*, from the REX3
specification's same-named bit; REX3's habit of clearing it for connected
segments does not carry over, because the exclusive end rule here never draws a
joint pixel twice). Every shipped writer that sets ``LSCONTINUE`` sets
``LSADVLAST`` too, and the X server's stippled fills set neither, so nothing
shipped depends on the difference.

The stipple-save command is the opcode in the command's low three bits being 2
(newport ``f77affc``: stored as ``0x2002`` at the ``COMMAND`` GO alias by the
OpenGL and IRIS GL wide-line code before it draws the copies of a stippled
wide line, then ``LSMODE`` and ``LSPATTERN`` are written again; *software
expectation* for the store, *inferred* for what it does). The model copies the
working stipple back: ``LSPATTERN`` takes the pattern rotated so that the bit in
use is first, and bits 7:0 of ``LSMODE`` take the pixels left on that bit. The
copies, drawn without ``LSCONTINUE``, then start where the line stood. The
command's opcode is the low three bits (newport ``2cdbc03``): the shipped
header names 0 no-op, 1 draw, 2 stipple save, 3 pixel read (``LDPIXEL``), 4
``ANTITOP``, 5 ``ANTIBOT`` and 6 ``ANTIAUX`` (*software expectation* for the
names and values). That the field is three bits wide, with the flags from bit 3
up, is *inferred*: the header gives no mask. The model compares the whole
field: 0 does nothing, 1 draws, 2 saves, 3 reads, and 4 to 7 are refused and
logged once with ``LOG_UNIMP``: the access draws nothing and completes
without a bus error (*approximation*; what the chip does is *unknown*, and
no command word in the reviewed software uses an opcode above 3). Opcode 3 returns framebuffer pixels through
``RWAUX1`` (*software expectation*: the OpenGL library stores ``0x23`` at the
GO alias and ``0xa3`` at the SET address, its read-span routine ``0x63`` and
``0xe3``, and the diagnostic's pixel-DMA tests use the same opcode with the
block bit, then each reads ``RWAUX1``; none stores to ``RWAUX1`` with it,
though one IRIS GL write routine takes its SET word from a runtime field, so a
write with opcode 3 is not proven absent). How the chip pads rows or aligns the
first word is *unknown*; the model's GetImage rule is the one above.

Wide lines, ``XSAVE`` and ``XYMOVE`` (which lines never use) are not
modelled, and ``INITFRAC`` is accepted and ignored (:ref:`sgi-lg1-gl-colour`).

.. _sgi-lg1-ports:

Ports and the selector
======================

``WCLOCK``, ``RWDAC`` and ``RWVC1`` share ``CONFIGSEL``, which names the
register of the chip behind the port that the next access to any of them
addresses (*software expectation*). A write stores the byte at the
plain offset and again at the GO alias, and the second store makes the
transfer. Reads are one deep: a read of the GO alias fetches the next byte
and returns the one the previous GO read fetched, and a read of the plain
offset returns the byte the last GO read fetched. A single byte is a
discarded GO read, a wait and a plain read (the PROM, NetBSD and the
kernel's and X server's cursor and VC1 code); a run is one discarded GO read
and then a GO read for each byte (the kernel's read-back of the colour
maps, display modes and scan tables). Both are *software expectation*; the
one-deep reading is *inferred*, from the kernel's scan reader taking
register 0x40 from a GO read and register 0x41 from the plain read that
follows it, and every sequence read fits it. A selector with no
register behind it reads zero and is logged.

The clock port, selector 2, takes the 17 clock bytes and the model discards
them. With selector 4 a read returns the board's configuration byte: bits
2:0 the board revision and bits 5:3 the monitor type (*software
expectation*), and bit 6. The model takes the first two from the properties
``board-rev`` (default 1) and ``monitor-type`` (default 0) and always reads
bit 6 as set. The values a real board reports are *unknown*, so every default
is an *approximation*; revision 1 takes the Bt479 path the PROM needs and no
other value was run. Bit 6 is set because a board without the video option
must read it set, or every start of the 5.3 and 6.2 X server would log a
failed open of its video device (*inferred*: no software or document states
what a stock board reads, and a routine failure message is not ruled out;
that the bit is a strap and not a probe is also *inferred*, newport
``edd0f76``, ``platforms/lg1/board-config-byte.md``). Nothing models the video
option; one that was added would drive the bit.

The kernel copies these bytes, with the geometry and the VC1 revision, into a
0x34-byte record that the X server's module reads (*software expectation*):
the board's name string at +0x00, width and height as halfwords at +0x20 and +0x22,
the size at +0x24, the revision at +0x28, the pixel-memory probe's code at
+0x29, the VC1 revision at +0x2a, the monitor type at +0x2b, a word at +0x2c
and a flags byte at +0x30. The record is software's: the model supplies
only the bytes it is built from. The word at +0x2c is 1 when bit 6 is clear
and 0 when it is set (*software expectation*). The kernels, both PROMs and
the diagnostic image only store it; the graphics initialisation program, run verbosely, prints "video option
installed" or "not installed" from it (read in the 5.3 program's test). The 5.3 and 6.2 X server, when it is 1, opens its
video device, logs one error and rewrites the word to 0 if the open fails,
and branches on the word in its video colour-map, video position and video
size code and in its pop-up colour store. The tile-fill and PutImage routines
do not test it: their ``AUX1`` choice comes from a field of the window's
multibuffer record (newport ``edd0f76``). With bit 6 always
set the word is 0, so the guest skips the video code. The flags byte, which has bit 7 set on
the IP20, also selects the X server's large-image path.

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
     - With the write address at ``0x82``, bits 5:4 of the byte pick which
       of four banks selectors 0, 1 and 3 reach; the write steps the
       address, so of four bytes sent in a row only the first picks. A
       read returns the control register at the address, then steps it.
     - Bits 7:6 of the byte pick the bank, and the byte reads back.

The model keeps four banks of 256 entries. Bits 5:4 of a selector-6 byte
written while the address is ``0x82`` pick the bank that palette writes,
reads and the read address reach until the next such write; a selector-6
write at any other address, such as the ``0x84`` the X server also uses,
leaves it. The low nibble's role is *unknown*: the model accepts any value
and uses bits 5:4 alone. The X server's install loads a bank by
``CONFIGSEL`` 0 and ``0x82`` to ``RWDAC``, ``CONFIGSEL`` 6 and ``(bank <<
4) | 0xf``, then for each entry ``CONFIGSEL`` 0 and the address and
``CONFIGSEL`` 1 and red, green and blue (*software expectation*, newport
``cc0e334``; each byte goes to ``RWDAC`` and to its GO alias). The normal
colour-map install and store leave their bank selected; the pop-up pair and
the cursor-colour routine restore the access bank to 0 afterwards, by
``0x82`` then ``0x0f`` (*software expectation*), and the model does the same since
its bank follows the last such pair (*inferred* that the address register
names a control register and steps after each byte). The model keeps the
four control registers at ``0x82`` to ``0x85`` and a selector-6 read returns
the one at the write address, then steps it (the data sheet's behaviour,
newport ``ce36c4e``, ``devices/bt479/README.md``, *established* for the
part; no shipped code reads it). The part's window registers at ``0x00`` to
``0x7f`` are not modelled and read zero (*approximation*). Which bank a pixel is shown through is the VC1's per-window
choice (:ref:`sgi-lg1-banks`), not this one. The PROM writes the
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
reads the counter back through selectors 4 and 5 (*software expectation*:
the retrace handler and the cursor code save and restore it while a user
process may be mid-transfer). Every window reads back what was stored:
a kernel request reads the colour maps, the register file, the
mode table and the tables in the SRAM (*software expectation*).

A register keeps only the bits the 4.0.5G PROM's power-on test expects
(newport ``a4e0391``, ``devices/vc1/README.md``; *software expectation*): the
test writes ``0x5555`` and then ``0xaaaa`` as two bytes, the second at the next
offset, reads two bytes back and compares them with the pattern cut to the
register's width. The cursor x (0x22) and the cursor line count (0x28) keep 11 bits,
the cursor y (0x24) 12 and the horizontal modulus (0x45) 3, so the first
byte of each keeps only its low 3, 4 or 3 bits and the second keeps all eight;
the other registers the test lists keep whole bytes. That the chip clears the
bits above the width is *inferred*: both tests expect it and no program reads
them otherwise. Only the register file is masked; the mode table, the SRAM and
the other registers keep whole bytes.

Register 0x80 of the register file reads the last byte that any of the
three data windows moved. The retrace handler, interrupting a two-byte
transfer at an odd address, reads it to re-store the half-written byte; no
shipped code writes the register (*inferred*: the sequence only makes
sense so, and any other reading corrupts the table; *unknown* whether the
chip has such a register).

Software reads the revision through selector 3 after setting the counter to
5 and takes ``(value & 7) - 1``; a result of zero skips the controller's
initialisation (*software expectation*). The ``vc1-rev`` property
(default 2, so software sees 1) must be 2 to 7; what a real part returns
is *unknown*.

The X server reprograms the controller after the kernel (*software
expectation*): registers 0x40 to 0x45 and 0x60 to 0x63 with other values,
a frame table of 0x600 bytes at SRAM 0x900 and 16 bytes at 0x2000, the first
32 display-mode entries set to ``0x0300``, and a per-scanline window-id table
rebuilt in the SRAM from its window clip lists, with run lengths in 16-bit
entries. The model stores and returns all of it, and scans out through the
two tables the next section describes. A mode word with bit 0 set shows one
nibble of the pixel, the one bit 1 names (:ref:`sgi-lg1-gl-buffers`).

``SYS_CTL`` bit 2 turns the video output on and the PROM's blank clears it
(*software expectation*); bits 5:4 are the cursor's (:ref:`sgi-lg1-cursor`)
and the rest are unknown. Bit 3 enables the display-ID tables
(:ref:`sgi-lg1-banks`; *inferred*, both initialisations set it with the
video bit). The timing tables the PROM loads are held and not interpreted:
their entry format is *unknown*, so the model scans out 1024 by 768 whatever
they say (*approximation*); :ref:`sgi-lg1-interrupts` has the retrace interrupt.

.. _sgi-lg1-banks:

Display IDs and colour-map banks
--------------------------------

Source: newport ``cc0e334`` (``devices/vc1/did-xmap.md``,
``devices/bt479/banks.md``). The X server gives each window a 5-bit display
ID and writes the three tables below (*software expectation*: the server's
colour-map and window code). That the VC1 reads them at scan-out and hands
each window's bank to the colour map, so that the four banks are chosen per
window and not per board, is *inferred*: nothing shipped reads the result
back. The tables:

- **Frame table.** VC1 registers 0x40 and 0x41, high byte first, point at a
  table in the SRAM of 768 16-bit big-endian line pointers, one for each
  display line (*software expectation*: the X server stores 0x900, the kernel
  0x4000). A pointer with bit 15 set is a repeat count in the kernel's
  read-back; no program writes one, and the model reads it as an empty line
  (*inferred*).
- **Line record.** At each pointer, a 16-bit count, then that many 16-bit
  entries ``(x << 5) | did``: from pixel ``x`` on the line has display ID
  ``did`` (*software expectation* for the packing; *inferred* for the
  direction of use and that the first entry starts at 0). The X server
  alternates two record areas, at 0x2000 and 0x5000; the kernel's are at 0x4800.
- **Mode words.** VC1 window 1 holds 16-bit words, high byte first: display ID
  ``n`` is at byte ``2n``. Bits 3:2 are the colour-map bank and bits 7:4 an
  index offset in units of 16 (*software expectation*: the field layout; that
  the chip adds the offset to the pixel is *inferred*). The X server writes
  ``0x0300`` to every ID, then ``0x0304`` to 4, ``0x0308`` to 5, ``0x030d`` to
  6, ``0x033d`` to 7 and ``0x034d`` to 8; the kernel writes ``0x0300`` to all.

The model resolves a pixel by the display ID of its span, the ID's mode word,
and then entry ``(pixel + offset) & mask`` of that bank. With ``SYS_CTL`` bit 3
clear, or a table that is all zero, every pixel is display ID 0, and mode word
0 is bank 0 with no offset, so the PROM's console and the kernel's own tables
show bank 0 throughout (*approximation*: what the PROM stores in them is not
read). A count above 1024 entries is cut. Whether the pixel mask applies
before or after the offset, and the mode word's other bits (9:8, 14:12, 0), the
horizontal divider registers are *unknown*; the model stores them and
ignores them. The table's odd half, 32 more words at byte address
``0x40 + 2n``, is written once, as a copy of the even word for IDs 4 to 8
(``0x48`` to ``0x51``), and never refreshed; the kernel's initialisation
zeroes only 64 bytes from address 0, so what the odd half holds otherwise
is the chip's power-up state, *unknown*, and what it is used for is
*unknown*. The model reads the even half only, which matches every
software path (*inferred*).

The model reads the tables at scan-out and keeps no copy: a write to any of
them repaints the console, so a table the guest rewrites in place shows on
the next update. That is the order the X server needs on a window move
(newport ``1cbcb07``, ``devices/vc1/did-xmap.md``; *software expectation*
from the IRIX 6.2 X server): it copies the pixels, paints the exposed area,
and only then loads the new line records into whichever of 0x2000 and 0x5000
is idle and rewrites the 0x600-byte frame table at 0x900, with no register
write after. Until that last store the vacated area still has the old window's
display ID. The server's other callers of the same table loader were not
traced.

The X server's colour-map initialisation leaves bank 1 a grey ramp and
banks 0, 2 and 3 zero; after that the X server and the kernel load all four
banks (*software expectation* from the loaders, newport ``cc0e334``; the PROM and
the kernel's own initialisation write bank 0 and zero the others). The
server's seven hardware colour maps map to banks 0, 1, 2, 0, 3, 3 and 3
through their table bytes, with offsets 0x30 and 0x40 for maps 5 and 6;
map 3, the pop-up map, has table byte 0 but its own routines write bank 3 at
0x10 up. The default PseudoColor map is hardware map 1; the 8-plane maps are
handed out least recently used first, 1, 2, then 0. The cube in bank 2 is
the 8-bit TrueColor map (red in pixel bits 7:5, blue in 4:3 and green in
2:0). Who loads bank 0's gamma-curved twin is *unknown*. The cursor colours
are bank 3 entries 0x21 to 0x23 (*software expectation*). A bank snapshot
at the end of a boot says nothing about what a bank held while a window was
drawn. The grey ramp, the light-blue root colour and the icon colours are in
banks 1 to 3 (*inferred*).

.. _sgi-lg1-cursor:

The hardware cursor
-------------------

Source: newport ``cc0e334`` (``devices/vc1/cursor.md``). The VC1 draws a
pointer over the frame buffer. Software keeps its glyph in the VC1's SRAM and moves it with four register
bytes; the frame buffer is not touched.

- **Glyph.** 256 bytes: two planes of 128 bytes, each 32 rows of 32 pixels as
  four bytes a row, big-endian, the leftmost pixel in bit 31, row 0 on top.
  A pixel's code is ``plane 1 << 1 | plane 0``: 0 shows the frame buffer and
  1 to 3 are cursor colours. VC1 registers 0x20 and 0x21, high byte first,
  point at it: the X server stores 0x0700, the kernel 0x3000 (*software
  expectation* for the layout and addresses; *inferred* for the pixel rule
  and the row order).
- **Position.** Registers 0x22 and 0x23 hold ``x + 0x8c - hot x`` and 0x24
  and 0x25 ``y + 0x27 - hot y``, high byte first, so a pair of 0x8c and
  0x27 puts the glyph's top-left on screen pixel (0, 0). The model draws the
  glyph with its top-left at those values less the offsets, cut at every edge
  of the screen (*software expectation* for the constants; *inferred* that no
  other register moves it).
- **Enable.** ``SYS_CTL`` bits 5 and 4 both set; the X server sets and clears
  them together, and the model draws only when both are set
  (*software expectation*; *inferred* that bit 4 powers the generator and bit
  5 shows it).
- **Colours.** Code ``k`` is entry ``0x20 + k`` of colour-map bank 3: the X
  server writes entries 0x21 to 0x23 there and never the Bt479's overlay
  registers (*software expectation* for the stores; *inferred* that the
  cursor is drawn from them and that the base is 0x20, as nothing written by
  software supplies the bank or the base). Register 0x26 bits 5:3 and 7:6
  may choose them instead (*inferred*); the model fixes bank 3 and base 0x20
  and ignores those bits, an *approximation* (:re:`newport
  devices/vc1/cursor.md#colours @a74db074cfee; inferred; software`). The cursor
  colours do not go through the pixel mask or the display IDs.
- Register 0x26 takes 0xc8 and 0xcb from the X server and registers 0x27 to
  0x31 are never written; the model stores them and ignores them
  (*software expectation*; their roles are *unknown*).

The glyph's top-left, the pair of position registers less their constants,
goes to a viewer as the guest cursor whenever it changes while the cursor is
enabled, and a viewer is told there is none while it is not, so the head offers
pointer steering (:ref:`sgi-follow-pointer`).

The cursor is part of the line the console resolves, so a move or a new
glyph repaints the lines it covered. The model's PROM console shows the PROM's
own arrow, a 10 by 16 pixel shape near the right of the window, drawn from
the glyph the PROM loads (*approximation*: the size is read off a screendump
of the model, nothing was measured on a board).

.. _sgi-lg1-scanout:

Scan-out
========

The board owns a console of 1024 by 768. A display line is the frame buffer
row of that number; each pixel is looked up in the colour-map bank its
display ID picks (:ref:`sgi-lg1-banks`) through the pixel mask, and the
whole picture is black while ``SYS_CTL`` bit 2 is clear. The cursor
(:ref:`sgi-lg1-cursor`) is drawn over the line, and the overlay planes
(:ref:`sgi-lg1-overlay`) between the two (*approximation*: no source gives the
order of the cursor and the overlay planes). Lines are resolved when the
console updates, so drawing and colour-map changes show on the next update.

.. _sgi-lg1-overlay:

Overlay planes
--------------

Two more bits a pixel hold what goes over the picture, so that a pop-up menu
can come and go without the windows below it being drawn again. IRIX 5.3's X
server draws its menus in windows of a 2-plane overlay visual:

- **Select.** A draw reaches the planes with plane group 2 in ``AUX2`` bits
  31:29 (*software expectation*: ``OVERLAYPLANES`` in the shipped header
  ``sys/lg1hw.h``, and the server stores ``0x40000000`` before it draws a menu).
- **Depth.** Two bits are kept (*inferred* from the visual's depth and the plane
  mask of 3 the server draws with).
- **Transparency.** Value 0 shows the picture (*software expectation*: the
  server's ``SERVER_OVERLAY_VISUALS`` property declares pixel 0 transparent).
- **Colours.** Value ``v`` is entry ``0x10 + v`` of colour-map bank 3: the X
  server stores a menu's light grey, black and near white in entries 0x11 to
  0x13 there, then draws the menu's face with pixel 1 and its text with pixel 2.
  While it did so it never used the Bt479's own overlay registers, which
  ``sys/lg1hw.h`` names
  (*software expectation* for the stores; *inferred* that the board shows the
  overlay planes from those entries). The model fixes bank 3 and base 0x10
  whatever the display ID, and does not apply the pixel mask, an
  *approximation*.

.. _sgi-lg1-interrupts:

Interrupts
==========

The kernel's driver installs two handlers (*software expectation*). The
retrace handler is on GIO line 2, which reaches INT2 local 1 bit 7; it
acknowledges by clearing and setting bit 3 of the INT2 port register, and
nothing on the board is read or written for that. What on the board
generates the pulse is *unknown*: no VC1 field names it. The model pulses
the board's retrace output every 1/60 s of virtual time while ``SYS_CTL``
bit 2 is set (*approximation*: the monitor's rate comes from no source, and
a monitor type that picks another is not modelled), and the machine's INT2
latches each pulse's rising edge.

The FIFO handler is on GIO line 0, INT2 local 0 bit 0. It clears the INT2
mask bit, polls the INT2 status byte for the line to fall for up to 300000
microseconds, and otherwise prints a timeout message and sends a
kill signal to the processes that map the board (*software expectation* for
the sequence, *inferred* for the kill). The model asserts the line while the
FIFO of :ref:`sgi-lg1-registers` is full, 31 entries, and drops it when one
drains (*approximation*: nothing says what level raises it). INT2 does not
show that source in its status byte (*inferred*, see
:ref:`sgi-int2-status`), so the poll ends at once.

The board has two sysbus interrupt outputs, 0 the FIFO and 1 the retrace.
Both Indigo machines connect them to the GIO line gates of
:ref:`sgi-ip20-gio` (:ref:`sgi-ip12-gio` for the R3000 board).

.. _sgi-lg1-prom-console:

The PROM's console on the model
-------------------------------

With ``sgi-lg1`` fitted the stock 4.0.5D PROM finds the board, loads the
colour map and the VC1, and draws its text console: a bordered window on a
shaded background that carries the power-on diagnostic text. It does so
with the PROM's ``console`` variable at ``d`` as well as at ``g``. The window
geometry is the PROM's, not the board's: a word in the ROM image,
``0xbfc42e20`` in 4.0.5D and ``0xbfc45f40`` in 4.0.5G, is 1 in both, which
selects the window setup that sets a 20-pixel pitch, 80 columns and 20 rows
around the 9-pixel font (*software expectation*, from the PROM image). The 80 by 36 variant with
9 by 17 cells is taken only if that word is 0. The PROM writes ``XYWIN``,
``CONFIGMODE`` and ``AUX2`` once, then clears ``AUX1`` and sets ``RWMASK``,
and never writes the screen masks, so the model stores them without effect
and draws one 8-bit plane group (*inferred*). The PROM waits for a key or a click on
its Continue button after its diagnostics fail; the keyboard and mouse
(:doc:`kbd-mouse`) drive it on the model (:ref:`sgi-ip20-firmware`).

The 4.0.5G PROM runs register tests that 4.0.5D does not: the REX1's ``AUX1``
(ten bits) and the VC1's register widths (:ref:`sgi-lg1-vc1`). With ``sgi-lg1`` fitted
and no disk the model passes its graphics diagnostic and the screen shows only
the SCSI diagnostic's failure and the Continue prompt; with the ``AUX1`` mask
or the VC1 widths missing it also reported the graphics diagnostic as failed.
The last part of that test (at ``0xbfc07660``) fills one colour-map bank
with 0x55 and then 0xaa in all 256 entries and reads it back, comparing whole
bytes (newport ``f77affc``, ``devices/bt479/README.md``; *software
expectation*, read from the image). The model passes it on both revisions
(a unit test replays the sequence): the Bt479 takes the bank from the control
byte ``(map << 4) | 0xf`` after the ``0x82`` address step, the LUT1 from bits
7:6 of ``(map << 6) | sync | 2``, and the read phase is one dropped GO read
then a SET read and a GO read for each of the 768 bytes. The test runs on
every cold power-on that finds an Entry board. Its failure texts are not
printed during the power-on dispatch under any ``diagmode`` (*inferred*: the
log level word is cleared before the call and set after it, and no other
store to it was found); a failure shows only as the later "Graphics
diagnostic \*FAILED\*".

The R3000 Indigo's PROM 4.0.1 Rev C probes the board and draws its text
console on it as well, on the model, and prints no graphics diagnostic failure
(:ref:`sgi-ip12-firmware`).

.. _sgi-lg1-reset:

Reset and migration
===================

Reset clears the registers, the colour map, the VC1 and the frame buffer.
The memory controller's graphics reset line (:ref:`sgi-mc-graphics-reset`),
or the PIC1's on the R3000 Indigo (:ref:`sgi-pic1-graphics-reset`),
does the same when it is asserted, and nothing when it is released
(*inferred*: the PROM clears the bit and sets it again before it probes for a
board, and what a real board keeps through it is *unknown*). Migration carries the frame buffer and the rest of the board's state in
version 1, and the overlay planes in a section of their own that is sent only
when they hold something; the configuration properties come from the command
line on both sides, and the console is repainted on load.

.. _sgi-lg1-model-limits:

Model limits
============

- Not modelled: the drawing commands beyond those in
  :ref:`sgi-lg1-drawing` and :ref:`sgi-lg1-gl`, wide lines, the effect of
  ``LRQPOLY``, the CID nibbles of the second to fourth screen masks, reads
  of the pixel with ``DBLSRC``, the GL's rectangle copy (``0x30280329``),
  the cursor's crosshair and special modes, the VC1's timing tables as anything but stored bytes, the X server's
  path through the register page.
- A second head is a second ``-device``, in the other slot; it is not tied
  to the first in any way.
- Every reset value, the values the board returns for its revision, monitor
  and VC1 revision, and the two properties' defaults are approximations
  (*approximation*).
- The GIO window around the board and the option slots are on
  :ref:`sgi-ip20-gio` and :ref:`sgi-ip12-gio`.

.. _sgi-lg1-tests:

Tests
=====

``rust/sgi-lg1-engine`` carries unit tests for the register
read-back, the GO alias, each command with exact pixels, the colour map and
VC1 sequences, a whole bank read back the way the kernel does it, the display-ID
tables (the kernel's last line, a copied last entry), the saved state and each
rule of :ref:`sgi-lg1-gl` (colour layouts, dither, shading, slopes, the clip, the
write mask, the buffers, lines, the stipple's length and repeat, the VC1's register
widths and replays of the X server's window moves against a memmove); ``meson test rust-sgi-lg1-engine-tests``
runs them. ``tests/qtest/sgi-lg1-test.c`` starts the ``indigo`` machine with
``-device sgi-lg1`` and checks the probe sequence and the second head, the
shifted read-backs, the configuration byte and the VC1 revision and counter,
every command through the console's screendump so that the frame buffer,
the colour map and the scan-out agree, glyph rows in both step directions,
a scroll each way, the board-info probe and that it logs nothing, the pixel mask and the banks of both
colour-map variants, two display IDs on two banks, the overlay planes over the
picture, the cursor and its clipping,
the stippled fill, GetImage's discarded first read, the FIFO count and its
interrupt, the retrace and FIFO interrupts reaching INT2 through the GIO line
gates, the pixel DMA in both directions, through the MC's engine and through a
PIC1 descriptor on the R3000 Indigo, and its refusals, the refusal of a narrow
access and of a bad ``board-rev``, ``monitor-type`` or ``vc1-rev``, the
two catalogue slots and a migration of the drawn board.
``tests/qtest/sgi-indigo-r4000-test.c`` checks the GIO windows, and
``tests/qtest/sgi-indigo-r3000-test.c`` the board on the R3000 Indigo: the
probe in each head, the PIC1's reset and the refusals.

.. _sgi-lg1-pixel-dma:

Pixel DMA
=========

The X server draws a large PutImage (16384 pixels or more, when the
board-info flags byte is 2 or more, which it always is on the IP20) with
a private kernel request instead of through ``RWAUX1``. The
kernel programs the memory controller's graphics DMA with the mode ``0x50``
for host to board (``0x52`` for board to host) and, as the GIO address, the
physical address of the ``RWAUX1`` GO alias, ``0x1f3f0870`` on the first head and
``0x1f3f8870`` on the second, while ``CONFIGMODE`` holds ``0x807fe000``. It
refuses more than 0x40000 pixels, a width above 4096 or a height above 768.
Only PutImage uses it (*software expectation*, from the reviewed notes).
A board-to-host transfer (mode ``0x52``) is a run of GetImage loads, so its
first word is the thrown-away one (*approximation*: no shipped software
reads pixels this way).

The board registers its window with the controller as a target
(:ref:`sgi-mc-dma`, or on the R3000 Indigo the PIC1's, :ref:`sgi-pic1-gdma`),
and a line of a transfer at ``0x870`` is the same as a
run of stores to, or loads from, the ``RWAUX1`` GO alias: four pixels to a
word, the first in the high byte, so the latched command and position decide
where they land. A line at any other offset, or one whose length is not a
multiple of four, is refused and the controller ends the transfer
(*approximation*: what the board does is *unknown*). That the engine's
bytes arrive in the order of those words, big-endian, is *inferred*: the
host-data words and the memory they come from are both big-endian and
nothing else is known. The kernel's boot-time virtual-DMA self-test does not
involve the board: it asks the controller to fill memory (:ref:`sgi-mc-dma`).

On the R3000 Indigo the PIC1 moves the pixels (:ref:`sgi-pic1-gdma`). It aims
a descriptor's graphics address at the same port, the board's window plus
``0x870``, and the board sees one transfer for each descriptor in place of
one line; the board treats a run of any length that is a multiple of four
bytes like a run of lines (*software expectation*: the notes read the
kernel's pixel DMA aiming word 2 of the descriptor at the window plus a 12-bit
offset, and setting ``CONFIGMODE`` to ``0x807fe000`` for the transfer). The
chip never writes ``CONFIGMODE``.

.. _sgi-lg1-unknowns:

Open questions
==============

- Every reset value, and what a real board returns for its revision, monitor
  type and VC1 revision.
- What command bit 16 and ``AUX1`` bit 8 select in the pixel-memory probe,
  which of its two outcomes a real board gives, and what the outcome means.
- ``CONFIGMODE`` bits 31 and 22:13 and what raises the FIFO interrupt.
- The VC1's SRAM size, its timing-table format, the mode word's bits other
  than the bank and offset, and what the second (odd) half of the mode table is for.
- The REX1's part number, and which colour-map part a board below revision 2
  carries.
- The hardware's y origin: no manual states it, so the top-down reading is
  *inferred* from software.
- What a pattern command does for a row sent after y has reached ``YENDI``.
- Whether a pattern word starts at ``XSTARTI`` or on a grid in a window at a
  non-zero ``XYWIN`` origin.
- What a pattern row whose start is past ``XENDI`` draws (the model draws
  nothing, an *approximation*; the library orders the two values, so none is
  sent), what ``INITFRAC`` does and what opcodes 4 to 7 do.
- Which part of the console geometry belongs to the board: a 1024 by 768
  board's own preference is unknown, since the PROM picks the 80 by 20 grid
  from a fixed ROM word.
- The X server's path to the board.
- The chip's dither matrix, phase, compare and amplitude, what ``LRQPOLY``,
  ``FRACTION0/1``, ``DITHERRANGE`` and ``AWEIGHT`` do, whether out-of-range
  colours clamp as REX3's do, which nibble is buffer 0, what mode-word bit 0 means, whether the
  working stipple is the hardware's design, whether ``LSMODE``'s bytes are the
  live counter and its reload as in REX3 and what ``LSADVLAST`` and the
  stipple save do (all *inferred*), and whether a repeat of 0 means 256 on a
  line and is ignored in a fill (an *approximation*).
- How ``RWMASK`` and ``XSTATE``'s plane mask combine in the chip, and how
  several enabled screen masks and CID nibbles combine.
