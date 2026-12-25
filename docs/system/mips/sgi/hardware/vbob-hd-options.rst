.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-vbob-hd-options:

====================================================
TVO and DM5: video breakout box control channel
====================================================

Used in the Onyx 350 and the Onyx 3000 G-brick pipe, where
``display=dg5-2-tvo`` fits the TVO's box control channel (:ref:`sgi-ip53`,
:ref:`sgi-ip35`); a VPro V12 board's ``dm5`` property fits the DM5's
(:doc:`odyssey`). The TVO is a daughterboard of the DG5-2 display board of an
InfiniteReality pipe, which the Onyx 3000 G-brick holds (:ref:`sgi-ip35`;
*established*, :src:`007-4264-002 43`;
:re:`chips devices/tvo/README.md#1-what-the-tvo-is
@54384fb55f09; established; spec page`) and which a published Onyx 350
owner's build lists (:ref:`sgi-ip53`; *observed*, :src:`graphica-onyx350`).
The DM5 sits in a video breakout box beside a VPro V12 with the Dual Channel
Display option (*established*, :src:`007-4515-001 1`;
:re:`chips devices/dm5/README.md#1-identity-and-role
@54384fb55f09; established; spec page`);
the VPro boards of :doc:`odyssey` fit the machines of
:ref:`sgi-ip30`, :ref:`sgi-ip35` and :ref:`sgi-ip53`.

.. seealso::

   Platform pages: :ref:`sgi-ip30`, :ref:`sgi-ip35`, :ref:`sgi-ip53`.
   Related parts: :doc:`kona` (the pipe the TVO sits on),
   :doc:`odyssey` (the VPro board whose option port reaches the DM5),
   :doc:`xt-hdio` and :doc:`xt-digvid` (the :term:`XIO` video boards that
   are neither of these options).

The TVO and the DM5 are the two options that give a graphics pipe a
high-definition video output through a video breakout box (VBOB). Neither
has a register window, a DMA engine or an interrupt of its own
(*inferred*, :ref:`sgi-vbob-hd-options-interfaces`). The pixels
leave the graphics board on digital video cables, and the host controls the
option only by sending short messages on a serial two-wire bus to one slave,
which this page describes so that the slave can be modelled behind the
graphics model that already carries the bus. "HD GVO" is the product name
for the TVO cabled to a VBOB that carries the TOI option. Every fact about
the messages comes from shipped software read without hardware, so each is
a *software expectation* or weaker, as described in :ref:`sgi-ratings`. The
page records no hardware measurement.

.. _sgi-vbob-hd-options-sources:

Sources
=======

- SGI's *Onyx 3000 Series Graphics System Hardware Owner's Guide*,
  :src:`007-4264-002 43`, for the TVO daughterboard in the DG5 table.
- SGI's *Flashing the VBOB for Use with HD GVO (DG5-2/TVO)*,
  :src:`007-4636-001 1`, for the board set, the cabling and the box
  firmware, and SGI's *Video BreakOut Box* guide, :src:`007-4243-003 8`,
  for the box's inputs.
- SGI's *DMediaPro DM5 Graphics-to-Video-Out User's Guide*,
  :src:`007-4515-001 1`, for the DM5's hosts, cabling and ``gfxinfo`` line.
- The InfiniteReality pipe controller firmware
  (:src:`kona-arm1-6.5.30 address 0x0c00caa4`) and the pipe diagnostic
  (:src:`kona-ir-diagnostic-6.5.30`), read as binaries, for the TVO's
  identity, display-bus words, serial controller and every packet it sends.
- A published Onyx 350 owner's build article and its ``gfxinfo -vv``
  listing (:src:`graphica-onyx350`), cited *observed* for that system, for
  the TVO's part and revision.
- The VPro X server module (:src:`odyssey-x-6.5.30 address 0x16e0390`) and
  kernel driver archive (:src:`odyssey-kernel-6.5.30 address 0x2914`), read
  as binaries, for the DM5's messages.
- The ``hinv`` tool (:src:`irix-hinv-6.5.30 address 0x1000d0a8`), for the
  inventory line that names the XT-HDIO.

.. _sgi-vbob-hd-options-identity:

Identity
========

