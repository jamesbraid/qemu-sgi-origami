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
registers, runs a field clock for each started channel and moves no video. The rating words, the sources and the meaning
of "the model" are on the board page (:ref:`sgi-visws-sources`).

Sources
=======

In the chips repository this page draws on ``software/visws/video-io.md`` at
chips ``809466e7``, which reads the driver ``sgilivid.sys`` (Digital Media
5.2.2) and the user library above it, ``software/visws/analog-video-option.md``,
``devices/lithium/audio.md`` and ``platforms/visws/README.md``. The owner's
guides for the 320 and the 540 list composite and S-Video input and output
among the standard ports of both products.

Which products have it
======================

Both products list video input and output as standard ports (*software
expectation*, owner's guides), and the one driver pack covers both. The model
provides the channels on ``visws320`` and ``visws540``. The 540's optional
serial digital video board adds two serial digital inputs and outputs and a
genlock reference input; it is not modelled, and no 320 option of that kind is
known (*unknown*).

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
     - Next descriptor. One 4 KiB table of page frame numbers per field, its
       physical address in bits 31:7 with bits 2:0 set by the driver.
   * - 4 to 15
     - ``+0x20`` to ``+0x78``
     - Per-field offsets, sizes, blanking, windows, scale and pixel format,
       one even and one odd register for each field.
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
Delivery was *observed* on the model for the second input only: the HAL
delivered that channel's vector to ``sgilivid.sys`` in Windows NT 4.0 runs
that logged each window access. The other three channels were not started by
an application.

A channel starts counting fields when the driver writes control bit 1 (3 for
an output, ``0x1003`` for an input) and stops when it clears it. A field is
16.683 ms, one NTSC field of 59.94 Hz, whatever the channel's registers say
(*approximation*: PAL timing, genlock and the input source's own timing are
not modelled). At each boundary the model:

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

Timing
======

The user library's defaults are 525 lines at 59.94 Hz (858 clocks by 525
lines, 720 active) and 625 lines at 50 Hz (864 by 625), and a freshly loaded
output channel already holds the 525-line values the driver writes
(*software expectation*). The pixel clock is *unknown*. The model does not
generate timing.

Model limits
============

.. list-table::
   :header-rows: 1
   :widths: 40 16 44

   * - Behaviour
     - Rating
     - What would settle it
   * - Field clock at 59.94 Hz, status, parity, descriptor take, time stamp
       and interrupt as above. No descriptor walk and no pixel path: output
       goes nowhere, input writes nothing and no buffer is checked.
     - *approximation*
     - A specification, and a decision on a frame source and sink
   * - PAL and genlock timing, error and overflow status, general-purpose
       input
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

SGI's own tools then ran on both systems. Before the field clock existed,
``viddiag`` (Functional Test) answered "Cannot Receive Input Message!" to the
scaling and color tests and "Cannot Open Output Path!" to the clip test, and
VidCap's capture did nothing visible. With it, the scaling test reports
"Input Scaling Test passed!", which says only that every field of an unwritten
buffer is identical; the color and clip loopback tests report "Loopback Color
Test Failed!" and "Loopback Clip Test Failed!", as they must, since nothing
carries the output to the input; and VidCap's Single Frame and a timed capture
to disk finish without an error and with black frames (*observed* on the model,
NT 4.0 and Windows 2000 for ``viddiag``, NT 4.0 for the capture).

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
The field timers are not saved: a loaded channel restarts its field phase.
The register state has unit tests in ``rust/hw/i386/sgi-visws-io``.
