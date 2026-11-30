.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-visws-video-io:

=====================================
Video in and out: four DMA channels
=====================================

Used in :ref:`sgi-visws-board`: the SGI Visual Workstation 320 and 540.

.. seealso::

   Platform page: :ref:`sgi-visws-board`. The chip that holds the counters:
   :ref:`sgi-visws-lithium`. The analog chips on the same path:
   :ref:`sgi-visws-jack`.

The Visual Workstation moves video through four DMA channels, two outputs and
two inputs. SGI's Windows video driver maps one 32-bit register file for each.
SGI never released a specification, so every register below comes from the
driver and most ratings are *software expectation*. The model keeps the
registers, runs a field clock for each started channel and moves pixels
between guest memory and a test pattern, a host file and the other channel
(:ref:`sgi-visws-video-pixels`). The rating words, the sources and the meaning
of "the model" are on the board page (:ref:`sgi-visws-sources`).

Sources
=======

In the chips repository this page draws on ``software/visws/video-io.md`` at
chips ``809466e7``, which reads the driver ``sgilivid.sys`` (Digital Media
5.2.2) and the user library above it, ``software/visws/analog-video-option.md``,
``devices/lithium/audio.md`` and ``platforms/visws/README.md``. The owner's
guides for the 320 and the 540 list composite and S-Video input and output
among the standard ports of both products. The pixel path also draws on the
Audio/Video User's Guide (007-3870-001, chapter 3, including its table of
frame sizes and pixel formats), on the diagnostic ``viddiag.exe`` (61,712
bytes, image base ``0x400000``) and the user library ``sgival.dll`` (66,320
bytes, image base ``0x60060000``) from the same Digital Media 5.2.2 pack, and
on the capture driver ``sgilivfw.dll``, all from the NT 4.0 build.

Which products have it
======================

Both products list video input and output as standard ports (*software
expectation*, owner's guides), and the one driver pack covers both. The model
provides the channels on ``visws320`` and ``visws540``. The 540's optional
serial digital video board adds two serial digital inputs and outputs and a
genlock reference input. It is not modelled beyond the presence byte of its
input expander, which ``-machine visws540,x-sd1100=on`` sets (see
:ref:`sgi-visws-sd1100`); no 320 option of that kind is known (*unknown*).

Windows and registers
=====================

Addresses of the driver's code below are image offsets in ``sgilivid.sys``
from the Windows NT 4.0 build of SGI's Digital Media 5.2.2 pack (17,648
bytes, image base ``0x10000``). No firmware registry entry names that driver
image. Every statement cited this way is a *software expectation*.

The four channels sit at ``0xf8000000`` and ``0xf9000000`` (the outputs) and
``0xfa000000`` and ``0xfb000000`` (the inputs). The driver maps ``0x80`` bytes
of each and ``0x90`` of the first, to reach register ``0x11`` (*software
expectation*). It makes no PCI call and asks the HAL for interrupt levels 16
to 19. The driver's setup code (``0x105b2`` to ``0x105e3``) ties each window to
one interrupt level and one time stamp pair: ``0xf8000000`` to level ``0x10``
and the pair at ``0xff001350``, ``0xf9000000`` to ``0x11`` and ``0xff001358``,
``0xfa000000`` to ``0x12`` and ``0xff001340``, ``0xfb000000`` to ``0x13`` and
``0xff001348``. Register ``n`` is the 32-bit word at ``8 * n``, and every
driver access is 32 bits wide.