.. list-table::
   :header-rows: 1
   :widths: 56 14 30

   * - Fact
     - Rating
     - Source
   * - A DG5-2 comes with a "TVO (HD-GVO) daughterboard" that provides two
       high-resolution video outputs and two high-definition graphics TMDS
       video outputs. The DG5 board always sits in the rightmost graphics
       board slot of its pipe.
     - *established*
     - :src:`007-4264-002 43`;
       :re:`kona devices/dg/tvo-option.md#1-names
       @bdc966718490; established; spec page`,
       :re:`chips devices/tvo/README.md#1-what-the-tvo-is
       @54384fb55f09; established; spec page`
   * - HD GVO is the DG5-2/TVO board set with a TOI option in a VBOB,
       joined to it by TMDS cables. ``gfxinfo`` prints ``TVO option
       detected`` on such a system.
     - *established*
     - :src:`007-4636-001 1`, :src:`007-4636-001 2`;
       :re:`kona devices/dg/tvo-option.md#1-names
       @bdc966718490; established; spec page`,
       :re:`chips devices/tvo/README.md#names
       @54384fb55f09; established; spec page`
   * - SGI flashed the VBOB firmware for the DM5, and HD GVO needs
       different firmware. The affected spares are part ``013-2746-004`` or
       later, shipped for HD GVO, and the TOI daughtercard comes out while
       they are flashed. Boxes shipped from manufacturing and spares for the
       DM5 are unaffected.
     - *established*
     - :src:`007-4636-001 1`;
       :re:`chips devices/dm5/README.md#1-identity-and-role
       @54384fb55f09; established; spec page`,
       :re:`chips devices/tvo/placement.md#3-cabling
       @54384fb55f09; established; spec page`,
       :re:`kona devices/dg/tvo-option.md#1-names
       @bdc966718490; established; spec page`
   * - The VBOB's optional input is dual-link TMDS, a DVI standard that is
       sometimes included when the box is bought with HD GVO or DM5.
     - *established*
     - :src:`007-4243-003 8`, :src:`007-4243-003 9`;
       :re:`kona devices/dg/tvo-option.md#1-names
       @bdc966718490; established; spec page`
   * - The DM5 is a daughterboard in a VBOB. It needs a VPro V12 or higher
       with the Dual Channel Display option and IRIX 6.5.16 or later, and
       not every VPro workstation can be upgraded to it.
     - *established*
     - :src:`007-4515-001 1`;
       :re:`chips devices/dm5/README.md#1-identity-and-role
       @54384fb55f09; established; spec page`,
       :re:`odsy devices/display/dm5-option.md#1-what-the-option-is
       @7b992d8a446b; established; spec page`
   * - The DM5 converts the digital pixels to SMPTE 259M (NTSC and PAL
       timing) or SMPTE 292M (720p and 1080i). Two 2-meter DVI cables join
       the display option's DVI (L) and DVI (R) to ``DVI IN 0`` and
       ``DVI IN 1``, and the monitor cable runs from ``DVI OUT``.
     - *established*
     - :src:`007-4515-001 1`, :src:`007-4515-001 2`, :src:`007-4515-001 5`;
       :re:`chips devices/dm5/README.md#1-identity-and-role
       @54384fb55f09; established; spec page`,
       :re:`odsy devices/display/dm5-option.md#1-what-the-option-is
       @7b992d8a446b; established; spec page`
   * - ``gfxinfo`` prints ``DM5 connected to port 0`` when the cables and
       power are right. A VBOB powered after the graphics started needs
       the graphics restarted.
     - *established*
     - :src:`007-4515-001 10`;
       :re:`chips devices/dm5/placement.md#2-cabling-007-4515-001-pp-5-7-established
       @54384fb55f09; established; spec page`,
       :re:`chips devices/dm5/placement.md#3-identity-records-and-the-probe
       @54384fb55f09; established; spec page`
   * - The firmware reads the board identity word and takes the option
       type from bits 21-19 and the channel count as bits 18-16 plus one. Option
       type 3 is a TVO; the GVO option reads 6 (:ref:`sgi-kona-gvo`).
     - *software expectation*
     - :src:`kona-arm1-6.5.30 address 0x0c01dd38`;
       :re:`kona devices/dg/tvo-option.md#2-detection
       @bdc966718490; software expectation; software`
   * - A published Onyx 350 owner's ``gfxinfo -vv`` lists a TVO record with
       part ``030-1511-004`` revision C on a DG5-2 ``030-1242-001``
       revision K.
     - *observed*
     - :src:`graphica-onyx350`;
       :re:`chips devices/tvo/placement.md#2-by-host
       @54384fb55f09; observed; measurement`
   * - The pipe diagnostic has TVO register tests, run by its TVO test
       group. That it also checks the option record's name ``TVO`` and
       part ``030-1511`` and refuses a DG5-8 with a TVO is the reading of
       its strings in the notes, which give no address for them.
     - *software expectation* for the tests, *inferred* for the checks
     - :src:`kona-ir-diagnostic-6.5.30 address 0x100a7298`;
       :re:`kona devices/dg/tvo-option.md#2-detection
       @bdc966718490; software expectation; software`,
       :re:`kona devices/dg/tvo-option.md#3-initialisation-and-mode
       @bdc966718490; software expectation; software`
   * - The firmware's board configuration answer reports option mask
       ``0x40`` for option type 3. Its own table of video-output chip ids
       carries a separate board-type mask, ``0x7e``, for the TVO's ids; the
       two are different numbers and neither derives from the other.
     - *software expectation*
     - :src:`kona-arm1-6.5.30 address 0x0c00d2dc`,
       :src:`kona-arm1-6.5.30 table at file offset 0x41618`;
       :re:`kona devices/dg/tvo-option.md#2-detection
       @bdc966718490; software expectation; software`,
       :re:`chips devices/tvo/registers.md#constants
       @54384fb55f09; software expectation; software`
   * - The TVO has three video-output chips, ids ``0x5e``, ``0x5f`` and
       ``0x60``. The table lists each as four big-endian words: id,
       board-type mask, board type and flags.
     - *software expectation*
     - :src:`kona-arm1-6.5.30 table at file offset 0x41618`;
       :re:`kona devices/dg/tvo-option.md#2-detection
       @bdc966718490; software expectation; software`,
       :re:`chips devices/tvo/registers.md#constants
       @54384fb55f09; software expectation; software`
   * - ``hinv`` has no line for either option: a search of the tool for a
       TVO or DM5 string finds none, where the same search finds the
       XT-HDIO line at ``0x1000d0a8``.
     - *software expectation*
     - :src:`irix-hinv-6.5.30 address 0x1000d0a8`;
       :re:`kona devices/dg/tvo-option.md#1-names
       @bdc966718490; software expectation; software`,
       :re:`chips devices/dm5/README.md#1-identity-and-role
       @54384fb55f09; software expectation; software`,
       :re:`chips devices/xthd/README.md#2-identity-as-the-software-prints-it
       @54384fb55f09; software expectation; software`
   * - Whether a TVO fits an Onyx2 pipe.
     - *unknown*
     - The Onyx 3000 guide lists the option for that system only; a table
       of option boards in an Onyx2 guide would settle it.
   * - Which workstations accept the DM5.
     - *unknown*
     - The DM5 guide says not every VPro workstation can be upgraded and
       names no list.
   * - The DM5's assembly part number.
     - *unknown*
     - A published ``hinv -m`` of a system with it, or a photograph of
       the label.

.. _sgi-vbob-hd-options-interfaces:

Interfaces
==========

- Neither option has a window in a widget's address space, a DMA engine or an
  interrupt of its own. This is *inferred* from the absence of any code path
  that sets one up in the firmware and drivers read, and from the guides,
  which describe only cables (:re:`chips devices/tvo/README.md#2-interfaces
  @54384fb55f09; inferred; software`,
  :re:`chips devices/dm5/README.md#2-interfaces
  @54384fb55f09; software expectation; software`).
