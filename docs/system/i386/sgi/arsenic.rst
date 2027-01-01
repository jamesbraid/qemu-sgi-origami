.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-visws-arsenic:

=================================================
Arsenic: display back end, the frame-buffer floor
=================================================

Used in :ref:`sgi-visws-board`: the SGI Visual Workstation 320 and 540.

.. seealso::

   Platform page: :ref:`sgi-visws-board`. System side: :ref:`sgi-visws-cobalt`.
   The O2's display back end has the same layout: :ref:`sgi-gbe`.

Arsenic is the Visual Workstation's display back end: a register block at
physical ``0xd0000000`` that scans a frame buffer in main memory out to the
monitor or the flat panel. The PROM drives it for its text console, menus and
boot screens, and SGI's Windows drivers drive it for the desktop. This page
covers the registers and behaviours those programs need, which is the
"frame-buffer floor": what must be exact for the PROM, SGI's Windows NT 4.0
display miniport and the two Windows 2000 display drivers to start and draw,
and what may be approximated. The rendering engine has its own page
(:ref:`sgi-visws-rendering-engine`), and so do the video input and output
channels (:ref:`sgi-visws-video-io`).

No blit engine exists. The display back end takes no blit, and every GDI and
DirectDraw operation in SGI's NT 4.0 display driver is a packet sequence for
the rendering engine at ``0xc8000000``. That driver cannot draw one pixel
without a model of the engine. The Windows 2000 frame buffer miniport and the
boot video driver, like the PROM, run on the frame-buffer floor alone
(*software expectation*, cobalt 2d-blit-video page, unreviewed).

Linux names the block the display back end and SGI's software calls the chip
Arsenic. Its registers match the O2's display back end offset for offset. That
holds for every offset and field both Linux and SGI's drivers touch
(*software expectation*). For the cursor, capture and 10-bit gamma blocks that
no driver here touches, it is *inferred* from the identical layout. The
O2 page's field tables are the best available description of them and were not
tested on this machine.

SGI never released an Arsenic specification, so the ratings are mostly
*software expectation*, and no register has a known reset value; the model's
reset choices are in Model limits. The rating
words, the other sources with their commits, the firmware images and the
meaning of "the model" are on the board page (:ref:`sgi-visws-sources`). The
terms "PROM", "HAL" and "Linux" are defined there.

Sources
=======

This page draws on the cobalt repository (``github.com/jamesbraid/cobalt``) at
commit ``1cc0cc99f375``, files ``devices/cobalt-graphics/framebuffer-driver-floor.md``
(the "floor" page), ``devices/cobalt-graphics/display-engine.md``,
``devices/cobalt-graphics/prom-init.md``, ``devices/cobalt-graphics/board-data.md``
and ``devices/cobalt-graphics/README.md``. The visible rectangle rules
are from the display engine page at commit ``27c59a5``, the linear line pitch
rule from commit ``38fa8a8`` and the one firmware copy path that does not fit
it from commit ``3318a17``. Those pages read SGI's NT 4.0 display
miniport and display driver, the Windows 2000 boot video driver and frame
buffer miniport, the NT 4.0 HAL and PROM 1.1005 (PROM 1.0006 where named), by
disassembly. The floor page is unreviewed, so a fact that
rests only on it is marked "floor, unreviewed". The chips repository pages named
on the board page give the Cobalt side, and its ``software/firmware/visws/prom-console-path.md``
gives the PROM's self-test walk (not yet re-reviewed). Its ``software/firmware/visws/boot-path.md``
gives the console selection (chips ``3bed10c1d586``; unreviewed listing).

Register map
============

Offsets are from ``0xd0000000``. Names are plain descriptions of the offset.
Every register is a 32-bit word. The meaning of each field is *inferred* from
the O2's layout wherever this table says so, and the writes are what the
programs do (*software expectation*).

.. list-table::
   :header-rows: 1
   :widths: 16 56 28

   * - Offset
     - What
     - Rating
   * - ``0x000``
     - Control and status: chip revision in bits 3:0, a sense bit at 4, the
       dot-clock select in bits 29:28
     - *inferred*
   * - ``0x004``
     - Pixel clock PLL: ``M - 1`` in 7:0, ``N - 1`` in 13:8, ``P`` in 15:14,
       run in bit 20. The output is 27 MHz times ``M`` over ``N``, divided by
       ``2^P``.
     - *inferred*
   * - ``0x008``
     - CRT I2C lines, bit 0 data and bit 1 clock
     - *software expectation*
   * - ``0x00c``
     - System clock PLL. No driver here touches it.
     - *unknown*
   * - ``0x010``
     - Flat-panel I2C lines, bit 0 data and bit 1 clock
     - *inferred*
   * - ``0x014``
     - Identification word
     - *inferred*
   * - ``0x018``
     - Configuration
     - *inferred*
   * - ``0x01c``
     - Built-in self-test
     - *inferred*
   * - ``0x10000``
     - Live scan position: x in 11:0, y in 23:12, freeze in bit 31
     - *inferred*
   * - ``0x10004`` to ``0x1004c``
     - Timing words: totals, vertical and horizontal sync, blanking, flags
       (``0x10018``), frame lock (``0x1001c``), two scan-line interrupt
       positions (``0x10020``, ``0x10024``), flat-panel drive (``0x10028`` to
       ``0x10030``), pixel-enable windows (``0x10034``, ``0x10038``),
       colour-map windows (``0x1003c``, ``0x10040``) and the start positions of
       the DID, cursor and video-capture fetches (``0x10044`` to ``0x1004c``)
     - *inferred*
   * - ``0x20000`` to ``0x20008``
     - Overlay plane: width in tiles, live copy of the control word, control
       word
     - *inferred*
   * - ``0x30000`` to ``0x3000c``
     - Normal plane: width in tiles, height in pixels, live copy of the control
       word, control word
     - width and height *software expectation* as the drivers write them; the
       shown size is the windows' (*inferred*), rest *inferred*
   * - ``0x40000``, ``0x40004``
     - Per-pixel window ID (DID) plane: live copy and control word
     - *inferred*
   * - ``0x48000`` to ``0x4807c``
     - 32 per-window mode words
     - *inferred*
   * - ``0x50000``
     - Colour map, one dword per entry, ``R << 24 | G << 16 | B << 8``
     - *inferred*
   * - ``0x58000``
     - Colour-map FIFO status
     - *inferred*
   * - ``0x60000``, ``0x68000``
     - Gamma map, 256 dwords, and 10-bit gamma map, 1024 dwords
     - *inferred*
   * - ``0x70000`` to ``0x78100``
     - Hardware cursor: position, control, three colours, 64-dword glyph
     - *inferred*
   * - ``0x80000`` to ``0x80020``
     - Capture control words. Neither SGI's video input and output driver nor
       any display driver touches them, so what they do is not known.
     - *unknown*

The mode-word table at ``0x48000``, the 10-bit gamma map, the cursor and the
capture block are only stored. Reset values of every register are *unknown*:
nothing reads a register before it writes it, except the identification word,
the low nibble of ``0x000`` and the word at ``0x01c``, so any starting state
with the freeze bit and the live bits clear is acceptable. The model resets
every register to 0 except the two scan-line interrupt registers, which it
parks (*approximation*).

Extent and access widths
------------------------

The NT 4.0 miniport claims ``0xd0000000`` to ``0xd008001f``. Each piece of
software maps the block as follows, from the disassembly (*software
expectation*, unreviewed listing):