.. list-table::
   :header-rows: 1
   :widths: 14 16 70

   * - Register
     - Offset
     - Use by the driver (*software expectation*)
   * - 0
     - ``+0x00``
     - Control. The driver writes 0 to stop, 3 to start an output and
       ``0x1003`` to start an input.
   * - 1
     - ``+0x08``
     - Status. The driver reads it and never writes it.
   * - 2
     - ``+0x10``
     - Channel configuration, written twice with bits 1:0 clear and then set.
   * - 3
     - ``+0x18``
     - Next descriptor. One 4 KiB table of page frame numbers per field. The
       table's physical address is ``(value & ~7) << 4``, so bits 27:3 hold
       bits 31:7 of it, and the driver sets bits 2:0 (the driver shifts the
       low 32 bits of the address right by 4 at ``0x132f2`` and drops the
       upper half; the field's width in the hardware is *unknown*).
   * - 4 to 15
     - ``+0x20`` to ``+0x78``
     - Per-field offsets, sizes, blanking, windows, scale and pixel format,
       one even and one odd register for each field (laid out under
       :ref:`sgi-visws-video-fields`).
   * - ``0x10``
     - ``+0x80``
     - Genlock delay of an output.
   * - ``0x11``
     - ``+0x88``
     - Global sync word, in the first window only. The driver stores
       ``0xe79`` at load.

The driver writes register 3 as the table address with bit 2 and bit 1 set and
bit 0 set for the second field of a frame (``0x11866`` to ``0x118c9``). Its
handler reads bit 2 back (``0x1291b``) and its deferred routine reports an
error when the bit is still set (``0x12c64``, ``0x12d45``), so the engine
clears bit 2 when it takes the pointer. That the engine does so at a field
boundary is *inferred*.

The decode extent of a window is *unknown*. The model decodes ``0x90`` bytes
in each of the four, which covers every register above, and leaves the rest of
the 16 MiB each window is mapped to unassigned (*approximation*). All words
reset to 0 and keep what is written, in any byte lanes (*approximation*: the
reset values are *unknown*, and the odd words between registers, at ``+4``,
``+0xc`` and so on, are not shown to exist).

Status
======

The driver never writes the status register. Its handler (``0x128ac``) reads
it and, when bit 1 is set, processes the field and reads it again until bit 1
is clear (``0x129b5`` to ``0x129c9``), so it clears on read (*inferred*). The
parity of a field is bit 12 of an output's status and bit 17 of an input's
(``0x12951`` to ``0x1295d``). The model sets bit 1 at each field boundary of
a started channel, with the parity bit set on the second field and clear on
the first, and clears the word when the guest reads it (*approximation*). A
monitor read shows the word and clears nothing. Writes to it are dropped. What
the other bits mean is *unknown* beyond the driver's own error numbers, so the
model sets none: no underflow, overflow or sync loss is ever reported.

Interrupts
==========

Each channel has one level-sensitive interrupt, at levels 16 and 17 for the
outputs and 18 and 19 for the inputs, the levels the driver asks the HAL for.
The board page maps them to Cobalt entries of the same number (*inferred*).
Delivery showed on the model for the first output and both inputs:
the HAL delivered each channel's vector to ``sgilivid.sys`` in Windows NT 4.0
runs that logged each window access, the first output and the second input
for ``viddiag`` and the first input for VidCap. The second output was not
started by an application.

A channel starts counting fields when the driver writes control bit 1 (3 for
an output, ``0x1003`` for an input) and stops when it clears it. A field is
half the frame the output's timing registers describe (`Timing`_): 16.683 ms
for the 525 line values, 20 ms for the 625 line values (*approximation*: the
fields of a real frame differ by a line; genlock and the input source's own
timing are not modelled). At each boundary the model:

- takes the pending next-descriptor pointer if bit 2 of register 3 is set and
  clears that bit, and names the field by its bit 0; with no pointer pending
  the parity alternates, starting with the first field when a channel starts
  (*approximation*: the model does not read the table or the pixels, and does
  not know whether a buffer was queued);
- sets the status bits above and raises the channel's line, which stays high
  until status is read;
- latches the channel's time stamp and counter (below).

The handler calls the debugger's break routine when it reads status and finds
neither bit 1 nor the general-purpose input bit (``0x128e0`` to ``0x128ed``).
A guest that is slower than one field can then see a second interrupt for a
condition its first run already collected in its re-read loop. The model
therefore does not raise the line for a field that passes between a status
read that returned bits and the next read that returns none, and the
suppression lasts at most one field. The cap is there because the handler
leaves without a second read when the parity bit disagrees with its own field
count (``0x129ce`` to ``0x129dc``), and a latch held until a zero read would
then never be released. The rule is an *approximation*; an I/O APIC style
in-service latch would behave the same way, and whether Cobalt has one is
*unknown* (see :ref:`sgi-visws-cobalt`).

Time stamps
===========

Each channel has a pair of words in the audio engine's first page, a time
stamp and a media stream counter, at ``0xff001340``, ``0xff001348``,
``0xff001350`` and ``0xff001358``, assigned to the windows as above. The
driver zeroes both words of a pair before it starts a channel and treats them
as writable.

The handler reads the pair for each field. It takes bit 0 of the counter as a
flag apart from the count in bits 31:1 (``0x11638`` to ``0x11644``), and its
deferred routine compares the flag with the field id of the buffer in flight
(``0x12c5a`` to ``0x12c7e``). That the flag is the parity of the field that
just ended is *inferred*. At each field boundary the model writes the stamp in
microseconds since reset, the audio page's counter's unit and epoch, adds one
to the field count and sets bit 0 to the parity (*approximation*). With bit 0
held at zero the driver never completed a buffer for a second field
(on the model, NT 4.0, in runs that logged each window access). The
latch rule against the real field boundary is *unknown*.

The system time counter at ``0xff001200`` that the driver also reads is the
audio engine's; the video model does not carry a second one
(:ref:`sgi-visws-lithium`).

.. _sgi-visws-video-fields:

Field registers and the descriptor table
========================================

Each field has its own bank of registers: the first field uses registers 4,
6, 8, 10, 12 and 14 and the second 5, 7, 9, 11, 13 and 15, and bit 0 of the
next-descriptor value names the bank (*software expectation*, driver
``0x12ef0`` and ``0x1305c``). The driver reprograms the bank and register 3
for every field. Bit positions below are those of the words the driver and
``sgival.dll`` compose, and every one is *software expectation* unless the
row says otherwise.

.. list-table::
   :header-rows: 1
   :widths: 12 44 44

   * - Register
     - Output channel
     - Input channel
   * - 4, 5
     - Bits 11:0 offset, bits 31:12 stride
     - Same
   * - 6, 7
     - Bits 11:0 bytes in a line, bits 31:12 lines
     - Pages in the table
   * - 8, 9
     - Bits 9:0 horizontal blank, 19:10 active
     - Bits 9:0 first column, 19:10 last column, 29:20 filter count, 31:30
       filter
   * - 10, 11
     - Bits 9:0 top blank, 19:10 active, 29:20 bottom blank
     - Bits 9:0 first line, 19:10 last line, 29:20 start of field
   * - 12, 13
     - Bits 9:0 horizontal place, 19:10 vertical place, 29:20 width, 31:30
       filter
     - Bits 7:0 horizontal scale, 15:8 vertical scale
   * - 14, 15
     - Bits 3:0 pixel format, bit 4 notch filter, 7:5 clamp and expand, 8 and
       up ten-bit byte order
     - Bits 7:0 alpha, 11:8 pixel format, bit 12 dither, bit 13 ten-bit byte
       order

A transfer starts at byte ``offset`` of the first page of the table. The
library sets ``offset`` to the low 12 bits of the field's address, plus one
line for a field that starts on the second line of an interleaved frame, and
``stride`` to the line pitch plus the padding of a line for an interleaved
frame and to the padding alone otherwise (``sgival.dll`` ``0x60069608``, and
the values on the wire in the NT 4.0 runs: ``0x20`` for a separate field,
``0xb40b40`` and ``0xb40000`` for the two fields of an interleaved 720 pixel
frame of 4-byte pixels). That ``stride`` is the number of bytes the engine
skips after each line, and not the pitch, is *inferred*: it is the only
reading under which one rule gives both layouts. The library takes 4 bytes
off the padding when a line is not a multiple of 8 bytes, which says the
engine moves lines in units of 8 bytes (*inferred*).

The table holds one 32-bit little-endian page frame number for each 4 KiB
page of the field's buffer, up to 1024 (*software expectation*, driver
``0x12456`` to ``0x12482``; entries past the buffer are zero and a zero
inside the buffer fails the driver's own request). The engine reads the
pages the field spans, from the table's first entry on.

The output channel's line geometry and the input's capture window use one
coordinate system, in clocks across and in lines down a field's raster.
SGI's defaults for a 525 line picture put the output image at column 138 and
line 17, 720 pixels by 243 lines, and the input's window at columns 136 to 855
(inclusive) and lines 17 to 259, and the loopback tests need the two to
coincide (``sgival.dll`` ``0x60068758`` and ``0x60068578``; the NT 4.0 runs).
The model therefore reads input column *c* as output column *c* + 2 and line
*l* as line *l* (*inferred*).

.. _sgi-visws-video-formats:

Pixel formats
=============

The 4-bit format number gives the size of a pixel: formats 0 to 2, 6 to 8 are
4 bytes, 3 to 5 and 10 are 2 bytes and 9 is 1 byte (``sgival.dll``
``0x60067df2``; *software expectation*). What the numbers are comes from
SGI's diagnostic and capture driver, and the model uses these:

.. list-table::
   :header-rows: 1
   :widths: 10 36 54

   * - Format
     - Pixel
     - Evidence
   * - 0
     - 8-bit red, green, blue, alpha in memory order
     - ``viddiag.exe`` lists "8-bit RGBA" in its colour space list and builds
       the output buffer in that order (``0x4054b6``); the driver programs 0
       for it (*software expectation*)
   * - 2
     - 8-bit blue, green, red, alpha in memory order
     - VidCap's default "Uncompressed 32 bit BGRA" makes the driver program
       format 2 (on the model, NT 4.0); the byte order is the
       capture driver's label (*software expectation*)
   * - 4
     - 8-bit YCbCr 4:2:2, bytes Cb Y Cr Y (UYVY)
     - ``viddiag.exe`` "8-bit YCbCr 4:2:2" is 2 bytes a pixel, chroma then
       luma (``0x4054b6``); VidCap's "Uncompressed 16 bit UYVY"
       (*software expectation*)
   * - 7
     - 10-bit YCbCr 4:2:2: a 16-bit little-endian word of chroma then one of
       luma, the sample in the top bits
     - ``viddiag.exe`` "10-bit YCbCr 4:2:2"; its expected result for
       an 8-bit sample is the byte in the high half of the word
       (``0x405552``); how the 10 bits sit in the word is *unknown* beyond
       that
   * - 1, 3, 5, 6, 8, 9, 10
     - Not modelled
     - Sizes only; VidCap lists 24 and 16 bit BGR and 8 bit grey, and which
       numbers they are is *unknown*

Cb and Cr alternate along a line, Cb in the even column of the image
(*software expectation*, ``viddiag.exe`` ``0x405890``); on input the model
puts Cb on the even columns of the raster (*approximation*). Conversions in the
model (*approximation* unless the row says otherwise):

- A format 0 output pixel becomes YCbCr as ``viddiag.exe`` expects: Y =
  (263 R + 516 G + 100 B + 16896) / 1024, Cb = (450 B - 298 G - 152 R +
  131584) / 1024 and Cr = (450 R - 377 G - 73 B + 131584) / 1024, truncated,
  each put in the high byte of a 16-bit word; chroma is kept at each even
  pixel as (Cb of the pixel before + twice its own + Cb of the pixel after +
  2) / 4, and at the first pixel of a line from that pixel alone
  (*software expectation*: this is the result the loopback colour test
  demands byte for byte).
- A format 4 output byte *b* becomes the word *b* << 8, as the same test
  expects of an input read in format 7 (*software expectation*). A format 4
  input byte is the high byte of the word (*inferred*).
- An input in format 0 or 2 turns YCbCr into 8-bit RGB with the ITU-R BT.601
  studio-range matrix, clamped, and fills alpha from the alpha field
  (*approximation*: SGI's arithmetic and rounding are *unknown*).

.. _sgi-visws-video-pixels:

Pixel path
==========

When a started channel's field boundary finds a next-descriptor pointer
pending (the existing rule above), the model also moves the field:

- **Output.** It checks that the field's registers describe a field the model
  can move and keeps them and the pointer for the loopback below. Only if a
  file is named does it read the field's lines through the table into an
  image of the pixel format, place it on the raster at the channel's
  horizontal and vertical place and append it to the file.
- **Input.** It takes a source image for the field's parity (the field the
  bank names), cuts the window out of it and writes the lines through the
  table in the input's pixel format. Anything outside the source image reads
  as black (Y 16, Cb and Cr 128; the real blank level is *unknown*). With a
  scale set, format 4 is scaled first, as under :ref:`sgi-visws-video-scaling`.

A boundary that finds no pointer moves nothing, and the model reports no
underflow or overflow (the status meaning is *unknown*). A field the model
cannot move completes as before, without data, and the shell logs it once:
a scale register other than 0 on an input in a pixel format other than 4 or
on a window of an odd number of columns (scaled capture), a width that
differs from the bytes in an output line (scaled output), a nonzero filter
field, a pixel format outside the table above, or a table that cannot be
read. The channel's configuration word, register 2, chooses the input source
by bits 5:4: the driver writes 2 for the composite jack (VidCap and the
scaling test) and 3 for the serial digital input 1 with its internal
loopback path, which the colour and clip tests use (*software expectation*,
the NT 4.0 runs). Bits 7:6, the loopback source, were 0 in both
(*software expectation*).

**Loopback.** An input whose source is 3 takes the image the lowest-numbered
running output channel last put out for the same field parity. The input
reads the output's buffer again from guest memory at its own boundary, from
the registers and pointer the output took, so it sees what the buffer holds
then, which is newer than the output's field if the guest refilled it since
(*approximation*). Source 3 meaning
"the output channel" is *inferred* from the diagnostic's label. Which output
feeds which input in hardware, and any fixed delay, are *unknown*. An input
whose output has put out nothing for that parity writes nothing.

**Test pattern.** An input of any other source reads a deterministic pattern
as the video signal (*approximation*: a model feature, not hardware). It is
eight 90 pixel bars of 100% colour (white, yellow, cyan, green, magenta, red,
blue, black, the ITU-R BT.601 values) over the top three quarters of the
picture's lines, and a luma ramp from 16 to 235 with neutral chroma over the
rest, with black outside. The picture is 243 lines on columns 138 to 857 and
lines 17 to 259, unless the timing the input follows (see `Timing`_) has 625
lines: then it is 288 lines on columns 144 to 863 and lines 22 to 309, the
library's 625 line input window (*approximation*: the real signal's standard
is the source's). A frame's two fields are its even and odd lines, so the
pattern is the same in every frame, as the scaling test requires.
``x-video-in-pattern=off`` turns the pattern off, and such an input then
writes nothing. The name is a proposal.

**File sink.** ``x-video-out-file=PATH`` appends each field an output channel
puts out to ``PATH``, as a 32-byte header of eight little-endian 32-bit words
(the bytes ``VWFD``, the channel 0 or 1, the field's bank 0 or 1, the column
and line of the image, its width and height in pixels, 0) followed by the
pixels in format 7. The file is created, and truncated if it exists, when the
machine is built. ``x-video-out-max-fields=N`` (default 600, ten seconds, about
420 MB at 720 by 243 pixels and 498 MB at 720 by 288; 0 means no limit) stops
appending after N fields of both outputs together. The write happens in the
field timer, in the main loop and under the global lock. A write error
switches the sink off with a message on the host's error output and can leave a
partial last record. Both names are proposals. The file is a model feature,
not hardware.

The engine takes no time to move a field. The model does the whole transfer at
the boundary, so the guest sees the buffer filled when it sees the interrupt
(*approximation*). It does cost the host time: one output and one input at 720
by 243 pixels, measured as CPU time of the emulator process over 300 field
periods of 16.68 ms with a qtest client on a loaded host, took 1.6 ms a period
from the test pattern, 1.9 ms from the loopback in format 7, 3.3 ms from the
loopback with RGBA on both channels and about 1 ms more with the file sink
(10 to 20 percent of one core for one pair, twice that for two), all in the
main loop under the global lock. Only RAM is read or written: a table entry or
buffer page that names a device window or no memory fails the field, logged
once for the channel as a guest error, so a guest cannot make a transfer write
into the registers it runs on. The sizes the registers ask for are bounded
(4 MiB a field) before anything is allocated. A migration carries the pointer and registers of each
output's last field, not its pixels: the loopback reads them again from guest
memory.

.. _sgi-visws-video-scaling:

Scaled capture
--------------

An input's scale register (12 and 13) holds the horizontal scale in bits 7:0
and the vertical scale in bits 15:8, each 256 times the wanted size over the
window's size, and 0 for no scaling. The user library programs values from 1
to 255, so the hardware only reduces (*software expectation*). In the Windows
2000 build of ``viddiag.exe`` the scaling test programs 0x80 and 0x40 for half
and quarter width, 0x80 and 0x3f in bits 15:8 for half and a quarter of the
243 lines, leaves the window registers and the filter fields as they are, and
sets the table's page count (registers 6 and 7) to that of the scaled picture
and the stride to 0 (*software expectation*). It then scales an unscaled
capture itself to 720 / h by 243 / v pixels in integer division, so 360 and
180 columns and 121 and 60 lines (``0x40845f``), and accepts a mean absolute
difference of at most 5.1 per byte on the analogue inputs (*software
expectation*). The Windows 2000 and NT 4.0 builds of the diagnostic differ in
addresses, and no firmware registry entry names either image.

The model scales format 4 (8-bit YCbCr 4:2:2 in the byte order U Y V Y) and
leaves a field in any other format unmoved, with the reason logged once, as it
does a window of an odd number of columns. It scales each byte lane on its own,
the pass along the line first and then the pass across lines. The luma lane
has one sample per pixel. The Cb and Cr lanes have one per two pixels, and
each scales as a line of its own at the same factor, with the chroma pairs
rounded up to whole pixels. A line of n samples at scale k has the most
outputs m with (n - 2) * k + k / 2 + 256 >= 256 * m, and n when n is 1 (the
rule the user library fits k to: Windows 2000 ``viddiag.exe`` ``0x40545d``,
``sgival.dll`` ``0x6006906a``; *software expectation*). It gives 360 and 180
columns from 720 at 0x80 and 0x40, and 121 and 60 lines from 243 at 0x80 and
0x3f, the sizes the diagnostic compares. A count that rounds up instead would
give 122 lines at 0x80; the hardware's own count is *unknown*. Each output is
the mean of a window 256 / k samples wide, weighted by how much of each sample
it covers, rounded to nearest. The first window starts half a sample early,
and the first and last samples repeat for whatever of a window lies outside
the line. Each line takes whole units of 8 bytes on the bus as an unscaled
line does, so the diagnostic's widths (720, 360 and 180 pixels) pack with no
gap, and the stride and start offset registers apply as they do unscaled.
What is scaled is the window's own picture, so the 625 line input window (720
by 288) gives 360 by 144 at 0x8080 and the last output line still holds picture.