- The pixels of the TVO reach the VBOB over TMDS cables from the DG5-2, and
  those of the DM5 over two DVI cables from the VPro display option
  (*established*, :src:`007-4636-001 2`, :src:`007-4515-001 5`;
  :re:`chips devices/tvo/placement.md#3-cabling
  @54384fb55f09; established; spec page`,
  :re:`chips devices/dm5/placement.md#2-cabling-007-4515-001-pp-5-7-established
  @54384fb55f09; established; spec page`).
- The firmware writes no clock word and loads no logic for the TVO (*software
  expectation*, :src:`kona-arm1-6.5.30 address 0x0c00a548`;
  :re:`kona devices/dg/tvo-option.md#3-initialisation-and-mode
  @bdc966718490; software expectation; software`). The pipe
  diagnostic has a step that programs a clock for the TVO, which the sources
  read as part of its boundary-scan tests (*inferred*;
  :src:`kona-ir-diagnostic-6.5.30 address 0x100a7298`;
  :re:`kona devices/dg/tvo-option.md#3-initialisation-and-mode
  @bdc966718490; inferred; software`). How the board configures itself is
  *unknown*.
- The serial bus, below, is the only control path.

Neither option's reset behaviour is documented, and no register of either has
a known reset value (*unknown*).

.. _sgi-vbob-hd-options-bus:

The serial bus
==============

Both options are controlled by messages to one two-wire slave. Its 7-bit
address is ``0x77``: the bus bytes are ``0xee`` for a write and ``0xef`` for
a read (*software expectation*, :src:`kona-arm1-6.5.30 address 0x0c011d8c`
for the write and :src:`kona-arm1-6.5.30 address 0x0c011e0c` for the read,
:src:`odyssey-kernel-6.5.30 address 0x2914`;
:re:`kona devices/dg/tvo-option.md#5-the-serial-channel
@bdc966718490; software expectation; software`,
:re:`odsy devices/display/dm5-option.md#2-the-request-and-its-framing
@7b992d8a446b; software expectation; software`).
The firmware writes ``0xee`` to
its controller's data word as the first byte of a transfer. The VPro
driver forms the whole bus byte itself, ``0xee`` for a write and ``0xef``
for a read, and its controller adds no direction bit (*software
expectation*; :re:`chips devices/dm5/README.md#2-interfaces
@54384fb55f09; software expectation; software`).

How each host reaches the bus differs.

The TVO's control path is the display generator's serial controller, a pair of
words in the display-bus space that only the firmware reaches. The controller
is *inferred* to be of the PCF8584 kind from its control values
(:re:`kona devices/dg/tvo-option.md#5-the-serial-channel
@bdc966718490; inferred; software`); the cable
that carries the bus to the box, the TMDS cables' display-data wires, is
likewise *inferred*, since the bus that carries the monitor's display data
channel and the box's flash procedure uses no other control cable
(:src:`007-4636-001 2`).

The DM5's control path is the option port of the VPro board
(:re:`chips devices/dm5/README.md#2-interfaces
@54384fb55f09; software expectation; software`), the bus whose
command and status words the VPro page lists
(:ref:`sgi-odyssey-backend`). The model follows two clock parts on that
port and has no device at ``0x77``.

Display-bus words
-----------------

The TVO's display-bus words are numbered by word, one 32-bit word per
address; the firmware reaches word *n* at ARM address ``0x600000 + 4n``.
Each access below is a *software expectation* of the cited routine. No reset
value is known for any of them, and a value read after the firmware has run
is not a reset value.

.. list-table::
   :header-rows: 1
   :widths: 14 22 10 54

   * - Word
     - Name
     - Access
     - What the firmware does
   * - ``0x6300``
     - Pixel mux
     - Read, write
     - The format load reads it, replaces bits 5:0 with ``0x20`` when the
       format's pixel-clock divisor is 1, ``0x0c`` when it is 2 and ``0x1f``
       for any other divisor, clears bit 6, keeps the other bits and
       writes it back, for channel ids ``0x5e`` to ``0x60``, with delay
       loops around the store. What the field selects is *unknown*; that
       it is the pixels per clock is *inferred* from the divisor.
       :src:`kona-arm1-6.5.30 address 0x0c00b6e8`;
       :re:`chips devices/tvo/registers.md#register-pixel_mux
       @54384fb55f09; software expectation; software`
   * - ``0x8400``
     - Option mode
     - Write
     - Bits 12:11 are cleared and set to 1, the other bits being carried
       from a saved copy, at option start-up and again by every data-format
       request for the TVO's ids. The GVO option writes the same value; the
       DPLEX and DVP options write 2. What the field selects on the board
       is *unknown*.
       :src:`kona-arm1-6.5.30 address 0x0c00a548`;
       :re:`chips devices/tvo/registers.md#register-option_mode
       @54384fb55f09; software expectation; software`
   * - ``0xa000``
     - Serial data
     - Read, write
     - A byte to send, including the slave address after a start. The
       reset writes ``0x50`` twice and ``0x1c`` between them (``0x14`` for
       a controller at a word other than ``0xa000``), and reads it back once
       to check for ``0x50``. A received byte is read from it once the
       status is ready, the first read of a transfer being a dummy.
       :src:`kona-arm1-6.5.30 address 0x0c00d6fc`,
       :src:`kona-arm1-6.5.30 address 0x0c00dfb4`;
       :re:`chips devices/tvo/registers.md#register-i2c_data
       @54384fb55f09; software expectation; software`,
       :re:`chips devices/tvo/registers.md#register-i2c_ctl
       @54384fb55f09; software expectation; software`
   * - ``0xa001``
     - Serial control and status
     - Read, write
     - Written ``0x80``, ``0xa0`` and ``0xc0`` by the reset, ``0xc1`` and
       ``0xc5`` by a start, ``0xc3`` by a stop and, before the last byte of
       a read, ``0x40``; read as status, bit 7 busy and bit 3 not
       acknowledged. That ``0x40`` stops the controller acknowledging is
       *inferred*.
       :src:`kona-arm1-6.5.30 address 0x0c00d6fc`;
       :re:`chips devices/tvo/registers.md#register-i2c_ctl
       @54384fb55f09; software expectation; software`

