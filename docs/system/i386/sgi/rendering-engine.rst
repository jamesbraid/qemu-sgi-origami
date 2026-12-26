.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-visws-rendering-engine:

========================================================
Rendering engine: packet queue, 2D drawing and triangles
========================================================

Used in :ref:`sgi-visws-board`: the SGI Visual Workstation 320 and 540.

.. seealso::

   Platform page: :ref:`sgi-visws-board`. System side: :ref:`sgi-visws-cobalt`.
   Display back end: :ref:`sgi-visws-arsenic`.

The rendering engine is the part of Cobalt that draws. It fetches commands
from packets in main memory, writes pixels into buffers in main memory, and
reports through two interrupt causes on line 25 of the Cobalt interrupt
controller. SGI's Windows NT 4.0 display driver sends every GDI and
DirectDraw operation to it, so that driver cannot draw one pixel without a
model of the engine (:ref:`sgi-visws-arsenic`). This page covers the window
the kernel driver maps, the queue the engine walks, the buffers it draws
into, the 2D operations the display driver uses, pixel transfers and the 3D path
(points, lines and triangles with lighting, textures and the fragment
stages). Polygon stipple is modelled for 2D operations only, not for 3D
primitives; dither is an *approximation* (:ref:`sgi-cobalt-dither`). Video in
and out are other blocks, on :ref:`sgi-visws-video-io`.

No document describes this block and no public driver drives it, so every
behaviour here is read from SGI's drivers and none is measured on a
machine. The ratings are mostly *inferred*, and where the model chooses a
behaviour the drivers do not settle, it is an *approximation* and listed
under Model limits. The rating words, the other sources and the meaning of
"the model" are on the board page (:ref:`sgi-visws-sources`).

Sources
=======

This page draws on the cobalt repository (``github.com/jamesbraid/cobalt``) at
commit ``43aab73``, files ``devices/cobalt-graphics/graphics-engine.md``,
``devices/cobalt-graphics/packet-set.md``,
``devices/cobalt-graphics/draw-and-buffers.md``,
``devices/cobalt-graphics/2d-blit-video.md`` and
``devices/cobalt-graphics/family-comparison.md`` and
``devices/rendering-engine/registers.toml``. Later sections name these records
by file name without the extension.
Those pages read SGI's NT 4.0 miniport, display driver and OpenGL driver
(version 5.2.4) function by function. They are unreviewed; a fact that rests
only on them is *inferred* at best, whatever the driver code establishes. The
register and field names are those of the cobalt repository's generated
definitions, copied into ``rust/sgi-cobalt/src/rendering_engine.rs`` at that
commit. The 3D path also draws on ``software/windows/opengl-triangle-path.md``
(commit ``7b06314``), ``software/windows/opengl-depth-stencil-fog.md``
(``aae42e1``), ``software/windows/opengl-swap-points-formats-faces.md``
(``8a82c9b``), ``software/windows/engine-clip-degenerate-and-line-ends.md``
(``ba21e08``), ``devices/cobalt-graphics/rectangle-spans.md`` (``4f2ff15``;
its addresses are a *software expectation*),
``software/windows/opengl-pixel-transfers.md`` and
``software/windows/opengl-texture-levels.md`` (``aae42e1``),
``software/windows/opengl-occlusion-instruments.md`` (``d6fa0ad``) and
``devices/cobalt-graphics/textures.md`` (``ba21e08``); the link word is
its ``node_link`` word, the pixel-pipe mode word its ``pixel_pipe_flags`` and
a buffer descriptor its ``tlb_desc``.

Window
======

The window is ``0x19000`` bytes at ``0xc8000000`` (*inferred*). Every access
the drivers make is 32 bits wide; the model accepts 32 and 64 bits for a write and
splits the second, and any width for a read (*approximation*; see the command
processor). Offsets are from the base.

.. list-table::
   :header-rows: 1
   :widths: 18 56 26

   * - Offset
     - What
     - Rating
   * - ``0x0000`` to ``0x7fff``
     - No driver touches it. Reads return 0 and writes are logged.
     - *unknown*
   * - ``0x8000`` to ``0xbfff``
     - ``tlb_entry``, the translation table, 2048 entries 8 bytes apart. An
       entry is the number of the first 4 KB page of one tile, in its low 24
       bits.
     - *inferred*
   * - ``0xc000`` to ``0xc1ff``
     - ``tlb_desc``, the buffer descriptors, 64 entries 8 bytes apart,
       described below.
     - *inferred*
   * - ``0x10000``
     - ``exec_ctl``, the start. A write sets the position in bits 31:12; with
       bit 11 set the engine also starts at it. A read returns the position in
       bits 31:12. The idle count in the low bits is kept and ignored; the
       miniport always writes 2 there (*software expectation*) and what the
       engine counts with it is *unknown*.
     - *inferred*
   * - ``0x10008``
     - ``doorbell``. A write with bit 10 set makes a waiting engine look again
       at its node, and stop with cause bit 29 when that node is still not
       owned. When the node is owned the engine runs it and the owned nodes
       after it before that stop (*approximation*). A stopped engine ignores it
       (see Queue).
     - *inferred*
   * - ``0x10018``
     - ``int_cause``, the interrupt cause. A zero written to a bit clears it
       and a one leaves it, so the handler's write of 0 clears everything and
       the context switch's write of ``0x7fffffff`` clears only bit 31.
     - *inferred*
   * - ``0x10020``
     - ``int_enable``, the interrupt enable. The line is high while a cause in
       bits 30:29 is also enabled.
     - *inferred*
   * - ``0x18138``, ``0x18140``
     - ``scissor_min`` and ``scissor_max``, the corners. Stored and read back,
       not applied.
     - *inferred*, *approximation*
   * - ``0x185c0``, ``0x185c8``, ``0x185d0``
     - ``chain_next``, ``chain_this`` and ``tex_id``, the chain
       registers and the current texture number. A chain packet writes
       them, and a stop leaves them for the driver to read.
     - *inferred*
   * - ``0x18800``
     - ``ctx_dump``, the dump offset. A write saves the state into the node it
       names and sets cause bit 31 (see Context switch).
     - *inferred*, *approximation*
   * - rest of ``0x18000`` to ``0x18fff``
     - Plain storage.
     - *approximation*