The diagnostic's own scaler along the line is an area-weighted box filter on
8.8 factors, with +0x80 before the divide by 256 and a first window at half a
factor (*software expectation*, NT 4.0 ``viddiag.exe`` ``0x405dc6``). The
model's weights, rounding and half-sample phase follow it. The edge clamp, one
factor for all three lanes (the library computes a second horizontal factor
for the chroma count, equal to k for the seven values the diagnostic programs)
and the same filter across lines are each an *approximation*, and the model's
count rests on the sizes above, not on a capture. A field's two parities scale
as two separate pictures. What the hardware does is *unknown*: the filter and
its taps, the rounding, the number of lines and columns that come out when the
ratio does not divide, the chroma factor for other widths, whether a field's
lines scale together with the other field's, and the effect of the two filter
fields. A capture of a known pattern through scales 0x80, 0x40 and 0x8000 on
a real board would settle them, as would the diagnostic's pass across lines
(NT 4.0 ``0x405c4c``) and its factor routine (``0x405ba2``).

Timing
======

The user library's defaults are 525 lines at 59.94 Hz (858 clocks by 525 lines,
720 active) and 625 lines at 50 Hz (864 by 625), and a freshly loaded output
channel already holds the 525-line values the driver writes (*software
expectation*). The driver has no field for the standard: it stores the output's
registers 8 to 11 as the library composes them, with no 525 or 625 in its code,
so the registers are the only way the engine can learn it (*software
expectation*, read from the NT 4.0 driver and library). Register 8 and 9 hold
the blank and active clocks of a line and 10 and 11 the top blank, active and
bottom blank lines of the first and second field. The library's defaults, as
the driver stores them, are (*software expectation*):