The video-output chips' own registers sit at display-bus word ``0x200 +
0x100 x id`` (*software expectation*, :src:`kona-arm1-6.5.30 table at file
offset 0x41618`;
:re:`kona devices/dg/tvo-option.md#2-detection
@bdc966718490; software expectation; software`),
that is ``0x5e00``, ``0x5f00`` and ``0x6000``.

Controller protocol (TVO)
-------------------------

Each step below is a *software expectation* of the firmware routines named
by address. After every store of the reset, a start and a stop the firmware
sleeps 22000 ticks of its sleep routine, whose tick length is *unknown*, and
runs short delay loops around each store. A byte send has delay loops but no
sleep.

.. list-table::
   :header-rows: 1
   :widths: 24 76

   * - Step
     - Sequence
   * - Reset
     - In order, each followed by the sleep: write ``0x80`` to the control
       word and ``0x50`` to the data word; write ``0xa0`` to the control word
       and ``0x1c`` to the data word (``0x14`` for a controller at a word
       other than ``0xa000``); write ``0x80`` to the control word, then read
       the data word and fail, returning -1 and sending nothing further,
       unless its low byte reads ``0x50``; write ``0x80`` to the control word,
       ``0x50`` to the data word and ``0xc0`` to the control word
       (:src:`kona-arm1-6.5.30 address 0x0c00d6fc`).
       :re:`chips devices/tvo/guest-software.md#request-17-option-start-up
       @bf12f21cfc24; software expectation; software`
   * - Start
     - Write ``0xc1`` to the control word, the slave address byte to the data
       word, then ``0xc5`` to the control word
       (:src:`kona-arm1-6.5.30 address 0x0c00de40`).
       :re:`kona devices/dg/tvo-option.md#5-the-serial-channel
       @bdc966718490; software expectation; software`
   * - Send a byte
     - Store it to the data word, then read the status up to 30000 times
       until bit 7 is clear. Then bit 3 clear means the byte was
       acknowledged and set means it was not
       (:src:`kona-arm1-6.5.30 address 0x0c00dfb4`).
       :re:`kona devices/dg/tvo-option.md#5-the-serial-channel
       @bdc966718490; software expectation; software`
   * - Stop
     - Write ``0xc3`` to the control word
       (:src:`kona-arm1-6.5.30 address 0x0c00df58`).
       :re:`kona devices/dg/tvo-option.md#5-the-serial-channel
       @bdc966718490; software expectation; software`
   * - Receive
     - Read a byte after a status poll, as above; ``0x40`` goes to the
       control word before the last byte
       (:src:`kona-arm1-6.5.30 address 0x0c00e054`).
       :re:`kona devices/dg/tvo-option.md#5-the-serial-channel
       @bdc966718490; software expectation; software`

No caller of the configuration packets tests a byte's return value, so a
bus that never acknowledges slows each transfer by the poll limit and the
sleeps but does not stop the format load (*software expectation*,
:src:`kona-arm1-6.5.30 address 0x0c00caa4`). The reset does test one read:
the data word must read back ``0x50`` after the second ``0x80``, or the reset
returns -1
(:re:`chips devices/tvo/guest-software.md#request-17-option-start-up
@bf12f21cfc24; software expectation; software`).
The firmware's monitor-data request for channel ``0x5e`` resets
this controller, skips its display-data read on a failure and otherwise runs
the firmware's EDID reader on it (*software expectation*,
:src:`kona-arm1-6.5.30 address 0x0c00d6b0`;
:re:`chips devices/tvo/guest-software.md#request-80-monitor-data-read
@bf12f21cfc24; software expectation; software`). That
reader addresses 7-bit ``0x4d``, and what answers is *unknown*
(:re:`chips devices/tvo/guest-software.md#request-80-bus-sequence
@bf12f21cfc24; software expectation; software`). The option start-up request
overwrites the reset's result, so a failed reset does not change it
(*software expectation*, :src:`kona-arm1-6.5.30 address 0x0c00926c`;
:re:`chips devices/tvo/guest-software.md#request-17-option-start-up
@bf12f21cfc24; software expectation; software`). A model that reads the data
word back as written, and answers each byte as not busy and acknowledged,
satisfies every read the firmware makes of the controller for the
configuration packets.

.. _sgi-vbob-hd-options-framing:

Message framing
===============

A message is one transfer: start with the write address, a length byte, a
flag byte, a command byte, the payload bytes and a stop. The length byte is
the payload byte count plus 2 (*software expectation*,
:src:`kona-arm1-6.5.30 address 0x0c011d8c`,
:src:`odyssey-kernel-6.5.30 address 0x2914`;
:re:`kona devices/dg/tvo-option.md#5-the-serial-channel
@bdc966718490; software expectation; software`,
:re:`odsy devices/display/dm5-option.md#2-the-request-and-its-framing
@7b992d8a446b; software expectation; software`). The firmware's general command
request and the VPro driver send the flag byte as 0. The firmware's own
configuration packets send 1 there (:src:`kona-arm1-6.5.30 address
0x0c00caa4`), and what the flag means is *unknown*. A request with command
``0xa4`` and payload ``01 07`` is therefore ``04 00 a4 01 07`` from the VPro
driver, which sends the payload count plus 3 bytes after the address byte.

A reply read starts at ``0xef``. The firmware reads a length byte after the
controller's dummy read, treats 0 and ``0xef`` as no reply, and otherwise reads that many bytes, at most
``0x28``, not acknowledging the last (*software expectation*,
:src:`kona-arm1-6.5.30 address 0x0c011e0c`). The VPro driver takes the first
byte as the length, reads a 5 as 10 and reads at most 32 bytes (*software
expectation*, :src:`odyssey-kernel-6.5.30 address 0x2914`). No shipped
caller of the firmware's reply request is known, and what a reply carries is
*unknown*. That the firmware's first read is the controller's dummy read is
*inferred*.

.. _sgi-vbob-hd-options-commands:

Commands
========