.. list-table::
   :header-rows: 1
   :widths: 34 38 28

   * - Software
     - Mapping
     - Largest offset used
   * - NT 4.0 HAL
     - ``0xa0`` pages, uncached
     - ``0x70004`` (cursor control)
   * - NT 4.0 display miniport
     - ``0x80020`` bytes
     - ``0x68ffc`` (the 0x1000-byte gamma-table copy at ``0x68000``)
   * - NT 4.0 display driver
     - Nothing: it uses the miniport's mapping, returned in its information
       reply
     - ``0x780fc`` (cursor glyphs)
   * - Windows 2000 boot video driver
     - ``0x80020`` bytes
     - ``0x70004``
   * - Windows 2000 frame buffer miniport
     - ``0x80020`` bytes for itself, and ``0x80100`` bytes only in the reply
       that gives its display driver the ranges it may access
     - ``0x70004``
   * - SGI 5.2.4 Windows 2000 display miniport
     - ``0x80020`` bytes
     - not recorded
   * - Windows XP build 2223 boot video driver (``sgibvid.dll``)
     - ``0x80020`` bytes
     - ``0x70004``
   * - PROM 1.1005 main module
     - ``0x81`` pages, ``0x81000`` bytes
     - ``0x780fc``
   * - Linux
     - Reserves ``0x01000000`` bytes
     - not recorded

The Windows XP row is the boot video driver of the pre-release build 2223 (chips
``88df3b2a``, ``software/visws/hal-builds/xp-2223.md``), a *software
expectation* for that build alone. Its HAL holds no ``0xd0000000`` constant.

The ``0x80100`` bytes of the Windows 2000 frame buffer miniport are a reply to
its display driver, not a mapping the NT display driver makes. The HAL's
``0xa0`` pages are a mapping size, and its largest offset is ``0x70004``. Which
extent the hardware decodes is *unknown*. Software uses no offset above
``0x780fc``, and the PROM maps ``0x81000`` bytes, so a decode of at least
``0x81000`` bytes serves every program here. The model decodes ``0x81000`` bytes
(*approximation*).

Every access the drivers make is a 32-bit load or store, except byte loads. The
freeze bit is tested as a byte at ``0x10003`` by SGI's NT miniport, the Windows
2000 frame buffer miniport, the HAL and the PROM. The live copies at ``0x30008``,
``0x20004`` and ``0x40002`` are byte loads only in the NT miniport, the Windows
2000 frame buffer miniport and the PROM. The Windows 2000 boot video driver and
the HAL read them as dwords. The block must answer a byte read with the matching
byte, not fault or read as zero (*software expectation*, floor, unreviewed). The model answers 32-bit accesses and those byte reads, and
logs every other width as unimplemented and reads 0 (*approximation*).

What must be exact
==================

Each item below is read by a shipped program that branches on it, polls it or
lays out memory by it (*software expectation*, floor, unreviewed, unless the
item says otherwise).

- **Identification.** ``0x014`` reads ``0x666`` as a 32-bit load (*software expectation*). SGI's NT 4.0
  display miniport compares the whole dword. The two Windows 2000 drivers mask
  it to the low 16 bits first, and the PROM's self-test compares the whole dword.
  Every one of those display drivers refuses to attach, and the self-test fails,
  on any other value, so a read of ``0x666`` is required by all of them.
- **Chip revision.** The low nibble of ``0x000`` is read by the PROM as the chip
  revision. The real 320 shows "Display Engine: 002" in the revision text its
  firmware hands to Windows (*observed*). The model reads 2 there
  (*approximation*).
- **Dot-clock select.** Bit 25 of ``0x000`` must read 1 for the PROM to select
  the internal dot clock: the PROM writes ``0x30000000`` last only if bit 25 read
  set and no flat panel answered. That bit 25 reads 1 on the real chip is
  *inferred*, and what it means is *unknown*. The model reads it as 1
  (*approximation*).
- **Cobalt revision check.** The NT miniport attaches only when the Cobalt
  revision register's high nibble is ``0xa`` and its low nibble is neither 0 nor
  8, so revisions ``0xa0`` and ``0xa8`` never get SGI's display driver. The
  revision ``0xa4`` the model reads is accepted (:ref:`sgi-visws-cobalt`).
- **Live copies follow shadows.** Bit 0 of ``0x30008`` follows the same bit of
  the control word at ``0x3000c``, bit 0 of ``0x20004`` follows ``0x20008``, and
  bit 16 of ``0x40000`` follows ``0x40004``. After a shadow bit is cleared the
  live bit must clear within 200 ms for the programs that stall: the NT
  miniport and both Windows 2000 drivers poll it up to 20,000 times with a
  10-microsecond stall. The HAL's stop is one loop of at most 20,000 loads of the
  three live words with no stall, a few milliseconds at most, and it is skipped
  when the freeze bit reads set. The PROM's stop runs only when bits 29:28 of
  ``0x000`` read 3 and the freeze bit is clear, and the PROM writes
  ``0x20000000`` to ``0x000`` first, so a model that latches ``0x000`` never
  reaches the PROM's inverted 100 ms wait. After the PROM writes ``0x3000c`` with bit 0
  set the live bit must read 1, or the PROM waits forever (no time-out). The
  hardware's own delay is *unknown*. The model makes the live bit follow the
  shadow within one frame period (*approximation*).
- **Colour-map FIFO.** ``0x58000`` must read a low six bits above ``0x30``
  whenever software writes the colour map. The Windows 2000 boot video driver
  waits for that before each of its 16 entries, up to 1,000 tries of 10
  microseconds, and fails and prints a message for any other value, including
  ``0x40``. The NT miniport and the Windows 2000 frame buffer miniport wait before
  every 32nd entry for a low six bits of 0 or a value of ``0x30`` or more. The
  PROM waits before each of its two zero words while the low six bits are
  non-zero and at most ``0x10``. The HAL writes two words (``0xff00`` and
  ``0xffffff00``) at ``0x50000`` with no wait. A status of ``0x3f`` satisfies
  every reader. The model returns
  ``0x3f`` (*approximation*).
- **Live scan line.** Bits 23:12 of ``0x10000`` are the current line, read live.
  Bit 31 reads back what software set by writing ``0x80000000`` and clears when
  software writes 0 (the PROM freezes the counter that way when the console is
  not graphics). The NT driver treats a 48-line window starting at the screen
  height less a fudge as vertical blank. The counter must be monotonic and wrap
  at the vertical total in bits 23:12 of ``0x10004``, and the model advances it
  at the mode's line rate (*approximation*).
- **Retrace.** The register at ``0xca000000`` is read in the retrace handler: bit
  1 set means a frame has ended. The handler then writes the bitwise complement of
  what it read and does not read it again, which clears the bits only if a written
  0 clears a bit and a written 1 leaves it, so the register is write-0-to-clear
  (*inferred*). The interrupt is Cobalt line 24, latched. Bits 3:0 latch at
  the scan-line interrupts' lines (next item); bits above 3 are *unknown*.
- **Scan-line interrupt registers** (``0x10020``, ``0x10024``). The drivers park
  them at ``0xffffff``, but SGI's NT miniport then arms both: interrupt 0 to the
  screen height less a computed allowance less one, and interrupt 1 to the height
  plus one, plus two when the flat-panel timing flag ``0x1000`` is set. The
  PROM's hand-over parks both and writes ``0x1fff`` to ``0x10020``, which arms
  interrupt 0 at line 1 (*software expectation*, PROM 1.1005). The miniport's
  retrace handler passes the whole retrace word to its deferred routine, which
  acts on bit 0 by releasing the swaps held for retrace when the live line is
  between interrupt 0's line and the height less a small fudge, and on bit 1 as
  the frame end (*software expectation*: the NT 4.0 miniport of the 5.2.4 SGI
  Cobalt Graphics release, handler at image offset ``0x191ab`` and deferred
  routine at ``0x17dae``; no firmware registry entry names that driver image).
  So bit n of the retrace word latches when the beam reaches interrupt n's
  line (*inferred*). The model latches bits 3:0 at the armed lines, a line at or
  past the vertical total being parked, and latches bit 1 at the frame end only
  while interrupt 1 is parked. With the PROM's value bit 0 latches at line 1 of
  every frame and raises line 24, whatever guest runs. Each bit that newly
  latches lowers and raises line 24, because the miniport connects the line as
  latched and a level held high through the handler's acknowledge of an earlier
  bit would never interrupt again (*approximation*). A model that never latched
  bit 0 ran no swap copy and NT 4.0 stopped GL programs after four frames; the
  handler's release of held swaps on bit 0 is why (*software expectation*).
  Reset parks all four (*approximation*).
