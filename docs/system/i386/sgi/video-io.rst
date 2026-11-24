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
registers and moves no video. The rating words, the sources and the meaning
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

The four channels sit at ``0xf8000000`` and ``0xf9000000`` (the outputs) and
``0xfa000000`` and ``0xfb000000`` (the inputs). The driver maps ``0x80`` bytes
of each and ``0x90`` of the first, to reach register ``0x11`` (*software
expectation*). It makes no PCI call and asks the HAL for interrupt levels 16
to 19 (*software expectation*). Register ``n`` is the 32-bit word at ``8 * n``,
and every driver access is 32 bits wide (*software expectation*).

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

The decode extent of a window is *unknown*. The model decodes ``0x90`` bytes
in each of the four, which covers every register above, and leaves the rest of
the 16 MiB each window is mapped to unassigned (*approximation*). All words
reset to 0 and keep what is written, in any byte lanes (*approximation*: the
reset values are *unknown*, and the odd words between registers, at ``+4``,
``+0xc`` and so on, are not shown to exist).

Status
======

The driver never writes the status register and its interrupt handler reads it
more than once until it stops changing, so it clears on read (*inferred*). No
transfer ever starts, so no condition is raised: the model reads status as 0
and drops writes to it (*approximation*). What each bit means is *unknown*
beyond the driver's own error numbers, so the model sets none.

Interrupts
==========

Each channel has one level-sensitive interrupt, at levels 16 and 17 for the
outputs and 18 and 19 for the inputs (*software expectation*), which the board
page maps to Cobalt entries of the same number (*inferred*). The model has no
interrupt output: with no field boundary there is nothing to raise
(*approximation*). A driver waiting for a field interrupt waits forever, so
capture and play do not complete.

Time stamps
===========

Each channel has a pair of words in the audio engine's first page, a time
stamp and a media stream counter, at ``0xff001340``, ``0xff001348``,
``0xff001350`` and ``0xff001358`` (*software expectation*). The driver zeroes
both words of a pair before it starts a channel and treats them as writable.
The model stores them as plain words and maps them over the audio page, which
keeps its other registers (*approximation*). The latch rule against a field
boundary is *unknown*.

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
   * - No descriptor walk, pixel path, interrupts, field counter or latch of
       the pairs. Output goes nowhere and input returns nothing.
     - *approximation*
     - A specification, and a decision on a frame source and sink
   * - Window decode extent and the words between registers
     - *approximation*, *unknown*
     - The specification
   * - Reset values of every register, status meanings and the read rule
     - *unknown*
     - The specification, or a reading of the PROM if it touches them
   * - Line numbers as Cobalt entries 16 to 19
     - *inferred*
     - A HAL or Cobalt reading that ties the level to the entry
   * - Pixel clock and the sources of the global sync word
     - *unknown*
     - The user library's source tables, decoded

Guest check
===========

SGI's Digital Media 5.2.2 pack, run from a CD image, installs ``sgilivid`` in
Windows 2000 and Windows NT 4.0 on ``visws320``. After the restart the output
windows at ``0xf8000040`` and ``0xf9000040`` hold ``0xb408a``, the value the
driver writes when it creates a channel, and both desktops still draw
(*observed* on the model, not on hardware). NT 4.0 lists the driver as
started. Windows 2000 lists it under hidden non-Plug and Play drivers with
code 24, as it lists the audio driver that plays sound there. No access was
logged as unimplemented. Capture and play were not run, since no field
interrupt exists.

Tests
=====

``tests/qtest/sgi-visws-io-test.c`` covers the registers of all four windows
on both products, byte lanes, the status word, the decode extent, the pairs
and the audio page's counter beside them, and reset. The register state has
unit tests in ``rust/hw/i386/sgi-visws-io``.