The command bytes below are the ones the shipped software sends
(:re:`kona devices/dg/tvo-option.md#5-the-serial-channel
@bdc966718490; software expectation; software`,
:re:`odsy devices/display/dm5-option.md#3-what-the-x-module-sends
@7b992d8a446b; software expectation; software`). What each
does inside the box is *unknown*; the pair meanings are the software's own
reading of its payload and are *inferred* where marked. The TVO's firmware
takes its standard-definition (SD) branch when the total line count is 525
or 625 and its high-definition (HD) branch otherwise, and the DM5's loader
takes its SD branch when the format selector is 12 or 13 (both a *software
expectation*). That those two selectors are the standard-definition formats is
*inferred*, and how the selector follows the twelve formats the shipped
``dmconf`` offers is *unknown*.

.. list-table::
   :header-rows: 1
   :widths: 9 33 33 25

   * - Command
     - TVO sends
     - DM5 sends
     - Rating
   * - ``0x40``
     - Never.
     - A probe at start-up with no payload (bytes ``02 00 40``), then polls
       for a status of 10.
     - *inferred*; the probe is carried from an earlier reading and not
       re-read
   * - ``0x98``
     - 14 bytes of format information, in transaction 1.
     - 14 bytes, the last of the ten requests: the same timing words as
       in command ``0xa2``.
     - *software expectation*
   * - ``0x99``
     - One data-format byte in the data-format packet.
     - One byte taken from the format description.
     - *software expectation*
   * - ``0x9a``
     - One byte in transaction 3: 2 for SD, 1 for HD.
     - Never.
     - *software expectation*
   * - ``0x9b``
     - Blanking of channel ``0x5e``; the count and value bytes are
       *unknown*.
     - One byte, 1 to blank and 0 otherwise, from the screen control.
     - *software expectation*
   * - ``0x9d``
     - Never.
     - One byte taken from the format description.
     - *software expectation*
   * - ``0xa0``
     - Two bytes (2, Z) in transaction 4 and (3, Z) in transaction 5.
     - Two bytes (3, Z) as the fifth request and (2, Z) as the eighth.
     - *software expectation*
   * - ``0xa1``
     - Never.
     - One byte: 176 when a format-description word is 1, else 128 for HD; 8 or
       11 on the same test for SD.
     - *software expectation*
   * - ``0xa2``
     - 16 bytes in transaction 2.
     - 16 bytes as the third request.
     - *software expectation*
   * - ``0xa3``
     - Five payload bytes on a horizontal or vertical phase request.
     - Never.
     - *software expectation*
   * - ``0xa4``
     - Two bytes each in transactions 6 to 9.
     - Two bytes each in the first two requests.
     - *software expectation*
   * - ``0xa9``
     - Never.
     - Four bytes, the high and low byte of the input rectangle's x then y
       origin; sent by the loader and when the input window moves.
     - *software expectation*

Z is 1 for HD and 2 for SD in command ``0xa0``. The first byte of an
``0xa4`` pair reads as a value and the second as an index in the DM5's
notes, but which is which is *inferred*; the second bytes (7 to 10) read as
register or channel numbers.

.. _sgi-vbob-hd-options-tvo-order:

TVO order and payloads
======================

On a format load for channel ``0x5e`` the firmware sends nine packets, each
a start to ``0xee``, the bytes below and a stop, in this order. The bytes are
hexadecimal. All are a *software expectation*
(:src:`kona-arm1-6.5.30 address 0x0c00caa4`;
:re:`kona devices/dg/tvo-option.md#5-the-serial-channel
@bdc966718490; software expectation; software`). The sequence starts only when
the format record's "copies another channel" word is nonzero
(:src:`kona-arm1-6.5.30 address 0x0c00b770`). That the host sets that word
for the HD GVO output and not for a TVO used alone, which then sends no
packets, is *inferred*.

"Info" is the 14-byte block of format information. It is four
high-byte-first words (total pixels per line, active pixels per line, total
lines, and the line count of field 0, plus 1 when the total is 525),
followed by six bytes chosen by the total line count T
(:src:`kona-arm1-6.5.30 address 0x0c00cea4`):

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Format
     - Six tail bytes
   * - T = 525
     - ``01 0a`` <next line-count word, high, low> ``10 11``
   * - T = 625
     - ``01 39`` <next line-count word, high, low> ``16 17``
   * - T = 750
     - ``02`` <low byte of T> ``00 00 19 00``
   * - T = 1125, two fields to the frame
     - ``02 34`` <next line-count word, high, low> ``14 14``
   * - T = 1125 otherwise
     - ``04`` <low byte of T> ``00 00 29 00``
   * - any other T
     - none: the block is only the first eight bytes

The nine packets:

.. list-table::
   :header-rows: 1
   :widths: 6 94

   * - #
     - Bytes after the slave address
   * - 1
     - ``10 01 98`` Info
   * - 2
     - ``12 01 a2``, then ``06`` for SD or ``05`` for HD, Info, then ``01``
       for SD, or for HD ``04`` when the frame rate is 59.94, 29.97 or
       23.976 Hz and ``05`` otherwise
   * - 3
     - ``03 01 9a``, then ``02`` for SD or ``01`` for HD
   * - 4
     - ``04 01 a0 02``, then ``02`` for SD or ``01`` for HD
   * - 5
     - ``04 01 a0 03``, then ``02`` for SD or ``01`` for HD
   * - 6
     - ``04 01 a4``, then ``03 07`` for SD or ``01 07`` for HD
   * - 7
     - ``04 01 a4``, then ``04 08`` for SD or ``02 08`` for HD
   * - 8
     - ``04 01 a4``, then ``01 09`` for SD or ``03 0a`` for HD
   * - 9
     - ``04 01 a4``, then ``02 09`` for SD or ``04 0a`` for HD

The length bytes agree with the byte counts. The firmware holds the frame
rate as the rate times 65536 and tests it against 3928227, 1964113 and
1571291; it builds each constant by subtracting two base values, so a
search of the image for the whole constant finds nothing.

Other packets the firmware sends to ``0xee`` for the TVO (all a *software
expectation*):

- Option start-up: the option mode word is written, then the controller is
  reset (:src:`kona-arm1-6.5.30 address 0x0c00a548`;
  :re:`kona devices/dg/tvo-option.md#3-initialisation-and-mode
  @bdc966718490; software expectation; software`).
