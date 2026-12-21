.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-xt-hdio:

==================================
XT-HDIO: HD I/O video board
==================================

Used in no machine: the catalogue fits no XT-HDIO board and the model has no
device for it. The guide places the board in an :term:`XIO` slot of the "SGI
2000 and 3000 series workstations and servers and the Origin200 GIGAchannel
server" (:src:`007-3968-003 1`, *established*), and the Origin 3000 owner's
guide lists it among the XIO boards the X-brick supports
(:src:`007-4240-002 154`, *established*). The XIO slots of the machines of
:ref:`sgi-ip27` and of the X-bricks of :ref:`sgi-ip35` are the ones in this
manual that fit that description.

.. seealso::

   Platform pages: :ref:`sgi-ip27`, :ref:`sgi-ip35`.
   Related parts: :doc:`gigachannel` (the cabinet whose XIO slots the guide
   names), :doc:`bricks` (the X-brick), :doc:`divo` (another XIO video board
   of the same machines), :doc:`xt-digvid` (the DMediaPro board, whose guide cites this
   board's pixel packings).

The XT-HDIO is SGI's high-definition video input and output board. It
generates and receives uncompressed high-definition television signals in
real time (:src:`007-3968-003 xv`, *established*) over a 200-pin parallel
connector. The guide mentions no breakout box and cables the board
directly, so the board is *inferred* not to use the Video Breakout Box of the
DMediaPro and graphics options. This page records what the published owner's guide states.
It has no register map and the guide gives none, so every register-level
fact is *unknown* (`Register map`_). Facts are rated as described in
:ref:`sgi-ratings`.

Sources
=======

- *HD I/O Board Owner's Guide*, :src:`007-3968-003` (revision 003, August
  2000, covering board release 1.2). It gives the formats, genlock and
  timing features, the connectors and cables, a simplified block diagram,
  the video library interface and a sample ``hinv`` listing. It has no
  register map, no widget identity and no interrupt wiring.
- *SGI Origin 3000 Series Owner's Guide*, :src:`007-4240-002`, only for its
  table of XIO boards the X-brick supports.
- Published trees, searched for ``xthd``, ``xt-hdio`` and ``hdtv1``:
  mainline Linux at ``db2ddb871435``, the historical Linux/MIPS snapshot at
  ``c9bace5bce3e`` and OpenBSD's SGI branch ``sgi-is-alive-at-7.9`` at
  ``2df91d80c104``. None holds a driver for the board, and mainline Linux
  holds no match. The other two name the board as a component of the
  configuration graph (see Identity). No shipped binary has been read for
  this page.

Identity
========

.. list-table::
   :header-rows: 1
   :widths: 46 14 40

   * - Fact
     - Rating
     - Source
   * - The product is the "HD I/O Board" or "SGI HD I/O Board".
     - *established*
     - :src:`007-3968-003 1`
   * - It is an XIO card. The guide names the 2000 and 3000 series and the
       Origin200 GIGAchannel server, and says the board is "also supported
       in certain other SGI workstations and servers" without naming one.
     - *established*
     - :src:`007-3968-003 1`, :src:`007-3968-003 xv`
   * - The Origin 3000 owner's guide lists "XT-HD", "High-definition video",
       among the XIO boards the X-brick supports.
     - *established*
     - :src:`007-4240-002 154`, Table 7-1
   * - Whether the Onyx 350 and the Tezro take the board.
     - *unknown*
     - The HD I/O guide names no machine of the 3000 series, and the row
       above covers the Origin 3000 X-brick. A source naming those machines
       would settle it.
   * - IRIX needs release 6.5.4 or later; earlier releases do not recognise
       the board.
     - *established*
     - :src:`007-3968-003 xv`
   * - ``hinv`` prints ``XT-HDIO Video: controller 2, unit 0, version 0x0``
       for the board in the guide's sample listing.
     - *established*
     - :src:`007-3968-003 95`, :src:`007-3968-003 96`
   * - ``hinv`` takes the line from inventory class 12 (video), type 13. The
       XT-DIGVID line of :doc:`xt-digvid` is class 12, type 14. The line
       prints the record's controller, unit and version words.
     - *software expectation*
     - :src:`irix-hinv-6.5.30 address 0x1000d0a8`, with the type table at
       ``0x1000cd48`` and the XT-HDIO entry's code at ``0x10004c88``
   * - The controller number is 2 on every system.
     - *unknown*
     - The listing is a sample. A listing from a second system would settle it.
   * - The sample ``hinv -m`` listing prints ``HDTV1 Board`` with part
       ``030-1282-001`` revision A and ``HDTV_GENLOCK Board`` with part
       ``030-1382-003`` revision A.
     - *established*
     - :src:`007-3968-003 96`
   * - ``HDTV1`` is the I/O board and ``HDTV_GENLOCK`` its genlock
       daughtercard. The listing names no other video board, and the block
       diagram shows a genlock daughtercard.
     - *inferred*
     - :src:`007-3968-003 96` with :src:`007-3968-003 5`
   * - Linux/MIPS ``arch/mips/include/asm/sn/klconfig.h`` defines a
       configuration-graph component type ``KLTYPE_XTHD`` in the
       ``KLCLASS_PSEUDO_GFX`` class, with a ``klxthd_t`` record that holds a
       manufacturing NIC string. The header's comment describes the class
       as HDTV cards that reach the XIO link through a graphics hardware
       interface and are not graphics class for software purposes.
     - *software expectation*: the header defines ``KLTYPE_XTHD`` (``0x69``)
       and ``KLSTRUCT_XTHD`` (31)
     - Linux 5.3 (:re:`chips devices/xthd/README.md#2-identity-as-the-software-prints-it
       @a0754035dc21; software expectation; software`). The component class
       only: it gives no widget number, register or interrupt.
   * - OpenBSD defines ``KLSTRUCT_XTHD`` as 31 in
       ``sys/arch/sgi/include/mnode.h`` and names component 31 "xthd" in
       ``sys/arch/sgi/sgi/sginode.c``.
     - *software expectation*: the header defines the number
     - OpenBSD ``sgi-is-alive-at-7.9`` at ``2df91d80c104``
   * - The XIO widget part and manufacturer numbers the board presents.
     - *unknown*
     - A read of the shipped driver's attach path, or a hardware-graph dump
       of a machine with the board, would settle it.