.. list-table::
   :header-rows: 1
   :widths: 24 38 38

   * - Register
     - 525 lines
     - 625 lines
   * - 8 and 9
     - ``0xb408a`` (138 + 720 = 858)
     - ``0xb4090`` (144 + 720 = 864)
   * - 10
     - ``0x23f806`` (6, 254, 2)
     - ``0x248016`` (22, 288, 2)
   * - 11
     - ``0x33f407`` (7, 253, 3)
     - ``0x248017`` (23, 288, 2)

The pixel clock is 13.5 MHz for both standards (*inferred*: the guide
(007-3870-001, chapter 3, p. 64) gives a 27 MHz sample clock with 1440 samples
a line, 720 of them luma, so luma runs at half of it; 13.5 MHz divided by
858 x 525 and by 864 x 625 gives 29.97 and 25.00 frames a second). The model
adds each field's clocks per line times its lines for a frame, and halves it
for a field: 16.683 ms for the 525 line set and 20 ms for the 625 line set
(*approximation*: that the engine's field interrupt follows these registers is
not stated anywhere, and the guest sees only the interval). A set that gives a
field of less than 10 ms or more than 40 ms, or has a field with no clocks or
no lines, is treated as holding no timing, and the model runs the 525 line field
(*approximation*: this keeps a stray write from flooding the host, and what the
hardware does with timing the driver never programs is *unknown*).

