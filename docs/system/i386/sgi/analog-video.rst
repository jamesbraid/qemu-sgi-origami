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
at chips ``809466e7``, ``software/visws/option-cards.md`` at chips
``98b3b92b`` (the serial digital board) and ``platforms/visws/README.md``.

Which products have it
======================

Both owner's guides list composite and S-Video input and output as standard
ports (*software expectation*), and the decoder and encoder serve those jacks
(*inferred*, from the driver's jack names and chip records). Those two chips
are therefore most likely on the system board of both products. The input
expander is the exception: it is more likely on the 540's serial digital video
board, which is the "option board" the driver's firmware checks refer to
(*inferred*; a board photograph would settle it). The model provides the I2C
master and the three chips on ``visws320`` and ``visws540``. The 540 can also
set the expander's byte to the one a card with no signal would give (see
:ref:`sgi-visws-sd1100`); the board's signal paths and the genlock input are
not modelled (*unknown*).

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
     - One input byte, which reads 0, or ``0x15`` on a ``visws540`` started
       with ``x-sd1100=on``.

The register tables and the standards the driver loads are the driver's own
(*software expectation*). That the decoder is a Philips SAA7111A and the
encoder an SAA7121-family part is *inferred*, from the register tables.
Every chip register resets to 0 and keeps what is written, so the chip version
and the status read 0 and no signal is reported (*approximation*; the reset
values are *unknown*). The driver checks none of them. The expander's byte is
set out in the next section.

.. _sgi-visws-sd1100:

The serial digital video board (SD1100)
=======================================

The SD1100 is an option card of the 540. It is not a PCI device: it sits in
the 540's own AV connector and its four serial digital channels go straight to
the Cobalt I/O coprocessor (*established*, SGI's SD1100 guide, 007-3866-001).
Software finds it by reading the expander's byte, and the driver pack has no
other test for it (*software expectation*, the video library's probe at image
address ``0x6006b0be``; that the expander is on the card and not on the system
board is *inferred*). When the read succeeds the library lists the serial
digital jacks, the reference input and the dual-link outputs, and when it fails
it lists the analog jacks only.

The byte (*software expectation*, the library's signal-sense function at image
address ``0x6006b0d6`` and the jack driver's store of the board version at
image address ``0x1110c``):

- Bits 5:0 are three pairs of signal-sense bits: bits 1:0 serial digital input
  1, bits 3:2 serial digital input 2, bits 5:4 the reference input. For each
  pair an even bit set means state 0, both clear state 2, and the odd bit
  alone state 1. State 0 is no signal (*inferred*, from the control panel's
  three values "NTSC, PAL or None"; which of the other two is which standard
  is *unknown*).
- Bits 7:6 are the board version, which the driver files in the registry.

``visws540`` takes the option ``-machine visws540,x-sd1100=on`` (default
``off``). ``visws320`` has no such option. With it on, the expander answers
``0x15``: every sense pair reads state 0 and the board version is 0
(*approximation*). The value 0 for the version is the lowest and nothing says
what the shipped card reports (*unknown*; a read of the ``SD1100`` registry key
on a 540 with the card would settle it). That the sense bits of an idle card
read as state 0 and not as a state a connected source also produces is
*inferred* from the same panel strings; a capture of the byte with and without
a source would settle it. The byte is the same after a reset. With the option
off the expander reads 0, which the driver decodes as state 2 on every pair.
The option is machine configuration and the byte is saved state, so a snapshot
taken without the option and loaded with it reads 0 until the next reset.

The model's controller never reports a missing acknowledge (see the model
limits), so the read of the expander succeeds with the option off too, and the
library lists the serial digital jacks on both products whatever the option
says. A 540 or 320 without the card would not acknowledge that address, so the
library would list the analog jacks only (*inferred*, from the record of the
driver's probe). Making the expander fail to acknowledge when the option is off
needs a model of how an absent chip looks at the controller's status word,
which nothing held gives (*unknown*; a trace of the probe on a 540 without the
card would settle it). The option therefore changes the byte and not whether
the library finds a board.

Not modelled (*unknown*), each with what would settle it:

- The serial digital receivers and serialisers and the channel pixel path: the
  four channels keep the analog-path behaviour of :ref:`sgi-visws-video-io`
  whatever the option says. The board's chips are not identified; a board
  photograph or the Cobalt I/O coprocessor's documentation would settle them.
- The reference input and genlock: no signal ever arrives and no lock is
  reported. The guide's genlock delay unit is "CCIR 601 clock cycles"; nothing
  held says how a lock is signalled to software.
- The sense bits following a source: nothing sets a pair to state 1 or 2
  because a source is connected, since the model has no source to connect.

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
   * - Chip versions and status (all 0), the expander's byte (0, or ``0x15``
       with ``x-sd1100=on``)
     - *approximation*
     - The chip data sheets, a board photograph and a capture of the
       expander's byte on a 540 with and without the card
   * - No signal source, no routing of jacks to video channels
     - *approximation*
     - A reading of the user library's jack tables
   * - The serial digital board's receivers, serialisers and channel pixel
       path, and the genlock input
     - *unknown*
     - A 540 with the board, or its specification
   * - A missing acknowledge from an address no chip answers
     - *unknown*
     - The I2C master's specification, or a trace of the driver's probe on a
       540 without the card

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
controls show the driver's defaults on the model. The driver keeps a copy of
the decoder and encoder registers it wrote under
``Services\sgijack\Parameters`` in the Windows 2000 registry on the model.

On ``visws540`` with Windows NT 4.0 and the same pack, the panel lists the
composite and S-Video jacks, the two serial digital input and output jacks and
the reference input. Without ``x-sd1100`` an asterisk follows Serial Digital 1
In, Serial Digital 2 In and Reference In, and with ``x-sd1100=on`` none does
on the model. The composite and S-Video inputs, whose decoder status reads 0,
carry none either. That the asterisk marks a sense other than
state 0, and so means "signal present", is *inferred* from the byte 0 (state 2)
giving it and the byte ``0x15`` (state 0) not; no run produced state 1, and a
byte of ``0x2a`` would show it. Whether the "marked unavailable" reading on
``visws320`` above is this asterisk is *unknown*; a run of the panel on that
product would settle it.

The diagnostic ``viddiag.exe`` lists Serial Digital 1 In and Serial Digital 1
Out with the option on and off, and its screendumps are byte-identical
(same guest, on the model). The jack's routing to the video channels is not
modelled, so no signal comes in. The PROM's ``SGI REV INFO`` node was not
read out directly: the driver finding the hardware present is the only
evidence that it exists (*unverified*).

Tests
=====

``tests/qtest/sgi-visws-io-test.c`` covers the status word, byte reads and
writes of the decoder and the encoder through the driver's sequence, the
expander's byte, the plain words and reset on both products, and the
``x-sd1100`` option on the 540. The state has unit tests in
``rust/hw/i386/sgi-visws-io``.