Register map
============

.. list-table::
   :header-rows: 1
   :widths: 42 14 44

   * - Fact
     - Rating
     - What would settle it
   * - Register offsets, widths, access types and reset values of the
       board's XIO-visible space.
     - *unknown*
     - A read of the shipped driver and video library, written by a reader
       who does not implement the model.
   * - The interrupt the board raises and how it reaches the XIO link.
     - *unknown*
     - The same read.
   * - How the input and output DMA units move video to memory, and the
       descriptor or address format.
     - *unknown*
     - The same read.
   * - How the board's logic is loaded, and what the driver expects to find
       after reset.
     - *unknown*
     - The same read.

Formats
=======

The board supports formats of the Advanced Television Systems Committee
and several for high-definition motion pictures and post production, with
pixel clocks up to 74.25 MHz, 16 by 9 aspect ratio, 1920, 1280 and 720
active pixels in a line, and vertical rates of 24/1.001, 24, 25, 30/1.001,
50 and 60/1.001 Hz (:src:`007-3968-003 2`, *established*). All formats are
8-bit or 10-bit (:src:`007-3968-003 2`, *established*). The guide lists the
standards SMPTE 274M (a subset, up to 74.25 MHz), 296M, 295M, 260M, 240M and
293M, and Recommendation 709 (:src:`007-3968-003 2`,
:src:`007-3968-003 7`, *established*).

Table 1-1 of the guide, for release 1.2 (:src:`007-3968-003 2`,
*established*), with the library timing names exactly as printed:

.. list-table::
   :header-rows: 1
   :widths: 40 18 42

   * - Description
     - Rate
     - Timing name
   * - 1920x1080 interlaced
     - 30/1.001 Hz
     - ``1920x1080_5994i``
   * - 1280x720 progressive
     - 60/1.001 Hz
     - ``1280x720_5994p``
   * - 1920x1080 interlaced
     - 25 Hz
     - ``1920x1080_50i``
   * - 1920x1080 progressive
     - 24 Hz
     - ``1920x1080_24p``
   * - 1920x1080 progressive
     - 24/1.001 Hz
     - ``1920x1080_23.98p``
   * - 1920x1080 progressive
     - 25 Hz
     - ``1920x1080_25p``
   * - 1920x1080 progressive, segmented frame
     - 25 Hz
     - ``1920x1080_25PsF``
   * - 1920x1080 progressive, segmented frame
     - 24 Hz
     - ``1920x1080_24PsF``
   * - 1920x1080 progressive, segmented frame
     - 24/1.001 Hz
     - ``1920x1080_2398PsF``
   * - 1920x1035 interlaced
     - 60/1.001 Hz
     - ``920x1035_59.4i``

The guide spells some names differently elsewhere: Table 2-3 prints
``1920x1080_2398p`` and ``1920x1035_5994i`` (:src:`007-3968-003 22`,
:src:`007-3968-003 23`). Which spelling the shipped library accepts is
*unknown*. In a segmented progressive frame the two fields come from the
same progressive scan; in an interlaced format they are temporally
displaced (:src:`007-3968-003 2`, *established*).

Links and sampling
------------------

Two links carry the video. In 4:2:2 single-link mode Link A carries Y with
Cr and Cb and Link B is unused. In YCrCb 4:4:4:4 mode Link A carries
Y with the even Cr and Cb samples and Link B carries alpha with the odd
ones. In RGBA 4:4:4:4 mode Link A carries green with the even red and blue
samples and Link B carries alpha with the odd ones
(:src:`007-3968-003 7`, *established*). The board supports YCrCb and RGB at
8 or 10 bits, an alpha channel, up to 48 bits per pixel RGB in memory and
colour-space conversion in real time (:src:`007-3968-003 3`,
:src:`007-3968-003 4`, *established*). The guide for release 1.1 says up
to 13 bits of RGB in memory (:src:`007-3968-002 3`); the two agree if each
13-bit component sits in 16 bits, *inferred* (:re:`chips devices/xthd/README.md#1-what-the-board-is
@a0754035dc21; inferred; spec page`).