- **Tile geometry.** A tile is 512 bytes by 128 lines, 64 KB. The tile list is
  an array of 16-bit entries, one per tile, each the number of a 64 KB tile
  (the page frame number shifted right 4), from a 512-byte aligned list whose physical
  address goes in bits 31:9 of the control word at ``0x3000c``. Bits 14:13 of
  ``0x30000`` give the depth (0 for 8 bits, 1 for 16, 2 for 32). The widths in
  ``0x30000`` are whole tile columns in bits 12:5 with the remainder in 32-byte
  units in bits 4:0 (*software expectation*, NT, Linux and the O2's page agree).
- **Linear mode.** Bit 1 of ``0x3000c`` selects a linear frame buffer whose
  physical address shifted right 9 sits in the pointer field. The writers that
  put the exact width in ``0x30000`` (the PROM, and the Windows 2000 frame
  buffer miniport at 800 by 600, 8 bits, unsheared on the model) lay lines out
  the tile-column count rounded up, times 512 bytes apart. The two that write
  the rounded-up width, the Windows 2000 boot video driver and Linux, pack the
  lines at the visible width in bytes: 640 at 640 pixels (the boot video's
  drawing routines step lines by the mode width, ``sgibvid.dll`` 5.00.2172.1
  at image offsets ``0xd78`` and ``0x1349``; only its allocation is rounded to
  512-byte rows, and a memory dump of its Windows 2000 splash renders whole
  at that pitch and sheared at 1024 on the model). The model's pitch follows that split
  (*inferred*: it fits every writer except one untraced PROM console copy
  branch, and no register or document states it). When the exact width falls
  1 to 31 bytes past a whole column, the register floors to a remainder of 0
  and looks like a rounded one; no shipped mode falls in that window. Linux
  packs at the width it requests, which is the visible width only when it
  matches the timing's: if Linux asks for less, its line length is the
  requested width but the window is the timing's, so the packed pitch does not
  follow the visible width then. Linux and both Windows 2000 drivers set bit 1;
  SGI's NT 4.0 miniport uses the tile list instead.
- **Visible rectangle.** It comes from the pixel-enable windows, not from the
  tile registers. Every writer programs ``0x10034`` and ``0x10038`` with the
  active width less 2 and the active height. The width is ``(OFF - ON) mod
  total + 2`` and the height runs from vertical blank end (ON) to vertical
  blank start (OFF) (*inferred*: the formulas are read from NT, Linux and the
  PROM, the hardware's use of the windows is not documented). There is no start
  offset register. That the fetch pitch and the shown width are independent
  is *inferred* from the PROM's 640-pixel mode over a 1024-byte stride. The
  writers disagree on ``0x30000``: NT, the Windows 2000 frame buffer miniport and
  the PROM write the exact line length (``0x24`` at 640 pixels, 8 bits), Linux
  and the Windows 2000 boot video driver write whole columns (``0x40`` at 640
  and 800). Linux's 640 by 480 console reads ``0x30000`` = ``0x40``,
  ``0x30004`` = ``0x01e00000`` and ``0x3000c`` = ``0x07800003`` (two columns,
  height 480, linear at ``0x07800000``). The 2.2.10 kernel was seen writing
  height 480 for an 800 by 600 console on the model; that is unexplained and
  unverified (*unknown*).
- **Pixel byte order.** Red is in the top byte of a 32-bit pixel word in the NT
  table and the Windows 2000 drivers, and in the low byte in Linux; the 16-bit
  layout is the same in all three. The model keeps NT's order, because the NT
  and Windows 2000 drivers shipped and ran at 32 bits on the real machine and
  Linux's 32-bit mode was reported broken (*inferred*, cobalt commit
  ``ba21e08``). Which is right for the hardware, and the little-endian bit of
  the configuration word (``0x20`` of ``0x018``), are *unknown*. On the
  rendering-engine side SGI's NT display driver uses colour format word ``0``
  for 8 bits per pixel (an index), ``0x12000000`` for 16 bits (red in bits 15:11, green 10:6, blue 5:1, the
  spare bit at bit 0, so white is ``0xfffe``) and ``0x24000000`` for 32 bits
  (``0xRRGGBBxx``, white ``0xffffff00``). That fixes the engine's own byte
  order, and the order the display back end scans out stays *unknown*
  (*software expectation*, cobalt 2d-blit-video page, unreviewed).
- **I2C.** Bit 0 is data and bit 1 is clock in both registers. Writing a 1 pulls
  the line low and a 0 lets it float high, and a read returns 1 while the line
  is low (open drain). The CRT's DDC reader tries the three device write addresses
  ``0xa2``, ``0xa6`` and ``0xa0``, three times each. The flat panel's status
  device is at write address ``0x70`` and read address ``0x71`` through ``0x010``
  (*software expectation*, floor, unreviewed). Without a panel the model has no
  device on either bus, so every read returns 0 on both lines
  (*approximation*). With a panel selected, the flat-panel bus has the status
  device of :ref:`sgi-visws-arsenic-panel`, and for panel id 5 also its EDID
  store and brightness device, and with ``x-panel-sensor`` a colour sensor,
  and the CRT bus still has none.

What may be approximated
========================

Nothing shipped reads the difference in any of these.

- **The PLL.** The pixel-clock fields are write-only in effect. No lock bit is
  read, and every wait is a plain delay. A model can derive the refresh rate from
  the totals and the clock, or use the mode's nominal refresh.
- **Scan-out pacing.** Only the line number, the vertical-blank window and the
  retrace interrupt are observed. The exact horizontal timing, the sync and blank
  windows and the start positions of the DID, cursor and capture fetches are not
  read back by any shipped program.
- **Colour map, gamma and the 10-bit gamma map.** The model stores and returns
  what was written. Their effect is display only: the colour map and the
  256-entry gamma map are applied in scan-out
  (:ref:`sgi-visws-arsenic-scan-out`), the 10-bit gamma map is not.
- **Hardware cursor.** The NT display driver programs it, and a replacement
  driver can draw its pointer in software. Every other writer only switches it
  off: the Windows 2000 boot video driver, the frame buffer miniport and the HAL
  write 0 to ``0x70004``, and the HAL's stop also clears bit 0 of it by
  read-modify-write. The PROM writes the colours (``0x70008``, ``0x7000c``),
  position 0 and the glyph at ``0x78000``, then control 0, in that order. The NT
  display driver's order varies: parking writes the position then control,
  showing writes control 1 then the position, and set-pointer writes the position
  then control 1. A model that stores the words and honours bit 0 of control
  satisfies all of them. The model stores the words and draws the cursor as the
  O2's page does (*approximation*, :ref:`sgi-visws-arsenic-scan-out`).
- **The self-test's register walk.** It matters only to a model that is to pass
  the PROM's walk. A failed display test does not stop the boot.
- **Configuration word.** The model accepts any value.

The PROM display set-up
=======================

The PROM's display start-up reads its console setting. A setting beginning with
a lowercase or uppercase ``g`` runs the full sequence below. Any other value
only stops the display and writes ``0x80000000`` to ``0x10000``, which freezes the
timing counter. Every path first writes ``0x20000000`` to ``0x000`` (*software
expectation*, PROM 1.1005). The default console setting of an erased
environment is ``g`` (*software expectation*, PROM 1.1005, unreviewed listing). The
routine that chooses the console is a separate one: only a lowercase ``d``
selects the serial port, and every other value, including ``D`` and an unset
one, selects the display with a frozen display unless it begins with ``g`` or
``G``. The board page gives the rule. The console selection and the serial
driver make no Arsenic access.

The sequence, with the same values and order in PROM 1.0006 and 1.1005 for the
display writes (*software expectation*, PROM 1.1005):

.. list-table::
   :header-rows: 1
   :widths: 8 92

   * - Step
     - Action
   * - 1
     - Write ``0x20000000`` to ``0x000``.
   * - 2
     - If ``0x000`` shows bits 29:28 both set and the counter is not frozen: clear
       bit 0 of ``0x20008``, bit 0 of ``0x3000c`` and bit 16 of ``0x40004``, 1 ms
       apart, then poll for the live bits (``0x30008`` bit 0, ``0x20004`` bit 0,
       ``0x40000`` bit 16) to read **1**, up to 10,000 times 10 microseconds.
       The poll waits for the opposite sense from SGI's drivers, so it times out
       after 100 ms on a real stop and the boot goes on.
   * - 3
     - Probe the flat panel: read one byte from I2C device ``0x71`` through
       ``0x010``, twice if the first try gets no answer.
   * - 4
     - After 10 microseconds, write the identity gamma ramp ``i * 0x01010100``
       to ``0x60000`` to ``0x603fc``.
   * - 5
     - If the counter is frozen, write 0 to ``0x10000`` and wait 1 microsecond.
   * - 6
     - Write ``0xa7`` to ``0x018``. Only the panel case in step 26 changes it
       later.
   * - 7
     - Write 3 to all 32 mode words at ``0x48000``, and zero-fill the console
       frame buffer.
   * - 8
     - The timing step below, which writes every timing word.
   * - 9
     - For colour-map entries 0 and 1, wait while the low six bits of
       ``0x58000`` are neither 0 nor above ``0x10``, up to 1,000 times 10
       microseconds, then write 0 to ``0x50000`` and ``0x50004``.
   * - 10
     - Write the cursor colours ``0xffffff00`` (``0x70008``) and ``0xff000000``
       (``0x7000c``), then 0 to ``0x70000``, then copy a 128-byte glyph to
       ``0x78000`` and zero ``0x78080`` to ``0x780fc``, and write 0 to
       ``0x70004`` last. The cursor stays off in this routine. A later routine
       switches it on: at the diagnostic screen ``0x70000`` reads
       ``0x01200280`` and ``0x70004`` reads 1 (PROM 1.1005 on the model).

The timing step writes, in this order, with ``Ht`` and ``Vt`` the totals and
``hbs``, ``hbe``, ``hss``, ``hse``, ``vbs``, ``vbe``, ``vss``, ``vse`` the
blanking and sync fields of the mode record:

.. list-table::
   :header-rows: 1
   :widths: 8 24 68

   * - Order
     - Offset
     - Value
   * - 1
     - ``0x004``
     - the old value with bits above 15 cleared, which clears run
   * - 2
     - ``0x10004``
     - 0
   * - 3, 4
     - ``0x10008``, ``0x1000c``
     - vertical and horizontal sync, ``start << 12 | end``
   * - 5, 6
     - ``0x10010``, ``0x10014``
     - vertical blank, then horizontal blank with the start reduced by 5 and the
       end by 3
   * - 7, 8
     - ``0x1003c``, ``0x10040``
     - the colour-map windows
   * - 9
     - ``0x10028`` to ``0x10030``
     - the flat-panel drive words, panel ids only (below)
   * - 10 to 12
     - ``0x10044``, ``0x10048``, ``0x1004c``
     - the start positions of the DID, cursor and capture fetches
   * - 13, 14
     - ``0x30000``, ``0x30004``
     - width in tile columns and remainder, height in bits 31:16
   * - 15
     - ``0x004``
     - the PLL value with run set in the same write
   * - 16
     - none
     - wait 11 ms
   * - 17
     - ``0x10038``, ``0x10034``
     - both ``0xffffff``, pixel enables off
   * - 18
     - ``0x10004``
     - ``Vt << 12 | Ht``
   * - 19
     - ``0x30000``
     - the step 13 value with bit 15 set, then the plain value (a FIFO reset
       pulse)
   * - 20
     - ``0x20000``
     - ``0x2000`` then 0
   * - 21
     - ``0x3000c``
     - the frame buffer's physical address ``| 3`` (linear and enable)
   * - 22
     - ``0x40004``
     - 0
   * - 23
     - ``0x30008``
     - poll bit 0 until it reads 1, 1 microsecond apart, no time-out
   * - 24, 25
     - ``0x10034``, ``0x10038``
     - the real pixel-enable windows
   * - 26
     - ``0x000``
     - with a flat panel, ``0x018 |= 8`` and ``0x000 |= 0x04000000`` and no
       ``0x30000000``. Without one, if bit 25 read set, write ``0x30000000``.

The PROM does not write ``0x00c``, ``0x008``, ``0x10018``, ``0x1001c`` or the
capture block in this routine (*software expectation*, PROM 1.1005). A later
routine writes ``0xffffff`` to ``0x10020`` and ``0x10024`` and the complement of
the word at ``0xca000000`` back to it, which is the acknowledge SGI's retrace
handler uses.

The PROM's colour map
---------------------

At the diagnostic screen entries 0 to 10 of the colour map read, as
``R << 24 | G << 16 | B << 8``, ``0x00000000``, ``0xff000000``,
``0x00ff0000``, ``0xffff0000``, ``0x0000ff00``, ``0xff00ff00``,
``0x00ffff00``, ``0xffffff00``, ``0x7f9ebf00``, ``0x0000ff00`` and
``0x0000ff00``, and the gamma map holds the identity ramp ``i * 0x01010100``
(PROM 1.1005 on the model). The report's text is index 7 on
index 10, white on blue, and index 8 is the grey-blue of its background art.

Console frame buffer
--------------------

The console is 8 bits per pixel and linear. Its row stride is the width rounded
up to a multiple of 512 bytes, so a 1024 by 768 console has a 1024-byte stride.
It sits at physical ``0x2000000`` (32 MiB) in PROM 1.1005 and ``0xa00000`` in
PROM 1.0006, 2 MiB mapped uncached (*software expectation*, PROM 1.1005;
*inferred* for the uncached attribute). PROM 1.1005 has no memory descriptor for
it in the fixed list, so the machine must treat the range as RAM that the PROM
may overwrite (*software expectation*). The graphics reservation the Windows
drivers take is separate and is covered with the memory controller in
:ref:`sgi-visws-cobalt`; the board page maps the carve-out as ordinary RAM
(:ref:`sgi-visws-board`).

.. _sgi-visws-arsenic-scan-out:

Scan-out in the model
---------------------

The model scans the normal plane out to a graphic console, on request of the
display front end (a window, or ``screendump`` over QMP with ``-display
none``). The picture is what the registers describe at that moment
(*approximation*; the exact timing is not read by any shipped program).

- **Size.** The width and height are the pixel-enable windows' (``0x10034``,
  ``0x10038``) with the totals in ``0x10004`` (*inferred*, above), not
  ``0x30000`` and ``0x30004``. The width is capped at the fetch pitch, the
  byte width in ``0x30000`` rounded up to whole tile columns divided by the
  pixel size (*approximation*: nothing is known to program a wider window).
  A window that is off (``0xffffff``), totals still 0 or a height of 0 draw
  nothing and show a "Mode not set" screen, not logged: the PROM's timing
  step writes the totals as 0 first (above). The plane is drawn while bit 0
  of ``0x3000c`` is set. Sizes over 4096 either way are not drawn and are
  logged. A guest that never programs the windows
  shows nothing; every shipped writer does.
