.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-visws-jack:

=====================================================
Analog video chips: an I2C master and three chips
=====================================================

Used in :ref:`sgi-visws-board`: the SGI Visual Workstation 320 and 540.

.. seealso::

   Platform page: :ref:`sgi-visws-board`. The channels that carry the pixels:
   :ref:`sgi-visws-video-io`.

SGI's Windows driver ``sgijack.sys`` ("SGI 320/540 Video Jack System Driver")
is not for a PCI card. It reaches a video decoder, a video encoder and an
input expander through one memory-mapped I2C master, and moves no pixels. The
page covers that master and the three chips as the model has them. SGI never
released a specification, so every register below comes from the driver and
most ratings are *software expectation*. The rating words, the sources and the
meaning of "the model" are on the board page (:ref:`sgi-visws-sources`).

Sources
=======

In the chips repository this page draws on
``software/visws/analog-video-option.md`` at chips ``7f0a1bd2`` (the driver
``sgijack.sys`` 5.2.2 for Windows 2000 and NT 4.0), ``software/visws/video-io.md``
at chips ``809466e7`` and ``platforms/visws/README.md``.

Which products have it
======================

Both owner's guides list composite and S-Video input and output as standard
ports (*software expectation*), and the three chips serve those jacks
(*inferred*, from the driver's jack names and chip records). The chips are
therefore most likely on the system board of both products, and the "option
board" the driver's firmware checks refer to is more likely the 540's serial
digital video board (*inferred*; a board photograph would settle it). The
model provides the I2C master and the chips on ``visws320`` and ``visws540``,
and not the serial digital board or the genlock input (*unknown*).

The model's choice
==================

The driver decides whether analog hardware exists from two things: the
firmware's ``SGI REV INFO`` configuration node, and the firmware variable
``AnalogVideo``, which overrides the node whenever it exists and means
"present" only when it starts with ``y`` (*software expectation*). With the
hardware taken as absent the driver never touches ``0xff005000``. The PROM
builds the node, so on the model the driver finds the hardware present unless
the variable says otherwise. An unclaimed window reads as all ones, which sets
every status bit and makes the driver's start-up time out and fail. The model
therefore provides the master, with a status word that always reads idle, and
three chips that accept the driver's transfers (*approximation*). Whether a
real board answers the same way is *unknown*.

The I2C master
==============

The master is ``0x20`` bytes at ``0xff005000``, all accesses 32 bits wide
(*software expectation*).

.. list-table::
   :header-rows: 1
   :widths: 14 86

   * - Offset
     - Use by the driver (*software expectation*)
   * - ``+0x00``
     - Reset and mode. The driver writes ``0x80``, waits, then writes 0.
   * - ``+0x10``
     - Status when read and command when written. The driver polls bit 0
       (bus busy), bit 4 (transfer in progress), bit 5 (waiting for
       acknowledge) and bit 7 (bus error), each until it clears.
   * - ``+0x18``
     - The data byte, in and out.

The other words of the window are reachable from user mode through the
driver's controller controls. The model stores them as plain words
(*approximation*).

The status word reads 0 whatever was written, so a transfer is complete as
soon as its command is written (*approximation*). The commands the driver
writes are 4 and 5 (start, the second for a read or repeated start), 1
(continue), 3 (receive a byte) and 0 (finish) (*software expectation*; their
names are *inferred*). The model reads the driver's two sequences as follows
(*approximation*):

- A start makes the next data byte an address byte. Its bit 0 clear selects a
  write, and a chip with registers then takes a register number and then
  value bytes. The expander has no register number.
- An address byte with bit 0 set selects a receive. A receive command then
  loads the data word from the selected chip's register, the one last named.
- An address no chip answers stores nothing and a receive from it leaves the
  data word as it was.

How the real controller frames bytes and whether it signals no acknowledge are
*unknown*.

The chips
=========

.. list-table::
   :header-rows: 1
   :widths: 18 16 66

   * - Chip
     - Write address
     - Model
   * - Video decoder
     - ``0x48``
     - Registers 0 to ``0x1f``, plain bytes. The driver's table names register
       0 the chip version and ``0x1f`` the status.
   * - Video encoder
     - ``0x88``
     - Registers 0 to ``0x7f``, plain bytes. The driver's table covers
       ``0x26`` to ``0x7f``.
   * - Input expander
     - ``0x40``
     - One input byte, which reads 0.

The register tables and the standards the driver loads are the driver's own
(*software expectation*). That the decoder is a Philips SAA7111A and the
encoder an SAA7121-family part is *inferred*, from the register tables.
Every chip register resets to 0 and keeps what is written, so the chip version
and the status read 0, no signal is reported and the expander's board-version
bits read 0 (*approximation*; the reset values are *unknown*). The driver
checks none of them.

Model limits
============

.. list-table::
   :header-rows: 1
   :widths: 40 16 44

   * - Behaviour
     - Rating
     - What would settle it
   * - Status always idle, no timeout or error, the byte framing above
     - *approximation*
     - The I2C master's specification, or its decode in the PROM
   * - Which ASIC decodes ``0xff005000`` and the reset values of its words
     - *unknown*
     - Lithium or Cobalt documentation
   * - Chip versions, status and the expander's byte (all 0)
     - *approximation*
     - The chip data sheets and a board photograph
   * - No signal source, no routing of jacks to video channels
     - *approximation*
     - A reading of the user library's jack tables
   * - The serial digital board and the genlock input
     - *unknown*
     - A 540 with the board, or its specification

Guest check
===========

The same Digital Media 5.2.2 pack installs ``sgijack`` in Windows 2000 and
Windows NT 4.0 on ``visws320``. After the restart both start with no error,
the driver has run its I2C transfers (the data word at ``0xff005018`` holds
``0x92`` or ``0x12`` after a run) and both desktops still draw (on
the model). NT 4.0 lists the driver as started and Windows
2000 lists it under hidden non-Plug and Play drivers with code 24, as for the
audio driver.

The control panel (``sgivcp.cpl``, "Silicon Graphics Video Control") opens on
both systems with the composite and S-Video jacks selectable and the serial
digital jacks and the reference input marked unavailable, and its color
controls show the driver's defaults (*observed*). The driver keeps a copy of
the decoder and encoder registers it wrote under
``Services\sgijack\Parameters`` in the Windows 2000 registry (*observed*).
The jack's routing to the video channels is not modelled, so no signal comes
in. The PROM's ``SGI REV INFO`` node was not read out directly: the driver
finding the hardware present is the only evidence that it exists (*unverified*).

Tests
=====

``tests/qtest/sgi-visws-io-test.c`` covers the status word, byte reads and
writes of the decoder and the encoder through the driver's sequence, the
expander's byte, the plain words and reset on both products. The state has unit
tests in ``rust/hw/i386/sgi-visws-io``.