Genlock and timing
==================

The board locks to an analog trilevel reference at high-definition rates,
to an analog bilevel reference at standard-definition rates (with or
without converting the output to a high-definition timing), or to its own
digital input clock, and it can free-run (:src:`007-3968-003 3`,
*established*). Free-run accuracy is 25 ppm uncalibrated and better than
10 ppm after calibration, recalibrated to as good as 1 ppm
(:src:`007-3968-003 3`, *established*). A 525-line reference allows the
1080i 59.94 Hz, 720p 59.94 Hz, 1080p and PsF 23.98 Hz and 1035i 59.94 Hz
outputs, and a 625-line reference allows the 1080i 50 Hz, 1080p 25 Hz and
1080 PsF 25 Hz outputs (Table 2-3, :src:`007-3968-003 22`,
*established*). The guide gives no block that implements this beyond the
genlock daughtercard of the block diagram.

Connectors
==========

The front panel has one "HD 200-pin" interface carrying Link A and Link B,
two genlock BNC connectors (``GEN IN`` and ``GEN OUT``), one general-purpose
interface (GPI) connector and status LEDs for genlock lock and valid and for
the links (:src:`007-3968-003 6`, *established*).

- Two multiheaded cables ship with the board, a Panasonic one and a Philips
  one, each ending in four 50-pin connectors labelled input Link A (green),
  input Link B (red), output Link A (green) and output Link B (red). The
  pinouts follow the Panasonic HD-D5 and the Philips Spirit DataCine
  interfaces (:src:`007-3968-003 6`, :src:`007-3968-003 7`,
  :src:`007-3968-003 49`, :src:`007-3968-003 50`, *established*). An early
  Philips connector, part ``018-0802-001``, has a wiring error and part
  ``018-0802-002`` replaces it (:src:`007-3968-003 50`, *established*).
- The two genlock BNC connectors are a passive loop-through: a cable on one
  needs a 75 ohm terminator or the next device on the other
  (:src:`007-3968-003 57`, *established*).
- The GPI connector gives two channels of input and output trigger pairs
  for the input and the output video pipes. Each transmit pair is an
  optically coupled solid-state relay with 3750 V rms isolation and each
  receive pair an optoisolator (:src:`007-3968-003 52`,
  :src:`007-3968-003 54`, :src:`007-3968-003 55`, *established*).

Block structure
===============

Figure 1-2 of the guide draws these labels (:src:`007-3968-003 5`): the
``200-pin connector``, ``Receiver/ECL->TTL`` and ``TTL->ECL/driver`` stages,
``Loopback``, ``TRS analyzer``, ``TRS insertion``, ``Timing generator`` and
``E-E``, boxes labelled ``VIF`` and ``HDOC``, ``iXCC`` and ``oXCC`` each
beside a ``Gamma LUT`` of three ``SSRAM`` parts, ``Packer`` and ``Unpacker``
with FIFOs (``IP VFIFO`` and ``OP VFIFO``), a ``Local bus``, a box labelled
``GIF`` holding ``IDMA unit``, ``ODMA unit`` and a ``PIO unit`` that contains
an ``IOCTL bus controller``, a bottom box labelled ``XG``, the
``Genlock daughtercard``, ``GPI`` and ``External reference``. That the guide
draws these labels and boxes is *established*. The guide expands none of
``VIF``, ``HDOC``, ``iXCC``, ``oXCC``, ``GIF`` or ``XG``, so what they
stand for, what each block does beyond its label, and how ``XG`` attaches to
the XIO link are *unknown*.

Software interface
==================

Software drives the board through the video library. The board has one
video source node (the input), one video drain node (the output), a memory
source node and a memory drain node, and every transfer path holds exactly
one video node and one memory node (:src:`007-3968-003 11`,
:src:`007-3968-003 13`, *established*). Transfers use digital media buffers
(:src:`007-3968-003 12`, *established*). The device-specific header is
``dmedia/vl_xthd.h`` and its controls begin ``VL_XTHD_``. Table 2-1 lists
``EE_MODE``, ``INTERFACE_PRECISION``, ``LOOPBACK`` and ``OUTPUT_REPEAT``, and
page 19 also names ``VL_XTHD_VITC_LINE_OFFSET`` (:src:`007-3968-003 9`,
:src:`007-3968-003 19`, *established*). The events
are sync lost, stream started and stopped, sequence lost, control changed
and transfer complete, failed or in error (Table 2-5,
:src:`007-3968-003 36`, *established*).

Model limits
============

The model has no XT-HDIO. ``-device sgi-xt-hdio`` is not a device, no
catalogue machine fits the board and no guest sees one. The VBOB-based
high-definition paths of the graphics options are separate parts.

Tests
=====

``tests/qtest/sgi-board-test.c`` checks that an Onyx2 refuses
``-device sgi-xt-hdio`` as an unknown device, so a guest that needs the board
fails visibly instead of finding a stand-in.