- **Fetch.** Linear (bit 1 of ``0x3000c``): lines start at the address in
  31:9 and are a tile-column count rounded up times 512 bytes apart when
  ``0x30000`` has a remainder, and the visible width in bytes apart when it
  has none (*inferred*, above). Otherwise 31:9 gives a list of
  16-bit tile numbers, one per tile, row by row. Tile ``n`` is at
  ``n << 16`` and holds 128 lines of 512 bytes, as the tile geometry above.
  Only RAM is fetched: a line, tile list or tile that is not RAM, an entry
  with bit 15 set on a machine with under 2 GiB for one, reads as zero and is
  logged once as a guest error (*approximation*; what the hardware fetches
  there is *unknown*).
- **Pixels.** The depth in ``0x30000`` bits 14:13 and the type in bits 4:2 of
  the first mode word at ``0x48000`` give the format, and the mode word's
  buffer mode must be 3. 8 bits with type 0 is an index into the colour map
  at ``0x50000`` (entry ``R << 24 | G << 16 | B << 8``, the map selected by
  bits 9:5 of the mode word). 16 bits with type 6 is red in 15:11, green in
  10:6 and blue in 5:1, and with type 4 red in 14:10, green in 9:5 and blue
  in 4:0. 32 bits with type 5 is red in 31:24, green in 23:16 and blue in
  15:8. Words are read little-endian from memory. Showing a 15 or 16-bit
  pixel at 8 bits a channel widens each component by replicating its top bits;
  no shipped software or published source says what the chip does
  (*approximation*, *unknown*, cobalt commit ``ba21e08``). A true-colour pixel goes
  through the colour map a channel at a time when the mode word selects a map
  other than the first. Every colour then goes through the gamma map at
  ``0x60000``, one entry per channel value, unless bit 10 of the mode word is
  set. The 16 and 32-bit formats are the O2 page's types with the engine's
  channel positions, because the byte order the display reads is *unknown*
  (above), so they are an *approximation*. Any other combination, and the
  10-bit and 12-bit types, show a "not modelled" screen and are logged. The
  window ID plane is not drawn, and every pixel takes the first mode word; a
  guest that enables it is logged.