An input has no timing registers; the standard belongs to its signal. The model
gives an input the timing of the lowest-numbered running output, or of output 0
when none runs, so a loopback and a test pattern keep the standard the guest
programmed on the outputs (*approximation*: a PAL capture with the outputs
still at their 525 line values runs at 59.94 Hz). The 625 line rasters of the
test pattern are under `Pixel path`_. The half line of PAL's second field,
genlock lock and the delay of a locked output are *unknown*; the Lithium
specification's timing section, or a field interval measured on hardware with a
PAL source, would settle them.

Model limits
============

.. list-table::
   :header-rows: 1
   :widths: 40 16 44

   * - Behaviour
     - Rating
     - What would settle it
   * - Field clock from the output's timing registers at 13.5 MHz, equal
       fields, status, parity, descriptor take, time stamp and interrupt as
       above
     - *approximation*
     - A specification, or a field interval measured on hardware
   * - Descriptor walk, line placement, formats 0, 2, 4 and 7, loopback,
       test pattern and file sink as under :ref:`sgi-visws-video-pixels`; the
       transfer is instantaneous at the boundary
     - *approximation*
     - A hardware capture of a transfer, or the specification
   * - Scaled capture of format 4 as under :ref:`sgi-visws-video-scaling`
     - *approximation*; the hardware filter, rounding and sizes *unknown*
     - A hardware capture of a known pattern through scales 0x80, 0x40 and
       0x8000, or the diagnostic's pass across lines
   * - Scaled capture in other formats, scaled output, the filter fields,
       formats 1, 3, 5, 6, 8, 9 and 10, ten-bit byte order, notch, clamp and
       expand, dither
     - *unknown*, not modelled
     - The specification, or runs with the library's translation of each
       setting
   * - Which output feeds which input, loopback delay, the blank level, and
       the rounding of YCbCr to RGB
     - *unknown*
     - A hardware capture; the user library's source tables decoded
   * - Half line of PAL field two, genlock timing, error and overflow
       status, general-purpose input
     - *unknown*, not modelled
     - The specification
   * - No second interrupt for a field the running handler collects, for at
       most one field
     - *approximation*
     - Whether Cobalt keeps an in-service state per line
   * - Window decode extent and the words between registers
     - *approximation*, *unknown*
     - The specification
   * - Reset values of every register and the status meanings
     - *unknown*
     - The specification, or a reading of the PROM if it touches them
   * - Line numbers as Cobalt entries 16 to 19
     - *inferred*; delivery showed on the model for the second input only
     - A HAL or Cobalt reading that ties the level to the entry, and runs
       that start the other three channels
   * - Pixel clock and the sources of the global sync word
     - *unknown*
     - The user library's source tables, decoded