- Data format, for channel ids ``0x5e`` to ``0x60`` and a data-format code of
  3 to 9: the option mode word again, then ``03 01 99`` and one byte,
  7, 3, 4, 1, 2, 5 or 6 for codes 3 to 9 in turn. Any other code sends no
  data byte. What the codes mean is *unknown*
  (:src:`kona-arm1-6.5.30 address 0x0c00c280`;
  :re:`kona devices/dg/tvo-option.md#4-per-format-register-writes
  @bdc966718490; software expectation; software`).
- Phase, for channel ``0x5e`` when its record flag is set: ``07 00 a3``, a
  mode byte, the high and low byte of a line phase and the high and low
  byte of the pixel phase divided by 100. The mode byte is 2 when the total
  lines are at most 625 on a horizontal request and at most 600 on a
  vertical one, otherwise 1; the two thresholds differ in the software
  (:src:`kona-arm1-6.5.30 address 0x0c011780`,
  :src:`kona-arm1-6.5.30 address 0x0c011a4c`;
  :re:`kona devices/dg/tvo-option.md#5-the-serial-channel
  @bdc966718490; software expectation; software`).
- Blank, for the same channel: command ``0x9b``
  (:src:`kona-arm1-6.5.30 address 0x0c007024`;
  :re:`kona devices/dg/tvo-option.md#5-the-serial-channel
  @bdc966718490; software expectation; software`).
- A host-supplied command: the general framing above, flag 0
  (:src:`kona-arm1-6.5.30 address 0x0c011d8c`).

.. _sgi-vbob-hd-options-dm5-order:

DM5 order and payloads
======================

The DM5's loader runs only when the VPro board record's option word and the
format description's format selector are both nonzero (*software
expectation*, :src:`odyssey-x-6.5.30 address 0x16e0390`;
:re:`odsy devices/display/dm5-option.md#5-what-a-model-needs
@7b992d8a446b; software expectation; software`,
:re:`odsy devices/display/dm5-option.md#3-what-the-x-module-sends
@7b992d8a446b; software expectation; software`). It sends ten
requests in this order, each a message to ``0xee`` with flag 0. A failure of
any request ends the sequence (*software expectation*). "Pair" is the high
byte then the low byte of one 16-bit word of the format description; m is the
format selector.

.. list-table::
   :header-rows: 1
   :widths: 5 10 55 30

   * - #
     - Command
     - Payload, HD
     - SD
   * - 1
     - ``0xa4``
     - ``01 07``
     - ``03 07``
   * - 2
     - ``0xa4``
     - ``03 0a``
     - ``01 09``
   * - 3
     - ``0xa2``
     - 16 bytes: ``05``, six pairs of timing words, two bytes of timing
       words, then ``05`` when m is 2, 3, 5, 7, 10 or 15 and ``04`` otherwise
     - first byte ``06``, the sixth pair reduced by 1 when m is 12, last
       byte ``01``
   * - 4
     - ``0xa1``
     - ``b0`` when a format-description word is 1, else ``80``
     - ``08`` or ``0b`` on the same test
   * - 5
     - ``0xa0``
     - ``03 01``
     - ``03 02``
   * - 6
     - ``0xa9``
     - four bytes: the input rectangle's x then y origin as pairs
     - same
   * - 7
     - ``0x9d``
     - one byte from the format description
     - same
   * - 8
     - ``0xa0``
     - ``02 01``
     - ``02 02``
   * - 9
     - ``0x99``
     - one byte from the format description
     - same
   * - 10
     - ``0x98``
     - 14 bytes: the six pairs of request 3, then two bytes
     - same

All of it is a *software expectation* (:src:`odyssey-x-6.5.30 address
0x16e0390`;
:re:`odsy devices/display/dm5-option.md#3-what-the-x-module-sends
@7b992d8a446b; software expectation; software`).
Other messages: the input rectangle is sent again with command
``0xa9`` when the input window moves
(:src:`odyssey-x-6.5.30 address 0x156f690`) and ``0x9b`` carries blanking
(:src:`odyssey-x-6.5.30 address 0x16a56d0`;
:re:`odsy devices/display/dm5-option.md#3-what-the-x-module-sends
@7b992d8a446b; software expectation; software`).