Reset clears the tables and every register, parks the position at ``0xfffff``
(no node) and sets the scissor to the "everything" value the driver starts a
window with, ``0xf000f000`` and ``0x0fff0fff``. No reset value is known
(*unknown*), so these are the model's choice, an *approximation* (:re:`cobalt
devices/rendering-engine/README.md#behaviour-not-on-the-other-pages
@02f3224c9b1d; approximation; software`).

Queue
=====

The engine fetches packets from a pool in main memory (*inferred*). A
position is a number of 32-byte units into the pool, which is buffer
descriptor 0, so every fetch goes through the translation table
(*inferred*).

A node is a 32-byte header unit followed by packets. The first dword of the
header is the link word: bit 0 means the engine owns the node, bit 1 asks for
an interrupt and bit 2 for a sync, bits 11:3 are the number of 32-byte units
of packets after the header unit and bits 31:12 the position of the next node
(*inferred*). Every driver stores it there, through a second window onto the
pool at ``0xc0000000`` (see Aperture windows), and every wait of the drivers
tests bit 0 of that dword and nothing else. The OpenGL and display drivers
also copy the link word to dword 2 and keep a serial in dword 3; the engine
reads neither and writes neither (*inferred*). All three drivers count the
units the same way, so the engine reads exactly that many units after the
header (*inferred*).

Starting at a position, the model reads the link word. A node whose owner bit
is clear is not run. Otherwise it runs the packets, clears the owner bit in
dword 0, which is what the driver waits for, moves to the next position and
goes on. A node with the sync flag also gets bit 31 of that dword, in the
same store. It stops after a node whose link word asks for an interrupt, setting
cause bit 30. That the engine stops there and the miniport or the OpenGL
driver restarts it is a *software expectation* (four independent readings of
the drivers' stop handler, restart, kick and chunk count); which cause each
stop raises is an *approximation* (bit 30 for the interrupt flag, the one that
decrements the display driver's chunk count; what the two causes tell apart in
hardware is *unknown*).

An engine that reaches an unowned node, whether at the start position or after
running nodes, raises no cause: it waits there and runs the node once its
owner bit is set, with no further register write. The drivers expect this
(*software expectation*): the stop handler restarts the engine at the unowned
node it stopped at, and the OpenGL driver closes its next node with a plain
store and asks for no restart unless the node before it carried the interrupt
flag. The NT 4.0 miniport 5.2.4 starts a context's restore nodes and only
afterwards builds the chunk at the position they resume at (the start word at
``0x169d6``, then the clear or swap chunk and its link word from ``0x16a25``),
and closes a chunk's first node before it writes the others (*software
expectation*). A model that did not look again froze the guest under SGI's
OpenGL driver on Windows 2000 and NT 4.0, with the engine waiting at a node
the driver had closed in memory; that shows the drivers need the look, not how
the hardware makes it. Without a trace file the command processor reads the
waiting node's link word itself, spinning for about 50 microseconds and then
every millisecond of host time (see Model limits). With a trace file the model
looks again every 100 microseconds of virtual time at first and less often
after a long wait. How often the hardware looks, and what the idle count in
``exec_ctl`` bits 10:0 does, are *unknown*, and the period is an
*approximation*. A context dump write or a write to ``exec_ctl`` ends the wait
(*inferred*: the driver reads the dump's cause bit 31 as "saved and stopped",
and a start names a new position). A doorbell that finds the node still
unowned stops the engine with cause bit 29 instead (*inferred*). The miniport
rings the doorbell from three places (*software expectation*): when work is
appended to a node, which happens before its stop handler has run; from its
timer; and when suspending a node, only while the node in the engine has no
interrupt-flagged work left. Its stop handler is what switches to the next
ready node. A model with no such stop left Quake II and a GL program that
exits without drawing frozen, with the miniport ringing the doorbell a hundred
times a second and display driver nodes waiting; that shows the miniport needs
an answer to the ring (*software expectation*). A doorbell to an engine that
has stopped, after an interrupt flag or the idle cause, does nothing until
software starts it again (*inferred*). The stop handler retires one queued
item of the resource manager's node for every stop it sees (*software
expectation*). A model that ran a second node on the doorbell gave a second
stop with nothing queued, and Windows 2000 (Quake II) and NT 4.0 (GL test 1)
stopped with STOP 0xA in the miniport, so the model ignores a doorbell to a
stopped engine. The sync flag is not a stop: it orders earlier writes before
the node's result, which the model gives by finishing each node before the
next (*approximation*), and the retiring node carries the occlusion verdict
in bit 31 of its first dword (see Occlusion verdict). The occlusion-query
routines close their nodes with the flag alone and neither wait nor restart
the ring. So does the miniport's texture-table node once the display driver's
escape ``0x59`` has armed it, so the flag alone does not mean an occlusion
query (*software expectation* for the stores, from the user-texture table
section of ``devices/cobalt-graphics/graphics-engine.md`` in the cobalt
repository at ``3725c04``). What hardware does with the flag on either is *unknown*. The
readings are in the cobalt repository, commit ``a984c3f``.

The miniport starts the engine at an unowned link on purpose (*software
expectation*, cobalt ``software/windows/miniport-restart-and-idle.md`` at ``3725c04``, the
5.2.4 miniport for Windows 2000 and NT 4.0). After each stop its deferred
routine picks the next node and writes the start word: a queued drop first,
else the next node of a round-robin ring whose next packet is owned, else, on
a second pass, a node whose owner bit it does not test while that node's idle
count is under the threshold (``IdleOnOpenGL`` 20, ``IdleOnGDI`` 18, 0 while
an OpenGL context is active, ``IdleOnD3D`` 20). A stop that retired no node,
which the miniport reads as the retired-node position in ``0x185c8`` bits
31:12 being 0, adds 1 to the node's idle count and a stop that retired one
clears it. Each pick re-arms a 10 millisecond periodic timer whose handler
restarts the engine if the last pick found nothing, and otherwise writes the
doorbell. The start word's low byte is the constant 2 and no shipped file
reads it back. The PROM images do not map the engine's window (*inferred* from
a byte scan of the images; a firmware path that reaches the engine through an
address built at run time is not excluded).

What the model holds at an unowned link, with the rating of each statement:

- The engine does not advance, does not write memory and keeps ``0x10000`` at
  that node's position (*inferred*: the miniport tests the owner bit and
  guards its doorbell writes on it). It waits without end and raises no error
  (*approximation*: the miniport needs no limit, and whether the engine has
  one is *unknown*, see Model limits).
- It looks again at a start word with bit 11 and at a doorbell write with bit
  10, as well as at its own periodic look (*inferred*: the miniport needs a
  look at these two writes and no more).
- A doorbell on an engine waiting at an unowned link stops it and raises cause
  bit 29 (``0x20000000``) once (*inferred*). The miniport's handler also
  accepts ``0x40000000`` there and differs only in decrementing the chunk
  count (*software expectation*).
- A doorbell on an engine whose waiting node has since become owned runs that
  node and every owned node after it, and stops at the first unowned link with
  cause bit 29 (*approximation*). The record's reading is a stop at the next
  node boundary, after one node (*inferred*). A miniport cannot tell the two
  apart. A read of ``0x10000`` after a doorbell with two owned nodes waiting
  would settle it.
- A node flagged for an interrupt loads the chain registers, clears its owner
  bit, stops and raises cause bit 30 once (*inferred*). Only a chain packet or
  a guest write changes ``0x185c8``, so it stays 0 after the miniport's write
  of 0 until a chain packet runs (*software expectation*: the idle count
  depends on it).
- A write to ``0x18800`` sets bit 31 of ``0x10018`` whatever the engine is
  doing, and leaves the other cause bits as they were. Bit 31 is not an
  interrupt source (*software expectation*: the miniport reads it as "saved
  and stopped" and masks the line with ``0x60000000``).

The unit tests hold each of these with the walk drawing as it goes, without
the command processor.

The work is done before the register write that starts it returns, so a node
is complete as soon as it is queued. That satisfies the driver's wait for the
owner bit and for the serial it reads from the chain registers, and a model
that never cleared the bit would hang the driver (*inferred*). The engine
does not run on its own clock, except for the look at a waiting node
(*approximation*).

A chain packet (header ``0x97000020``, ``0x97000040`` or ``0x97000060``) writes
its payload to the chain registers: the next position, the node's own
position and serial, and for the long form the current texture number
(*inferred*). The model does not jump on it; control follows the link words.
In every chain the drivers write, the position is the next field of the link
word of the node holding it, so the two reach the same node; the model logs
once when they differ (*inferred*). What the engine does with a chain packet
in hardware beyond loading the registers is *unknown*.

Context switch
==============

To switch away from a render node the miniport writes the position of the
node's saved-state node, in 32-byte units, to the dump offset register
``0x18800``, waits for cause bit 31 and acknowledges it with a write of
``0x7fffffff`` (*inferred*). Each render node has a 4 KB page in the pool with
a restore node at ``+0``, a node of translation-table packets at ``+0x3e0`` and
a saved-state node with its header at ``+0x80`` and 26 units of data from
``+0xa0``, ending in the long chain packet at dwords 202 to 205 (*inferred*).
The miniport starts a switched-in node at the page start, so the engine runs
the three nodes and continues at the resume position, and rewrites only the long
chain packet and dwords 200 and 201 of the saved image itself (*inferred*).
That makes a write to the dump offset a request to fill the saved image.

The model fills dwords 0 to 201 of the node at the position written with the
state it keeps, each register as the packet that sets it (mode word, colour
format, colour, background, texture environment, colour test, logic operation,
texture parameters, stipple, line pattern and repeat, primitive mode,
transform flags, scissor), then the bias packet at dword 199, and sets cause
bit 31 (*approximation*). It leaves the long chain packet alone. The form is
the model's own, since what the engine saves, and how much of the 208 dwords
it covers, is *unknown*. The window origin is not saved: the driver's blank
image has no packet for it, and the restore node sets it, so a saved one would
override the node's (a texture upload then draws at the window's offset, off
its buffer; *software expectation*). The model also writes the
model-view-projection and normal matrices, the viewport, the depth buffer
descriptor, the depth test word and the polygon offset packet, and the current
colour while it is the one written last, so a switch keeps them. State of the
3D pixel pipe the model does not apply (lights, materials, texture, blend,
stencil, fog) is not kept, so it is not saved.

Packets
=======

A packet is a header dword and payload dwords. Bits 31:21 are an address,
bits 11:5 the count of payload dwords and bits 4:0 an instance. A header of 0 is
skipped, which is how the zero padding of a node is read (*inferred*). A
vertex packet's length comes from its instance bits, not from its count
(*inferred*). A header with bits 31:30 set writes dwords to window
positions in 8-byte units, which is how the driver loads the translation
table and the descriptors (*inferred*). A packet the model does not
implement is skipped by its count and logged once.

Buffers
=======

A descriptor's bits 31:21 are the first translation-table slot of the buffer,
20:14 the tiles in a row, 13 the width of a tile row (0 for 128 bytes, 1 for
512), 12:10 the tile size as a power of four in 4 KB pages and 9 marks a buffer
the engine reads flat (*inferred*). A buffer is a rectangle of tiles; tile
``slot + row * tiles_per_row + column`` holds 512 bytes by 128 rows, or
128 bytes by 32 to 2048 rows, laid out row by row (*inferred*; the order of
bytes inside a tile is an *approximation*). A flat buffer, and any buffer
whose format word has bit 31 set, is a run of rows 2048 bytes apart, one after
the other through its tiles, whatever its descriptor says (*inferred*): the
display driver splits a host buffer offset into x = offset & 0x7ff and
y = offset >> 11, and the one sampled readback below the first row agrees.
A flat row wider than 2048 bytes, such as one of 1024 pixels at 32 bits, runs
into the next row; the engine logs that once as unimplemented.

The drivers draw past a descriptor's tile columns at a mode change, when
a whole-buffer clear still names the previous mode's descriptor (*software
expectation*, cobalt commits ``669b9bd`` and ``ba21e08``). The model drops
what the descriptor does not back and logs ``draw outside the buffer's
tiles``; clamping, wrapping and ignoring all fit the drivers, so what the
engine does is *unknown* and the drop is an *approximation*.

The display drivers send the end of a horizontal line as x0 + width, not as
the last pixel (*inferred*, from the vertices the drivers sent in model runs on
``visws320`` and ``visws540``).
That holds for one-row fills, such as a window's top edge from 85 to 555
beside a border column from 554 to 555, for mask rows drawn with the line
stipple on, such as a 32-pixel row from 992 to 1024 on a 640 by 480 screen at
8 bits (two tile columns, 1024 pixels), and for the glyph cache fill, which
steps each cell to the end vertex of the one before. The model stops a
horizontal line one pixel short of its end vertex unless bit 27 of the
primitive mode word, the closed-line bit, is set (*inferred*: a drawn end
gives a 32-pixel pattern row a 33rd pixel and puts one past the last tile
column). With the bit set both ends are drawn, which the solid trapezoid
routine needs because it sends ``right - 1`` under that bit (*inferred*; no
traced stream sets it). A horizontal line right to left stops short of its end
vertex the same way, and a line off the horizontal keeps both ends; both are
an *approximation*, as nothing shows which pixels the engine draws there.

Bit 18 of a format word, span mode, marks the one-row transfers of a flat
buffer (*inferred*); the model ignores it and keeps the end-exclusive spans of
the textured line below.

Pixels are 8, 16 or 32 bits from the depth field of a format word (*inferred*).
At 16 bits red is in bits 15:11, green in 10:6 and blue in 5:1 and at 32 bits
the colour is ``0xRRGGBBxx`` (*inferred*). Both are stored little-endian
(*approximation*). The display driver sends a 16-bit colour spread to the
32-bit layout and the engine narrows it (*inferred*).

The front buffer is descriptor 2 and the display driver draws it by default
(*inferred*). The display back end scans out the same tiles through its tile
list (:ref:`sgi-visws-arsenic`); the model has no scan-out yet, so a drawn
screen is visible only in memory (*approximation*).

Aperture windows
================

The NT miniport reaches buffers through four more physical windows of
16 MiB each, at ``0x80000000`` plus the descriptor id shifted left 24:
id 0 the packet pool at ``0x80000000``, id 2 the front buffer at
``0x82000000``, id 5 the 8-bit overlay at ``0x85000000`` and id 6 the
overlay's back buffer at ``0x86000000`` (*software expectation*, the addresses
in the miniport; the engine start-up fails if a mapping fails). Text-mode
Setup and the display driver's CPU paths draw through the id 2 window
(*software expectation*).

A window address is the id in bits 29:24, a line in bits 23:13 and a byte of
the line in bits 12:0, so every line is ``0x2000`` bytes whatever the buffer's
row length (*software expectation*). That the engine converts the line and
byte to the buffer's tiles, with the descriptor's slot and row length and the
translation table, is *inferred*; the model does so, rows of 512 bytes in
tiles of 128 lines at the usual descriptor. The pool is a flat run of bytes at
its window. A second window at ``0xc0000000`` reaches the same pool memory
(*inferred*); what it does differently is *unknown*. Accesses may be 8, 16 or
32 bits, little-endian (*approximation*). A byte the buffer does not back,
such as one past its last tile column, reads 0 and ignores writes, and the log
says so once for each window (*approximation*). Which block decodes the
windows is *unknown*: the miniport touches no memory-controller register.

A CPU access to a buffer window (ids 2, 5 and 6) stays a bus access that the
device serves, and never waits for the engine or the tile pool (except with
``x-gpu=gpu``, for a frame the GPU holds newer). It reads or
writes guest memory through the pool's translation as the CPU last saw it, and
the engine does not settle the pool after it. The window is not mapped
as RAM because a line is 8 KiB while its memory is one row of a tile, 128 to
2,048 bytes, so a 1280 by 1024 buffer would need about 10,000 aliases and KVM
maps no region smaller than a page (*approximation*; the arithmetic is
*inferred* from the layout above). The contract puts a CPU access to a render
target behind a finish or sync node: the display driver's synchronise hook
sends a sync node and spins on its owner bit before it touches a surface
(*software expectation* for the hook, *inferred* that GDI calls it before
every CPU access; cobalt ``software/windows/icd-completion-points.md`` at ``9865e70``).
The access therefore sees every draw that node waited for. A read of memory an
unfinished draw will write sees the pixels as they stand (*approximation*; what
the hardware returns is *unknown*). A trace file makes the access wait for the
walk so the run is recorded in order with it.

2D operations
=============

Every operation is a primitive mode word, vertices on the 2D vertex port, a
mode word and the state the operation needs (*inferred*). Four vertices of a
quad or strip give a rectangle that covers pixels from the left and top edge
up to, not including, the right and bottom (*inferred*). Each further pair
of vertices of a strip closes the next rectangle with the pair before it, as a
triangle strip covers it (*inferred*). The NT 4.0 miniport 5.2.4 sends its
swap copy that way: one strip of eight vertices, the top and bottom of each
column edge in turn, for three rectangles of a window's row of tiles
(*software expectation*).
Vertices add the window origin; a negative coordinate is cut off at the
buffer's origin.

A fan of four vertices that is not a rectangle, which a plain fill draws as a
one pixel high strip with an end cut by one pixel, is filled as two triangles,
each pixel by its centre (*approximation*). The readings give the coverage
of rectangles only, so which pixel the cut end covers is *unknown*; the model
takes a centre on a left or top edge in and one on a right or bottom edge
out. A fan with no area, such as four vertices on one line, is not drawn and
is logged once; whether the hardware draws a line is *unknown*. A textured
quad that is not a rectangle is not drawn.

The window parameters cut every drawing operation but the clear into a tiled
buffer: their valid mask has one bit for each of five rectangles from bit 27,
each a minimum and an inclusive maximum corner as ``y << 16 | x``, in buffer
coordinates after the window origin, and a pixel is drawn if it is in any
valid rectangle. With
no bit set nothing is cut (*inferred*; the display driver's own unclipped fills
and readbacks send a mask of 0, a *software expectation*). An earlier reading
had the display driver drawing exactly the rectangles it means to, so that the
clip never mattered; an NT 4.0 install trace shows fills that run to x 2048
under a clip of 248 to 513, which only the engine's clip can cut (*inferred*).
The clip IDs are not applied, and neither is the scissor to a 2D operation
(*approximation*); the 3D path applies the scissor.

The clip does not cut a flat host buffer. The drivers send its vertices in
buffer coordinates and mean the whole transfer: a readback batch sends a mask
of 0 and no rectangle, and an OpenGL transfer sends a mask of 0 or the whole
range, -2048 to 2047, with a full scissor (*software expectation*, cobalt
commit ``669b9bd``). Not cutting is the model's choice (*approximation*). Which
coordinates a clip rectangle is in, before or after the origin, is *unknown*;
no driver decides it for a screen buffer.

The CPU draw takes a guest's corners at face value, so it bounds what it holds
and walks (*approximation*; the hardware's limits are *unknown*). A textured
rectangle of more than 2^26 texels is not drawn and is logged once, whatever
the window shows of it: whether a short row faults depends on columns the
window hides. The GPU back end draws a textured rectangle only inside the 4096
by 4096 grid and at most 16384 pixels across and down, and stops the device
for any other. A fill holds at most 1 MiB of a row, except that a row read
before it is stored is held as far as it is backed. A line walks only the
pixels in front of the buffer's origin, in the tile worker's tile and in the
bounding box of the enabled window rectangles (a flat buffer ignores them), and
stops after 65536 pixels that fault, so a line that starts more than 65536
faulting pixels before the first backed one draws nothing (the stepping walk
drew the backed part). A line still costs the pixels it walks in that region,
backed or not; a fill costs rows times width.

.. list-table::
   :header-rows: 1
   :widths: 28 54 18

   * - Operation
     - What the model does
     - Rating
   * - Rectangle clear
     - Five words: a descriptor number, a byte mask, a value and the first
       and last corners as ``y << 16 | column``, in columns of 32 bytes. The
       bytes of each column whose mask bit is set take the value repeated as
       a 32-bit word. It ignores the mode word and the origin.
     - *inferred*
   * - Solid fill, point, line
     - The colour register's colour, through the logic operation when the
       mode word enables it. A line is one pixel wide with both ends drawn,
       except a horizontal line without the closed-line bit, which stops one
       pixel short of its end vertex: the drivers send x0 + width.
     - *inferred*, lines *approximation* (whether bit 27 alone decides the
       end, and the end of a line off the horizontal, are *unknown*: a pixel
       capture of a diagonal GDI line and of a large solid polygon would
       settle them)
   * - Textured line, pixel transfer
     - Draw, read and copy pixels, here as lines and triangles in pixel
       transfer mode: see Pixel transfers below.
     - *inferred*, *approximation*
   * - Stipple
     - An 8 by 8 pattern for fills and a repeating pattern along a line, bit
       0 leftmost; a clear bit takes the background colour when the opaque
       bit is set and leaves the pixel otherwise.
     - *inferred*, *approximation*
   * - Stipple spans (primitive type 6)
     - Vertices pair up, and each pair ``(x0, y)``, ``(x1, y)`` is one
       horizontal span: the pixels of row ``y`` from ``x0`` up to, not
       including, ``x1``, after the window origin is added. The span is drawn
       as a one-row rectangle fill: cut by the window clip and at the
       buffer's origin, a draw past the buffer's tiles a logged fault as for
       any fill, and through the 8 by 8 stipple of the row above when mode bit
       14 is set (a span without it is solid). Pixel ``(x, y)`` takes bit
       ``8 * (y & 7) + (x & 7)``. A set bit gives the colour register's
       colour; a clear bit the background colour when the opaque bit is set,
       and no pixel otherwise. The logic operation applies when its bit is
       set. At 8 bits a colour is its low byte. A pair with ``x1`` at or
       below ``x0`` draws nothing and is not logged. A pair on two rows, or a
       span in a texture or pixel transfer mode, is not drawn and is logged
       once. A vertex with no partner waits, and is dropped with a log line
       once when the next primitive mode word arrives. The width and the other
       bits of the mode word are ignored. The display driver sends
       ``0x18002020``, ``0xc0008000`` and then ``0x18a33060`` vertices
       (*software expectation*); the coverage, stipple order and right edge
       are the model's reading of them (see Model limits). The GPU back end
       draws no 2D operation: a span closes the open batch and runs on the
       CPU.
     - *software expectation* for the words, *approximation* for the spans
   * - Screen copy
     - The source is read as a texture of the same format, in texel units
       with a bias of one half; it is read before anything is written, so
       overlapping copies behave as a move whatever the direction bits say.
       The display driver words an overlapping copy ``0x80000500``,
       ``0x80000100``, ``0x80000300`` or ``0x80000700`` (*software
       expectation*: ``vCopyBlt`` at ``0x12e30`` of the NT 4.0
       ``sgcodd.dll`` writes them), bit 9 set when the source's left edge is
       left of the destination's and bit 10 when its top edge is not above the
       destination's (*inferred*), the order a hardware scan has to take to
       read before it writes; a move gives the same pixels in all four cases.
       With the blend bit set and the logic operation bit clear each source
       texel is blended over the destination pixel by the blend packet, as in
       3D (see Blend below). Windows 2000's alpha blend sets it with the word
       ``0xba000000`` and the alpha in the constant (*software expectation*:
       ``vAlphaBlend`` at ``0x319ac`` of Windows 2000's ``sgcodd.dll`` stores
       the word before its copy; no instruction of the NT 4.0 driver's
       ``vCopyBlt`` at ``0x12e30`` or its siblings stores the field that
       enables the blend). A texture fill takes no blend (*unknown*, see
       below), and the rounding is the 3D one, to the nearest byte
       (*approximation*; the hardware's is *unknown*).
     - *inferred*
   * - Stretch
     - Nearest texel, taking the source position at the left and top edge of
       each destination pixel.
     - *approximation*
   * - Pattern fill
     - The 8 by 8 brush is a texture read with coordinates scaled by the map
       size and wrapped, so pixel ``(x, y)`` takes texel ``(x mod 8, y mod 8)``.
       A map of 16 texels or less on its longer side is read from row
       ``32 - 2 * longer side`` of the descriptor's rows, as a 3D texture
       level is (8 by 8 from row 16, 4 by 4 from row 24, 16 by 16 from row 0);
       the display driver copies its brush to row 16. A larger map starts at
       row 0 (*unknown*: no driver sends one; a capture of such a fill would
       settle it).
     - *inferred*
   * - Colour key
     - A copy writes a pixel only when the source texel passes the colour
       test, which the display driver sets to "not equal" the key. A 16-bit
       texel is widened to 8-bit channels by bit replication first.
     - *inferred*
   * - Glyph blit
     - An 8-bit mask texture, type 8, whose texels that pass the colour test
       take the colour register's colour.
     - *inferred*
   * - Text at 8 bpp
     - The display driver's cached-glyph route draws with colour type 6 (draw
       buffer word ``0x30100000``) and sends the palette index shifted left
       by eight (cobalt commit ``ba21e08``). Under that type the model takes
       the colour from bits 15:8; every other 8-bit draw takes bits 7:0.
       Taking bits 7:0 for it draws white text as index 0.
     - *software expectation* for what is sent, *inferred* for the reading
   * - Logic operations
     - All 16 codes, numbered as the GL enumerants after clear, on pixels of
       8, 16 and 32 bits.
     - *inferred*

Pixel transfers
===============

SGI's OpenGL driver draws, reads and copies pixels, and loads textures, as
primitives through the texture path: the mode word carries bits 19 and 18
together, the source is a texture sampled by nearest filtering and the
destination is the draw buffer (*software expectation*, cobalt
``opengl-pixel-transfers`` at ``aae42e1``). A draw takes a host image as a
linear texture, a read takes the buffer as the texture and a linear host
buffer as the draw buffer, and a copy takes the buffer as both. The model
draws a line (primitive type 1) or a triangle (type 3) with both bits set this
way, whatever its draw flags say, with window coordinates and the window
origin (*approximation*: the miniport's swap copy never writes the flags).
Quads with bit 19, the display driver's copies, stretches, patterns and
glyphs, keep the 2D rules above.

- A line is a row: one texel a pixel along the texture coordinates plus the
  bias, rounded down, from the first vertex up to but not including the last
  (*inferred*; ``(s, t)`` of the first vertex at the first pixel). The
  coordinate is worked in Q16 as a triangle's is (*approximation*). The driver
  sends a row of the host image as one line of the destination's width. A line
  over 8192 pixels is not drawn and is logged once.
- A triangle, which the driver sends two of for a rectangle copy with the
  destination corners and the source rectangle's corners as texture
  coordinates, covers the pixels whose integer coordinate it holds by the 3D
  rule (left and top edges in), so a rectangle covers its pixels once
  (*approximation*: "one past the last pixel" is the driver's rectangle; the
  hardware's rule is *unknown*). The texel is the texture coordinate
  interpolated in screen space with the exact edge weights, in Q16 (``s *
  65536`` rounded to nearest, saturating), floored, plus the bias in Q16,
  shifted right 16 (*approximation*). No culling. The direction bits of the
  primitive mode word, which the driver sets for an overlapping copy, are
  ignored, so the second triangle sees what the first wrote (*unknown*; the
  driver copies an overlap through a scratch image instead). A triangle over
  4096 pixels wide or tall is not drawn and is logged once.
- A linear buffer, the texture word's bit 31 or the draw buffer word's bit 31
  and its descriptor, is a run of 2048-byte rows through the page list; the
  texel ``(s, t)`` is byte ``t * 2048 + s * bytes`` (*inferred*; see Buffers).

Source types, by the readings (cobalt ``textures`` at ``ba21e08`` and
``opengl-pixel-transfers``): each is a texel the transfer turns into red,
green, blue and alpha bytes, and a buffer type turns them back.

.. list-table::
   :header-rows: 1
   :widths: 12 58 30

   * - Type
     - Layout, little-endian in memory
     - Rating
   * - 4
     - 32 bits, red in the top byte (memory A, B, G, R): the buffer's own
       layout
     - *inferred*
   * - 5
     - memory R, G, B, A, red at the lowest address: the host's RGBA bytes
     - *inferred*, from six pairs of host format and type
   * - 2
     - 16 bits, red 15:11, green 10:6, blue 5:1, alpha bit 0
     - *inferred*
   * - 3
     - 16 bits, red 15:12, green 11:8, blue 7:4, alpha 3:0, the layout of the
       host's packed type that the driver declares as 3
     - *approximation*
   * - 6, 7, 8
     - luminance (red, green and blue, alpha 255), luminance then alpha, one
       byte copied into all four channels
     - *inferred*, *approximation*
   * - 9, 10
     - raw 16-bit and 32-bit words: depth buffers as the driver reads and
       writes them, 24-bit depth with its stencil byte on top
     - *inferred*
   * - 0
     - 8-bit index
     - *inferred*
   * - 14, 15, and 1, 11 to 13
     - YUV forms, and codes with no writer: not modelled, logged once
     - *unknown*

A source word goes to a buffer of the same depth unchanged when the matrix is
off and the type is 9 or 10, or is 0, 2, 3 or 4 and the buffer's colour type
is the same or no colour type (*approximation*: it holds for the pairs the
readings define; whether a copy of a type 2 colour buffer sends type 3, which
the model converts, is *unknown*). The engine does no depth conversion: a read
of depth returns the buffer's words, and the driver decodes the 16-bit code
with its own table (*inferred*, cobalt ``opengl-depth-stencil-fog`` at
``aae42e1``). Every other pair goes through the four channels: bytes widened
by bit replication, then narrowed by truncation, a 16-bit alpha bit set when
alpha is 128 or more (*approximation*), and stored as buffer type 2, 3, 4 or
5; any other pair is logged once and not drawn. A draw into the depth or
stencil bytes is a 32-bit colour draw under a colour mask of ``0x00ffffff`` or
``0xff000000``, and a colour from RGB bytes is three passes of an 8-bit source
of three times the width, each under the mask of one channel, which the colour
mask stage does.

The colour matrix (packet ``0x944c42c0``, mode bit 20) is 22 words: four rows
of four coefficients and a bias, as floats, then two clamp words. Each output
channel is ``sum(M[r][c] * in[c]) + b[r]`` of the source's bytes (*inferred*:
rows are outputs; *software expectation*: the words), worked in Q16: the
coefficients and biases rounded to nearest, the bias counted as 255 times, the
sum rounded half up and clamped to 0 to 255 (*approximation*). With the bit
clear the matrix is off. The clamp words, ``0`` and ``0xffffffff`` as the
driver sends them, would bound the packed result; any other value is logged
once and not applied (*unknown*).

A fragment of a transfer meets the colour test (the colour key and the alpha
test word, on the converted colour), the logic operation, the colour mask and
the blend of 3D fragments (*inferred*: the driver keeps bits 31:21 of the mode
word for a draw), then the scissor and the window clip, neither of which cuts a
flat host buffer. Draw-pixels keeps the depth test, stencil and fog bits too.
The driver sends z (port B's raster-position depth, when the depth test
applies) and a fog value before each batch (*software expectation*, cobalt
``opengl-pixel-transfers`` at ``ba21e08``) and the model drops them: those
bits are logged once and ignored (*approximation*; what the engine does with
them is *unknown*).

3D drawing
==========

A primitive goes to the 3D path when its draw flags select a transform
(bits 31:30), its type is triangles, the depth test is enabled, or it carries
a colour of its own: a colour in a vertex packet, or the current colour
(header ``0x09280080``) written after the colour register, with no texture on.
SGI's display driver sends none of these, so its fills and copies keep the 2D
rules above. A pixel transfer, a primitive with mode bit 19 set (every
draw-pixels, copy, read-back and glyph blit sets it with the texture bit),
is never 3D whatever else its mode word keeps, such as a depth test bit or
transform flags (*approximation*: the hardware has no such switch that the
readings show, and a GL host fill in window coordinates with no depth test,
no colour packet and a strip or fan type is drawn by the 2D rules). The route
is decided at the first vertex after a primitive-mode packet and holds for the
rest of that primitive. Everything
below is the model's own reference arithmetic, written at the top of
``rust/sgi-cobalt/src/draw3d.rs``; no document or measurement gives the
hardware's, so each item is an *approximation* unless it says otherwise.

Implementation note: where the state allows it, the CPU rasteriser draws a
triangle a row at a time through borrowed buffer rows, and a 2D copy or pixel
transfer line a run at a time, instead of a pixel at a time. The stored words,
the engine state, the log and the dirty pages are those of the pixel-at-a-time
reference: ``src/tests/fast.rs`` and ``src/tests/xfer.rs`` draw random scenes
both ways and compare every byte, and the replay digests of the recorded
streams are the same.

What the readings fix (*software expectation*, from the cobalt pages above):

- Draw flags ``00`` send window coordinates, ``10`` clip coordinates for the
  engine's viewport map and ``11`` object coordinates for the model-view-
  projection matrix and then the viewport. Only these three are ever written.
  The matrix is 16 floats read row by row: word ``4i + k`` multiplies vertex
  component ``k`` into clip coordinate ``i``. SGI's driver forced onto the
  engine transform sends words that give, read that way, the clip coordinates
  its own host path sends for the same vertices; read by columns they do not.
  The viewport is three scales then three offsets. A vertex packet's
  instance bits say which of colour, normal, w and texture coordinate it
  carries, in that order before x and y; port B adds z.
- The viewport offset carries -1024 and a sub-pixel constant (0.492 in x,
  0.508 in y), the y scale is negative, and the miniport adds 1024 to the
  window origin.
- Bit 12 of the primitive mode word is ``GL_CCW``, bits 13 and 14 cull front
  and back faces. A strip's alternate triangles run the other way.
- A depth buffer is 16 bits (a three-bit exponent of leading ones and a
  13-bit mantissa) or 24 bits (depth in the low three bytes, stencil in the
  top byte). A clear writes raw words, which the 16-bit read-back does not
  round-trip.

What the model chooses:

- A vertex is placed in f32 without fused multiply-add: each clip coordinate
  is ``m0 * x + m1 * y + m2 * z + m3 * w`` summed in that order, and a window
  coordinate is ``x / w * scale + offset``, z likewise.
- A missing z is 0 and a missing w is 1 under ``10`` and ``11``; z is not used
  in window mode without a depth test (*inferred*, from the driver's own
  ``glVertex2`` handling). The window origin is added after the viewport map
  (*inferred*: the 1024s cancel only that way). The bias pair is the texture
  window offset and not in the position chain (*inferred*).
- A pixel is sampled at its integer coordinate, not at a half. With that
  convention the 0.492 offset turns the GL pixel ``floor(x)`` into
  ``round(x - 0.492)`` only approximately (the two differ for 1.58% of
  positions), and a half-pixel convention would shift every image by half a
  pixel (*approximation*). Coordinates snap to 1/64 pixel, rounding half
  up. The 2D fan fill above samples at half pixels and keeps doing so, since
  its trace evidence is for integer coordinates only.
- Coverage is the edge function with the top-left rule, y down (the 2D
  rule). Colour and depth interpolate in screen space by the exact edge
  weights (no perspective correction, whatever w is), a channel rounding half
  up and depth truncating. Flat shading takes the last vertex. Texture
  coordinates are the exception: see 3D texturing.
- Window z becomes ``z * 0x3fffffff`` and 24-bit depth is that shifted right
  6, 16-bit depth that shifted right 14 then encoded by truncation, which are
  the driver's own clear values. A 16-bit fragment is compared with the stored
  word as a code. Test and write are independent mode bits; a depth test with
  no buffer of a known format passes and is logged once.
- A triangle with no area, a vertex whose w is not above zero or a
  coordinate beyond 32768 pixels, draws nothing. The model does not clip.
  Pixels left of x 0 or above y 0 or past 4095 are not drawn. The scissor box
  (maximum corner included) and the window clip rectangles apply to each
  pixel, and a flat host buffer is not cut by the window clip. The scissor is
  in the driver's own space, before the window origin: the box plus the origin
  is the screen rectangle (*inferred*; the first triangle of our first
  OpenGL test program under SGI's driver on Windows 2000 sends scissor (-1024,
  -1024) to (-705, -785), origin (1048, 1067) and window clip (24, 43) to
  (343, 282)).
- A point is the pixel its vertex rounds to. A line is one pixel wide with
  both end pixels, with colour and depth interpolated along the longer axis.
  Width above 1, anti-aliasing and line stipple are logged once and ignored.
- Colour is 8 bits a channel from ``trunc(255 * c + 0.5)`` worked out exactly
  in integers (0.7 is 178, not the 179 that f32 arithmetic gives), stored in
  the buffer's own layout: red in the top byte at 32 bits, 16-bit colour
  truncated to five bits a channel. A 3D draw into an 8-bit buffer is logged
  and not drawn.

Polygon stipple (mode bit 14) is not modelled: the model draws without it
and logs it once (``sgi-cobalt-engine: 3D polygon stipple is not modelled``).
Dither (mode bit 25) is described in :ref:`sgi-cobalt-dither`. Lighting, the
fragment stages and texturing have page sections of their own below.

Polygon offset
--------------

Register ``0x499``, header ``0x932ac040``, holds two floats. Word 1 is the
``glPolygonOffset`` factor as given. Word 2 is the units already multiplied by
the depth buffer's smallest step, 2^-16 for 16 bits and 2^-24 for 24 bits, in
window z from 0 to 1 (*software expectation*, SGI's OpenGL driver for Windows
NT 4.0 and Windows 2000, cobalt ``draw-and-buffers`` and ``packet-set``
at ``f2244916``). The driver rounds the product of the units and that step
once, to a single, and sends it only for a context with a hardware depth
buffer; ``glPolygonOffsetEXT`` sends its bias as word 2 as given (*software
expectation*, cobalt ``opengl-dither-4444-polygon-offset`` at ``3725c04``).
A default context sends both as 0 (*inferred*). The model stores both words as
sent, saves them with the context and keeps them in a snapshot.

The engine sees only mode word bit 28 and these two words (*inferred*). The
conditions under which the driver sets bit 28 are the driver's, not the
engine's: the depth test is on with a hardware depth buffer, the factor or
the units is not 0, any one of the three offset enables is on (so with only
the line enable on, filled triangles are offset, which GL does not do), and
every face drawn is filled. A triangle of any other polygon mode is offset by
the driver on the host and leaves bit 28 clear (*software expectation*). The
model tests bit 28 alone.

A triangle drawn with bit 28 set has ``o`` added to the window z of each
fragment before the depth is encoded, and the sum is clamped to 0 to 1
(*approximation*; the engine adding the factor times the larger depth slope
plus the units, as the driver's host path does, is *inferred*). In the model's
integers, with window z as ``z * 0x3fffffff``, the same for either winding:

.. code-block:: none

   F = trunc(factor * 65536), at most 2^36 either way, 0 for NaN
   U = trunc(units_word * 0x3fffffff), at most 0x3fffffff either way, 0 for NaN
   m = max(|dz/dx|, |dz/dy|)      per pixel, from the plane through the three
                                  vertex z, exactly, as a fraction
   o = trunc(F * m / 65536) + U,  at most 0x3fffffff either way
   z' = clamp(z + o, 0, 0x3fffffff)

Both conversions and the division truncate toward zero, as the model's vertex
z does. A units value of 1 is the depth step 2^-24 or 2^-16 times
``0x3fffffff`` and truncated: 63 for 24 bits and 16383 for 16 bits, so a unit
is just under one step of the stored depth (*approximation*). With bit
28 clear, or both words 0, no fragment changes. The offset is the same on the
CPU path and the GPU path: the CPU works out ``o`` once per triangle and the
kernel adds and clamps.

The slope measure (the larger partial derivative, not the root of the sum of
squares), per-triangle against per-fragment slope, the number format of the
sum (window float, 24-bit integer or the 16-bit code), its rounding, the
clamp, the sign when the viewport's depth scale is mirrored, and whether bit
28 changes points and lines are each *unknown*, and the model's choice for
each is an *approximation*. The model offsets neither points nor lines and
logs once that a point or line was drawn with bit 28 set.

The tests discriminate the model's formula, not the hardware's. They pin the
offset as an exact integer, and the stored 24-bit depth word as an exact value,
for a factor, units, negative values, NaN, values beyond the clamps, either
winding of the triangle and bit 28 clear. Scenes of triangles under a depth
test, where the offset decides which of two wins, are drawn on the CPU path and
the GPU path and must leave the same words. No reading fixes the unknowns.

.. _sgi-cobalt-dither:

Dither
------

Mode word bit 25 is ``GL_DITHER`` and nothing else, and SGI's OpenGL driver
sends it for every colour format it lists, with ``GL_DITHER`` on from the
context's first make-current validation (no creation-time path was found)
(*software expectation*, read from the shipped driver: cobalt
``draw-and-buffers`` at ``3a73e123`` and
``opengl-dither-4444-polygon-offset`` at ``3725c04``). No packet the driver
sends carries a pattern, seed or matrix (*software expectation*). The
generated register set grades the field itself *inferred*. SGI's Cobalt
graphics datasheet (page 2) lists "Dithering for 4-, 5-bit RGB components" and
the product guide (page 12) "Dithering for 4- and 5-bit RGB components"
(*established* as the documents' words). From these the engine dithers the
4-bit components of the 12-bit 4:4:4:4 format and the 5-bit components of the
15-bit 5:5:5 format and leaves the 8-bit components of the 32-bit format alone
(*inferred*: the lists name nothing wider).

The model dithers a 3D triangle, line or point drawn into a 16-bit colour
buffer when bit 25 is set (*approximation*), and nothing else. At 32 bits, in
an 8-bit index buffer, in a pixel transfer and with bit 25 clear the colour is
stored undithered. A host image uploaded to a texture level is drawn with mode
word ``0xc0000``, bit 25 clear, so it is never dithered whatever the context's
state (*software expectation*). A draw of pixels into a colour buffer keeps
the context's bit 25 (*software expectation*) and the model does not dither it
(*approximation*: what the engine does is *unknown*). A 3D draw into a 16-bit
buffer always stores the 5:5:5 layout, so no 4-bit component is dithered: the
model has no 4:4:4:4 colour buffer for 3D draws. A window has none either: the
display driver's plain format list offers only 8-bit index, 5:5:5 and 8:8:8:8
by desktop depth, so colour type 3 reaches a 3D draw only through a
single-buffered pbuffer of the extended list, which no shipped program creates
(*software expectation*; that its first draw selects type 3 is *inferred*). A
buffer's colour type 3 is 4:4:4:4 (*inferred*) and a pixel transfer stores
4-bit channels into it, but a 3D draw ignores the colour type and stores 5:5:5
(*approximation*); whether the engine stores 4:4:4:4 from a 3D draw into a
type 3 buffer is *unknown*. A dithered 3D draw into a buffer of colour type 3
is logged once as "dither into a 4:4:4:4 colour buffer" and drawn as 5:5:5.

The colour is worked on as the 8-bit channels the pipe holds, after the blend
and before the logic operation and the colour write mask. A logic operation
replaces a blend, so the order against the blend decides only whether the
blended colour or the fragment colour is dithered. The red, green and blue
channels each gain the threshold ``M[y & 3][x & 3] >> 1``, saturating at 255,
and the pixel then keeps the top five bits as always. ``x`` and ``y`` are the
pixel's coordinates in the colour buffer. ``M`` is the 4 by 4 Bayer matrix:

.. code-block:: none

    0  8  2 10
   12  4 14  6
    3 11  1  9
   15  7 13  5

A threshold is 0 to 7 of the 8 values one 5-bit step spans, so a channel moves
by at most one step. A value that is exact in five bits is not left alone: the
pipe holds it widened by bit replication (``v << 3 | v >> 2``), which has low
bits set from ``v`` = 4 up, so a channel of 5-bit value ``v`` from 4 to 30
moves at ``2 * floor(v / 4)`` of the 16 matrix positions, and only 0 to 3 and
31 never move. A flat 5-bit colour or a 15-bit texel drawn under the driver's
bit 25 therefore picks up one-step noise (*approximation*: whether the engine
leaves such a value alone is *unknown*). Alpha is not dithered and the 16-bit
pixel has no alpha. The CPU path and the kernels store the same words.

The matrix, the thresholds, which channels are dithered, the rounding, whether
the pattern depends on pixel position alone, and the order against blend,
logic operation and colour write mask are each *unknown*, and the model's
choice for each is an *approximation*. Pixels from the engine will not match
the hardware's, and nothing here can compare them without a capture. The
driver's own host path is no evidence: it turns bit 25 off for the spans it
draws and dithers on the CPU with a generic table of SGI's span code. A
published read-back of a gradient drawn into a 15-bit buffer on a real 320 or
540 would settle the matrix, the thresholds and the rounding, and the same
gradient under blend and under a logic operation would settle the order.

The tests discriminate the model's formula, not the hardware's. They pin the
stored word of a gradient at each of the 16 matrix positions, the absence of
any change at 32 bits and with bit 25 clear, the order against the logic
operation, dither under a colour mask, a colour test, a depth test and a
texture, points and lines, the note for a 4:4:4:4 buffer, and scenes, half of
them dithered, whose words the CPU path and the GPU path must match.

3D lighting
===========

A vertex gets its colour from the engine's own lighting, not from a colour
packet, when bit 23 of the lighting mode word (header ``0x05260020``) is set.
SGI's driver does that for up to four lights with colours in range and sends
the engine the lights, the materials and a normal with every vertex
(*software expectation*, cobalt ``opengl-triangle-path`` at ``7b06314``).

What the readings fix (*software expectation*):

- The mode word: bit 31 two-sided, bits 30:27 the enables of lights 3 to 0,
  bit 26 normalise, bit 25 specular, bit 24 specular-only (no driver sets it;
  the model logs it once and ignores it) and bit 23 lighting.
- The registers: the scene ambient colour, eight material blocks (emission,
  ambient, diffuse and specular, front and back; the specular block's fourth
  word is the shininess) and the current colour, in one run from header
  address ``0x029``. Each light has a vector block of six words (the unit
  vector to the light, then the half vector, in eye space), a colour block
  of nine (ambient, diffuse, specular) and a scalar, picked by the packet's
  instance field. A directional light is loaded once, every other light has
  its vector block sent again before each vertex. The scalar is 1.0 for a
  directional light and otherwise the attenuation with the host's spot table
  folded in, so the engine has no table of its own.
- A vertex's normal is the application's, in object space, in every
  draw-flags mode, and the driver sends the inverse transpose of the
  model-view matrix as the normal matrix. A vertex's colour slot, or the
  current colour, carries the host's contribution, already clamped.

What the model chooses, all *approximation* unless marked, in integers so
that the CPU and a later GPU kernel agree bit for bit. A float register word
becomes Q16 fixed point as ``floor(clamp(f, -256, 256) * 65536)`` (a NaN is
0), ``mul(a, b)`` is ``(a * b) >> 16``, and the sums need up to 70 bits:

- The eye normal is the normal matrix times the vertex normal, the matrix
  read row by row (``n[r]`` is the sum over ``c`` of ``m[3r + c] *
  normal[c]``, shifted right 16). That layout is *inferred*: the first face
  of the driver's lit cube, with the words read as rows, has an eye normal
  perpendicular to its edges for a projection of scale 2.41 on both axes (a
  45 degree field of view), and read as columns it needs a negative scale.
  With bit 26 the normal is scaled to unit length, ``n[r] * 65536 / isqrt(sum
  of squares)`` truncated towards zero, and is 0 if its length is.
- For each enabled light, ``ndl`` and ``ndh`` are the dot products of the
  normal with the unit and half vectors, shifted right 16 and floored at 0.
  The specular factor is ``ndh`` to the power of the shininess rounded to an
  integer from 0 to 128 (repeated squaring with ``mul``) when bit 25 is set
  and ``ndl`` is above 0, otherwise 0. Per channel the light adds ``mul(
  scalar, t)`` with ``t = mul(La, Ma) + mul(ndl, mul(Ld, Md)) + mul(spec,
  mul(Ls, Ms))``, where the scalar is at least 0.
- The colour is the emission plus ``mul(scene ambient, Ma)`` plus the sum of
  the lights plus the host colour, and the alpha is the diffuse alpha plus
  the host alpha. Each clamps to 0 to 1 and becomes a byte as ``(v * 255 +
  0x8000) >> 16``. The host colour is added before the clamp (*unknown* in
  the readings).
- With two-sided lighting each vertex is lit twice, with the front material
  and the normal, and with the back material and the reversed normal, and a
  triangle takes the colour of the side it faces (*unknown*: the readings
  name only the flag and the two material sets, and cobalt
  ``opengl-triangle-path`` says what the engine does with the second set
  is unknown; a buffer pair, not a face, is what "front and back" means in
  the driver's fill routine, cobalt commit ``8a82c9b``).
- A diffuse block sent with instance 1, which the driver does only for
  ``glColorMaterial`` of ambient and diffuse, also sets that side's ambient
  colour to its red, green and blue (*inferred*, cobalt ``7b06314``).

.. list-table::
   :header-rows: 1
   :widths: 40 14 46

   * - Behaviour
     - Rating
     - Test that fails if it changes
   * - Normal matrix read by rows
     - *inferred*
     - ``the_lit_cube_face_of_the_catalogue_takes_its_eye_normal_from_the_matrix``
   * - Q16 arithmetic, byte rounding, ambient, diffuse and specular terms
     - *approximation*
     - ``a_light_adds_ambient_diffuse_and_specular_terms`` and the cube face
       pin the bytes
   * - Specular exponent rounded to an integer, and no specular where the
       light is edge-on
     - *approximation*
     - ``the_specular_exponent_is_the_shininess_rounded_to_an_integer``
   * - Scalar on all three terms, negative scalar as 0
     - *approximation*
     - ``the_scalar_scales_the_light_and_a_negative_one_switches_it_off``
   * - Normalise only with bit 26
     - *approximation*
     - ``the_normal_is_scaled_to_unit_length_only_when_the_mode_word_says_so``
   * - Host colour added before the clamp
     - *unknown*
     - ``emission_the_host_colour_and_the_alpha_sum_reach_the_colour``; a lit
       scene with a host colour that pushes a channel past 1 under SGI's
       driver
   * - Two-sided: back material and reversed normal
     - *unknown*
     - ``two_sided_lighting_lights_a_back_facing_triangle_with_the_back_material``;
       a lit two-sided scene under SGI's driver, or the specification
   * - Instance 1 on a diffuse block sets the ambient colour
     - *inferred*
     - ``instance_one_on_the_diffuse_block_makes_the_ambient_follow_it``

3D fragment stages
==================

A fragment from a 3D triangle, line or point passes these stages in order,
which is GL's order and not the mode word's bit order (*approximation*): the
texture, the colour sum, fog, the alpha test, the stencil and depth tests and
the depth write, blend or logic operation, the colour mask, then the store.
Each stage is on when its pixel-pipe mode word bit is set.

The order shows only in the words a fragment stores and the faults the model
logs. The CPU path reads a fragment's depth word before sampling the texture
when the depth test is on, the stencil test is off and every texture level a
sample can read has a decoded copy, so no texel can fault, and it goes no
further when the depth test fails. A fragment dropped that way stores the same
words and logs the same faults as one that runs every stage, and the fragment
statistics count it as dropped by the depth test even when the alpha test
would also have rejected it. In which order the engine reads depth, texels
and the alpha channel is *unknown* (*approximation*, see the table below).

- Colour sum (bit 17). SGI's driver sends a secondary colour before each
  vertex (header ``0x190b1020``, three bytes in bits 31:8, red first) and
  sets this bit with lighting bit 25 clear, which is GL's separate specular
  colour: the engine adds the colour after texturing (*inferred*, cobalt
  ``opengl-triangle-path`` at ``7b06314``). The model interpolates it like
  the colour (flat shading takes the last vertex's) and adds it to red, green
  and blue, each saturating at 255, leaving alpha alone.
- Fog (bit 21). The driver sends GL's fog factor ``f`` as a byte before each
  vertex (header ``0x192b2020``; observed ``0xe6``, ``0x99`` and ``0x33`` for
  0.9, 0.6 and 0.2) and the fog colour as three bytes in bits
  31:8 (``0x922a4020``), so the engine blends towards the colour as GL does
  (*inferred*, cobalt ``opengl-depth-stencil-fog`` at ``aae42e1``). The
  model interpolates the value in screen space like the colour, even under
  flat shading, and blends red, green and blue as ``(F * c + (255 - F) * fog
  + 127) / 255``; alpha is not fogged (*approximation*). Open question: the
  cobalt readings give the byte as ``trunc(255 * f)``, which is ``0xe5`` for
  0.9, but ``0xe6`` was captured for a linear fog of start 2 and end 12 on a
  quad at z of -3 (``f`` 0.9), so the driver's rounding on that path is
  *unknown*. The model takes the byte as sent and does not compute it.
- Alpha test (bit 22). Header ``0x924a5040``: word 1 holds the channel
  enables in bits 31:28 (the OpenGL driver sends 8, the alpha byte, the
  low byte of the colour) and the comparison in bits 27:25 as the depth test
  numbers it, word 2 the reference (*inferred*, cobalt ``packet-set``).
  The test compares the fogged, summed fragment colour's enabled bytes with
  the reference, and a fragment that fails touches neither depth nor colour.
- Stencil (bit 31). Header ``0x938af040``: word 1 holds the reference in
  bits 7:0, the read mask in 15:8, the function in 19:16 (numbered as the
  depth test is) and the operations in 23:20 (stencil fails), 27:24 (stencil
  passes, depth fails) and 31:28 (both pass); word 2 holds the write mask in
  its low byte. The operations are keep 0, zero 1, replace 2 (with the
  reference), increment 3 and decrement 4 (both stopping at 255 and 0) and
  invert 5. The stored byte is the top byte of a 24-bit depth word, whose low
  three bytes are the depth (*software expectation*, cobalt
  ``opengl-depth-stencil-fog`` at ``aae42e1``; the codes *inferred*). The
  test is ``reference & mask`` against ``stored & mask``; a fragment it
  rejects, or that fails the depth test, changes the stencil byte only, in
  the bits the write mask names, and draws no colour. A 16-bit depth buffer
  has no stencil byte in any reading, so the test is skipped there and logged
  once (*unknown*). The stencil test runs before the depth test, as in GL
  (*approximation*).
- Blend (bit 23), which a pixel transfer takes too: a screen copy of the
  display driver, as the line and triangle transfers do. Header
  ``0x928a7040``: word 1 holds the destination factor in bits 31:28, the
  source factor in 27:24 and the equation in 23:20, word 2 the constant colour
  with red in 31:24 and alpha in 7:0. Equations are add 0,
  minimum 1, maximum 2, subtract 3 and reverse subtract 4; factors are zero 0,
  one 1, the other operand's colour 2 and its complement 3 (the destination's
  for the source factor, the source's for the destination factor), source
  alpha 4 and 5, destination alpha 6 and 7, constant colour 8 and 9, constant
  alpha 10 and 11, and for the source only 12, alpha saturate (*inferred*:
  the codes are the driver's, cobalt ``draw-and-buffers`` at ``8a82c9b``,
  and they match CRIME's bit for bit). The model blends 8-bit channels, rounds
  each product ``c * f / 255`` to the nearest byte and saturates the sum; the
  minimum and maximum ignore the factors; a code outside the tables is a
  factor of 1 or an addition and is logged once (*approximation*). The
  destination of a 16-bit buffer is its five-bit channels widened by bit
  replication, with an alpha of 255, since the driver replaces destination
  alpha factors when a buffer has none.
- Logic operation (bit 24). Header ``0x92ca9020``, the operation in bits
  31:28 as the 2D path numbers it, applied to the whole pixel word including
  alpha at 32 bits. It replaces a blend when both bits are set, as the driver
  never sets both (*inferred*).
- Colour mask (bit 26). Header ``0x92eaa020``, a 32-bit mask with red in the
  top byte; a pixel bit where the mask is clear keeps the buffer's value. At
  16 bits the mask is read in the buffer's layout through the top five bits of
  each channel (*inferred*), so bit 0, the alpha bit of a 5551 pixel, is never
  in it: a masked 16-bit store, a transfer's too, always keeps the buffer's
  bit 0 (*approximation*). A mask of zero is mode bit 27, which discards
  colour and is separate.

.. list-table::
   :header-rows: 1
   :widths: 40 14 46

   * - Behaviour
     - Rating
     - Test that fails if it changes
   * - Fog value is GL's fog factor scaled to 0 to 255 (255 is no fog) and
       blends by the formula above, rounding to the nearest byte, after the sum
     - *approximation*
     - ``fog_blends_the_fog_colour_by_the_interpolated_value``,
       ``the_secondary_colour_is_added_after_the_colour_and_saturates``
   * - Colour sum saturating per channel, alpha untouched, interpolated with
       the colour; the driver's separate specular is this sum after lighting
       with its specular bit clear
     - *approximation*
     - ``the_secondary_colour_is_added_after_the_colour_and_saturates``,
       ``separate_specular_adds_the_hosts_secondary_colour_after_the_lighting``
   * - Alpha test after fog and before depth
     - *approximation*
     - ``the_alpha_test_runs_after_fog``,
       ``a_fragment_the_alpha_test_rejects_writes_neither_depth_nor_colour``
   * - Alpha test comparison codes
     - *inferred*
     - ``the_alpha_test_compares_the_fragments_alpha_with_the_reference``
   * - Stencil codes, the three operation paths, read and write masks, and
       the stencil test before the depth test
     - *inferred*
     - ``the_stencil_test_compares_the_masked_reference_with_the_stored_byte``,
       ``each_stencil_operation_runs_on_its_own_path``,
       ``the_stencil_write_mask_limits_the_bits_an_operation_changes``
   * - Stencil with a 16-bit depth buffer
     - *unknown*
     - ``a_stencil_test_alone_leaves_depth_alone_and_without_24_bits_is_logged``;
       a pixel format that offers stencil with 16-bit depth, or the
       specification
   * - Blend factor and equation codes
     - *inferred*
     - ``blend_source_factors_scale_the_source_alone``,
       ``blend_destination_factors_scale_the_destination_alone``,
       ``blend_equations_combine_the_scaled_colours_and_saturate``
   * - Blend arithmetic: 8-bit channels, nearest rounding, saturation, after
       fog and the depth test; a 16-bit destination widened and opaque
     - *approximation*
     - ``a_translucent_fogged_fragment_blends_over_the_buffer``,
       ``blending_into_a_16_bit_buffer_sees_an_opaque_destination``,
       ``the_blend_words_constant_colour_is_a_factor``
   * - Logic operation replaces a blend; colour mask polarity and 16-bit
       layout
     - *inferred*
     - ``a_logic_operation_combines_the_pixels_and_replaces_a_blend``,
       ``the_colour_mask_keeps_the_buffer_bits_it_clears``

Occlusion verdict
=================

The only occlusion query the OpenGL driver (5.2.4, NT 4.0 and Windows 2000)
exposes is the instruments extension with its depth-pass instrument. Start
sends the depth-test word (``0x936ae020``) with bits 28:27 both set, an
update while the measurement runs sends bit 27 alone, and Stop sends both
clear; a clear sends both clear too. Stop and Read close the open node with
the sync flag alone (no interrupt flag, no wait, no restart), and when the
ring returns to that node, three closes later in a ring of four, the driver
reads its first dword once and stores bit 31 as 0 or 1 in the
application's buffer. A poll with nothing retired sends a padding node to
keep the ring moving. No counter, register or interrupt is read
(*software expectation* for the driver, from the cobalt repository's
``software/windows/opengl-occlusion-instruments.md`` at ``d6fa0ad``).

What the engine does is *inferred* from how the driver uses the bits. The
model keeps one latch. A depth-test word with bit 28 set clears it. A
fragment that gets through every test of a triangle, line or point while bit
27 is set sets it; turning bit 27 off does not clear it, so a measurement
that spans several nodes, depth-word updates and a Stop keeps what it found.
When a node whose link word has the sync flag retires, the engine stores
the node's first dword with the owner bit clear and bit 31 equal to the
latch in one 32-bit store, after the node's own fragments and every earlier
node's are in memory. The store has to be one: the driver tests bit 0 and
then reads the dword once, so a bit 31 written after the owner clear would be
lost (*software expectation*). Bit 31 is also the top bit of the next
position in the link word; the engine has the next position by then and the
driver writes a fresh link word before it reuses the node (*inferred*). Nodes
without the sync flag get the owner clear alone. The latch is part of the
engine's saved state; a context dump image does not carry it, and a restore
that replays a depth word with bit 28 set clears it.

A constant bit 31 of 0 satisfies every caller the drivers have, so the
latch is a fidelity choice, not a requirement. These parts of it are
*approximation* or *unknown*:

- Which fragments count. The model counts a fragment of a triangle, line or
  point that passes the scissor and window clip, the alpha test, the stencil
  test and the depth test, and counts a fragment when the depth test is off.
  Pixel transfers do not count. Whether the hardware counts after the alpha
  or stencil tests, whether early rejection counts, and whether the depth
  test has to be enabled are *unknown* (*approximation*).
- Whether a bit 28 write clears the latch at the packet or at the node's end,
  and whether publishing clears it: the model clears it at the packet and
  does not clear it on publish, so a second Read with no drawing between
  returns the same bit (*unknown*).
- Whether the engine writes bit 31 of nodes without the sync flag, or for
  link flags beyond sync alone, and whether it stores 0 there when no
  measurement ran (*unknown*). The model stores it on every node with the
  sync flag, the texture-table node and the display driver's fence nodes
  (sync with an interrupt flag) among them, where no reader is known.
- Whether the saved context carries the latch (*unknown*).

Each is settled by a run of an application that uses the extension against
a known scene on the real board (one fragment that fails only the alpha,
stencil or scissor test, a second Read, a context switch mid-measurement),
or by the specification of the depth-pass instrument, which no document held
gives. The GPU back end reports no per-fragment result, so with ``x-gpu=gpu`` a
3D triangle drawn while bit 27 is set stops the device, naming it (see Device
fault); the CPU engines count it as above.

3D texturing
============

A 3D primitive with mode bit 18 set and bit 19 clear is textured. The texture
packet (header ``0x93cc0080``) and the environment packet (``0x91ea2040``) say
how, and the fragment colour goes through the environment function before the
colour sum. The words are the driver's (*software expectation*, cobalt
``textures`` at ``ba21e08``): the first has the linear bit in 31, the type
in 30:27, the depth in 26:25 and the descriptor id of level 0 in 24:19; the
second the minification filter in 31:29 (nearest, linear, then nearest or
linear from the nearest level, and from two levels), the magnification filter
in 28, the T and S wrap modes in 27:26 and 25:24 (repeat 0, clamp to the
border colour 1, clamp to the edge 2) and the log2 of the level-0 height and
width in 23:20 and 19:16; the third the highest level in 31:28, the lowest in
27:24 and the fraction bits of the level of detail in 23:21; the fourth the
border colour, red in the top byte, which the driver sends when either axis is
a clamp to the border and otherwise leaves as whatever its stack held.
The words of the catalogue's textured quad, ``0x24600000 0x30660000 0x600000``,
are a 64 by 64 type 4 level at descriptor 12 with linear filters, and
``0x00660000`` for nearest. The environment word has the function in 31:29
(modulate 0, decal 1, blend 2, replace 3, add 4) and the base format in 28:25
(RGB 0, RGBA 1, luminance 2, alpha 3, intensity 4, luminance-alpha 5), the
second word the environment colour. The base format, not the type, says whether
a texel has alpha: RGB and luminance take 255, alpha takes colour 0. What the
engine does with the words is *inferred* where the pages say and *unknown*
elsewhere, and everything below is the model's own reference arithmetic,
integers only, so that a back end on another processor agrees (*approximation*).

- A vertex's s and t are the two texture words of its packet, or the current
  texture coordinate (``0x0cc``) when it has none; r and q are not used. Its
  w is the clip w under draw flags ``10`` and ``11`` and 1 in window mode. The
  vertex keeps ``q = round(2^28 / w)``, at least 1 and at most 2^36, and
  ``s`` and ``t`` rounded to Q16 within 2^30.
- A pixel's position in Q16 texels of level 0 is
  ``floor(sum(wt * q * (s << mapw)) / sum(wt * q))`` over the vertices, ``wt``
  being the exact edge weights: perspective-correct. A point and a line use
  the same sum with their own weights and always the magnification filter on
  the lowest level (word 3, bits 27:24).
- The level of detail is ``256 * log2(rho)`` less 4096, rounded down, with
  ``rho`` the largest of the four texel steps of the position one pixel along
  x and along y, in Q16. It is worked out only when the filters differ with the
  footprint. A level of detail of 0 or less, or no step, magnifies. Otherwise
  it keeps the fraction bits of the third word (*inferred*: the field's meaning
  rests on its name, and the nearest-level filters' rounding is *unknown*, see
  the model limits), is clamped to the lowest and highest level, and picks the
  minification filter's level: the nearest
  integer for the one-level filters, and for the two-level ones the level
  below and the one above, blended by the fraction in eighths of 256, rounded
  half up. Magnification and the filters without mipmaps use the lowest
  level, which the driver sets to 0 for the filters without mipmaps (cobalt
  ``textures`` shows it forcing both level limits to 0 there, which it
  would not need to do if the engine ignored them: *inferred*). What the
  engine samples when magnifying a mip mapped texture whose lowest level is
  above 0 is *unknown*.
- Level k, of ``max(1, size >> k)`` texels a side, is in descriptor
  ``id + min(k, kc)``, with ``kc`` the levels whose longer side is 32 or more.
  A level from ``kc`` on, 16 texels or less on a side, shares that descriptor's
  128-byte rows from row ``32 - 2 * longer side``, so 16, 8, 4, 2 and 1 start
  at rows 0, 16, 24, 28 and 30 (*inferred*, cobalt ``opengl-texture-levels``
  at ``aae42e1``: the driver builds consecutive descriptors and fills the tile
  at those rows, and no reading shows the engine's rule). A texel is at
  ``x * bytes`` of its row, in the tiles of the descriptor (*approximation*:
  the order inside a tile is *unknown*).
- The nearest filter takes the texel of ``u >> 16``. The linear filter takes
  the four texels around ``u - 0.5`` with 8-bit weights (the fraction's top
  byte) and sums them as ``(sum + 32768) >> 16`` a channel. Repeat takes the
  coordinate modulo the size and clamp to the edge the nearest texel. Clamp
  to the border colour is described under Texture borders below.
- Texture borders. The driver gives the engine the interior of a bordered
  texture: it takes twice the border from both sizes before it sizes, tiles
  or allocates a level and before it writes the log2 fields, and no packet
  or descriptor carries a border width (*software expectation*, cobalt
  ``opengl-texture-borders`` at ``694204d``). The model therefore adds a
  border to no address, and a level's size, tiles and log2 fields are the
  interior's (*inferred* for the engine). The border the driver can ask for
  is a colour, word 4. The driver builds and sends it when either axis is a
  clamp to the border (code 1, GL_CLAMP), whatever the other axis's code is;
  when neither is, the word holds uninitialised stack bytes (*software
  expectation*). The driver refuses GL_CLAMP_TO_BORDER, so code 1 is the only
  way to ask for a border (*software expectation*). The sampler returns that
  colour and never border texels (*inferred*: nothing else reaches the
  engine). The model:

  - takes the wrap code of each axis alone, S from bits 25:24 and T from bits
    27:26, so that one axis may repeat while the other clamps to the border
    or the edge. A texel with either coordinate outside its level under
    code 1 is the border colour, whatever the other axis's code is
    (*approximation*: the order the engine tests the axes in is *unknown*,
    and the model's result does not depend on it);
  - reads word 4 only when an axis has code 1 and takes it as zero otherwise,
    so a draw with codes 0 and 2 is the same whatever the word holds
    (*approximation*: whether the engine reads the word under other codes
    is *unknown*);
  - uses one colour for every level, tested against the size of the level
    sampled (*approximation*);
  - gives the colour the base format's alpha and colour rules of a texel, so
    that an RGB texture's border is opaque and an alpha texture's has colour
    0 (*approximation*; *unknown* whether the engine does);
  - treats the linear filter's four texels one by one, so that near an edge
    the border colour blends with the edge texel by the same weights as two
    texels (*approximation*; what the engine blends at an edge is *unknown*).

  Where the extra texels of a bordered upload land is *unknown*: the driver
  describes the host image to its store routines with the border included
  and sizes the level without it, and where the rows are converted for the
  engine is not known to the model. The model has no border to put them in;
  the transfer packets place the rows they say.
- Types 2 to 8 are texels as the pixel transfers read them (see Pixel
  transfers); any other type, a filter code above 5, wrap code 3, a base
  format above 5 or decal on luminance, alpha, intensity or luminance-alpha
  (which GL leaves undefined) logs once and draws untextured. The texel is
  classed first, and the functions work on bytes with a product rounded to the
  nearest byte as the blend does (``(a * b + 127) / 255``). Modulate
  multiplies colour and alpha. Decal replaces the colour of an RGB texel and
  mixes by the texel's alpha for RGBA. Blend mixes the fragment towards the
  environment colour by the texel (``(f * (255 - t) + c * t + 127) / 255``)
  and multiplies the alpha, or for intensity mixes it. Replace takes the
  texel, keeping the fragment's alpha for RGB and luminance. Add sums the
  colour, saturating, and multiplies the alpha; the environment colour the
  driver sends with it is not used (*unknown*). Open question: the driver
  masks that colour by base format for Add (cobalt ``textures``), which
  suggests the engine uses it; the model's behaviour is unchanged. An alpha
  texel leaves the fragment's colour alone.

The CPU path samples from a decoded copy of each level it reads. A copy is
compared with the guest's bytes at the first use of each engine call (a
register write, a poll, an aperture access or the walk a start begins) and goes
stale at once when the engine itself stores to one of its pages, so a draw into
the texture it samples sees its own earlier pixels. A store by a guest CPU or a
device while a call runs shows to sampling from the next call
(*approximation*). A level of more than 1048576 texels is read texel by texel,
with the same result, and the copies hold at most 192 MB of host memory, raw
and decoded together, before they start over. They are not part of the
migration stream.

Reset and migration
===================

Reset clears the engine and drops the interrupt line, and revives an engine
that stopped on an internal error, except after a fault of a tile thread or
the GPU back end (see the device fault). The migration stream holds every
register, both tables and the vertices of a primitive in progress, and the
window parameters, as one blob the engine writes and reads. The shell waits for
the engine's thread to finish what is queued before it resets, stops the guest
or saves, so a stream never holds a half-run node. The
stream is version 1: the shell's own layout, with the engine's state version
(6) beside the blob. An engine state of another version is refused.

Where the engine lives
======================

The engine is the Rust crate ``rust/sgi-cobalt``, behind the ``BoardEngine``
interface of ``rust/sgi-engine`` and built into ``libsgi_gpu.a`` with the other
board engines. The device ``sgi-cobalt-engine`` in ``hw/i386/sgi`` is a C shell
over that library. It owns the six sysbus regions, the interrupt line, reset
and the migration stream; the crate owns everything behind the window,
including the trace. The engine always runs on a command processor thread of
its own, off the vCPU and the big lock (see :ref:`sgi-visws-cobalt-processor`):
a register write is queued and returns. The thread reaches guest memory through
the ``dma-memory`` link without the big lock: RAM only, borrowed as host memory
for the length of an access, with the pages written marked dirty when it ends
and its 2 and 4 byte accesses ordered, so a driver polling a node's owner bit
sees the node's drawing first. A node or buffer in MMIO or unmapped space is a
guest error and not a bus access (*approximation*).

The interrupt line. The shell sets the line to the Cobalt chip with
``qemu_set_irq`` from its pump, under the big lock. Under KVM with an in-kernel
interrupt controller, and when the ``cobalt`` link names the chip (the machine
sets it unless the I/O trace is on, which must see every line change), the
processor's thread sets the line itself and the chip sends the message from
there. ``qemu_set_irq`` needs the big lock and the thread cannot take it: a
caller that holds the lock may be waiting for the thread (a settle, a save, a
traced aperture access) and would never finish. The chip keeps the engine's
entry (state, routing, mask, spacing) under a lock of its own that both sides
take, so the rules of the chip's interrupt controller (:doc:`cobalt`) hold on
either path. A rise that the spacing holds back is left to the pump, which arms
the chip's timer: the thread posts the event as before. Every set reads the
cause and enable word after taking one gate, so the last set is the last read
whichever thread made it, and the line the guest sees ends equal to
``cause & enable != 0`` (a ``loom`` model in ``rust/sgi-pipeline-loom``, with
the declined set as its second case and a set that reads before the gate as the
case that fails). The shell's pump sets the line through the same gate.
``x-direct-irq=off``, TCG and the I/O trace deliver every set from the pump's
bottom half, but through the same lock and gate: only the thread's own send is
skipped. What the direct set saves has not been measured.

``x-gpu`` is ``off`` (the default, the CPU rasteriser) or ``gpu``, which adds
the GPU back end below. There is no inline engine to choose, and no
property that turns the processor or the RAM-backed pool window off. A machine
with a trace file does not get the RAM-backed pool window (see
:ref:`sgi-visws-cobalt-ram-window`).

The CPU's accesses to the packet pool through its two windows do not wait
for the thread: the shell reaches the pool as RAM, beside a walk, through a
copy of the pool's descriptor and table that the engine keeps current. A
driver that polls a node's owner bit reads the node as the engine's until the
walk hands it back, and spins meanwhile. That the engine runs beside the CPU
is *inferred*: every wait on the owner bit in the 5.2.4 drivers is an
unbounded spin with no count, stall call or timeout (NT 4.0 ``sgcomp.sys`` at
``0x17318``, ``sgcodd.dll`` at ``0x2b357``, ``sgcoicd.dll`` at ``0x6901a99a``;
Windows 2000 ``sgcomp.sys`` at ``0x16b3e``, ``sgcodd.dll`` at ``0x2c801``,
``sgcoicd.dll`` at ``0x6901bccf``; *software expectation*), and the only
bounded waits are the I2C ones, 200 ms. How long a node stays owned is
*unknown*. The order of a CPU store against the walk's read of the same bytes
is the host's, with no bus arbitration (*approximation*). A driver that writes
a node's body before its owner word, and leaves a node the engine owns alone,
never sees the order; one that wrote the owner word first would see the walk
run a half-written body. The crate's tests pin this: one holds the thread in a
walk and shows the CPU's pool access return; one fills nodes through the
window beside the walk and compares memory and cause with the inline engine,
and its control writes the owner word first and must differ. The thread's
2 and 4 byte accesses are ordered, but the drivers poll with 1 byte reads,
which are plain, so the shell puts a release fence before and an acquire fence
after each CPU pool access (untested on a weak-memory host). Each pass of a
driver's spin is a pool read that takes the big lock, so a vCPU waiting on a
long walk costs host CPU time and does not idle; the lock is not yielded
between reads. With a trace file the pool accesses wait for the thread, so the
trace keeps the order of the guest's accesses.

The shell serves a CPU access to the pool window itself. It asks the engine
where the pool byte lives, then reads or writes that guest memory through the
machine's DMA address space, as a device's DMA would; a store marks its page
dirty and drops translated code over it. An access the pool's table does not
back, any access with a trace file, and any while the engine is quiesced for a
save, a load or a reset, or has faulted, goes to the engine and is answered as
the section on buffers says. Under TCG a CPU store to the pool window is
posted: it completes in place and does not end the translation block, because
it changes no memory map, reads no CPU state and raises no interrupt. Loads
are not posted, so a driver's poll of an owner bit still ends its block. The
flush view, whose store can start a walk, and the front, overlay and overlay
back windows are not posted, and with instruction counting every access ends
its block. The CPU
therefore sees its own stores to the pool at once and in program order, as for
RAM (*approximation*: the model treats the window as a view of the pool's
memory, as above, and whether the hardware posts such a store is *unknown*).

The CPU's accesses to the three buffer windows do not wait for the thread either
(but see lazy write-back below): they reach the buffer's memory as it stands
through the same copy of the descriptors and table, which the shell updates on
the CPU's own table and descriptor writes before the processor applies them, so
a window access after a table write goes through the new entry. That needs no
wait because the contract puts every CPU access to a render target behind a
finish or sync node (*software expectation*, the completion points of the 5.2.4
ICD and miniport); a guest that reads a buffer while a draw it has not waited
for runs sees the memory as it stands (*approximation*). With a trace file a
window access waits for the thread, so the trace keeps the order of the guest's
accesses. The shell waits for the thread when the guest stops, on reset, before
the engine's state is saved or loaded, and for the GPU back end's test hooks.
The screen dump does not wait: Arsenic reads guest RAM while the thread may
still draw, so a dump taken during a frame may show part of it
(*approximation*). With the CPU rasteriser it first waits for the processor
when a queued job still has pixels to store, as a window access does (see the
command processor below), so the frame it reads is not torn by draws whose
completion the guest has already seen.

The thread never asks QEMU which RAM the CPU wrote. A GPU back end that holds
copies of RAM pages reads the guest's copy of every page a batch needs and
compares it with what it holds (see the GPU back end below), so a CPU store, a
device's DMA and a migration load all reach it the same way, and nothing in a
register access takes the big lock down. The engine therefore works with more
than one vCPU and with KVM (``x-gpu`` ``off`` and ``gpu`` with two vCPUs under
KVM's default dirty tracking drew the TCG frames; the dirty ring was not run).

A machine with the Visual
Workstation therefore needs ``libsgi_gpu.a``, which meson builds only with
cargo and rustc 1.95 or newer: configure refuses the machine without it.

.. _sgi-visws-cobalt-ram-window:

Pool window as RAM
==================

A CPU access to the pool window that the device serves (from guest memory
directly, as above) costs a VM exit under KVM, so a driver's stores to a node,
its polls of the node's owner bit and its doorbell would each cost one. On a
machine with no trace file, whatever its vCPU count, the window's tiles are
therefore mapped as RAM that aliases the guest memory the pool's translation
names. The map follows every change of the pool's descriptor and table, and a
tile the table does not back stays a bus access. The node view is then plain
memory: the CPU's stores and polls reach the node without the device
(*approximation*: the order of a store against the engine's read is the host's,
as above). The flush view at ``0xc0000000`` is mapped over the same tiles, so
the driver's link-word store is a plain store too and rings no doorbell: the
command processor finds it by reading the link word of the node a parked
engine waits at (*approximation*: the hardware's look is *unknown*). A tile the
table does not back stays a bus access in both views, and a link store there
rings the doorbell as before. The map does not apply to the front, overlay and
overlay back windows, whose accesses stay as described above; the host no
longer queues their stores, so each reaches the engine as it is made.

With a trace file the pool window stays a bus access, because a trace holds
every store, which RAM does not show it. There is no property to choose either
way, and the machine does not say which it got.

With more than one vCPU the same map and the same doorbell serve every
processor. A vCPU's node stores are plain memory and its owner-bit store
reaches the device under the big lock, so rings from two processors are taken
one after the other and the engine reads a node after the ring that announces
it (*approximation*: the order of a store against the engine's read is the
host's, as above). Which vCPU rang is not recorded: the engine looks at its own
place in the chain. Whether the drivers ring from two processors at once is
*unknown*.

That the drivers write a node's body through the node view, poll its owner bit
there, and set the owner bit with a 4-byte store of the link word through the
flush view is a *software expectation* of the 5.2.4 drivers (OpenGL driver
``0x6901e566``, miniport ``0x28f16``); the bit is set after the node's other
stores in every doorbell of a 2,603-doorbell Quake II log of the model, on one
processor (*inferred*). Which block decodes the flush view, and whether the
hardware reads the node at the store or later, are *unknown*; a bus capture of
the two windows would settle them.

Tile-parallel drawing
---------------------

``x-render-threads`` is the number of host threads that draw a node's
primitives, from ``0`` to ``8``, and ``4`` by default. ``x-gpu=gpu`` draws on the GPU back end and never on the
pool. Otherwise every primitive the CPU rasteriser draws is a job of the pool:
3D triangles, points and lines, 2D points, lines, spans and the solid and
stippled fills, and clears. With ``0``
the pool has no thread: the thread that walks runs the tiles itself whenever it
waits for the pool or settles it, through the code the threaded setting runs, so
the settings differ only in who runs a tile. The crate's inline engine draws
each primitive itself, one at a time, which is the reference the others are
held to.

A job is plain data: the primitive's vertices, the box of pixels it can write,
and the number of an entry of the pool's state table. An entry is a copy of the
engine's registers, made once for a run of primitives drawn under the same
registers, and a new copy that equals the last (in every register a draw reads)
is not made. The entry also holds the decoded copies of the levels the state
samples, taken when the entry is made, so a guest store to a texture after the
job is queued does not change what it draws. An entry is not rewritten while a
queued job names it. The pool holds at most 4,095 jobs and 8 million pixels of
box area at once, and the thread that walks waits, running tiles, when either
is full.

A tile of 64 by 64 pixels has one owner, which draws the jobs that reach it in
the order the packets gave them, each held to the tile. Every pixel then sees
the writes the one-thread engine would give it, in the same order, so the
pixels and depth words are the same whatever the number of threads.

A job waits for the pool to drain first when it reads or writes pages that a
pending job writes or reads through another layout (a layout is the
descriptor's tile table slots and geometry and the bytes of a pixel), or when
its texture reads pages a pending job writes. A pending job reads a texture's
pages only for a level its entry holds no decoded copy of, so a store to a
texture that queued jobs sample from their copies does not wait for them. A
barrier job is not queued: the
thread that walks drains the pool, so every job before it has retired, and then
draws it whole. The barriers are the primitives that read memory that is not
the pixel they write (screen copies, stretches, glyphs and pixel transfers), a
clear of a buffer the state does not name as its colour or depth buffer, a 2D
draw or clear that reaches past the buffer's tiles (it gives up at the first
row the buffer does not hold, which a tile's share would not), any draw whose
buffer is flat, a 3D draw whose colour and depth buffers share pages through
two layouts, and one whose texture reads pages it writes. A barrier stalls the
walk and the pool and never the vCPU. A pixel transfer line is the exception:
where the pages it can store to and read (from its two ends, at most 64 rows
each) meet no page a queued job stores to, and none it stores to is one a
queued job reads, the walk draws it at once beside the queued jobs, since no
byte it touches is one of theirs. A texture upload's rows therefore do not wait
for the triangles before them. A line whose pages are not known that way, or
meet the queued jobs', is a barrier. A counted primitive (the depth word's
occlusion count is on) is queued like any other: each tile records whether a
fragment passed, and the latch takes the passes of the jobs before a marker
when the marker completes (the next depth word that touches the count drains
first, so the latch is never cleared under a pass not yet taken). Under the
command processor the pool is not drained at a finish or sync node or at the
end of a call: those complete at once or when retirement reaches the jobs they
wait for, as the next section says. The walk drains the pool only for a
barrier, for a clash of pages, for a
depth word that touches the count while a counted job is queued, for a ring
that comes round to a node whose hand-back is still waiting, and at reset and
before a save. The inline engine, which the crate's tests use as the reference
and the device no longer starts, drains at a finish or sync node, at the end of
each register write or look and before a save. The pages the threads wrote are
reported dirty at each completion and again as runs when the pool is idle,
which is when the spans are given back, so every page is reported at least once
after its last store. A thread that panics faults the engine like a failed GPU
back end. A page a job writes marks any decoded texture copy read from it stale
when the job is queued, and the first use in each call compares the guest's
bytes again.

How the real engine orders the pixels it draws in parallel, and when a draw is
complete to the bus, are *unknown*; a capture of the engine's result for
overlapping blended triangles, and of the time its owner bit or stop interrupt
follows the last of them, on a physical Visual Workstation would settle them.
The model keeps the order of the packets for every pixel, the same as the
one-thread engine, and completes a call when the pool has drained: each an
*approximation*. Its limit is a guest that depends on another order of
overlapping triangles that no depth test separates, or on a draw still
unfinished when the engine reports idle; the model would draw it differently.
The crate's tests pin the model's order against the one-thread engine, on random
frames at 1, 3 and 8 threads and on the whole suite drawn through the pool,
which says nothing about the hardware's.

.. _sgi-visws-cobalt-processor:

Command processor
-----------------

One command processor thread owns the engine: the schedule, the registers, the
walk and the tile pool. The vCPU side only queues and reads. The rules are
written on the primitives of the other boards' engines: the register-write ring
of ``rust/sgi-odyssey`` (``GFifo``, mounted into the crate), the shared tile
pool and the shell's RAM borrows.

The vCPU side. A register write goes into the ring as an (offset, value)
pair and the write returns; a write of the cause register clears its bits
at once and a write of the enable register takes effect at once, both also
queued so the processor's copy and the trace stay in order. A 4-byte store of
a node's link word with the owner bit set, through the flush view, reaches the
node's memory like any other store and then sets the doorbell: one word
holding the latest store's position, which the processor takes and clears. A
doorbell wakes a parked engine, which looks again at its own node; it does not
force a walk and it can never fill, so the store never waits. The ring holds
4,095 writes; only when that many are queued does a write wait for the
processor (back-pressure). That a store may wake a waiting engine is a legal
strengthening of a look (*inferred*; the contract for the completion points
allows it).

A register read never waits. Cause and enable read the values above. The
execution, scissor, chain, texture and context-dump registers read the status
published at the last retirement, a set of words written under a sequence
counter so a reader never sees half of one update. The walk does not publish:
the words are those a marker carried when it completed, or the walk's own once
every job and marker has retired. The tables and the register file
read the last value the CPU wrote or a table-load packet set; a CPU access
through a window finds its tile in that table with no lock, each entry one
atomic word that the CPU writes by half and the processor publishes whole. That the
miniport reads ``0x10000``, ``0x185c0``, ``0x185c8`` and ``0x185d0`` only after
the stop interrupt, which the processor raises after it publishes, is a
*software expectation* of the 5.2.4 miniport; a read before it can see an
older value (*approximation*; a driver that polls one of them while the engine
runs would show it, and a bus capture of such a read would settle what the
hardware returns).

The shell serves every read from a page of RAM that holds, word for word, what
the read above returns, and the vCPU side and the processor store into it
whenever they change a value: under KVM a read is then no exit, where each
read used to cost one. A write still reaches the device. No register in the
window changes when it is read, so none has to stay on the bus
(*approximation*: no model register clears or counts on a read, and whether a
hardware register does is *unknown*; no driver reads one for that). A read of
8, 16 or 64 bits returns the bytes of the words it covers, where a bus access of
those widths was refused; the drivers read 32 bits (*approximation*). The page
is not migrated: reset, a load and a fault rebuild it from the engine, and an
engine that has faulted reads all ones on the page as before. A read no longer
runs the shell's pump, so the tile map, and the interrupt line where the
processor does not set it itself, follow the processor's notify and the next
write, and not the next read.

The processor. It applies the queued writes in order: a start word walks, a
kick of a parked engine looks again, a kick of a stopped engine does nothing, a
context dump saves the registers as they stand when it is applied, and writes
them and sets bit 31 of the cause register once every earlier draw has retired. The timed look at a parked engine that a trace file keeps (the miniport's
restart tick is a start-word write and arrives the same way) is a queued entry
too, so it runs in order with the writes. The walk follows the links in link
order whatever order the driver rang the nodes in, which for a chain is tail
first. At an owned node it copies the node's command bytes (the header's unit
count gives their length, at most 16,352 bytes), decodes them, hands each
triangle to the pool, and clears the owner bit with one 4-byte release store
of the link word right after the decode, so a driver that rewrites a node the
moment it reads the bit clear cannot change what is drawn (*software
expectation*: the Windows 2000 and NT 4.0 OpenGL and display drivers reuse a
node on the clear bit). The walk is the only thing that clears a bit, and it
clears only the node it is at, so a clear bit always has its draws queued or
done: an engine that stops or parks has left no node cleared and undrawn. At an
unowned link the engine parks without advancing and looks again on a start
word, a kick, a doorbell or the timed look (*approximation*: what the hardware
does there is *unknown*; see the queue section).

Finish and sync nodes are markers in the job stream. When the walk reaches
one it queues the marker behind the jobs already queued, with the engine's
registers as they then stand and the guest address of the node's link word, and
goes on: a finish node ends the walk, a sync node does not. The processor does
not wait for the pool. It polls the jobs' counts, which the tile threads
decrement and never notify, and retires jobs in order behind a tail. A marker
completes, in stream order, once the tail reaches the jobs it waits for, and
those are only the jobs whose pixels the CPU could see unfinished once it has
the node: a job that stores to a page the pool window maps as RAM (which the
CPU reads with no window access to catch), a job that samples a texture level
the engine keeps no decoded copy of (the guest may rewrite those texels once it
has the node), and, for a sync node, the counted jobs its verdict waits for.
Every other queued job's pages are in the record the GPU back end's lazy
write-back uses (:ref:`sgi-visws-cobalt-gpu`), from the moment the job is
queued until the pool next goes idle. A CPU access through a buffer window, or
a CPU write of a table entry or descriptor 0, that touches such a page waits
until the processor has drawn everything queued, as there, and a table-load
packet that points the pool window at such a page, or rewrites descriptor 0,
drains the pool first. The contract puts
every CPU access to a render target behind a finish or sync node and the
drivers reach tile memory through the windows (*software expectation*, as for
the GPU back end), so a guest that keeps to it reads the drawn pixels.
Completing before the drawing is the *approximation*: a read by any other path
(a debugger or a monitor command) can see a frame part drawn,
and a tile thread that panics after a completion faults the engine with that
completion already out. A tile job does not otherwise fail once queued: it
stores only to RAM the pool has mapped, or notes a pixel it cannot reach. The
completion clears the
owner bit, for a sync node with the occlusion verdict in bit 31 in the same
store; a finish node also sets the cause bit. The verdict is the latch with the
passes of every job before the marker, and none after it. A completion reports
the pages the threads wrote before it; then the processor publishes the status
the marker carried and sets the cause bits after, and the interrupt line follows
the cause and enable words, so a guest that takes the interrupt reads the new
status and memory. Under KVM with an in-kernel interrupt controller the
processor sets the line itself (below); otherwise it posts an event and the
shell's bottom half sets it. The
shell's pump re-arms the notify with an exchange on its flag before it asks
whether the processor has settled, and the processor's wake is an exchange on
the same flag, so a pump that finds work pending always has a notify still to
come; a plain store there lost it on a model of the two (a ``loom`` model in
``rust/sgi-pipeline-loom``, no hardware fact). The
idle stop of a kick at an unowned link and the context dump are markers too. The
processor does not park while a marker or a job is in flight. A node that
carries no marker is handed back as soon as it is decoded when no marker is
waiting, and behind the waiting markers when one is, so the guest sees nodes
clear in stream order. The drivers take a later node's clear to mean that the
earlier ones are done and rewrite them, so a clear that jumped a waiting marker
would let the marker's later clear land on a rewritten node. When the walk
comes round to a node whose hand-back is waiting it waits for that completion,
since the owner bit would read as a new node. The ordering chain is: a tile thread's stores,
then its release decrement of the job's count; the processor's acquire load
that reads zero, then its release store of the owner word; the guest's load of
the owner word. That the hardware clears the bit when it has read the node is
*inferred*; that it does so before the drawing ends is *unknown*. The model
lets the processor run ahead of the drawing (*approximation*): a CPU read of
memory a queued draw will write, other than through a window, sees the old
pixels until the pool has drawn it, which the contract never does. A ``loom``
model in ``rust/sgi-pipeline-loom`` checks the record's order: the mark is set
before the completion is published and cleared only after the processor has
acquired the job's count, so a guest that has the node and finds the page
unmarked, or waits for the settle, reads the job's pixel; setting the mark
after the completion, or clearing it before the job retires, fails the model.

With the GPU back end the readback plays the pool's part. Finish and sync
nodes, the idle stop and the context dump are markers behind the readback
ticket of the batch that holds their pixels. At the end of a walk the
processor closes the batch without waiting for it: the copies of the
stored-to pages are queued behind the batch as a ticket, and a later poll
writes the ticket back once the GPU has finished it, oldest first, and then
completes the markers it covers. A page that two tickets store to is written
back against what the older ticket wrote, so a byte the newer batch restores
stays restored. A plain node is handed back when its batch is submitted or
sealed, since the batch has copied every page it reads by then and a plain node
promises no pixels. A batch that holds a pixel transfer is the exception: its
nodes are markers, because the guest may read the transfer's destination once
it has them. A sync node's occlusion verdict is taken when the node is walked.
A CPU draw, a scan-out compose and a settle of the processor still wait for the
GPU and write every dirty page back, since the pixels of plain nodes stay in
the pool until a marker or one of those asks for them. When the ring comes
round to a node whose marker waits for its readback, the processor blocks on
the oldest ticket's submission instead of polling the device.

When the processor has nothing to walk it goes idle until the guest restarts
the engine, spinning for as long as the last idle spell took (50 us to 1 ms)
before it sleeps, and for 50 us after an idle spell over 1 ms, so a guest that
stops using the engine does not keep a core busy. A guest's turn between two
stops is a few hundred microseconds, so the spin spares most wakes. While the
processor waits for the pool to retire the jobs before a stop or a hand-back,
it runs a ready tile itself and yields only when none is ready; a tile a held
worker owns stays that worker's. The two rules change only how long the host
waits, not what the guest sees.

Concurrency checks. The orderings above are the host's, not the hardware's, and
the page keeps what was checked apart from what is argued. Checked, with
``loom`` models in ``rust/sgi-pipeline-loom`` that copy the operations and
orderings of the code and of the shared primitives (they mount the register
ring, the doorbell and the idle sleep themselves): the register ring and the
full ring, the coalescing doorbell, the processor's sleep and wake, the
retirement chain (a tile thread's stores and damage mark, its release count,
the processor's acquire of the count, the tail, the owner clear by an atomic
AND or the sync node's whole-word store, and a guest that reads the owner word:
every pixel is visible when the owner bit reads clear), the stale record behind
a completion that did not wait for its draw, a two-slot ring reused
by a third job, a producer that runs tiles while it waits, and the pump's
notify against the processor's wake, and the interrupt word against the
guest, the processor and the pump setting the line. Argued, not checked: the
tile queue's hand-off between a producer and the worker that owns a tile, which is a
store-then-load pattern that ``loom`` cannot order (it treats sequentially
consistent operations as acquire-release), so its model clears the flag with an
exchange and the sequentially consistent form is argued from the C11 model;
the models are copies, so a change to the real code that the copy does not
follow goes unseen. Not run: a weakly ordered host (AArch64 hardware or an
emulator of one), a litmus tool, ThreadSanitizer and Miri (the stable
toolchain has neither). The litmus files are kept with the evidence. The one
reordering an x86 host allows is a store after a later load, which is why the
pump's re-arm is an exchange. Locks on the data path: the pool's counted locks
(its log, skip and fault mutexes and its table lock) were taken zero times over
the Quake II trace (1,579,241 jobs) and the two Windows NT 4.0 traces, at no
tile thread and at four. The count does not cover everything. The park's wake
takes a mutex when it finds the processor asleep, as a register write does, and
so does the tile pool's wake of a sleeping worker. The outbox (interrupts and
events), the call slot, the fault text and the scanout plane's word list also
remain. None is taken while a pixel is drawn or a job retired.

Faults. A panic on the processor or in a tile thread, or a GPU failure, sets
one fault flag and posts a device fault; the shell stops the machine for it; the
processor publishes no completion after it and drops what is queued
(*approximation*, as the section on the device fault). Nodes handed back before
the fault have their draws done, except those whose completion did not wait for
them (above).

Memory a node names by address, such as a texture or a host vertex buffer, is
read when the triangle is drawn, not when the node is copied; a node's vertex
data is in its copy. That the drivers never write texture or buffer memory with
the CPU while a draw that names it is unfinished is a *software expectation* of
the ICD's completion points, and the model has no guard for a breach
(*inferred*; a driver or test that rewrites such a page after the node's bit
clears and before its draw would show it).

The engine reaches guest memory as RAM only, with a trace file too: a node or
buffer in MMIO or unmapped space is a guest error and not a bus access
(*approximation*). Whether the hardware reads nodes or buffers from a device's
registers is *unknown*; a driver that places one there, or a bus capture of an
engine read of such an address, would settle it.

Reset discards the queued writes, the doorbell and the markers, lets the pool
finish what it holds without completing anything, and resets the registers. A save and a migration wait until the
processor has done everything queued, so the saved state carries no queue and
its version is the engine's ordinary one. With a trace file the processor
writes the trace, and the pool window stays a bus access so the trace holds
every store.

The test-only string property ``x-ram-window-stats`` only reports counters; no
property switches the pool window as RAM. It gives, in its four engine fields,
the doorbells set, the doorbells the processor took (fewer when they
coalesced), the writes that waited for a full ring, and the times the
processor parked; then the doorbell stores that reached the device
(``trapped``, none for a node in a mapped tile), the tile maps, and the register reads that reached the device
(``reg-reads``, none while the page serves them), and how many windows
queue the CPU's stores (``coalesced``, none: a store reaches the engine as it
is made). The test-only string
property ``x-settle`` waits until the processor has done everything queued and reads ``idle``,
``faulted`` or ``busy``; the qtests use it because a register read does not
wait.

.. _sgi-visws-cobalt-gpu:

GPU back end
============

The crate's ``gpu`` feature (off by default, so a build without it has no wgpu)
adds a back end that draws 3D triangles, pixel transfers, clears, 2D points, lines, spans,
rectangle and fan fills and textured rectangles with compute kernels on ``sgi-gpu-core`` and stores the same words as the CPU reference
above (*approximation*, as the reference itself is). Every scene and random
case gave the same words on the two adapters tested, llvmpipe and an RTX 4090;
the arithmetic is integer only, so other adapters are expected to
agree (*inferred*). Guest
RAM stays the truth. The GPU holds a pool of 4 KB guest pages for the colour
and depth buffers a batch draws into and for the texture levels and transfer
sources it reads, and a table from page frame to pool slot (page frames below
4 GB).

The engine records each triangle the kernels support into a batch instead of
rasterising it. The set-up that decides what is drawn (cull, winding, back
colours, the 1/64 snap, the polygon offset of the triangle) is the CPU's.
The kernels do the rest per pixel in integers: the top-left rule on exact
64-bit edge functions, the weights, the scissor, the window clip and, in the
order of the fragment stages above, the colour sum, fog, the alpha test, the
triangle's offset added to z, the stencil and depth tests in both depth
formats, blend or logic operation, the colour mask and the colour store at 16
or 32 bits. A batch closes for one of the reasons below, and a close submits
it to the GPU. Only a close that the engine makes because something needs the
pixels (the first two reasons) waits for the GPU. It copies back every page the
batches in flight may have stored to, in one submission, and writes the pages
the kernels did store to into guest RAM; until then the pixels are in the pool
and guest RAM holds the old ones. Any other close leaves the batch running
while the next one records. Up to four batches are in flight, and a fifth
waits for the oldest. A page that several batches stored to is copied back,
compared and written once. The reasons are:

- at the end of every node walk, or when the render queue runs empty, before
  the engine hands back the nodes whose pixels the batch drew (a node is held
  until then, and a ring that comes round to a held node closes the batch
  first), and before an interrupt cause is posted; the compose for scan-out
  closes it the same way. With the lazy write-back below a stop or the end of
  a walk does not close the batch: it stays open, and the reasons that follow
  close it;
- before the CPU reads or writes the buffers through a window;
- when a primitive draws into other colour or depth buffers than the batch's;
- when a table entry or descriptor that a buffer or a pixel transfer of the
  batch reads is rewritten, when it holds 4096 primitives or 256 distinct
  states, or when its pages would not fit the pool;
- when a primitive reads pages (a texture level, a transfer's source) that
  the batch has stored to, or stores to pages the batch has read, because
  the tiles of a batch run in parallel and only a tile's own primitives are
  ordered.

A texture is the exception to the table rule. A driver binds the next texture
by rewriting a descriptor and the table entries of the texture window, and
such a rewrite does not close a batch that only a texture read. When the next
textured primitive finds a descriptor or table entry that the batch holds with
another value, the kernels read the texture through a copy of its descriptors
and table entries, which the batch keeps in spare ones past the guest's, and
the same texture seen again finds its copy. A buffer or pixel transfer that
would change what such an entry holds, or a batch with no spare room, closes
it as the table rule says. The words stored are those the CPU reference
stores for the same rebinding: the crate's texture tests draw a scene that
rebinds one texture after another on both and compare every word and log line,
on llvmpipe.

Dither and polygon stipple do not stop the device. The kernels
dither as the CPU reference does, and draw without polygon stipple, as the CPU
reference does, with the engine adding the CPU's note once (*approximation*).

Clears run on the GPU. A clear is drawn as words: its buffer is read with
4-byte pixels, a 32-byte column is eight words, and a word takes the bytes of
the value that the column's byte mask names (the mask bit of byte *b* is
``b % 32``, the value repeats every 4 bytes) and keeps the others, so a full
mask stores without reading. A clear's rows and columns are recorded as one
primitive and ordered with the triangles of the batch by tile, like any other.
The kernels store what the CPU reference stores for every pinned scene and for
150 random clears over noise, on the three tiled buffers, on llvmpipe. A clear whose descriptor the engine cannot decode, or whose
columns or rows reach past the 4096 by 4096 grid the batch bins (a word
column of 4095, 16 KB of a row), is not a CPU draw: the first logs the guest
error and draws nothing, as the reference does, and the second is a device
fault naming the clear (see Device fault). A clear that reaches memory its
descriptor and tables do not back stores every word that is backed and logs one
guest error for the batch, where the reference stops at the first row it
cannot reach (*approximation*: the stores of the rows after it differ;
``a_clear_past_the_tiles_stores_what_is_backed`` pins the difference).

2D points, lines, spans and rectangle fills (a quad whose vertices are the corners of a
rectangle, without the texture mode) run on the GPU. The set-up that decides what is
drawn (the pixel a vertex rounds to, the origin, the open end of a horizontal
line, the foreground and background as pixels of the buffer, the window
clip) is the CPU's; the kernel takes each pixel of the primitive's box and
decides whether it is on it. A line's pixel is the one the integer error
walk of the reference reaches: along the longer axis, step *k* is *k* pixels
from the start, and the other axis has moved by *k* times the shorter delta
over the longer, rounded half up. That is exact on 32 bits for the lines the
kernel takes, and the line stipple index is *k*. A fill's pixel is drawn once
for each valid window rectangle that holds it, as the reference fills each
rectangle's part in turn, so a logic operation that undoes itself does so;
a point or line pixel is drawn once if any rectangle holds it, and a flat
buffer has no window clip. A pixel is combined with the pixel there by the
logic operation if one is on, and stored at the buffer's own width, so 8, 16
and 32-bit buffers and flat buffers draw. A span of two rows, or a textured
one, draws nothing and the engine notes it once, as the reference does; a
draw buffer the engine cannot decode logs the reference's guest error. A
line longer than 32768 pixels, any of these reaching past the 4096 by 4096
grid the batch bins, and a draw into a flat buffer past byte 2048 of a row
(where two pixels are one word of a later row, which no lane owns), is a device fault naming it (see Device fault), not a CPU
draw. Pixels no table backs store nothing and log once for the batch, where
the reference stops at the first row it cannot reach (*approximation*, as for
a clear; ``a_fill_and_a_line_past_the_tiles_store_what_is_backed`` pins the
difference for a fill and a line). The kernels store what the reference stores for 300 random scenes
of points, lines, strips and spans in 8, 16 and 32-bit buffers under random
stipples, logic operations, window clips and origins, on llvmpipe.

With ``x-gpu=gpu`` the Cobalt engine draws nothing on the CPU, whatever the size of the draw or
the state it is drawn under. The engine's CPU draw is not reachable in this mode. The counter
``cpu_routed`` in the statistics and the qtests is a guard on that, not a measurement: it stays
0, and a draw that reached the CPU would stop the device. A primitive the kernels do not take is a
device fault (see Device fault), not a fall-back. The scan-out is the Arsenic display back end's, and
in this mode the GPU composes it too, for every viewer (see Scan-out on the GPU below): the CPU's
compose of the plane does not run. ``cpu-scanout-reads`` in the statistics counts the guest RAM
reads a CPU compose of the display makes with the GPU set, whichever code makes them; it stays 0.

What the CPU reference notes or logs, the back end does too. Where the reference then draws,
so does the back end; where it logs and draws nothing, so does the back end, with the same note
or log. A guest that asks for one of these states gets the reference's picture and an
information line, not a fault. Each is an *approximation* of a board that does what the guest
asked: the reference's own degraded draw stands in for it. The evidence is the reference
(``draw3d::Target::new``, ``draw::textured``, ``draw::quad`` and ``xfer::Xfer::new`` in the
crate), the same words and notes on every pinned and random scene, and the pinning test named here:

- a texture state the sampler cannot use is drawn untextured
  (``a_texture_state_the_sampler_cannot_use_draws_untextured_as_the_cpu_does``);
- a stencil test with no 24-bit depth buffer is dropped, and a depth or stencil test with no
  buffer to hold it is dropped, with the reference's note (``random_full_scenes_match_the_cpu``);
- a blend code beyond the tables is read as one and add (the pin "blend codes beyond the
  tables");
- a depth, stencil or fog test beside a transfer, and a colour matrix with clamp words, are
  noted and ignored (``a_transfer_the_cpu_notes_is_noted_the_same_and_drawn_or_not_as_it_is``);
- a 3D draw into an 8-bit buffer draws nothing (the pin "3D draw into an 8-bit buffer");
- a transfer whose texture format is not modelled, a transfer line over 8192 pixels, a transfer
  triangle over 4096 and a quad that is not a rectangle draw nothing
  (``random_transfers_match_the_cpu``, ``a_quad_that_is_not_a_rectangle_is_noted_and_draws_nothing``).

The reference logs the texture-format note on every textured quad and the back end once.

The faults name what the kernels leave out:

- a 3D point or line; a 3D triangle drawn under an occlusion count (a batch has no per-triangle
  verdict); a flat (linear) colour buffer, or a depth buffer whose descriptor has the flat page
  type, under a 3D triangle; a textured draw with no colour or depth buffer;
- a texture whose levels are flat (linear) runs of rows, whose descriptors the engine cannot
  decode, or whose levels need more pages than the pool holds; a draw that needs more pages than
  the pool holds; a page frame above 4 GB; a batch that cannot hold the primitive;
- a transfer into a flat buffer that reaches past pixel 4095, or a transfer triangle of a doubled
  area over 2^34;
- a textured rectangle whose texel does not step by a whole number along each axis (a
  stretch), one over 16384 pixels across, a 2D draw reaching past the 4096 by 4096 grid, a line
  over 32768 pixels, and a draw into a flat buffer past byte 2048 of a row;
- a primitive that reads bytes it also stores to, other than the copies below: a texture that is
  the buffer drawn into, a copy onto itself whose source is above or left of its pixel (the
  reference's walk reads what it has stored, which parallel tiles do not keep), or one with a
  stretch.

``every_refusal_stops_the_device_naming_its_reason`` and the tests it sits with build a draw for
each reason that the engine can reach and assert the message; the reasons it does not (a batch
that cannot hold a primitive, a descriptor the engine cannot decode, a transfer reaching past the
grid) are guards.

A copy whose source shares pages with its destination but no byte with it is drawn: the batch
compares the physical byte runs of both. A textured rectangle copied onto itself with a
whole-number step of one is drawn in bands as tall (or, on one row, as wide) as its offset, from
the side the source is on, each in a batch after the one before, which is what the reference's
read-every-texel-first copy makes of it. A pixel transfer onto itself with a constant offset from
pixel to texel and the source below (or, on one row, right of) the pixel is drawn the same way.

Triangles of a doubled area from 2^34 (about 4 million pixels) draw: their depth weights times a
30-bit depth go through 128-bit products (the colour, fog and texture weights already fit).
A fan fill (a fan of four vertices that is not a rectangle) draws the pixels the reference's
centre test of its two triangles names. A textured rectangle (screen copy, pattern fill, glyph)
draws with the colour key, blend, logic operation and window clips of the reference; the
reference's own texel column and row of every pixel are computed on the CPU and checked to be a
whole-number step along each axis (wrapped for a pattern), and the kernel walks that step. The
kernels store what the reference stores for 300 random rectangle scenes in 8, 16 and 32-bit
buffers from tiled and flat sources, for the 300 random 2D scenes (which include fans), for the
pinned scenes and for the three recorded traces, whose memory digests equal the CPU engine's
on llvmpipe and the RTX 4090.

Lit triangles do draw on the GPU: lighting is part of the CPU's vertex stage,
so the kernels see only the colours.

The fragment stages use no floating point. The CPU's blend, fog and colour sum
are integer formulas (the fog value is the byte the driver sent, interpolated
like a colour), so the kernel's are the same formulas on 32-bit integers
(``shaders/frag.wgsl``), and nothing in them depends on how an adapter rounds.
A fragment the alpha test rejects stores neither depth nor colour, and the
kernel drops it before it reads the depth word. The CPU may read the word
first, which no stored word or logged fault shows. The secondary colour and
fog bytes travel in the per-triangle record, and each stage's state in the
per-state record, zero where the stage is off so a stale register does not make
a new state.

Every batch reads the guest's copy of each page it needs and compares it with
the pool's: the pool keeps a 64-bit hash of what each slot holds, and a page
whose guest copy still hashes the same is not uploaded again. Nothing tells
the pool which pages the CPU, a device or a state load changed, so none can be
missed, and a store that lands while the batch reads is seen by the next one.
Hashing a page costs about 0.3 microseconds (measured: the hash alone, of a
page held in cache, on the development host; the hashing counter of
``x-gpu-phases`` holds more, so reads higher), paid for each page of a batch
whether or not it changed, besides the copy of the page out of guest RAM. The
page's words go into four independent lanes, which are then folded together. A
change to a single 64-bit word always changes the hash (each word is mixed into
its lane by a bijection, and the fold is a bijection of each lane); two pages
that differ in several words could collide with probability about
2\ :sup:`-64` (*approximation*), which would leave the old pixels in the pool
until the next change.

Only the bytes the kernels changed go back to the guest. The pool keeps the
guest's copy of each page the batches store to, as the first of them read it,
and merges the kernels' page into guest RAM, so no byte a kernel left as it was
read is written and a CPU store to other bytes of the page while the batches run
stays, as a device's DMA to part of a page would. A store to the very bytes a
kernel draws is the engine's, as the later write (*approximation*: the order of
a CPU store against a draw to the same word is *unknown* for the hardware). Where
the host lends its RAM the merge is one pass over the page's 8-byte words: a
word whose bytes all changed is stored whole, any other by an atomic
compare-and-swap of its changed bytes, so a guest store to the word's other
bytes at the same moment is not lost, and the page is marked dirty once.
Elsewhere (a bus path, an unaligned span) the runs of changed bytes are found
and each is its own copy, up to 2048 a page. The crate's span tests pin both:
the merge stores only the changed bytes and keeps a guest store between two
changed ones, and agrees with writing the runs. A page that the guest changed
after a batch read it, and that a later batch needs, is not loaded over the
pixels: the pages of the batches in flight are written back first, and the
later batch then reads the guest's page. A reset or a state load drops the
batches in flight without writing their pages back. A failure of the device is
a device fault (see Device fault below).

A draw into pixels the guest's tables do not back is logged once a batch
rather than once a triangle. Two buffers that share pages, or a draw whose
pixels two triangles of a batch reach through different table entries of one
page, are not modelled.

Texture sampling and pixel transfers divide integers exactly, so no result
depends on how an adapter rounds a float. The CPU reference works them in 128-bit
integers: the perspective position of a pixel is the floor of
``sum(w * q * s) / sum(w * q)`` over the vertices, with exact edge weights
``w``, 1/w in Q28 ``q`` and coordinates in Q16, and the level of detail is
``256 * log2`` of the largest of four such positions' differences, by repeated
squaring of the top 64 bits. The kernels (``shaders/big.wgsl``) do the same
sums and the same floor division on 128 bits held as four words, including the
weights of the steps along x and y that the level of detail uses. The division
subtracts rounds of a 20-bit digit taken from a float estimate of the quotient
kept below it, then finishes by shift and subtract on what is left. The float
picks how many rounds run and the integer remainder alone decides the result;
the pixel-transfer kernel (``shaders/xfer.wgsl``) calls the same division, so
transfers use it too. That the estimate cannot change a result is a property of
our own kernel, tested and not proved: a differential test outside the crate
ran about eight million divisions against i128, each with four to twelve
estimates from nothing to far too large, on llvmpipe and an RTX 4090. There is
no reciprocal to prove equal to a correctly rounded division: both sides
divide integers exactly. The cargo tests compare
the kernel's division, product, logarithm and perspective position with i128 on
random inputs of every bit length and on the edge cases, and the division with
an estimate of nothing, one that overshoots and one that undershoots (run on
llvmpipe and an RTX 4090). The floats in the path are the
conversion of a vertex's w, s and t to ``q``, ``s`` and ``t``, which the back
end does in the same Rust code as the reference (``tex.rs``) before the kernel
sees integers, and the quotient estimates, which cannot change a result.

A textured triangle samples before anything else tests the pixel, so a texel
no page backs drops the pixel and is logged once a batch like any draw outside
the tiles. The CPU drops a depth-failed fragment before sampling only where no
texel it could read can fault, so the two leave the same words and notes. The
pages of every level the sampler can reach (levels ``lowest`` to ``highest``,
in the descriptors and from the rows the Texturing section gives) are loaded
with the batch, and the descriptors are sent decoded in the board buffer.

A flat buffer's row is 2048 bytes apart, and a pixel at or past byte 2048 of
its row, as a window blit of 640 pixels at 32 bits sends, lands on the memory
of a later row (*inferred*; the driver is read to split a host offset that
way). The CPU draws it there and notes it once. The kernel does the same for a
flat source texel and a flat destination pixel, with the same note: tiles run
in parallel, so the batch bins such a pixel where its memory is, ``2048 / bpp``
pixels left and a row down for each band, and the lane that owns the word draws
every pixel of the primitive that lands on it in the CPU's order (a triangle's
rows from the top, a line from its first pixel). A pixel of a row that the next
row's pixels overwrite is therefore overwritten, and a blend reads the word the
earlier pixel stored. The note is the CPU's: a destination pixel notes when it
passes the colour test, the kernel reports it in bit 1 of its flag word, and the
engine logs it when the batch has run; a source texel notes when it is read,
before the window clip, so a line's reads are checked when the line is recorded
(the kernel never sees its pixels outside the scissor). The log line therefore
appears when the batch closes rather than during the packet, never in a
different place for a source read (*approximation*). Seven pinning scenes in
``src/tests/gpu_scenes.rs`` and 200 random scenes fix this, on the software
adapter and on an RTX 4090.

A transfer's line or triangle becomes one primitive. A line takes the inverse
of the CPU's walk, the step ``k`` of ``x0 + (x1 - x0) * k / n`` that a pixel is,
which is unique along the longer axis; a triangle takes the same exact weights
as a 3D one. The source texel is the CPU's Q16 expression, floored on 128 bits,
and the pixel then meets the colour test, blend, logic operation and colour
mask of ``Target::pixel`` at 8, 16 or 32 bits. A transfer into a flat host
buffer marks the page of each store dirty, since its 8 by 8 pixel tile spans
four pages.

The engine hands a transfer's line or triangle to the back end through
``Gpu3d::xfer_line`` and ``Gpu3d::xfer_triangle`` and keeps the batch open. One
the kernels do not take is a device fault.

Scan-out on the GPU
-------------------

With ``x-gpu=gpu`` and a display, the engine composes Arsenic's plane
(:ref:`sgi-visws-arsenic-scan-out`) on the GPU, from the frame buffer's pages
in the pool, for every viewer. A viewer that imports GPU images is lent the
buffer the compose draws into, and nothing is copied to the CPU. The console, a
screendump and a viewer that reads shared memory need the picture in host
memory: the same compose is drawn into a buffer of the engine's, read back, and
the display back end keeps the words as its frame. The pixels are the GPU's and
only the copy is the host's. The display back end has no asynchronous update,
so it waits for the compose and the read with the main loop lock held, for
every console update and sample: bounded by the GPU wait of 10 minutes, after
which the machine stops with the fault named. A compose and read of 1280 by
1024 took 2.6 to 3.8 ms on llvmpipe and on the RTX 4090, against 1.9 to 2.2 ms
for the CPU's compose of the same plane (measured idle, with no console
attached): the GPU's compose is not faster than the CPU's at this size. The
CPU's compose of the plane is the reference the tests compare with, and what
``x-gpu=off`` shows: the GPU's frame equals it word for word (*approximation*,
as the reference is). In ``x-gpu=gpu`` the CPU does not compose the plane for
any viewer, and no state of the plane is left to it.

The Arsenic device keeps its registers and says what they describe: the size,
the pixel format, linear or tiled, the pitch the width rule gives, the address
of the frame buffer or tile list, the cursor, and the four colour tables as the
gamma and colour maps make them. The engine reads the frame buffer from the
pool, or the tile list from guest RAM and each tile it names, brings the pages
that changed since the last frame into the pool (read and compared as a batch's
are, after closing the open batch and writing its pixels back), and a kernel draws
each pixel: its bytes, the table lookup for the format, then the cursor, which
bypasses the tables. Arsenic's arithmetic is not copied: the engine crate's
tests compile the Arsenic crate's own ``Scanout::compose`` and compare, on the
PROM's console, every pitch rule at 8, 16 and 32 bits, tiled planes with the
tile list swapped by its pointer and by rewriting it, and random planes with
random tables and cursors. The pool follows a swap or a store by a page
found changed by its hash and uploaded again; a page found unchanged is not.

The compose is checked into a frame that is not lent, on any adapter. The lend
itself, a dma-buf frame to a viewer, needs an adapter that exports memory and
has not been run (*unknown*).

A plane whose pages do not all fit the pool is drawn in strips of lines: the
engine loads the pages a strip reads, a kernel pass draws the strip into its
place in the destination, and the next strip's pages take the pool's slots. A
strip is at most 4096 lines, and a multiple of the lines that put the next
strip at an offset the adapter can bind. A tiled plane's strip reads its tile
rows' lists from guest RAM. The device stops, naming it, only where the least
strip that can start there alone needs more pages than the pool holds
(``a scan-out strip of 4 lines that reads 274 pages, more than the pool's
64``); see Device fault. The least strip is the lines that put the next at an
aligned offset, up to 64 for an odd width, so a pool of 64 pages stops on a
plane 4095 pixels wide. The pool of 16384 pages a machine has stops on none
the display back end can describe: 64 lines of a plane 4096 pixels wide at 32
bits are 256 pages. A plane taller than 4096 lines is more than one strip,
and one wider than 4096 pixels is one pass, which the kernel draws as it does
any width the adapter dispatches. The display back end draws no plane over 4096
pixels in either direction in any mode (it shows the "Mode not set" screen,
:ref:`sgi-visws-arsenic-scan-out`), so the engine's tests reach those sizes and
a guest does not.

A line the plane reads that is not RAM is zero, and so is a page frame at 4 GB
or above, which the CPU finds no RAM at on this machine: one message of the
reference's, ``scan-out of 0x... is not RAM``, is logged for the first, with the
address of the CPU's first failed read: a linear line's start, a tile list's
address, or the 512-byte piece of a tile. As the CPU does, a linear line is zero if any of it is not RAM, a tiled line is zero
if its tile row's list is not, and a tile that is not RAM is zero in the line
that is otherwise drawn. The pool holds whole pages, so RAM that ends inside a
page is not RAM to the GPU where the CPU would read the bytes before the end,
and a row of a frame buffer that straddles two RAM regions is a bus failure to
the CPU and black where the pool reads each page and the GPU shows it. Neither
is tested, and neither can happen on a Visual Workstation, whose RAM is a
multiple of 128 MiB (*unknown*).

The engine's tests equal the CPU's compose word for word on planes of 4100 by 6,
24 by 4200, 4104 by 4101 (linear) and 130 by 4200 and 640 by 4097 (tiled),
composed by blocks the Arsenic crate draws and stitched; on every format and
both layouts at 600 lines with a pool of 64 pages, the least the engine takes;
and on random planes with that pool. A kernel change that a plane in one pass
would not show (the strip's first line, the lines that read as zero) is caught by
them.

A compose that fails the device, or whose strip the pool cannot hold, stops the
machine as a failed batch does (see Device fault): the engine's message is
reported once, naming the adapter and the scan-out compose, and the display
back end does not draw the plane on the CPU in its place. A readback the engine
cannot queue stops the machine with ``sgi-arsenic: the GPU did not compose the
plane; stopping the machine (restart with x-gpu=off)``, said once however many
updates follow. A lent frame the engine
returns no picture for without a failure (the frame is of another size than the
plane, which a mode change makes) is not drawn, and the viewer is lent the new
size at the next sample. Once the GPU has been released the machine is stopped,
and the display shows the last frame it read.

Choosing the back end
---------------------

``x-gpu=gpu`` starts the back end on the process-wide device of
``libsgi_gpu.a``, as the other boards' ``x-gpu`` does. Only a hardware adapter
is taken: an adapter that runs on the host CPU (lavapipe, SwiftShader, WARP) is
refused, because the GPU path on it is slower than ``x-gpu=off``. The refusal
names ``x-gpu=off`` and ``SGI_GPU=software``, the one setting that opens a
software adapter instead (and only that one); it is what the qtest uses. Any
other value of ``SGI_GPU`` but ``off`` is an error. The machine refuses to
start, saying why, rather than draw on the CPU, when ``SGI_GPU=off`` is set,
when no adapter opens or the only one is software, or when the library was
built without the crate's ``gpu`` feature (``sgi_cobalt_new`` refuses a GPU
request there).
``libsgi_gpu.a`` builds the crate with that feature, so no configure option or
second build directory is needed; the crate's own default build still has no
wgpu. ``SGI_GPU=software cargo test --features gpu`` in ``rust/sgi-cobalt`` runs
the back end's tests on lavapipe and skips without an adapter unless
``COBALT_REQUIRE_GPU=1``.

Lazy write-back
---------------

With ``x-gpu=gpu`` a finish or sync node, an idle stop and a context dump
complete when the batch that holds their pixels has been submitted or sealed,
not when its readback has landed. There is no eager mode to choose. The pages
the kernels stored to stay newer in the pool than in guest RAM, and are written
back when something looks at them:

* a CPU access through a buffer window (ids 2, 5 and 6), read or write, to a
  frame the GPU holds newer settles the processor first, and the settle waits
  for the write-back even when the processor is idle; a CPU write of a table
  entry that points the pool window at such frames, or of descriptor 0, does
  the same, and so does a table-load packet that does either. The pool window
  shows 16 MB of tiles from the first slot of descriptor 0, so a table write
  for any other slot does not write back; the buffer windows settle those
  frames when accessed. A reader of a render-target page that goes by plain RAM
  or DMA, not through a window, and whose slot is outside the pool window can
  see old pixels until the next settle or the age bound below (*approximation*;
  the guest paths that do this are *unknown*);
* a stop, save, reset or scan-out compose writes back every page;
* once the pages stored to and not queued pass an eighth of the pool, or the
  oldest of them (an open batch's from its first draw) has waited 100 ms, the
  next batch to close, or the next stop that would seal one, queues a readback
  that no marker waits for. While the engine draws, a page the CPU reads
  without a window is therefore out of date for at most 100 ms plus a batch
  and the GPU's readback (*approximation*: a bound, not zero; an idle engine
  queues nothing). The readback takes 0.8 ms at the median and 4 ms at the 99th
  percentile (*inferred*: a replay of a Quake II trace on an RTX 4090, from the
  queueing of a readback to its landing, at a host load of about 300), and
  depends on the adapter, so it is not a bound on a slower one.

A stop seals the open batch instead of closing it. The draws stay recorded; the
pages they read and nothing stores to (texture levels, a transfer's source) are
loaded into the pool, as a close would load them, and the pages they store to
are marked stale, so a window access settles the processor, which closes the
batch and writes the pages back. They stay stale until then, whatever an older
batch's readback does to the same pages. A guest that sees the stop complete can then
reuse the texture memory: the batch runs with the texels it loaded and does not
read those pages again. A draw recorded later that reads such a page compares
it with the loaded one, once a stop, and closes the batch first if the guest
changed it. The batch is submitted when something needs the pixels (a window
access, a table write it reads, a scan-out compose, a save, a settle), when it
is full, when a draw conflicts with it, past the readback bound above, or when
the processor has been idle for the length of its spin. A batch with a store to
memory the CPU reads without a window is closed at the stop, as below.

A batch with a store to memory the CPU reads without a window keeps the markers
behind it waiting for the readback until it lands: a pixel transfer to a flat
host buffer (``glReadPixels``, a copy from the screen), whose bytes the driver
reads after its finish, and a store to a page the pool window aliases as RAM.
A clear into a flat buffer is refused, since the kernels clear tile addresses.
A guest store to a page the pool holds newer pixels of, by a path that is not a
buffer window, is merged by the write-back (the bytes the batch changed win,
the others stay) and is not detected.
``x-prof-stats`` counts ``lazy-markers``, ``eager-markers``,
``lazy-bound-readbacks`` and the accesses that wrote back (``ap-flushes``).

The contract puts a CPU access to a render target behind a finish or sync node,
and the drivers reach tile memory through the windows (*software expectation*,
``software/windows/icd-completion-points.md`` and
``software/windows/engine-readbacks.md`` of the cobalt repository). That no guest reads or stores to tile memory by another path is
*inferred*, from the contract and from the graphics memory being carved out of
the operating system's own, and cannot be tested. A QMP or monitor read of a
render target's guest RAM, or a debugger's, while the machine runs sees the
pixels of the last write-back and so may be stale (*approximation*); a stopped
machine sees all of them.

The completion is the *approximation* lazy write-back adds: a marker is
published once its batch is submitted or sealed, so a GPU failure of the batch
is found when it is submitted or at the next look of the processor, which polls
while batches are in flight, with the completion already out. The guest may see
the owner bit clear and the stop interrupt for work that never completes, and
may act on it (write a disk block, print on the serial port) before the machine
stops with the
device fault. What it cannot do is read stale pixels through a buffer window:
an access to a frame the GPU holds newer waits for the write-back first. The
cargo test ``a_lazy_marker_is_published_for_a_batch_whose_failure_comes_after`` holds the
difference between completing at submission and at the readback.

Device fault
------------

A GPU failure or timeout during any command is a device fault: an adapter that
is lost, refuses a submission or a map, fails a readback, reports a validation
error, or does not answer a wait in time. It covers every kind of batch (3D
draws, pixel transfers, a scan-out compose) and a device lost between commands.
The engine stops: the batches not yet written back are lost (with lazy
write-back that includes batches whose completion the guest saw), their nodes
are not handed back unless a stop sealed the batch first, nothing after them
runs on the GPU, and the CPU does not redraw them. A batch is not waited for
when it is submitted, so a failure shows at the next call that waits or at the
next check of the device, not at the batch; it is found before any page is
written back and before any node is handed back or any interrupt cause posted,
so no completion is published after a failure, except that lazy write-back
publishes a completion at the submission or the seal, which can precede it (the
qtest makes the next batch fail, or the device be lost, and checks that the
machine stops with one error line). A sealed batch is submitted, and so a
failure of it found, when it closes or when the processor has been idle for the
length of its spin. QEMU reports one error line, naming the adapter, the kind
of batch and the adapter's message, and stops the machine in the
``internal-error`` run state (``query-status`` shows it). The real board has no
engine that loses a batch, so the stop is an *approximation* of one that never
fails, chosen over drawing on with lost pixels. Restart QEMU with ``x-gpu=off``
to run the guest on the CPU engine.

A primitive or state the kernels do not take (above) is a fault too: the engine
stops as for a lost batch, and the one error line names the adapter and what is
not drawn, ending "restart with x-gpu=off". Nothing is drawn on the CPU in its
place.

The wait for the GPU is bounded. The shared GPU crate waits for a submission in
20 polls of 30 s, with a warning after each, then reports a timeout and the
fault, so a hung adapter ends the run after ten minutes; the read-back then
waits up to 30 s more for the buffer-mapping callback and faults if it does not
come. A slow adapter is not taken for a lost one. A cold shader compile on a
software adapter takes about 25 s, and a frame's batch on llvmpipe about 0.55 s
(measured at host load 150 to 320), far under the bound. A lost
device or a refused submission is reported by the adapter's own error callbacks
as soon as wgpu sees it, without waiting for the bound (*inferred*: the tests
inject these failures, and none has been provoked on a real adapter).

The faulted engine answers every register read with all ones, drops every
register write, reads zeros from the windows, and runs no node. Its state is
not saved: a machine with a faulted engine refuses to migrate. A device lost
between commands, or a failure that arrives while the machine is paused, stops
the machine the same way, at the next ``cont`` in the second case. Any engine
fault stops the machine, including a panic in the engine's thread; the error
line names the engine's own message.

A guest reset does not clear a fault of the GPU back end or of a tile thread,
and nothing in the machine can. A panic of the command processor's own step is
the exception: the reset resets the engine and clears that fault. In
``internal-error`` a bare ``cont`` is refused ("Resetting the Virtual Machine
is required"), so ``system_reset`` comes first. After the ``cont`` that
follows, the engine reports and stops the machine again, once for each
reset (*approximation*: before the register page, the first register access
did; a read of the page no longer reaches the device). Only a new QEMU process recovers.

The qtest reads the back end's counters and adapter through the test-only
string properties ``x-gpu-stats`` and ``x-gpu-adapter``, and makes the next
batch fail, or the device be lost at once, through ``x-test-gpu-fault``.
``x-gpu-stats`` includes ``composed``, the frames the GPU composed for a
display, and ``cpu-scanout-reads``, the guest RAM reads a CPU compose of the
display makes with the GPU set. Nothing but a CPU compose reads there, so 0
means none ran. ``x-gpu-display-check`` runs a CPU compose as the qtest's
reference, which is not counted.
``x-gpu-phases`` reports where the back end's time went: the nanoseconds the
command processor spent in the steps that ran with the GPU back end (zero
where the draws run on the walk's thread); the nanoseconds spent recording
primitives, running batches and in each batch phase (reading each page from
guest RAM, hashing it, uploading changed pages, submitting, waiting for the
device, reading the stored-to pages back, finding their changed bytes and
writing them to guest RAM); the bytes uploaded and written back; the pages
asked for; and the batches closed for each reason of the list under GPU back
end (a hazard, a change of buffers, a full batch, a draw or read the CPU makes
of the batch's pixels, a rewritten table entry or descriptor that a buffer or
transfer reads, or one a texture reads with no spare copy left, the end of a
walk or the processor running out of work). The hashing counter also holds the
copy kept of each page the batches store to and the hash of a page after its
write-back. Without a GPU back end the property is empty. The clock is the
host's monotonic one, read about twice a phase, so the counters are for
finding a limit, not for a guest-visible time. The qtest checks the pages,
bytes uploaded and closes against ``x-gpu-stats``.

``x-prof-stats`` is a second test-only string property, of ``name=value``
words, for the counters of what the engine is asked to do and where it waits:
nodes by kind, the markers completed, the time the command processor spent
working, waiting for the pool and idle, the triangles, lines, points, 2D
quads, clears and pixel transfers drawn with the time each took, state
packets, table loads, tile-pool settles and their wait, tile snapshots,
texture decodes and the CPU's window accesses with their bytes. Histograms
whose names start ``m-`` time a marker's round trip stage by stage (the owner
store to the processor's copy, the pool's retirement, the interrupt line, the
shell's pump and the guest's first register read), the engine's turn and the
guest's turn between two stops, and the processor's wakes. The counters belong
to the process, not to one engine, and count once a node or a draw, never a
fragment. They read as host time and event counts for finding a limit, and are
no guest-visible value. No qtest reads them.

Trace and replay
================

The trace is how a guest's packet streams are captured and replayed against
the model without a machine. Start the machine with the engine's trace
property, here for a 320, and run the guest as usual:

.. code-block:: shell

   qemu-system-i386 -machine visws320 ... -d unimp,guest_errors -D engine.log \
       -global sgi-cobalt-engine.trace=engine.trace

The file is written as the guest runs and flushed every line. A ``W`` line is
a guest write to the window, as hex offset and value. An ``N`` line is a node
the engine walked: its position, its link word and the packet words after the
header unit. An ``S`` line is where the engine stopped and the cause bits
then. A start or doorbell write is followed by its ``N`` lines and one ``S``
line. A ``P`` line, with the position, is a waiting engine that found its node
owned on its timed look; its ``N`` lines and ``S`` line follow it in the same
way, and the replay runs the look there. Looks that find nothing are not
written. An ``A`` line is a run of CPU window accesses: the window id, the 4
KB page of the window as hex, ``R`` or ``W``, the number of accesses and the
bytes they moved. Accesses to one page in one direction are one line, and any
other line ends the run, so a run still open when QEMU exits is lost. The
replay skips ``A`` lines. They show whether a guest draws through the windows:
runs on window 2 are writes to the screen by the CPU, as against the packets
in the ``N`` lines. ``-global sgi-cobalt-engine.trace-aperture-values=N`` adds
to each write run the offset in the page and the value of its first N writes,
as ``offset:value`` in hex with the most significant byte first, one digit
pair for each byte written, for example ``A 2 3 W 128 128 0:ff 1:00``. That
shows the colours and widths a driver writes. Reads show no values. The first
line is a comment naming the format version: 2 since ``P`` lines were added,
and version 1 traces, which have none, replay as before. Version 3 traces come
from the engine that waits at an unowned node after running nodes. In a trace
before version 3, an ``S`` line with cause bit 29 after a start or a look
matches a replay that waits at the same position with the same cause bits but
29; after a doorbell it must match exactly.

Replay a trace with ``scripts/sgi-cobalt-replay.py``, which runs the crate's
``replay`` example with cargo (the build image has it):

.. code-block:: shell

   scripts/sgi-cobalt-replay.py build-replay engine.trace \
       --ppm screen.ppm --size 1024x768 --bytes 1

It prints the counts of writes, starts, nodes and mismatches, a digest of the
memory the replay left, then every distinct thing the model logged, and saves
the front buffer. What to look
for when a stream fails:

- ``unimplemented: packet at 0x... is not modelled`` names a packet the
  driver sent that the model skips; the address is bits 31:21 of its
  header, which ``packet-set`` in the cobalt repository lists. A
  primitive type, a texture format or a quad that is not a rectangle is
  logged the same way. These are the next things to implement.
- ``guest error: node outside the packet pool``, ``packet runs past its
  node``, ``draw outside the buffer's tiles`` and ``draw buffer descriptor is
  not usable`` mean the driver's tables, descriptors or lengths do not fit
  the layout the model assumes. Look in the trace for the ``W`` lines to
  ``8000`` and ``c000`` just before, and for the ``N`` line's link word
  against its word count: a node that is one unit short or long points at the
  length reading under Model limits.
- A guest that hangs shows in the live trace as a run of doorbells
  ``W 10008`` each followed by an ``S`` line at the same position with cause
  ``20000000``: the engine keeps finding an unowned node, so the driver and
  the model disagree on who owns it or where the link word is. A guest that
  waits for an interrupt shows a last ``S`` line with cause ``0`` and no
  ``P`` line after it, or an interrupt flag the model did not raise.
- A mismatch line means the replay stopped somewhere the recorded run did not.
  The trace holds what the model did when it was recorded, so a mismatch
  shows that a change to the model altered the queue's behaviour, not that
  the model differs from the hardware. Replaying old traces after every
  change to the queue is its use.
- The ``--ppm`` image of the front buffer shows what the packets drew. Pass
  the mode's size and bytes a pixel; a stream that draws nothing, or only
  part of the screen, usually has an ``unimplemented`` line before it.

Model limits
============

Each item is an *approximation* or *unknown*, with what would settle it.

.. list-table::
   :header-rows: 1
   :widths: 34 14 52

   * - Behaviour
     - Rating
     - What would settle it
   * - The two interrupt causes, and when the engine raises each
     - *approximation*
     - The specification, or the miniport's handling observed in a boot
   * - What a chain packet does besides loading the chain registers
     - *unknown*
     - The specification
   * - What the engine saves at the dump offset, and in what form. The model
       saves the 2D and geometry registers and none of the lighting run, the
       light blocks, the fog, blend, colour mask and stencil words or the
       current normal: with them the 208-dword node would overflow, and an
       OpenGL context that relies on the engine keeping them across a switch
       would lose them
     - *approximation*
     - The specification; a capture of a real switch of an OpenGL context
   * - Which fragments set the occlusion latch (after the alpha, stencil and
       scissor tests, with the depth test off, from transfers), when a depth
       word clears it, whether publishing or a context switch does, and
       whether nodes without the sync flag carry bit 31
     - *approximation*, *unknown*
     - A real board's verdict for a scene of known fragments, with the
       extension's Read called twice and a context switch between
   * - Whether work runs between guest accesses, and how long it takes
     - *approximation*
     - A measurement on a real machine
   * - How fast the model draws against the hardware. A Quake II timed demo
       on the model reaches 30 frames a second under KVM with ``x-gpu=off``
       (median about 40, ten of ten runs at 30 or more, at a host load near 60)
       and does not under TCG (no run above 23). With ``x-gpu=gpu`` under KVM
       the median ranged from 22 to 36 as the host load rose from 100 to 165,
       so host load moves the result. The frame rate is wall-clock time and
       includes start-up; what rate the hardware reaches is *unknown*
     - *unknown*
     - A frame rate of the same demo from a real 320 or 540 under SGI's
       driver
   * - How often a waiting engine looks at its node, whether it has a limit,
       what the 2 in the start word's low byte counts and what bit 6 of the
       idle word ``0xfffff040`` is, which cause bit a doorbell stop raises,
       whether an engine stops with an interrupt at an unowned link without a
       doorbell, whether a doorbell stops it after one node or at the first
       unowned link, and whether a stopped engine ignores a doorbell
     - *approximation*, *unknown*
     - The specification; or a read-only trace of ``0x10000`` and
       ``0x10018`` while a context waits at an unowned link, and after a
       doorbell with two owned nodes waiting. The miniport reads nothing back
       that would settle them
   * - The gap between a waiting engine's looks without a trace file: the
       processor reads the link word in a spin of about 50 microseconds and
       then every millisecond of host time while an engine waits, so a node the driver closes after a long wait is run up
       to a millisecond later
     - *approximation*
     - A measurement of a real engine's look, or the specification
   * - The gap between a waiting engine's looks with a trace file. The first 33 are 100
       microseconds apart, then the gap doubles five times to 3.2
       milliseconds and stays there until a start, a doorbell or a context
       dump write begins the wait again, so a node the driver closes late in a
       long wait is run up to 3.2 milliseconds after it is closed, not up to
       100 microseconds. The back-off bounds the host cost of an engine a
       guest leaves waiting: 10,000 timer callbacks a second of virtual
       time cost about 0.07 host core on the model (about 7 microseconds a
       callback, measured at the PROM's idle loop), 312 a second at the cap
     - *approximation*
     - A measurement of a real engine's look, or the specification
   * - The level of detail's fraction bits (word 3, bits 23:21) as a count of
       bits kept, and how the one-level minification filters round the kept
       level (the model rounds to the nearest, which reads only the first
       fraction bit)
     - *inferred*, *unknown*
     - Under each one-level filter, a gradient of texel steps sampled with the
       field at 0 and at 7, from a real engine, or the specification
   * - Pixel order inside a tile and the byte order of 16 and 32-bit pixels
     - *approximation*
     - A frame buffer capture from a real machine
   * - The half-texel bias a copy sends, at coordinates that are not whole
       numbers
     - *unknown*
     - A guest that sends them; the display driver's copies use whole
       numbers, where the bias makes no difference
   * - Clip IDs, and the scissor on 2D operations
     - *approximation*
     - A guest that depends on them
   * - Pixel sampling at integer coordinates, the 1/64 snap rounding half up
       and top-left ties
     - *approximation*
     - The pinning tests in ``tests/raster.rs``; a GL fan of 16 triangles
       around a point with additive blend writing each covered pixel once, and
       pixel captures from a real machine
   * - Interpolation of colour and depth in screen space with exact integer
       weights, rounding half up (depth truncated), no perspective correction
     - *approximation*
     - Pinning tests on gradients; a textured plane receding to 10:1, and
       whether the engine corrects colour for w
   * - Flat colour from the last vertex; which colour register a primitive
       with no colour packet reads; the rule that sends a primitive to the 3D
       path, and that a pixel transfer never goes there
     - *approximation*
     - The OpenGL driver's packet streams for flat fills with no depth test; a
       register that says which colour is current; whether the engine applies
       the draw flags to the vertices of a transfer, which the miniport's swap
       copy sends without ever writing them (*unknown*)
   * - No clipping, rejecting a primitive for w at or below zero or a
       coordinate beyond 32768 pixels
     - *approximation*
     - A capture of the engine's own clip, or a guest drawing under the
       clip-volume hint across the eye plane
   * - Which winding bit 12 calls front with y down, and each strip triangle
       judged by its own facing
     - *inferred*
     - A GL test with culling on, run under SGI's driver
   * - 16-bit depth by truncated code, compared as a code; raw clear words not
       encoded
     - *approximation*
     - Depth read-back of a cleared buffer
   * - Depth write taken from bit 30 alone. Two cases pull the other way: the
       driver's own depth store (``0x28000000``, test on, colour discarded,
       bit 30 clear) writes nothing under this rule though it exists to
       write, and a stencil-only pass (bits 31, 29 and 27 set, 30 clear) must
       leave depth alone
     - *approximation*
     - Whether the engine writes depth with the test bit alone, and what
       bit 30 means beside it: a capture of either pass, or the
       specification
   * - Points and one-pixel lines: Bresenham, interpolation along the longer
       axis, width and ends of wide lines, and the ends of a line off the
       horizontal
     - *approximation*, *unknown*
     - A capture of GL lines and of GDI diagonal lines; how the engine draws
       a wide line
   * - Which pixels a fan that is not a rectangle covers
     - *unknown*
     - Pixel captures of GDI polygon fills from a real machine
   * - Whether the window parameters cut a draw into a flat host buffer, and
       whether a clip rectangle is in coordinates before or after the origin
     - *approximation*, *unknown*
     - The specification, or a trace of a readback with a non-zero clip
   * - Stretch sampling position and stipple origin
     - *approximation*
     - Pixel captures of GDI stretches and brushes from a real machine
   * - Which descriptor field gives the 2048-byte row pitch of a flat buffer
     - *unknown*
     - A second flat buffer of another shape in a guest trace, or the
       specification
   * - Reset values of every register
     - *unknown*
     - The specification, or a read-only sample after power-on
   * - Which chip decodes the aperture windows, what the second pool
       window does differently, and what a read past a buffer's row length
       returns
     - *unknown*
     - The specification, or a read of the windows on a real machine
   * - Pixel transfers: the byte layout of types 3 and 7, channel widening,
       narrowing and the Q16 matrix arithmetic; which pairs of source and
       buffer type go through unchanged; the sampling position and rounding of
       a triangle copy
     - *approximation*
     - Pinning tests in ``tests/xfer.rs``; a capture of a draw, read or copy
       of each format, with a matrix, from a real machine
   * - Draw flags of a transfer, what the engine does with the direction
       bits of an overlapping copy beyond the scan order they imply, and the
       matrix clamp words
     - *unknown*
     - A trace of the miniport's swap copy and of the driver's overlapping
       copy; the specification
   * - Primitive type 6 (``0xc0008000``), which the display driver sends for
       the spans of a path filled with an 8 by 8 monochrome brush
       (``vFillRectSpans`` at ``0x1153e``) and for such polygons with more
       than 328 points (``bFillSetup`` at ``0x22b32``, the store at
       ``0x22d71``; *software expectation*, NT 4.0 ``sgcodd.dll``). The model
       reads each vertex pair as one span, end-exclusive on the right, with
       the stipple of mode bit 14 anchored to the pixel position after the
       origin and bit 0 leftmost, as a fill draws it; that no driver reads a
       type 6 pixel back and no description of the engine is held makes this
       *inferred* at best. Which pixel the stipple routine's last vertex
       covers (``vStipTrapezoid`` at ``0x2268e`` ends its spans one pixel
       further than the solid ``vSolidTrapezoid`` at ``0x221e4``, which sends
       ``right - 1`` under the closed-line bit of a type 1 line and so draws
       both ends; *inferred*), whether the logic operation
       applies, what a span draws with mode bit 14 clear (the model draws it
       solid; the driver always sets the bit), what the width bits mean and
       what a pair on two rows or an odd vertex does are *unknown*
     - *approximation*, *unknown*
     - A pixel capture from a real 320 or 540 of a hatch-brush polygon fill
       and of a convex outline of more than 328 points with a monochrome
       brush, or a pattern that sends spans of known ends, rows and stipple
       to the engine; the specification
   * - Rounding of a blended copy (Windows 2000's alpha blend), whether the
       blend of an 8-bit copy means anything, the alpha of a 16-bit source
       texel (a copy reads 0, a triangle copy reads bit 0, which differs only
       under a source-alpha blend word), and whether the blend bit does
       anything for a texture fill, which the model ignores
     - *approximation*, *unknown*
     - A pixel capture of a Windows 2000 alpha blend of known colours, or
       the specification
   * - 3D texturing: the sampling position, filter weights and level of
       detail arithmetic, the shared small-level rows, the base-format rules
       of the environment functions and perspective correction
     - *approximation*
     - Pinning tests in ``tests/texture.rs``; a GL test of a receding
       checkerboard, a magnified 2 by 2 texture and mipmap levels in order
       of distance, under SGI's driver
   * - The order in which the engine reads a fragment's depth word, texels and
       alpha channel, and whether a fragment that fails the depth test still
       reads its texels (a texel no page backs under a failing depth test)
     - *unknown*; the model's choice is an *approximation*
     - A texture tile no page backs under a draw whose depth test fails
       everywhere, watched on the bus of a real machine, or the specification
   * - When the texture cache sees a store by a CPU or a device while the
       engine is drawing (the model: from the next engine call)
     - *unknown*; the model's choice is an *approximation*
     - A store to a texture during a draw, read back under SGI's driver on a
       real machine, or the specification's statement of when the cache is
       invalidated
   * - When the pixels of a GPU batch reach guest RAM: at the next close that
       waits, so a read of those pages as plain RAM in between (a screen dump,
       or a device reading guest RAM without closing the batch) sees the older pixels
     - *approximation*
     - A capture of the hardware's frame buffer while a draw is in progress
   * - Coordinate limits of the texture position: the sum is held in 128 bits,
       and its worst case is between 2^125 and 1.5 times 2^126, depending on
       the count (an area of 2^47 from vertices 2^23 sixty-fourths of a pixel
       apart, a 1/w of 2^36, a coordinate of 2^30 shifted by a map size of
       2^12), under 2^127 by a factor of 2 to 4
     - *approximation*
     - Widen the vertex limit, the clamps or the map size only with that
       sum worked again
   * - Texture borders: where the extra texels of a bordered upload land,
       whether the engine clips them, and which colour a linear filter
       blends with the edge texel; whether the border colour takes the base
       format's alpha and colour rules; whether the engine reads word 4
       under other codes than 1
     - *unknown*
     - A bordered upload read back, a clamped linear draw with a border colour
       across the edge, one with an RGB or alpha texture and one with a repeat
       texture and word 4 set, from a 320 or 540
       under SGI's driver; the specification
   * - A texture of 565 or colour-index texels, YUV texels, the ``r`` and
       ``q`` coordinates, what the ADD function does with the environment
       colour, and a missing middle level
     - *unknown*
     - A texture of each, under SGI's driver; the specification
   * - Polygon offset's slope measure, number format, rounding, clamp, sign
       under a mirrored depth scale, and effect on points and lines
     - *approximation*
     - A depth read-back or a screenshot of coplanar decals from a 320 or 540
   * - Dither: the matrix, which low bits each channel adds, rounding,
       whether alpha is dithered, whether a value exact in five bits is left
       alone, and the order against blend, logic operation and colour mask
     - *unknown*; the model's choice is an *approximation*
     - A published gradient read-back in a 15-bit buffer from a real 320 or
       540
   * - Dither of a 4:4:4:4 (12-bit) colour buffer: whether a 3D draw stores
       4:4:4:4 into a buffer of colour type 3 (the model stores 5:5:5). Only
       an extended-list pbuffer reaches it, and no shipped program makes one
     - *unknown*
     - A program that creates a 12-bit pbuffer and draws into it under SGI's
       driver, read back
   * - Polygon stipple of 3D primitives
     - *approximation*
     - A capture of stippled output, or the specification. The 3D path logs it
       once and draws without it
   * - The time between a driver's doorbell and the engine's read of the node
       (the model copies at the engine's walk, which a store to a waiting
       node starts at once), and whether the hardware
       clears the owner bit at the read or after the drawing
     - *unknown*; the model's choice is an *approximation*
     - A bus capture of the pool window across a doorbell; or a driver that
       rewrites a node after the clear and a drawing that shows which body ran
   * - Whether the retirement chain's orderings hold on a weakly ordered host
       (the processor, the tile threads and the guest on AArch64, under KVM or
       TCG): the models are checked under ``loom`` only
     - *unknown*
     - The litmus files of the evidence run under ``litmus7`` on an AArch64
       host, and a guest soak on one
   * - Whether the engine reads a node or buffer from MMIO, which
       the model makes a guest error
     - *unknown*; the model's choice is an *approximation*
     - A driver that places one in a device's registers, or a bus capture of an
       engine read of such an address
   * - Whether the CPU's stores to the pool window are posted on the hardware,
       and whether a store reaches the pool before the next load of it
     - *unknown*; the model's choice is an *approximation*
     - A bus capture of the pool window under a driver that stores a node and
       polls its owner bit
   * - Whether the CPU rewrites a texture's or a host buffer's pages while a
       draw naming them is queued
     - *inferred* not (the ICD's completion points)
     - A guest or test that rewrites such a page between a node's clear and its
       draw, and the pixels that show which contents were drawn

Tests
=====

The crate's own tests pin the CPU engine file by file. ``src/tests.rs`` covers
2D fills, clips, host images and the packet queue. ``src/tests/`` covers
triangles (``raster.rs``), polygon-stipple spans (``stipple_spans.rs``), the
3D packets, depth, culling and clipping, points and lines (``threed.rs``,
``depth.rs``, ``clip.rs``, ``lines.rs``), lighting, fog, the colour sum, the
alpha test (``light.rs``, ``fragment.rs``), texturing (``texture.rs``,
``texcache.rs``), pixel transfers (``xfer.rs``), the occlusion verdict
(``occlusion.rs``) and the tile pool (``tiles.rs``). Where a file says so,
its expected words come from an independent restatement of the arithmetic.
``fast.rs``, ``span.rs`` and ``pooldiff.rs`` run random scenes through the
faster paths and the reference and compare every byte. The crate also runs the shared engine interface's conformance clauses and replays a
recorded run through the interface and through the bare engine, which must
store the same words. With ``COBALT_REPLAY_TRACE`` naming a trace of a guest
run, that test replays it the same way. A trace holds no texture contents, so
every texel a replay samples reads as zero; ``COBALT_REPLAY_NOISE=LO-HI,...``
(hex byte addresses) makes memory nobody wrote in those ranges read as fixed
pseudo-random bytes and leaves the ranges out of the digest, so the texels take
part in the comparison. The ignored test ``replay_on_the_gpu`` replays a
recorded trace on the GPU back end behind the render queue, prints its counters
and phase times, and with its ``EXPECT`` variable set requires the digest the
CPU engine leaves.

With the ``gpu`` feature, ``src/gpu/tests.rs``, ``frag_tests.rs``,
``tex_tests.rs``, ``xfer_tests.rs`` and ``scanout_tests.rs`` run packet
streams over the same guest RAM on the CPU path and the GPU path and compare
every byte, and compare the kernels' arithmetic with the CPU's over whole
input ranges. A change to a kernel's text must fail the comparison. They also
cover the fault: a batch that fails (a refused submission, a timed-out wait)
and a device lost before a command each stop the engine with the CPU drawing
nothing, its nodes still owned, and the fault kept across a reset. A primitive
the kernels decline stops the engine the same way and names the reason, and a
compose into a destination too small is no fault. They need an adapter and
skip without one (``COBALT_REQUIRE_GPU=1`` makes that a failure). A software
adapter counts as none unless ``SGI_GPU=software`` is set.

The qtest ``sgi-cobalt-engine-test`` drives the device with packets in guest
memory and checks the buffer, the interrupt line, the timed look of a waiting
engine, reset and migration, and draws one shaded triangle, one lit
translucent triangle and the catalogue's textured quad through the doorbell.
With ``x-gpu=gpu`` it makes the next batch fail three ways and checks that the
machine stops in ``internal-error`` with one error line naming the adapter,
that nothing later draws, and that a reset and ``cont`` stop it again at the
first access. A primitive the GPU declines stops the machine, naming it.
It checks the queue's rules through
the device: link order, the finish node's bit clearing only after the draws
before it are in memory, the pool tiles following the table, a trace file
leaving the window a bus access, the window mapped as RAM with one, two or four
vCPUs, two vCPUs ringing a chain beside the walk, and a GPU fault after
consumed nodes stopping the machine with no completion returned.

The GPU back end is accepted on scenes held in
``rust/sgi-cobalt/src/tests/gpu_scenes.rs``. A scene is a guest RAM image with
one owned node of packets, so the CPU reference and a GPU run start from the
same words. ``random_scene(seed)`` draws unlit triangles, lines and points in
the three coordinate modes with random depth, cull, scissor, origin and window
clip state, 16 and 32-bit colour, and vertices at the snap, depth-code and
rejection boundaries; ``random_scene_full(seed)`` adds lighting, fog, colour
sum, the fragment stages, stencil, textures and pixel transfers.
``pinning_scenes()`` holds one hand-built scene for each behaviour a port
could get wrong, such as the top-left rule, 1/64 snapping, the depth code
bands, the row-by-row matrix and ``w`` at or below zero. ``run_cpu`` gives the
reference memory and ``compare`` lists every differing word; a back end passes
with none, on every scene on each adapter tested.