Guest check
===========

SGI's Digital Media 5.2.2 pack, run from a CD image, installs ``sgilivid`` in
Windows 2000 and Windows NT 4.0 on ``visws320``. After the restart the output
windows at ``0xf8000040`` and ``0xf9000040`` hold ``0xb408a``, the value the
driver writes when it creates a channel, and both desktops still draw
(on the model). NT 4.0 lists the driver as
started. Windows 2000 lists it under hidden non-Plug and Play drivers with
code 24, as it lists the audio driver that plays sound there.

SGI's own tools then ran on both systems with the pixel path. ``viddiag``
(Functional Test, NTSC, internal loopback path) reports "Loopback Color Test
Passed!" for each of its three colour spaces, 10-bit YCbCr 4:2:2, 8-bit RGBA
and 8-bit YCbCr 4:2:2, and "Loopback Clip Test Passed!" for both clipping
regions, Active Video and Half of Active, on NT 4.0 and on Windows 2000
(on the model). The colour test compares the captured buffer with
its own conversion byte for byte, so the RGBA pass says the conversions above
agree with ``viddiag.exe``'s. Before the pixel path these two tests failed.

The scaling test (Input Scaling Test, Composite In) reports "Input Scaling
Test passed!" on NT 4.0 for all nine combinations of vertical and horizontal
Full, Half and Quarter (on the model). It captures a field
unscaled and one of the same parity scaled, scales the first itself and
compares within 5.1 per byte, so the pass says the model's filter is within
that tolerance of the diagnostic's, not that it equals the hardware's. Windows
2000 was not run for it.