- **Overlay.** While bit 0 of ``0x20008`` is set, an 8-bit plane is fetched
  from the tile list at bits 31:9 of that word: 16-bit entries, one per tile,
  row by row, each tile 512 bytes by 128 lines as the normal plane's. Its
  width is the tile columns of ``0x20000``, the whole columns in 12:5 plus one
  if the remainder in 4:0 is not 0, and the rectangle it covers is the normal
  plane's, from the same origin (*inferred*: the form and the width are the
  normal plane's by analogy, and the drivers write them that way, *software
  expectation*; the cobalt repository's display page at commit ``ad1693e``).
  Index 0 is clear and shows the normal plane. Any other index ``v`` is
  colour map entry ``0x1100 + v``, always through the gamma map, whatever the
  mode word says about bypass, and is drawn above the normal plane and below
  the cursor (*inferred*: the Windows 2000 display driver describes this
  plane as 8-bit colour index with transparent index 0 and writes its palette
  from entry ``0x1100`` up, skipping 0, *software expectation*; the order is the
  O2 display chip's). The pixels of a line past the overlay's own columns, and
  those whose tile list or tile is not RAM, are clear, and the overlay is
  drawn only while the normal plane is (*approximation*). The overlay has no
  linear form here, and the model reads no other bit of ``0x20008``
  (*approximation*). The Windows 2000 driver draws its software pointer and
  the text caret here when the hardware cursor cannot hold them
  (*software expectation*). What the hardware shows for the other overlay
  indices, the overlay's double buffering and its timing against the normal
  plane are *unknown*. The GPU compose does not draw the overlay.
- **Cursor.** While bit 0 of ``0x70004`` is set the 32 by 32 glyph at
  ``0x78000`` is drawn over the picture with its top-left corner at the 12-bit
  two's complement position in ``0x70000`` (x in 11:0, y in 27:16): two bits a pixel,
  leftmost in the top bits of each dword, two dwords a row, value 0
  transparent and 1 to 3 the colours at ``0x70008`` to ``0x70010``. Bit 1
  draws a crosshair through the position in the first colour instead. The
  cursor bypasses the gamma map. The placement is the O2 page's, without its
  timing corrections (*inferred*, *approximation*).
- **Off.** With the plane off the console shows a "Display off" screen.
- **Viewers.** The picture goes to the console and to a ``display-shm``
  viewer as lines of 0x00RRGGBB. With ``x-gpu=off`` the
  display back end composes it on the CPU, from the registers and the frame
  buffer's bytes in guest RAM. With ``x-gpu=gpu`` it never does: the engine's
  GPU compose of the same plane (:ref:`sgi-visws-cobalt-gpu`) is the picture.
  A viewer that imports GPU images is lent that compose in its own memory. The
  console, a screendump and a viewer of shared memory are given it read back
  from the GPU, for any plane the registers describe, in strips where its pages
  exceed the engine's pool; the update waits for the read with the main loop
  lock held. The
  words equal the CPU's compose, so the two modes show the same picture
  (*approximation*, as the CPU's is). A compose the GPU cannot make is a
  device fault that stops the machine (:ref:`sgi-visws-cobalt-gpu`), not a
  picture drawn by the CPU. The model has no way to know the guest stored to
  the frame buffer, so each sample is a new picture. While the cursor is
  shown its position goes to a viewer as the guest cursor, and a viewer is told
  there is none while it is hidden, so the head offers pointer steering
  (:ref:`sgi-follow-pointer`).
- **Trace.** The ``sgi_arsenic_plane`` trace event decodes the plane on every
  write of ``0x30000``, ``0x30004`` and ``0x3000c``: the size, the pixel
  format, whether it is linear, and the frame buffer address or the tile list
  address.
- **Frame period.** The retrace interrupt and the line counter run at the
  dot clock in ``0x004`` (27 MHz times ``M`` over ``N`` divided by ``2^P``
  while run is set) and the totals in ``0x10004``. Until the guest sets both
  the model uses 75 Hz and 800 lines, and a write to either restarts the
  frame (*approximation*).

.. _sgi-visws-arsenic-panel:

Mode and panel fallback
-----------------------

The PROM chooses its mode record from bits 7:5 of the panel status byte
(*software expectation*, PROM 1.1005):

.. list-table::
   :header-rows: 1
   :widths: 30 70

   * - Panel id
     - Mode record
   * - 3
     - 1024 by 768 at 60 Hz
   * - 4
     - 1280 by 1024 at 60 Hz
   * - 5, the 1600SW panel
     - 1600 by 1024 at 60 Hz, 1670 by 1080 total
   * - anything else, or no answer
     - 1024 by 768 at 75 Hz: pixel clock 78,750 kHz, 1312 by 800 total, ``M N P`` of
       35, 6 and 1

With no device on the I2C bus both lines read 0, there is no answer, and the
PROM falls back to 1024 by 768 at 75 Hz with no flat panel. The NT miniport then
falls back to its own mode table the same way (*software expectation*, floor,
unreviewed). Without a panel selected the model has none, so the PROM's console is
1024 by 768 at 75 Hz (*approximation*). The mode tables, the 26 rows of PROM 1.1005 and the 27
of the NT miniport, agree on clock, totals and ``M N P`` in 24 rows, and are in
the cobalt repository's display page.

The flat-panel status device
~~~~~~~~~~~~~~~~~~~~~~~~~~~~

What the programs do on the flat-panel bus, and what the model does about it.
"PROM" is PROM 1.1005. "NT miniport" is SGI's NT 4.0 display miniport from the
Cobalt graphics driver 5.2.4, read by disassembly, and "panel library" is the
``sgiFP.dll`` that driver ships. The PROM and the miniport carry the same
bit-bang routines (the same line masks and the same sequence of start, address,
data and stop), so their transfers are one protocol.

.. list-table::
   :header-rows: 1
   :widths: 40 40 20

   * - Fact
     - Where
     - Rating
   * - The status read is a start condition, the address byte ``0x71`` (the
       device must acknowledge), one data byte answered with a not-acknowledge,
       then a stop. There is no command or register byte.
     - PROM ``0x1140927`` and ``0x11409a5``; NT miniport ``0x1cff0`` with
       transfer routine ``0x1cf50``
     - *software expectation*
   * - The status write is a start, the address byte ``0x70``, one data byte
       and a stop. It is always the byte just read with bit 2 changed.
     - PROM ``0x11409be``; NT miniport ``0x1d062``
     - *software expectation*
   * - Before a transfer the PROM releases both lines and gives up, with no
       answer, unless both read high. Both programs' transfer routines then
       clock out up to nine stop conditions to free a stuck bus before the
       start (PROM ``0x1142f47`` and ``0x1142ea5``, NT miniport ``0x1ce9e``).
     - PROM ``0x1140927``; NT miniport ``0x1ce9e``
     - *software expectation*
   * - The PROM reads the byte up to twice and the miniport up to three times.
       A failed read counts as no panel, and so does an id of 0.
     - PROM ``0x113175c``; NT miniport ``0x119f0`` to ``0x11a0e``
     - *software expectation*
   * - Bits 7:5 of the byte are the panel id. The PROM acts on 3, 4 and 5
       (table above) and treats every other value as no panel. The NT miniport
       treats every non-zero id as a panel.
     - PROM ``0x113175c``; NT miniport ``0x1d03a`` and ``0x11a0e``
     - *software expectation*
   * - Id 5 is SGI's 1600SW digital panel, 1600 by 1024.
     - Linux frame buffer driver, panel names; cobalt display page
     - *software expectation*
   * - For id 5 the PROM writes the status byte back with bit 2 set (ids 3 and 4
       pick their record and write nothing); the NT miniport sets bit 2 for the video power state "on" and clears it
       for standby, suspend and off. Set therefore means normal operation and
       clear means power save, which is also how the cobalt page names it. What
       the panel does when the bit is clear is *unknown*.
     - PROM ``0x1140a05``; NT miniport ``0x1ca7e`` and ``0x1d0a8``
     - *software expectation* (the sense), *inferred* (the meaning)
   * - Bit 0: the panel library's EDID writer reads the byte, clears the bit
       and writes it back before the first EDID byte, then sets it again after
       the last, so the store is writable only while the bit is clear. No
       program reads the bit otherwise.
     - panel library ``sgiFP_SetEDID`` ``0x600018c8`` (the clear is the
       ``and al, 0xfe`` at ``0x6000195b``)
     - *software expectation* (use), *inferred* (meaning)
   * - Bit 3: ColorLock clears it for a whole calibration run and writes the
       saved byte back afterwards. What it gates is *unknown*.
     - ``ColorLock.exe`` ``0x407c0c`` to ``0x407cb7``, restore ``0x407de5``
     - *software expectation* (use), *unknown* (meaning)
   * - Bits 4 and 1: every program writes back what it read, and none reads
       them.
     - same
     - *unknown*
   * - With a panel the NT miniport lists only the mode records that carry the
       flat-panel timing flag (``0x1000``) and not the key flag (``0x2000``),
       which in its table is 1600 by 1024 at 60 Hz alone, and leaves the other
       records unlisted. Without a panel it lists the records without the flag.
     - NT miniport ``0x1afa2`` to ``0x1afc3``
     - *software expectation*
   * - Both Windows 2000 display drivers find the panel from the drive windows
       the PROM left set (the two registers at ``0x10028`` and ``0x1002c``),
       not from the bus.
     - cobalt display page, framebuffer-driver floor
     - *software expectation*, floor, unreviewed
   * - With a panel the NT miniport reads an EDID over this bus at the write
       addresses ``0xa2``, ``0xa6`` and ``0xa0``: it writes offset 0, then in
       a second transfer reads 256, 256 and 128 bytes, and accepts a block whose version byte
       is 1 or 2 and whose checksum is zero. A device that does not answer is
       retried and ignored. ColorLock reads the second 128 bytes of the store
       (offset ``0x80``) the same way. The miniport takes only the physical
       size from it (bytes ``0x15`` and ``0x16`` in centimetres) and the
       information request returns the version, gamma and power-management
       bits too.
     - NT miniport ``0x1d0ea``, ``0x1d182`` and ``0x1d20e``; ColorLock
       ``0x407df9``
     - *software expectation* (transfers), *unknown* (the bytes and which of
       the three addresses answers on a panel)
   * - The Windows XP build 2223 boot video driver reads only the drive windows
       at ``0x10028`` and ``0x1002c`` to choose one of two mode records. It
       never reads ``0x010`` and has no I2C routine, so it does not depend on the
       flat-panel status device.
     - chips ``88df3b2a``, ``software/visws/hal-builds/xp-2223.md``
     - *software expectation*, for build 2223 only, not shipped XP
   * - A second device at ``0x50`` takes instruction bytes of the form
       ``(channel or 0x24) << 2`` (read), ``(channel or 0x28) << 2`` (write,
       then a data byte) and ``(channel or 0xf8) << 2`` (a one-byte
       transfer), with levels 0 to 63. The panel library reaches it for
       brightness through a raw-transfer request of the display driver, and
       reads the byte back without a repeated start. The model is
       :ref:`below <sgi-visws-arsenic-brightness>`.
     - panel library ``sgiFP_SetBrightness``, ``sgiFP_GetBrightness``
       (``getPot`` ``0x600011f4``, ``setPot`` ``0x60001288``); NT miniport
       ``0x1348a``
     - *software expectation* (address and form), *unknown* (what the
       channels dim)

The model implements the status device, and only when the ``x-panel-id``
property of ``sgi-arsenic`` is set to a panel id from 1 to 7 (the default, 0,
is no panel and keeps the behaviour above). It answers the two addresses
``0x70`` and ``0x71``, returns the id in bits 7:5 and bit 2 as last written, and
returns 0 in the other bits. A write changes bit 2 only. Reset clears bit 2.
With panel id 5, the 1600SW, it also holds an EDID store (below). The
bus is wired-AND with no clock stretching, takes no time and reads back the
master's own drive, so a read of ``0x010`` returns bit 1 for the clock held low
and bit 0 for the data held low by either side (*approximation*). Any other
address, and the EDID addresses on a panel id other than 5, do not answer, so a
master gets a not-acknowledge (*approximation*). The CRT bus keeps no device.
A panel id the programs treat differently (the PROM ignores 1, 2, 6 and 7) is
passed through as given. Panel ids 3 and 4 have a PROM record and no known
product, and the NT miniport lists only the 1600 by 1024 record for them too.

The EDID store
~~~~~~~~~~~~~~

No dump of any SGI flat panel's EDID is public (the community EDID archive at
its January 2026 state and a web EDID gallery hold no entry from this vendor),
so the model's block is synthesized from what the programs and the records
fix, and every other byte is an *approximation*. What settles it: a read of a
1600SW's store, or an EDID quoted from one.

.. list-table::
   :header-rows: 1
   :widths: 30 50 20

   * - Field
     - Model
     - Rating
   * - Store size and addresses
     - 256 bytes, read at ``0xa2``, ``0xa6`` and ``0xa0`` alike, one store
       (the miniport stops at the first address that answers). A write whose
       first byte is the offset sets the read pointer, which advances by one
       per byte read and wraps at 256. A read with no offset write continues
       from the pointer.
       The panel library's EDID writer clears status bit 0 before its data
       bytes (above), which is what gates the store in the programs. The model
       ignores that bit: every data byte after the offset is refused with a
       not-acknowledge and logged as unimplemented, so the store never changes.
     - *approximation*; the write path is *inferred* from the programs and
       *unknown* in effect
   * - Block 0 (128 bytes)
     - Header, EDID 1.3 (bytes ``0x12`` and ``0x13``), extension count 0 and
       a checksum that makes the 128 bytes sum to zero, which is what both
       programs test.
     - *software expectation* (version and checksum), *approximation*
       (everything below)
   * - Block 1 (bytes ``0x80`` to ``0xff``)
     - All zero, so the 256 bytes also sum to zero. Whether the real second
       half is an extension, a copy or blank is *unknown*; ColorLock reads it
       and requires only a correct checksum.
     - *approximation*
   * - Manufacturer and product
     - ``0x4ce9`` (SGI, the word the O2 kernel's EDID helper accepts: member
       ``crime_i2c.o`` of IRIX 6.3 patch SG0003443, helper at ``0x830``),
       product ``0x1600``, no serial, week and year 0. The product value comes
       from an unverified forum quote of an adapter's EDID, not from the
       panel.
     - *software expectation* (manufacturer), *unknown* (the rest)
   * - Physical size
     - 37 by 24 cm in bytes ``0x15`` and ``0x16`` (the miniport's only use of
       the block), 370 by 237 mm in the detailed timing, from the 0.231 mm pitch
       the O2 X server's table implies. The same forum quote gives 16 by 10 cm,
       which the model does not follow: an adapter with its own
       microcontroller is that quote's source, so it is no evidence for the
       panel's store.
     - *inferred*
   * - Detailed timing 1
     - 106,913 kHz, 1600 by 1024 active in 1670 by 1080 total, the PROM's
       1600SW record; sync offsets and widths 0 and the sync flags digital
       separate, because no record gives them.
     - *software expectation* (active and total), *unknown* (sync)
   * - Other fields
     - Digital input, gamma 2.2, feature byte with only the preferred-timing
       bit, no chromaticity or established timings, unused standard timings,
       the monitor name ``1600SW`` and two unused descriptors.
     - *unknown*

Only panel id 5 has a store. Ids 3 and 4 name panels with no product or record,
and ids 1, 2, 6 and 7 name none, so their EDID addresses stay silent
(*approximation*). The records name no difference between the 320 and the 540
on this bus: both boards carry the same flat-panel option connector, and the
SD1100 connector is the 540's alone.

.. _sgi-visws-arsenic-brightness:

The brightness device
~~~~~~~~~~~~~~~~~~~~~

The command bytes match a Xicor X9221-family dual 64-position potentiometer
(data sheet FN8163): a slave byte ``0101`` plus four address bits, with no
read/write bit, and an instruction byte ``I3 I2 I1 I0 0 P0 R1 R0``. That the
part is an X9221 or a pin-compatible one is *inferred*, from the match alone;
no board marking is held. The model follows the programs' use of it with panel
id 5 only:

.. list-table::
   :header-rows: 1
   :widths: 30 50 20

   * - Fact
     - Model
     - Rating
   * - Address
     - Answers the byte ``0x50`` alone, for a read or a write. ``0x51`` is
       another address on this part and does not answer.
     - *software expectation*
   * - Read a channel
     - Instruction ``0x94`` (channel 1) or ``0x90`` (channel 0), then the
       master clocks one byte back with no repeated start. The device sends
       the wiper and releases the line once the master has acknowledged
       it, so a stop can follow.
     - *software expectation*; the single byte is *approximation*
   * - Write a channel
     - Instruction ``0xa4`` or ``0xa0`` and one data byte, 0 to ``0x3f``,
       which becomes the wiper. A larger byte is refused with a
       not-acknowledge and logged as unimplemented, because the programs
       never send one and nothing says what the part does.
     - *software expectation* (use), *unknown* (above ``0x3f``)
   * - Store a channel
     - Instruction ``0xe4`` or ``0xe0``, a transfer of the wiper to the
       channel's data register, taken when the instruction byte is
       acknowledged (the part takes it at the stop; no program tells the
       two apart).
     - *inferred* (meaning), *approximation* (timing)
   * - Reset
     - The wiper loads from the data register, which survives a reset but
       not a restart of QEMU, and is 0 to begin with, so the library's
       brightness (``0x3f`` minus the wiper) starts at 63. The real
       register's contents, and whether it survives a power cycle, are
       *unknown*.
     - *approximation*
   * - Any other instruction, such as the O2 kernel's ``0xb0`` and ``0xc0``
       data-register read and write (member ``crime_i2c.o`` of IRIX 6.3 patch
       SG0003443, the backlight routine near ``0x2bf8``, read in part), or a
       second data byte
     - Not acknowledged and logged as unimplemented.
     - not modelled
   * - What the two channels dim
     - Nothing: the model does not change the picture. Two lamp banks and a
       coarse and a fine control are both only readings of the records.
     - *unknown*

.. _sgi-visws-arsenic-sensor:

The colour sensor
~~~~~~~~~~~~~~~~~

ColorLock measures through a sensor that clips onto the monitor and plugs into
a port on its back, and it asks whether one is there with the same exchange
(presence test ``ColorLock.exe`` ``0x4080e3``, measurement ``0x416470``). The
exchange is one command byte written to ``0x30``, a wait the application sets,
then four bytes read from ``0x31``. The measurement retries each half up to
400 times with 10 millisecond sleeps (``0x416470``), the presence test seven
times (compares at ``0x408141`` and ``0x4081a1``).
Command ``0`` is the presence test and ``0x0a`` a measurement; the chip, the
meaning of a command and the unit of the reading are *unknown*, and a sensor
that talks over USB instead (the calibration library exports a USB open call)
is not on this bus at all. Whether an unclipped sensor port answers is
*unknown* too.

The model has no sensor unless the ``x-panel-sensor`` property of
``sgi-arsenic`` is on, and the device refuses to realize with it on and any
panel id but 5. With it on, ``0x30`` takes
a command byte of ``0`` or ``0x0a`` and refuses any other with a
not-acknowledge and an unimplemented-access log line, and ``0x31`` sends four
bytes ``00 00 01 00`` and releases the line once the master has acknowledged
the last. The reading is the same for both commands and every time, a
non-zero number chosen because ColorLock divides an application constant by
it (*approximation*). ColorLock copies the four bytes into a 32-bit value
last byte first (the loop at ``0x416533`` to ``0x416561``, from the buffer the
read at ``0x4164f0`` fills), so the first byte is the most significant and
``00 00 01 00`` reads as ``0x100`` (*software expectation*, application side;
the sensor's own byte order is *unknown*). Without the property both addresses give a
not-acknowledge, as before.

Results of runs on the model (not hardware facts, so unrated; ``visws320``,
PROM 1.1005, console on the display, screendumps). With ``x-panel-id=5`` the
PROM's console and menus are 1600 by 1024 and the PROM reads the status byte
twice and writes it back with bit 2 set. Ids 4 and 3 give a 1280 by 1024 and a
1024 by 768 console, and id 1 a 1024 by 768 console with no write-back. Windows
NT 4.0 SP4 with Cobalt graphics 5.2.4 reaches its logon and desktop at
1600 by 1024, shows an ``Invalid Display Settings`` dialog for the 640 by 480
mode it had saved, and lists only 1600 by 1024 at 60 Hz in 256 colours, 32768
colours and true colour, with no 1280 by 1024 mode, as its mode filter says. It
reads the status byte four more times and tries each of the three EDID
addresses 39 times, with no answer (before the EDID store was modelled).
Windows 2000 reaches a 1600 by 1024 true-colour desktop with the same kind of bus traffic; there is no run of it without a panel, and it
finds the panel from the drive windows, so this does not show the id mattered to
it. Without a panel the 12 modes from 640 by 480 to 1280 by 1024 are offered
(an earlier run on the model, not repeated here).

Self-test
---------

The PROM's self-test reads ``0x014`` and expects ``0x666`` (*software
expectation*, PROM 1.1005). Another word, ``0x01c``, starts a built-in self-test
when written: the self-test writes 0, polls bit 31 for completion and reports a
failure when bits 27:24 are non-zero, and reports a code of ``0x7777777`` if
bit 31 never sets (*inferred*). The self-test then walks the registers below bit by bit. Its routine reads the
register, writes it with the mask bits set, reads the dword 4 bytes above (a dummy
read), reads the register, writes it with the mask bits clear, repeats with
``0x55555555`` and ``0xaaaaaaaa`` through the mask, and writes the original value
back. Every register must hold the written bits under its mask, and the dummy
read 4 bytes above each, including unlisted neighbours such as ``0x1001c`` and
``0x8000c``, must answer without a fault or a change of state. A failed walk is a
soft failure: the PROM stores a code, prints it and waits for Esc, and the display
test never halts the self-test (*software expectation*, PROM 1.1005,
prom-console-path page, not yet re-reviewed). The first check reads ``0x014`` and
skips the walk if it is not ``0x666``. The 40 walked registers, address and mask:

.. list-table::
   :header-rows: 1
   :widths: 40 20 40

   * - Register
     - Mask
     - Note
   * - ``0x018``
     - ``0xef``
     - bit 4 not tested
   * - ``0x10004`` to ``0x1004c`` in steps of 4
     - ``0x00ffffff``
     - except ``0x10018``, which uses ``0x7f``
   * - ``0x20000``
     - ``0x3fff``
     -
   * - ``0x20004``, ``0x20008``
     - ``0xffffffe3``
     - the live copy is written too
   * - ``0x30000``
     - ``0xffff``
     -
   * - ``0x30004``
     - ``0xffff0000``
     - height only
   * - ``0x30008``, ``0x3000c``
     - ``0xfffffe03``
     - pointer and bits 1:0
   * - ``0x40000``, ``0x40004``
     - ``0xffffffff``
     -
   * - ``0x70000``
     - ``0xffffffff``
     - cursor position and control
   * - ``0x70004``
     - ``0x3``
     -
   * - ``0x70008``, ``0x7000c``
     - ``0xffffff00``
     - cursor colours
   * - ``0x80000``, ``0x80004``
     - ``0x00ffffff``
     - capture words
   * - ``0x80008``
     - ``0x1f``
     -
   * - ``0x80010``, ``0x80014``, ``0x80018``, ``0x80020``
     - ``0xffffffff``
     -

The built-in test at ``0x01c`` runs only in the extended boot mode, with about
67 million loop iterations before the poll and up to 134 million reads. The PROM
needs bit 31 to read set and bits 27:24 to read clear when it polls
(*software expectation*, PROM 1.1005). The model returns bit 31 set and bits
27:24 clear on every read of ``0x01c``, whether or not the test was started,
and stores every bit under every mask above (*approximation*). No source says
when the hardware sets the bit, or whether it reads set outside a test.

The PROM image's strings "Enable VGA Mode", a boot-menu entry, and "Monitor, Mini
DB15 VGA with DDC2B Control", a device name, touch no display register
(*software expectation*, floor, unreviewed).

The five boot-time writers
==========================

All the programs agree on every field layout. They differ in order, waits and
which optional registers they touch, which is the evidence that the hardware
accepts more than one order. A model that gives the same result for all of them
has the right contract (*software expectation*, floor, unreviewed). In the table,
"NT miniport" is SGI's NT 4.0 display miniport, "boot video" and "frame buffer
miniport" are the Windows 2000 boot video driver and frame buffer miniport, and
"HAL" is the NT 4.0 HAL's boot display.

.. list-table::
   :header-rows: 1
   :widths: 14 17 17 17 17 18

   * - Step
     - NT miniport
     - Boot video
     - Frame buffer miniport
     - HAL
     - PROM 1.1005
   * - ``0x000``
     - ``0x30000000`` last
     - ``0x30000000`` first, never again
     - ``0x30000000`` last
     - not written, ``\|= 0x04000000`` with a panel
     - ``0x20000000`` first, ``0x30000000`` last if bit 25 read set and no panel
   * - PLL ``0x004``
     - clear run, 40 ms, ``0x4101``, 40 ms, run, 1 s, ``0x4101``, 100 ms, then
       value, 40 ms, run, 200 ms
     - clear run, 20 ms, value with run, 20 ms
     - as boot video, value written again after the tile registers, then an 11
       ms stall
     - clear bits above 15, value with run in one write, no waits
     - value with run in one write, 11 ms
   * - ``0x018``
     - ``0xe5``, ``0xe7`` for sync on green, ``0x08`` added, bit 0 cleared with a
       panel and set again by mode flag ``0x2000``
     - ``0xad``, ``0xac`` with a panel, then ``0x10004`` read and discarded
     - ``0xa5``, ``0xad`` with a panel
     - ``0xa7``, then ``\| 0x08``
     - ``0xa7``, ``0xaf`` with a panel
   * - ``0x10018``
     - 4 for hsync flag, 1 for vsync flag
     - 5 if the hsync flag is set, else 0
     - 0
     - 0
     - not written
   * - DID, cursor and capture start positions
     - computed
     - ``0xffffffff``
     - computed
     - DID and capture computed, cursor not written
     - computed
   * - ``0x30000``
     - whole columns, remainder in 32-byte units
     - width rounded up to whole columns, remainder 0
     - whole columns, remainder and depth
     - a precomputed word
     - whole columns, remainder
   * - ``0x20000``
     - full width then pulse
     - 0
     - full width, ``0x2000``, then 0
     - 0 then pulsed
     - ``0x2000`` then 0
   * - ``0x3000c``
     - tile list ``\| 1``
     - base ``\| 3``
     - tile list pointer ``\| 3``
     - base ``\| 3``
     - base ``\| 3``
   * - Stop wait
     - waits for the live bit to clear
     - clear
     - clear
     - clear, no stall, skipped when frozen
     - waits for it to read **1**, and times out after 100 ms, and only runs if
       bits 29:28 of ``0x000`` read 3 and the freeze bit is clear
   * - Colour map
     - wait before every 32nd entry
     - 16 entries, a wait before each
     - wait before every 32nd entry
     - two words, no wait
     - two zero words, a wait before each
   * - ``0x48000`` words
     - not written
     - 32 words of 3
     - first word only: 3 at 8 bits per pixel, ``0x17`` at 32
     - 32 words of 3
     - 32 words of 3

What the hardware does with each difference is *inferred*.

Model limits
============

Each item below is an *approximation* or *unknown*, with what would settle it.

.. list-table::
   :header-rows: 1
   :widths: 30 16 54

   * - Behaviour
     - Rating
     - What would settle it
   * - Reset values of every register
     - *unknown*
     - The specification, or a read-only sample from the PROM monitor after
       power-on and before any operating system has run
   * - Extent of the block, access widths
     - *approximation*, *unknown*
     - The specification, or the PROM's address decode table
   * - Delay of the live copies after a shadow write, and the line rate
     - *approximation*
     - The specification, or a capture of a real machine's registers
   * - Bit 25 and the low nibble of ``0x000``, and the revision the model reads
     - *approximation*, *unknown*
     - The specification, or a boot log from a real machine
   * - The reset value of the two scan-line interrupt registers: both parked at
       ``0xffffff``, so no line latches a bit until software arms one
     - *approximation*
     - A read of ``0x10020`` and ``0x10024`` from a real machine before the
       PROM writes them
   * - Retrace register bits above 3, its write semantics, whether each
       latched bit is a new edge on line 24, and when bit 1 latches with
       interrupt 1 parked
     - *unknown*, *approximation*
     - The specification
   * - Pixel byte order and the little-endian configuration bit
     - *unknown*
     - A frame buffer capture from a real machine
   * - Linear pitch rule (whole tile columns with a remainder in the width
       register, the visible width without one; every writer except one
       untraced PROM console copy branch fits), and the windows' modulus
       (the total, not the total plus one) and inclusive OFF
     - *inferred*
     - The specification, or a capture of a real machine at a mode whose width
       is not a multiple of 512 bytes
   * - What the hardware shows for the 2.2.10 console's height of 480 at
       800 by 600
     - *unknown*
     - A capture of Linux on a real machine, or the specification
   * - What a stop does to scan-out, and the stop-wait sense of the PROM
     - *unknown*
     - A capture of a real machine's stop
   * - Which bits of the panel status byte a panel latches, its reset value and
       whether it keeps bit 2 across a reset; what bits 0 and 3 gate, what bits 4
       and 1 mean, and the effect of bit 2
     - *unknown*, *approximation*
     - A flat-panel 320 or 540, or the specification
   * - The bytes of the 1600SW's EDID store, which of its three addresses
       answers, its write path, and the EDIDs of the other panel ids
     - *unknown*, *approximation* for the 1600SW (the page above)
     - A read of a 1600SW's store, or an EDID quoted from one
   * - What the colour sensor is, what its commands mean and the unit and byte
       order of its reading
     - *unknown*, *approximation* (a fixed non-zero reading)
     - A ColorLock run on real hardware, or the sensor's data sheet
   * - What the brightness device's two channels dim, its reset contents and
       the instructions the part has beyond the three the library uses
     - *unknown*, *approximation* for the use the library makes
     - A 1600SW, or the part's board marking
   * - DDC on the CRT bus, and the panel ids other than 3, 4 and 5
     - *unknown*, not modelled
     - A flat-panel 320 or 540, or the specification
   * - The overlay: colour map entry ``0x1100`` as the palette window, index 0
       clear, gamma always applied, its place between the plane and the
       cursor, and the tile list as its only fetch form
     - *inferred*, *approximation*
     - The specification, or a picture of a real machine's Windows 2000
       desktop with the pointer in the overlay
   * - Cursor, capture block and the 10-bit gamma map
     - *approximation*, *unknown*
     - The O2 page's field tables tested on a real machine
   * - No blit engine exists. The rendering engine and the video in and out
       channels are other blocks
     - not covered here
     - :ref:`sgi-visws-rendering-engine` and :ref:`sgi-visws-video-io`