Before each message the driver may first touch a second two-wire device on
the option port, the option card's clock part, whose 7-bit address is
``0x1f``; the driver shifts it left one and adds one for a read, giving bus
bytes ``0x3e`` and ``0x3f``. It
reads register 5, writes register 0 as ``0x10`` and writes register 5 back
with bit 5 cleared; for channel 1 it writes register 0 as ``0x20`` and sets
bit 5 instead (:re:`chips devices/dm5/README.md#2-interfaces
@54384fb55f09; software expectation; software`). The driver does this only when a board record word is not
4, and skips it when it is 4 (*software expectation*,
:src:`odyssey-kernel-6.5.30 address 0x2914`;
:re:`odsy devices/display/dm5-option.md#2-the-request-and-its-framing
@7b992d8a446b; software expectation; software`). One reading of the same record
takes 4 to mean a DM5 is attached, which would skip the step in the normal
case, so whether a DM5 ever sees it is *unknown*, as is what the registers
select (*inferred*, from the sequence, to route the option port to the DVI
connector's control channel).

The option card's identity is read from the same port at ``0x1f``, a low
nibble of 3 meaning a dual-channel card, in which case the driver reads
register 7 as well (:re:`chips devices/dm5/README.md#2-interfaces
@54384fb55f09; software expectation; software`), and the loader is *inferred*
to need that read to succeed; this is carried from an earlier reading and not
re-read.

Timing between the DM5's messages is *unknown*: no delay or poll between the
ten requests is recorded in the sources.

.. _sgi-vbob-hd-options-one-slave:

One receiving device
====================

The two options use the same write address, the same length-flag-command
framing and the same command bytes ``0x98``, ``0x99``, ``0x9b``, ``0xa0``,
``0xa2`` and ``0xa4``. Where both send a command, the ``0xa0`` pairs
(2, Z) and (3, Z) and the ``0xa4`` pairs (1, 7), (3, 0x0a), (3, 7) and (1, 9)
are the same, case by case, as are the layouts of the 14-byte and 16-byte
blocks. The differences are the TVO's flag byte of 1 in its configuration
packets, commands ``0x9a`` and ``0xa3`` that only the TVO sends, commands
``0xa1``, ``0x9d`` and ``0xa9`` that only the DM5 sends, and the TVO's
``0xa4`` pairs (2, 8), (4, 8), (2, 9) and (4, 0x0a), which the DM5 never
sends.
That one device behind both options receives these messages is *inferred*
from the match
(:re:`odsy devices/display/dm5-option.md#4-the-same-command-set-on-the-infinitereality-side
@7b992d8a446b; inferred; software`,
:re:`kona devices/dg/tvo-option.md#5-the-serial-channel
@bdc966718490; inferred; software`). The VBOB carries different firmware for HD GVO and for the
DM5 (:src:`007-4636-001 1`, *established*), so one slave model may need to
let the command set differ by product; what each firmware does with each
command is *unknown*.

Model
=====

``display=dg5-2-tvo`` on an ``ir3`` or ``ir4`` pipe (:doc:`kona`) makes the
option board as a child device of the pipe, ``sgi-kona-tvo``, with a two-wire
bus and one slave on it, ``sgi-vbob``, at 0x77. The pipe's engine plays the
firmware's display requests and calls the board for the display-bus words they
make; the board answers the four words above and nothing else.

- The serial controller (words ``0xa000`` and ``0xa001``) follows the
  controller protocol above. While serial output is off (control bit 6
  clear), bits 5:4 of the last control value pick the register the data word
  reaches: the own address, the interrupt vector or the clock, as the
  PCF8584's registers S0', S3 and S2 are selected (:src:`philips-pcf8584-1997
  Tables 4 and 5, pp. 9 and 10`); the reset's read back of the own address
  needs this. With it on, a start sends the address byte last written to the
  data word, a byte is taken as it is stored (status bit 7 never set), bit 3
  is set when the address or a byte was not acknowledged, and the first data
  read of a transfer from ``0xef`` is the dummy read. That the part is a
  PCF8584 is *inferred* from the values, which match its datasheet
  (:re:`chips devices/tvo/guest-software.md#controller-register-selects-and-the-pcf8584-match
  @4e34e48d22dc; inferred; software`).
- The slave takes a message as framed above. The length byte says where it
  ends, so the slave delivers it with its last byte and does not wait for a
  stop. It keeps the command, flag and payload of the last message and counts
  messages and malformed ones (one cut short by the stop, or with bytes after
  its end). It logs every message under ``unimp``: what a command does in the
  box is *unknown*. A command the shipped software never sends is logged under
  ``guest_errors``.
- The pixel mux and option mode words are stored and read back; their reset
  value is *unknown* and the model resets them to 0.
- The engine plays the display requests the firmware answers for a TVO, on
  the controller. Request 17 (start-up) writes the option mode
  word and resets the controller; the reset's failed read back is not acted
  on (:re:`chips devices/tvo/guest-software.md#request-17-option-start-up
  @4e34e48d22dc; software expectation; software`). Request 88
  (data format) on a TVO chip id (``0x5e`` to ``0x60``) writes the mode word
  and sends ``03 01 99`` with one byte for a code of 3 to 9, or without it
  for any other code
  (:re:`chips devices/tvo/guest-software.md#request-88-data-format
  @4e34e48d22dc; software expectation; software`). Request 22 (format
  load) for channel ``0x5e`` stores the total lines (word 21), and when
  word 275 is nonzero it opens the phase and blank gate (nothing closes it
  but a reset) and sends the nine packets, from the record's frame rate
  (word 19), fields (20), pixels per line (22), active pixels (24) and line
  counts (303, 304)
  (:re:`chips devices/tvo/guest-software.md#request-22-format-word-positions-and-the-nine-packet-condition
  @4e34e48d22dc; software expectation; software`).
  Requests 31 (channel ``0x5e`` only) and 60 send the blank packet
  ``03 00 9b``, once the gate is open. Request 31 stores bit 0 of its flag as
  the channel's blank bit and sends 1 when the flag is nonzero or the bit is
  set, unless a request 60 blank is in force. Request 60 counts: a nonzero
  flag adds one and, from none, blanks; a zero flag takes one off (the count
  stays at none if it was) and, at none, redraws from the stored bit
  (:re:`chips devices/tvo/guest-software.md#requests-31-and-60-blank-packet
  @4e34e48d22dc; software expectation; software`). Requests 26 and 65 hold
  the count for their duration, so with none in force they send the blank and
  then the redraw
  (:re:`chips devices/tvo/guest-software.md#requests-26-and-65-and-a-release-at-count-zero
  @b799ee0e2b79; software expectation; software`). Requests 11
  (horizontal, in hundredths of a pixel, divided by 100 toward zero) and 13
  (vertical, sign and magnitude in lines, sent as two's complement in 16
  bits) store their value whether or not the gate is open. Once it is, they
  send ``07 00 a3``, a mode byte (2 up to 625 total lines for a
  horizontal set and 600 for a vertical one, else 1) and the two phases, each
  with the other's last value. A vertical set the firmware stores elsewhere
  (for display channel 1) is not seen, so the next horizontal one sends the
  older vertical value (:re:`chips devices/tvo/guest-software.md#requests-11-and-13-phase-packet
  @4e34e48d22dc; software expectation; software`). The gate, total
  lines, phases, blank count and monitor bytes are saved in a snapshot.
- Request 80 (monitor data) for channel ``0x5e`` resets the controller, probes
  the display-data slave 0x4d (address bytes ``0x9a`` and ``0x9b``) six times
  (a start, the byte, a status poll, a stop; a status with a bit of ``0x16``
  set resets the controller and repeats that probe before its stop, which the
  model bounds at three retries), then sends the read address, reads one
  dummy byte with no poll before it and 128 more after a poll each, writing
  ``0x40`` before the last, and stops. A poll that gives up after 10000 reads
  is not a failure. When the bytes start with the EDID header, bytes 9
  to 11 are reply words 2 to 4 (low bytes). Every other reply word is 0, which
  is an *approximation* for the words 6 to 16 the firmware leaves unwritten,
  and the EDID content is also an *approximation*: what answers at 0x4d is
  *unknown* and the model has no device there
  (:re:`chips devices/tvo/guest-software.md#request-80-bus-sequence
  @4e34e48d22dc; software expectation; software`; that the late ``0x40``
  refuses a 129th byte is *inferred*).
- The option's channel is the one after the display channels, named by chip
  id ``0x5e``, and exists from start-up: the firmware makes it from the
  option type alone and does not ask whether the chip answers. It answers
  requests 19 (channel configuration read) and 21 (resize read) for that id
  before any format is loaded, and the X server sends both while it starts
  and waits for the replies. Bit 10 of the configuration's first word marks
  a TVO's channel (:re:`kona devices/dg/tvo-option.md#8-the-channel-and-the-requests-about-it
  @aa9658b39ff8; software expectation; software`). Of the replies before a
  format load, the resize offset and size (0, 0, 1280, 1024) are in that
  reading and most of the other zero words are *inferred* there.
  Limitation: the firmware keeps records for ``0x5f`` and ``0x60`` as well;
  the model has the one channel, and a request that names either is logged
  and changes nothing.
- The identity word is the GVO's ``0xf9311002`` with option type 3 in bits
  21-19, ``0xf9191002``, and the option mask is ``0x40`` (*software
  expectation*, above). The high byte ``0xf9`` is the rack capture's, an
  *approximation*.
  The option board's record is 030-1511-004 rev C named TVO on a 030-1242-001
  rev K display board (*observed*, above).

``dm5=on`` on a V12 (:doc:`odyssey`) makes the same slave a child of the board,
``sgi-vpro-dm5``, behind the display option port. The engine hands the port's
transfers to the box when the address byte is 0xee or 0xef, and the slave takes
messages and reads as above. The words the board's driver writes to the port
are the engine's reading of the kernel's use (an *approximation*): a start
word with the address byte, a send word for each byte, a receive word, and a
stop that ends the transfer. Reaching the box through the port is the only DM5 access the
model has; what the VPro side carries beyond those words is *unknown*.

Model limits
============

- A read of a reply from ``0xef`` answers a length byte of 0, which both
  readers treat as no reply, and logs it under ``unimp``. What a reply carries
  is *unknown*: no shipped caller uses one, and the model does not guess it.
- The packets' effect in the box is *unknown* and the model sends them
  without waiting: no byte is timed, and the firmware's sleeps between the
  controller's stores are not played. A format load's record words other than
  those above, and the channel's frame counts after a snapshot, are not kept.
  For a total line count the info
  block has no tail for, the block is its first eight bytes with the full
  block's length bytes, as the page reads the firmware.
- Request 26's genlock clock enable (a zero word) and its kept flag are not
  modelled.
- Request 80 for a display channel 0 to 7, which the firmware serves from a
  controller at word ``0x8800``, is not played.
- The video-output chips' own registers (words ``0x5e00``, ``0x5f00`` and
  ``0x6000`` and up) are not answered, and the TMDS video output has no
  consumer: the model has no video out for the TVO.
- No timing is modelled: a byte is taken as it is stored, with no sleeps.
- A transfer open at a snapshot is not restored, on the TVO's controller or on
  the DM5's option port; the next transfer starts afresh.
- The slave does not tell the HD GVO firmware from the DM5's
  (:ref:`sgi-vbob-hd-options-one-slave`). The Onyx2 rack's ``ir3`` pipe
  refuses ``dg5-2-tvo`` with a stated reason, and the other Onyx2 pipes do not
  offer it: no source places a TVO there.
- The DM5's VPro-side encoding is *unknown* and the model has only the
  framing above: the words that carry a transfer to the box are the engine's
  reading (an *approximation*), a byte the box refuses sets the port's not
  acknowledged bit, and a V10 or older board refuses the property. The DM5's
  own video chips and cable outputs are not modelled.
- The XT-HDIO is a separate XIO board. The guide that describes it names no
  breakout box, so it is *inferred* not to share this channel.

Tests
=====

``sn0-origin2000-kona-tvo-test`` runs the pipe on an Origin 2000 machine with
an ``ir3`` pipe: the option mask, the registers and their reset, the
controller's reset sequence with its register select and a message to the
slave byte for byte, an address nothing answers, a malformed message, a reply
read, the engine's data format, the refusal on an ``ir2`` pipe and a
migration. ``sn1-odyssey-test``
covers the DM5 on a V12: a message through the option port, a read from
``0xef``, and the refusal on a V10. It checks the framing only, not what the
VPro side sends. No qtest covers the engine's handling of requests 11, 13,
17, 26, 60, 65 and 80 or the identity word: those lines describe the engine's
reading of the shipped software, not a tested contract.

Open questions
==============

.. list-table::
   :header-rows: 1
   :widths: 58 14 28

   * - Question
     - Rating
     - What would settle it
   * - What each command byte does in the box, and what the flag byte of 0
       or 1 selects.
     - *unknown*
     - The box's operating firmware, or a capture of the bus.
   * - How the TVO configures itself with no logic download, and what its
       clock programming is.
     - *unknown*
     - A netlist, a photograph of the board or a dump of its configuration
       device.
   * - What bits of the pixel mux and the codes 3 to 9 of the data format
       select.
     - *unknown*
     - The caller that supplies the codes.
   * - Whether the serial bus rides in the TMDS cables.
     - *unknown*
     - The cable pinout or the board's schematic.
   * - The serial controller's part and register set.
     - *unknown*
     - A datasheet matching the control values.
   * - What the clock part on the VPro option port is, and what its
       registers 0 and 5 select.
     - *unknown*
     - The card's schematic or a capture of the port.
   * - The VPro side of the DM5 bus: the registers that raise a start, clock
       a byte and report it, beyond the model's option port words.
     - *unknown*
     - A reading of the VPro driver's transfer routines.
   * - The settling and timing the box expects between messages.
     - *unknown*
     - A capture of the bus.