VidCap captured the pattern: its preview shows the eight bars
on both systems, and a frame written to disk by Capture Frames on both is a
720 by 480 32-bit BGRA frame, stored bottom first, that equals the pattern
byte for byte, with the first field on the odd rows of the buffer (on the
model). The check is a separate implementation of the pattern but uses
the model's own YCbCr to RGB matrix and chroma placement, so it shows that
the window, the interleave and the orientation are right and says nothing
about SGI's colour arithmetic. The file sink wrote 60 fields
of 699,872 bytes with the header above, the first pixel white, as the cap of
60 allowed. Capture Video, the timed capture, wrote one frame
on NT 4.0 (2 frames per second for 1 second; it equals the pattern).
Windows 2000's Capture Video at 2 fps ended with "No frames captured" in a
guest with 128 MB, and the model is not the cause. To skip frames, VidCap
queues a pair of dummy field buffers for each frame it
skips, before the transfer starts: 14 pairs for 2 fps. The capture library's
debug log shows the queue call failing on the eighth pair, with no channel
register written yet (on the model; the same at 3 fps, while 4 fps needs only 7
pairs and works). The driver answers a failed page lock with a resource error
(*software expectation*, ``0x1242a`` in the 18,288 byte Windows 2000 build of
``sgilivid.sys``). The pairs queued before the first failure grew with the
guest's RAM: 7 at 128 MB, 19 at 256 MB and 38 at 512 MB, where the frames came
back (on the model; that the cause is a limit on locked pages is *inferred*).
NT 4.0 queued 28 at 128 MB and returned frames.

Two defects showed up on the way and are fixed. With the pair of the second
input read at the wrong word and bit 0 of the counter fixed at zero, the
driver never completed a buffer. With a second interrupt raised for a field
that the running handler had already collected, the driver's handler found no
cause and broke into the debugger, which is a blue screen at the interrupt's
level (``KMODE_EXCEPTION_NOT_HANDLED``, ``0x80000003``, ``sgilivid.sys`` on the
stack, NT 4.0); that is the in-service rule above.

Tests
=====

``tests/qtest/sgi-visws-io-test.c`` covers the registers of all four windows
on both products, byte lanes, the status word, the decode extent, the field
clock with its interrupt lines, status and pairs, the parity the descriptor
pointer names, the in-service rule, a monitor read of status, migration of a
running channel, the pairs and the audio page's counter beside them, and reset.
For the pixel path it runs an output into an input through the loopback and
checks the bytes, an output that stopped and restarted, the pattern at known
columns and with ``x-video-in-pattern=off``, a half-scale capture of the
pattern, the file sink with its header and its cap, and a migration between
an output's field and the input that reads it. The field timers are not
saved: a loaded channel restarts its field phase. The register state, the
descriptor walk, the formats and conversions, the pattern, the loopback and
the scaler have unit tests in ``rust/hw/i386/sgi-visws-io``.
A 625 line output's field interval has a qtest too.
