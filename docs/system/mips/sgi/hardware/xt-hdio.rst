.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-xt-hdio:

==================================
XT-HDIO: HD I/O video board
==================================

Used in no machine by default. ``-device sgi-xt-hdio,slot=io2`` puts the
board in an empty :term:`XIO` slot of an :ref:`sgi-ip27` machine, and the
model's choices are under :ref:`sgi-xt-hdio-model`. The guide
places the board in an XIO slot of the "SGI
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
   board's pixel packings), :doc:`dm3` (the board whose XG front end and GIF
   design this one shares).

The XT-HDIO is SGI's high-definition video input and output board. It
generates and receives uncompressed high-definition television signals in
real time (:src:`007-3968-003 xv`, *established*) over a 200-pin parallel
connector. The guide mentions no breakout box and cables the board directly,
so the board is *inferred* not to use the Video Breakout Box of the
DMediaPro and graphics options.

This page is the hardware reference for the board. The published guide has
no register map, so every register, descriptor and sequence on this page is
what SGI's shipped driver and video library do with the board: a *software
expectation* at best. Nothing was read from a running board, and no reset
value is known. Facts are rated as described in :ref:`sgi-ratings`.

Sources
=======

- *HD I/O Board Owner's Guide*, :src:`007-3968-003` (revision 003, August
  2000, covering board release 1.2). It gives the formats, genlock and
  timing features, the connectors and cables, a simplified block diagram,
  the video library interface and a sample ``hinv`` listing. It has no
  register map, no widget identity and no interrupt wiring.
- *HD I/O Board Owner's Guide*, :src:`007-3968-002` (release 1.1), for the
  13-bit RGB wording and the UST and MSC rule.
- *SGI Origin 3000 Series Owner's Guide*, :src:`007-4240-002`, only for its
  table of XIO boards the X-brick supports.
- The reverse-engineering record of the board in the ``chips`` repository,
  cited with its pages. It reads the IRIX 6.5.10 driver and video library of
  SGI's HD I/O 1.2 software, and the register table of that set's diagnostic.
  It also reads the IP27 :term:`PROM` 6.156 (board discovery), the IRIX 6.5.30 IP27
  kernel and ``hinv``, and the guide's revision 002.
  Of the FPGA images only the names and lengths were read. Video register
  values were only sampled.
- Published trees, searched for ``xthd``, ``xt-hdio`` and ``hdtv1``:
  mainline Linux at ``db2ddb871435``, the historical Linux/MIPS snapshot at
  ``c9bace5bce3e`` and OpenBSD's SGI branch ``sgi-is-alive-at-7.9`` at
  ``2df91d80c104``. None holds a driver for the board, and mainline Linux
  holds no match. The other two name the board as a component of the
  configuration graph (see Identity).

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
       @feee5ba940e5; software expectation; software`). The component class
       only: it gives no widget number, register or interrupt.
   * - OpenBSD defines ``KLSTRUCT_XTHD`` as 31 in
       ``sys/arch/sgi/include/mnode.h`` and names component 31 "xthd" in
       ``sys/arch/sgi/sgi/sginode.c``.
     - *software expectation*: the header defines the number
     - OpenBSD ``sgi-is-alive-at-7.9`` at ``2df91d80c104``
   * - Widget part ``0xc102``, manufacturer
       ``0x2aa`` (682): the XG ASIC. The
       InfiniteReality and the DMediaPro boards
       present the same part, so the part number
       alone does not name this board.
     - *software expectation*
     - :re:`chips devices/xthd/attach.md#identity @feee5ba940e5; software expectation; software`
   * - The version word ``hinv`` prints is the
       inventory state word, which the driver
       stores as 0. It is not the widget revision.
     - *software expectation*
     - :re:`chips devices/xthd/attach.md#attach @feee5ba940e5; software expectation; software`
   * - The widget revision number.
     - *unknown*
     - A read of the widget identification register on a board.

.. _sgi-xt-hdio-attach:

The identity a board must present
---------------------------------

.. list-table::
   :header-rows: 1
   :widths: 30 44 26

   * - What is read
     - Required
     - Rating and source
   * - Widget identification
     - Part ``0xc102``, manufacturer ``0x2aa``.
     - :re:`chips devices/xthd/attach.md#identity @feee5ba940e5; software expectation; software`
   * - XG configuration word, ``0x64``
     - Bits 2:0, the subsystem, read 1. The boot PROM and the driver
       both test it.
     - :re:`chips devices/xthd/attach.md#attach @feee5ba940e5; software expectation; software`
   * - One-wire identity text
     - Contains ``Name:HDTV1``, or the driver refuses the board.
     - :re:`chips devices/xthd/attach.md#attach @feee5ba940e5; software expectation; software`
   * - One-wire part number, video library
     - The main board's part number contains ``1282`` and ends in a suffix of
       2 or more (:ref:`sgi-xt-hdio-nic`).
     - :re:`chips devices/xthd/start-up.md#the-one-wire-text @fc5e5113b600; software expectation; software`
   * - Genlock daughtercard
     - A second one-wire part named ``HDTV_GENLOCK`` marks it as fitted.
       Without it the library skips the daughtercard.
     - :re:`chips devices/xthd/attach.md#identity @feee5ba940e5; software expectation; software`

The boot PROM recognises the board before any driver runs. This sequence was
traced in the IP27 PROM 6.156 only. It clears bits 15:12 and 3:0 of the
widget control word at ``0x24``, writes the widget's own number to bits 3:0
and 3 to bits 15:12, reads ``0x64``, and on subsystem 1 reads the one-wire
text through 32-bit accesses at ``0x98``. It parses a ``Name`` field, of
which it keeps at most 31 characters, and a ``Laser`` field, a serial number
in hexadecimal. The PROM needs neither: it adds a board of type ``0x69``
even if the text cannot be read. It resets nothing, loads nothing and uses
no DMA or interrupt (:re:`chips devices/xthd/README.md#4-hardware-contract
@feee5ba940e5; software expectation; software`). The DM3 page's reading of
the IP35 PROM 6.210 covers the same path on :ref:`sgi-ip35`, apart from
``Laser`` (:ref:`sgi-dm3-recognition`).

The IP35 PROM 6.210 also stores the control word, ``0x0f003200`` ORed with
the link number, to ``+0x800024`` of every widget behind a crossbar of part
``0xd100``. The routine is a *software expectation* (:src:`ip35-prom-6.210
0x1fc4d2f0`) and that it reaches this board is *inferred*. On this board the
offset is pipe 0's raster word, and the store arrives before the GIF is
loaded, so a model has to accept it then. What the board does with it is
*unknown* (:re:`chips devices/xthd/README.md#4-hardware-contract
@feee5ba940e5; inferred; software`).

The driver then attaches in this order, each step a *software expectation*:

1. Map a 16 MiB window of the widget.
2. Read ``0x64``. A subsystem other than 1 fails the attach. Bits 5:3 (map
   RAM size, printed as 32k times the code) and bits 7:6 (map RAM type) are
   only printed.
3. Read the one-wire text through the port at ``0x9c`` and require
   ``Name:HDTV1``.
4. Read the widget status word at ``0x0c``. Bit 5 set prints a warning that
   the XIO slot is the slower 400 MB/s kind, and the attach goes on.
5. For each pipe, set up a 2 KiB status ring and four 16 MiB slot mappings.
6. Connect three interrupts: the XG error and one for each pipe.
7. Initialise the XG (:ref:`sgi-xt-hdio-xg-init`), invalidate ``0x8000`` map
   RAM entries and create the nodes of the two pipes.

Attach touches no GIF register and loads no FPGA, and the driver has no
watchdog for a board that stops producing fields (:re:`chips
devices/xthd/attach.md#attach @feee5ba940e5; software expectation;
software`,
:re:`chips devices/xthd/attach.md#error-paths @feee5ba940e5; software expectation; software`).
The driver creates ``video/xt-hd`` in the :term:`hardware graph` with one
node for each pipe, which the library opens as ``/hw/video/xt-hd/<unit>p0``
and ``p1``.

Two other drivers register for the same part and leave this board alone. The
base kernel's InfiniteReality driver returns when ``0x64`` bits 2:0 are not
0 (:re:`chips devices/xthd/README.md#5-the-guest-software-chain
@feee5ba940e5; software expectation; software`). The DM3 driver requires its
own one-wire name, or the reader's text ``page A data not available``, which
it also accepts, each a *software expectation* (:ref:`sgi-dm3-identity`).

On :ref:`sgi-ip27` hosts the driver also rewrites bits 7:4 of the 64-bit
:term:`Hub` register at ``0x9200000001c003a8`` (node number in bits 39:32)
for some Hub revisions and settings. It is a host-side workaround, not a
board register (:re:`chips
devices/xthd/attach.md#xt-hd-widget-identity-and-driver-attach
@feee5ba940e5; software expectation; software`).

.. _sgi-xt-hdio-registers:

Register map
============

Offsets are bytes from the base of the board's 16 MiB widget window. Every
register is one 32-bit big-endian word. Every reset value is *unknown*, and
so is what a byte or halfword access, or an offset not listed, does. The
names are this page's descriptions; the board has no published ones. Every
offset and width is a *software expectation* (:re:`chips
devices/xthd/registers.md#registers @feee5ba940e5; software expectation;
software`); the rating column rates the effect described.

Widget block and XG
-------------------

.. list-table::
   :header-rows: 1
   :widths: 14 8 60 18

   * - Offset
     - Access
     - Register and what software sees
     - Rating
   * - ``0x0c``
     - r
     - Widget status. Only bit 5 is tested: set means a 400 MB/s slot. What the
       bit encodes is unknown.
     - *software expectation*
   * - ``0x24``
     - rw
     - Widget control, read back after it is written. See the field table
       below.
     - *software expectation*
   * - ``0x2c``
     - w
     - Stored 0 before the error interrupt is enabled and never read. That it
       is the request time-out word is inferred from its place.
     - *inferred*
   * - ``0x34``
     - w
     - Interrupt destination, upper: address bits 47:32 in bits 15:0 and the
       target widget in bits 19:16.
     - *inferred*
   * - ``0x3c``
     - w
     - Interrupt destination, lower: address bits 31:0.
     - *software expectation*
   * - ``0x5c``
     - w
     - Interrupt vectors: pipe 1 in bits 7:0, pipe 0 in bits 16:9, XG error in
       bits 25:18, with ``0x20100`` ORed in. That bits 8 and 17 are enables is
       inferred.
     - *software expectation*
   * - ``0x64``
     - r
     - XG configuration: subsystem in bits 2:0 (1), map RAM size code in bits
       5:3, map RAM type in bits 7:6. Bits 31:8 are unknown.
     - *software expectation*
   * - ``0x6c``
     - rw
     - Error cause (:ref:`sgi-xt-hdio-errors`). Software writes back what it
       read and expects 0, so write-one-to-clear is inferred. The library also
       stores 0 here, repeatedly, as a delay while it loads FPGAs.
     - *software expectation*
   * - ``0x74``
     - rw
     - Water marks. Initialisation keeps bits 27:16, writes ``0x3f40`` to bits
       15:0 and 0 to bits 31:28. The diagnostic treats bits 27:0 as storage.
       What the marks control is unknown.
     - *software expectation*
   * - ``0x94``
     - r
     - Address of the failing map RAM entry, printed for error bits 12 and 13.
       That it is bits 19:0 is inferred.
     - *software expectation*
   * - ``0x98``
     - rw
     - One-wire port as the PROM drives it, with 32-bit accesses.
     - *software expectation*
   * - ``0x9c``
     - rw
     - One-wire port as the driver reaches it. That it is the low word of the
       port at ``0x98`` is inferred.
     - *software expectation*

The bit layout of the one-wire port is *inferred* from the DM3 reading of
the same kind of port: a pulse value from bit 10 up, a sample value from bit
2 up, done in bit 1 and the data in bit 0. The widths of the two values are
*unknown* (:re:`chips devices/xthd/registers.md#register-xg_nic
@feee5ba940e5; inferred; software`).

The fields of widget control:

.. list-table::
   :header-rows: 1
   :widths: 12 66 22

   * - Bits
     - Field
     - Rating
   * - 3:0
     - The board's widget number.
     - *inferred*
   * - 9
     - Part of the constant ``0x3200`` software writes. The meaning is unknown.
     - *unknown*
   * - 15:12
     - The PROM writes 3 here and ``0x3200`` holds the same 3. That it is a
       link credit field, as in other widgets' control words, is inferred.
     - *inferred*
   * - 17
     - XG error interrupt enable. GIF initialisation and the error handler set
       it; detach clears it.
     - *software expectation*
   * - 25:22
     - Interrupt target widget.
     - *inferred*

Map RAM and FPGA programming
----------------------------

.. list-table::
   :header-rows: 1
   :widths: 14 8 60 18

   * - Offset
     - Access
     - Register and what software sees
     - Rating
   * - ``0x100000``
     - w
     - Map RAM, 32768 words (:ref:`sgi-xt-hdio-dma`).
     - *software expectation*
   * - ``0x120000``
     - rw
     - FPGA DONE and INIT bits, and the serial programming of the GIF
       (:ref:`sgi-xt-hdio-fpga`).
     - *software expectation*
   * - ``0x800004``
     - rw
     - GIF reset and enable word. GIF initialisation stores 0 when asked to
       reinitialise. The library also streams colour converter bytes to offsets
       from here.
     - *software expectation*
   * - ``0x80000c``
     - rw
     - Bits 6:0 select one FPGA behind the GIF and bit 7 pulses its programming
       pin.
     - *software expectation*
   * - ``0x880804``, ``0x881004``, ``0x881804``, ``0x882004``, ``0x883804``
     - w
     - Byte ports of the packer, unpacker, VIF, HDOC and daughtercard bridge
       loads (:ref:`sgi-xt-hdio-fpga`).
     - *software expectation*

GIF DMA block
-------------

The GIF register file starts at ``0x800000``. It is a file of 64-bit slots,
and software only reaches the low word of a slot, at slot base plus 4. Pipe
0 is the output pipe (host to video) and pipe 1 the input pipe (:re:`chips
devices/xthd/dma.md#xt-hd-dma-map-ram-the-two-pipes-the-status-ring
@feee5ba940e5; software expectation; software`).

.. list-table::
   :header-rows: 1
   :widths: 13 13 8 48 18

   * - Pipe 0
     - Pipe 1
     - Access
     - Register and what software sees
     - Rating
   * - ``0x800014``
     - ``0x80002c``
     - rw
     - DMA control (:ref:`sgi-xt-hdio-dma`).
     - *software expectation*
   * - ``0x80001c``
     - ``0x800034``
     - rw
     - Start address, bits 23:0: the byte offset of the first line in the slot.
     - *software expectation*
   * - ``0x800024``
     - ``0x80003c``
     - rw
     - Raster word.
     - *software expectation*
   * - ``0x800054``
     - ``0x800044``
     - w
     - Stored 0 when the status ring is set up. That it returns the board's
       write index to entry 0 is inferred.
     - *software expectation*
   * - ``0x80005c``
     - ``0x80004c``
     - w
     - Stored 0 at the start of each transfer. Its effect is unknown.
     - *software expectation*

.. list-table::
   :header-rows: 1
   :widths: 14 8 60 18

   * - Offset
     - Access
     - Register and what software sees
     - Rating
   * - ``0x800064``
     - r
     - GIF identity: bits 31:8 read ``0x474946`` (the letters ``GIF``) once the
       GIF is loaded, bits 7:0 are a version. The driver requires the letters.
     - *software expectation*
   * - ``0x80006c``
     - rw
     - Time counter. Stored 0 when the driver synchronises it with the host
       clock.
     - *software expectation*

Video and colour converter blocks
---------------------------------

The video library programs these after it loads the FPGAs. To the host they
are read and write words, except the daughtercard's index word. The values
the library writes were only sampled, and the formulas and lookup table
details are not reviewed, so this page gives neither except for the output
raster size. What each word does in the video path is *unknown* unless the
table says otherwise (:re:`chips devices/xthd/registers.md#registers
@feee5ba940e5; software expectation; software`).

.. list-table::
   :header-rows: 1
   :widths: 40 42 18

   * - Offsets
     - Block and use
     - Rating
   * - ``0x800804``, ``0x80080c``, ``0x800814``, ``0x800824``, ``0x800844``,
       ``0x80084c``, ``0x800854``
     - Packer. ``0x80080c`` is written before each input transfer with its
       size.
     - *software expectation*
   * - ``0x801004``, ``0x80100c``, ``0x80101c``, ``0x801044``, ``0x80104c``
     - Unpacker.
     - *software expectation*
   * - ``0x801804``
     - Video input control.
     - *software expectation*
   * - ``0x80180c``
     - Video input enable, bit 0. The kernel keeps a shadow.
     - *software expectation*
   * - ``0x80182c``
     - Video input demultiplexer.
     - *software expectation*
   * - ``0x802004``
     - Video output control. The library holds bit 24 set while it reprograms
       the block.
     - *software expectation*
   * - ``0x80200c``
     - Video output enable, bit 0. The kernel keeps a shadow.
     - *software expectation*
   * - ``0x802014``
     - Output raster size: the sample count minus 1 in bits 11:0 and the line
       count minus 1 in bits 22:12, from a single reading of the library.
     - *software expectation*
   * - ``0x80201c``, ``0x802024``, ``0x802054``, ``0x802074``, ``0x80207c``,
       ``0x802084``
     - Output horizontal timing and FIFO enables.
     - *software expectation*
   * - ``0x80202c`` to ``0x80204c``, every 8 bytes
     - Five words of two 11-bit line numbers (bits 10:0 and 21:11).
     - *software expectation*
   * - ``0x802064``, ``0x80206c``
     - Output resynchronisation point and window end: sample in bits 11:0, line
       in bits 22:12.
     - *software expectation*
   * - ``0x802804``, ``0x80280c``
     - Input colour converter control.
     - *software expectation*
   * - ``0x802814``, ``0x80281c``
     - Input converter lookup table control and data port. The data port takes
       many writes.
     - *software expectation*
   * - ``0x803004``, ``0x80300c``
     - Output colour converter control.
     - *software expectation*
   * - ``0x803014``, ``0x80301c``
     - Output converter lookup table control and data port.
     - *software expectation*
   * - ``0x803804``, ``0x80380c``
     - Genlock daughtercard only: data (8 bits) and index of an indirect
       register file (:ref:`sgi-xt-hdio-genlock`).
     - *software expectation*

.. _sgi-xt-hdio-dma:

DMA
===

Map RAM
-------

The board has its own address space in 16 KiB pages, translated by the map
RAM: the entry for a board address is at ``0x100000 + 4 * (address >> 14)``.
The driver writes no host address into any other register. Entries are plain
32-bit big-endian stores, and neither the map RAM nor the status ring is
byte-swapped (:re:`chips devices/xthd/dma.md#map-ram @feee5ba940e5; software
expectation; software`).

.. list-table::
   :header-rows: 1
   :widths: 14 66 20

   * - Entry
     - Value
     - Rating
   * - valid
     - Bit 29 set, and bits 27:2 holding the system DMA address of the page
       shifted right by 14.
     - *software expectation*
   * - invalid
     - Bit 28 set, with a count running down to 0 in the low bits.
     - *software expectation*

.. list-table::
   :header-rows: 1
   :widths: 40 40 20

   * - Board address
     - Contents
     - Rating
   * - ``k * 0x1000000``, k = 0 to 3
     - Pipe 1, slot k.
     - *software expectation*
   * - ``0x4000000 + k * 0x1000000``
     - Pipe 0, slot k.
     - *software expectation*
   * - ``0x8000000``
     - Pipe 0 status ring.
     - *software expectation*
   * - ``0x9000000``
     - Pipe 1 status ring.
     - *software expectation*

Each ring and each mapped buffer has ``0x4000`` bytes of invalid entries
before and after it. No register carries a ring or slot address, so the
board is *inferred* to have them built in. An access to an invalid entry is
*inferred* to set error cause bit 13. One transfer is at most 16 MiB, 1024
pages (:re:`chips devices/xthd/dma.md#map-ram @feee5ba940e5; software
expectation; software`). The order of pixel bytes in memory is set by the
packer and unpacker images and is *unknown*.

One transfer
------------

A transfer runs on one pipe over a list of buffers until the last completes.
The driver keeps at most five buffers outstanding on a pipe and uses the
four slots in rotation. It keeps a shadow of each DMA control word, which
starts at ``0xea040`` for pipe 0 and ``0xa040`` for pipe 1 (:re:`chips
devices/xthd/dma.md#one-transfer @feee5ba940e5; software expectation;
software`):

1. Store 0 to the pipe's start word (``0x80005c`` or ``0x80004c``), then
   ``shadow | 0x10000`` to DMA control.
2. For each buffer, write its map RAM entries, then
   ``shadow | 0x10000 | (1 << slot)`` to DMA control.
3. Set bit 0 of the video enable word, ``0x80180c`` for input or ``0x80200c``
   for output. Where this falls among the arming stores is *unknown* here.
4. At the end, wait for the slots to drain, clear the video enable and store
   the bare shadow.

How the driver holds a slot in its repeat-one-field mode is *unknown* here.
On an error the XG error handler did not cause, the driver stores
``shadow | 0x10`` (abort) first. When the handler has recorded an error the
driver writes neither the abort nor the video enable (:re:`chips
devices/xthd/dma.md#one-transfer @feee5ba940e5; software expectation;
software`).

.. list-table::
   :header-rows: 1
   :widths: 16 64 20

   * - DMA control bits
     - Meaning
     - Rating
   * - 3:0
     - Slot valid, one bit for each slot. Each arming store carries one slot's
       bit. That a 0 leaves another armed slot armed is inferred from that.
     - *software expectation*
   * - 4
     - Abort.
     - *software expectation*
   * - 9
     - Set for a raster of interleaved frames.
     - *software expectation*
   * - 10
     - Set for the repeat-one-field mode.
     - *software expectation*
   * - 12
     - Set from the raster's vertical flip flag.
     - *inferred*
   * - 16
     - Set on every arming store. The driver posts field events only when it is
       set; whether it tests its shadow or reads the register back is unknown,
       and so is what the board does with the bit.
     - *software expectation*
   * - others
     - The constant bits of the shadows.
     - *unknown*

Raster word and start address
-----------------------------

.. list-table::
   :header-rows: 1
   :widths: 22 58 20

   * - Bits of the raster word
     - Meaning
     - Rating
   * - 11:0
     - Line length in 32-bit words, always even.
     - *software expectation*
   * - 23:12
     - Lines in a field.
     - *software expectation*
   * - 24, 26
     - Mode flags of unknown meaning.
     - *unknown*
   * - 25
     - Progressive.
     - *software expectation*

The start address is 0, or for a vertical flip the byte offset of the last
line. With Inferno 6.2.5 capturing 1920x1080 interlaced into one buffer it is
that of line 1078, the last line but one (*software expectation*, run
``irix-20270101T165427-08af64``); that this too turns the whole picture over
is *inferred*. It is below 16 MiB. The data carries no field or frame delimiters: the
board is given a line length and a field length. The driver rejects a
progressive raster that is not interleaved (:re:`chips
devices/xthd/dma.md#raster-and-start-address @feee5ba940e5; software
expectation; software`).

.. _sgi-xt-hdio-ring:

Status ring
-----------

Each pipe has one ring in host memory of 16 entries of ``0x80`` bytes.
Software uses the first two words. Word 0 holds a 24-bit counter in bits
23:0, which the driver extends to 64 bits and uses to time-stamp buffers.
What it counts, and in what units, is *unknown*. Word 1 holds the flags
(:re:`chips devices/xthd/dma.md#status-ring @feee5ba940e5; software
expectation; software`).

The host clears flag bit 0 with an atomic AND, copies the entry, advances
modulo 16 and stops at the first entry whose bit 0 is clear. No register
acknowledges an entry. That the board makes bit 0 visible after the rest of
the entry is *inferred* from that protocol (:re:`chips
devices/xthd/dma.md#status-ring @feee5ba940e5; software expectation;
software`).

.. list-table::
   :header-rows: 1
   :widths: 12 44 44

   * - Flag bit
     - Pipe 0 (output)
     - Pipe 1 (input)
   * - 0
     - Entry valid.
     - Entry valid.
   * - 1
     - Field identity.
     - Field identity.
   * - 2
     - With bit 3 clear, transfer error and sync lost.
     - With bit 5, error and sync lost.
   * - 3
     - With bit 2, sync gained.
     - Transfer error.
   * - 4
     - Transfer error.
     - Sequence lost.
   * - 5
     - Not used.
     - Input changed: sync lost if bit 2 is set, sync gained if clear.
   * - 7
     - Field interrupt.
     - Field interrupt.
   * - 11:8
     - Slot 0 to 3 done.
     - Slot 0 to 3 done.
   * - 15:12
     - Slot 0 to 3 aborted.
     - Slot 0 to 3 aborted.

The bit positions and what the driver does with them are a *software
expectation*; what each means on the board is *unknown*. Bit 6 and bits
above 15 are not tested (:re:`chips
devices/xthd/interrupts.md#status-ring-flags @feee5ba940e5; software
expectation; software`).

Done bits release slots in order, and a slot that completes out of order
only posts a transfer error. An aborted bit completes the slot and then
posts a transfer error. On a field interrupt the driver reads the host
clock, takes word 0 and advances its field counter by 1, or by 2 for
interleaved interlaced frames outside the repeat-one-field mode. For an
interlaced raster it adds one more when bit 1 is clear and the counter is
odd (:re:`chips devices/xthd/dma.md#completion-and-errors @feee5ba940e5;
software expectation; software`,
:re:`chips devices/xthd/interrupts.md#status-ring-flags @feee5ba940e5; software expectation; software`).
Which field's time a buffer is stamped with is *unknown* here. The guide
says the application's UST and MSC pairs are kept in software and are valid
only during a transfer (:src:`007-3968-002 37`, *established*).

.. _sgi-xt-hdio-interrupts:

Interrupts
==========

.. list-table::
   :header-rows: 1
   :widths: 34 30 36

   * - Source
     - Field of ``0x5c``
     - Serves
   * - Video 0
     - bits 7:0
     - Pipe 1, input.
   * - Video 1
     - bits 16:9
     - Pipe 0, output.
   * - XG error
     - bits 25:18
     - The error cause word at ``0x6c``.

All three share one destination, written to ``0x34`` and ``0x3c``, and one
processor. The video sources have no status or mask register: the handler
reads only the status ring and writes nothing to the board (:re:`chips
devices/xthd/interrupts.md#sources @feee5ba940e5; software expectation;
software`). The board is *inferred* to write a ring entry and then send a
:term:`Crosstalk` interrupt with the pipe's vector to the destination.

.. _sgi-xt-hdio-errors:

XG error interrupt
------------------

The handler resets the widget first, then reads the cause word, writes the
value back and expects 0. For bits 12 and 13 it prints the map RAM address
from ``0x94``. It then repeats XG initialisation and, if the GIF is loaded,
sets control bit 17 again, so the next error interrupts too (:re:`chips
devices/xthd/interrupts.md#xg-error-interrupt @feee5ba940e5; software
expectation; software`). Software expects the cause to survive the widget
reset, which is *inferred* from the handler returning early when the cause
reads 0. No board register write for the reset is listed, so it is
*inferred* to go through the host platform.

.. list-table::
   :header-rows: 1
   :widths: 10 68 22

   * - Bit
     - Error the handler reports
     - Rating
   * - 0
     - Overlap on the board's back-end bus.
     - *software expectation*
   * - 1
     - Back-end bus PIO data response overflow.
     - *software expectation*
   * - 2
     - Back-end bus PIO command response overflow.
     - *software expectation*
   * - 3
     - Back-end bus valid while idle.
     - *software expectation*
   * - 4
     - Back-end bus bad command.
     - *software expectation*
   * - 5
     - Back-end bus bad interrupt.
     - *software expectation*
   * - 6
     - Crosstalk address.
     - *software expectation*
   * - 7
     - Crosstalk bad command.
     - *software expectation*
   * - 8
     - Crosstalk read request time-out.
     - *software expectation*
   * - 9
     - Crosstalk response.
     - *software expectation*
   * - 10
     - Crosstalk request.
     - *software expectation*
   * - 11
     - Graphics-side FIFO overflow.
     - *software expectation*
   * - 12
     - Map RAM parity.
     - *software expectation*
   * - 13
     - Invalid map RAM entry.
     - *software expectation*
   * - 14
     - Back-end bus command parity.
     - *software expectation*
   * - 15
     - Back-end bus data parity.
     - *software expectation*
   * - 16
     - Back-end bus parity.
     - *software expectation*
   * - 17
     - Crosstalk request credit overflow.
     - *software expectation*
   * - 18
     - Crosstalk request credit underflow.
     - *software expectation*
   * - 19
     - Crosstalk response credit overflow.
     - *software expectation*
   * - 20
     - Crosstalk response credit underflow.
     - *software expectation*
   * - 21
     - Graphics-side cache line credit overflow.
     - *software expectation*
   * - 22
     - Graphics-side cache line credit underflow. The handler also prints the
       double word underflow message.
     - *software expectation*
   * - 23
     - Graphics-side double word credit overflow.
     - *software expectation*
   * - 24
     - Graphics-side double word credit underflow. The handler never tests it;
       the assignment follows the order of its messages.
     - *inferred*
   * - 25
     - Command FIFO overflow.
     - *software expectation*
   * - 26
     - Output DMA FIFO overflow.
     - *software expectation*
   * - 27
     - Input DMA response size.
     - *software expectation*
   * - 28
     - Input DMA response with an invalid tag.
     - *software expectation*
   * - 29
     - Back-end bus write too short.
     - *software expectation*
   * - 30
     - Crosstalk write to a full FIFO.
     - *software expectation*
   * - 31
     - Not tested.
     - *unknown*

.. _sgi-xt-hdio-startup:

Start-up and FPGA loading
=========================

.. _sgi-xt-hdio-xg-init:

XG initialisation
-----------------

The kernel does this at attach, at board reset and after an error, a
*software expectation* (:re:`chips
devices/xthd/start-up.md#xg-initialisation-kernel-at-attach-reset-and-error
@feee5ba940e5; software expectation; software`):

1. Store the widget number, the interrupt target in bits 25:22 and ``0x3200``
   to ``0x24``, and read it back.
2. Write the interrupt destination and the vectors.
3. At ``0x74``, keep bits 27:16, write ``0x3f40`` to bits 15:0 and 0 to bits
   31:28.

.. _sgi-xt-hdio-accept:

Video library start-up
----------------------

The video daemon's library decides whether the board is usable. It makes
these checks in this order, each a *software expectation*
(:re:`chips devices/xthd/start-up.md#start-up-acceptance-video-daemon
@fc5e5113b600; software expectation; software`):

1. The driver's version is 2, the driver accepts the unit number and reports
   the same one back, and it returns the one-wire text.
2. It reads the one-wire text (:ref:`sgi-xt-hdio-nic`). The downrev messages
   printed here are warnings and do not stop the start.
3. It loads the GIF (:ref:`sgi-xt-hdio-fpga`). A missing or wrong-length
   file, or a load that fails, ends the start.
4. It requests the first board reset. A failure is only reported.
5. It loads the other FPGAs. Any failure ends the start.
6. It requests the second board reset, which runs GIF initialisation
   (:ref:`sgi-xt-hdio-gif-init`). A failure is only reported.
7. It writes the packer and unpacker words and opens both pipe nodes. A node
   that does not open ends the start.

A failure in steps 3 to 7 that ends the start prints
``xthdInit: can init xthd device``. None of the steps compares the version
byte of ``0x800064``, and the library does not read that word. No
daughtercard register is read. Of the board's values the steps read only the
DONE, INIT and ready bits, besides what the driver reads at attach and
at GIF initialisation.

.. _sgi-xt-hdio-nic:

The one-wire text
^^^^^^^^^^^^^^^^^

The library reads ``Key:value`` fields separated by ``;`` and searches
forward only, so each part's ``Part``, ``Serial`` and ``Revision`` come in
that order. ``Revision`` needs a ``;`` after its value, or the library's
next search follows a null pointer.

.. list-table::
   :header-rows: 1
   :widths: 30 50 20

   * - Item
     - What the library does
     - Rating
   * - Main board
     - The first ``Part`` value that contains ``1282``. If the first does not,
       it is taken as the daughtercard's and the next as the main board's.
     - *software expectation*
   * - Suffix
     - The number from the tenth character of ``Part``
       (``030-1282-NNN``).
     - *software expectation*
   * - Suffix 1
     - Prints ``XTHD WARNING: Xthd main board, unit %d, is downrev
       hardware``.
     - *software expectation*
   * - Suffix below 2
     - Asks for ``gif_1``, ``hdoc_1``, ``vif_1``, packer and unpacker images
       without ``.xla``. The 1.2 software ships only the ``.xla`` names, so
       the GIF load fails and the start ends.
     - *software expectation*
   * - Suffix 2 or more
     - Asks for the shipped names. The revision letter does not matter here,
       so a model can present ``030-1282-002``.
     - *software expectation*
   * - Packer and unpacker words
     - ``0xd00`` for a suffix below 2, or suffix 2 with a revision letter
       below ``D``, otherwise ``0x1000``.
     - *software expectation*
   * - Daughtercard
     - Fitted if the text contains ``Name:HDTV_GENLOCK``. Without it the board
       is accepted and the bridge FPGA is not loaded.
     - *software expectation*
   * - Daughtercard suffix below 4
     - Prints a downrev warning and goes on.
     - *software expectation*

These rows are from :re:`chips devices/xthd/start-up.md#the-one-wire-text
@fc5e5113b600; software expectation; software`.
The guide's sample board, ``030-1282-001``, cannot start under the 1.2
software. That it is an earlier board than that software supports is
*inferred*.

.. _sgi-xt-hdio-fpga:

FPGA loading
------------

The kernel loads no FPGA at attach. The video daemon's library maps the
window and loads the bitstreams from Intel HEX files in this order. A file
must hold exactly the number of data bytes shown or the library refuses it
(:re:`chips devices/xthd/start-up.md#fpga-loading-library
@fc5e5113b600; software expectation; software`):

.. list-table::
   :header-rows: 1
   :widths: 8 50 14 14

   * - Order
     - Step
     - Select in ``0x80000c``
     - Bytes
   * - 1
     - The GIF, serially through ``0x120000``.
     - none
     - 126866
   * - 2
     - The first board reset: XG initialisation and map RAM invalidation, with
       no GIF initialisation.
     -
     -
   * - 3
     - The genlock daughtercard's bridge FPGA, only when the daughtercard is
       fitted.
     - ``0x40``
     - 35428
   * - 4
     - Output controller (HDOC).
     - ``0x08``
     - 104066
   * - 5
     - Output colour converter (oXCC).
     - ``0x20``
     - 218976
   * - 6
     - Unpacker.
     - ``0x02``
     - 104066
   * - 7
     - Video input formatter (VIF).
     - ``0x04``
     - 104066
   * - 8
     - Packer.
     - ``0x01``
     - 104066
   * - 9
     - Input colour converter (iXCC).
     - ``0x10``
     - 218976
   * - 10
     - The second board reset: GIF initialisation with the ``0x800004`` store
       and no widget reset. Then the packer and unpacker words, and the two
       pipe nodes are opened.
     -
     -

A change of pixel packing or colour conversion loads the matching packer,
unpacker or converter image again. The 1.2 software's ``ixcc_0`` and
``oxcc_0`` files hold 218980 bytes, which the library would refuse; whether
it ever asks for them is *unknown*.

The bits of ``0x120000`` that software reads:

.. list-table::
   :header-rows: 1
   :widths: 50 25 25

   * - FPGA
     - DONE
     - INIT
   * - GIF
     - 0
     - 1
   * - Packer
     - 2
     - 3
   * - Unpacker
     - 4
     - 5
   * - Input colour converter
     - 6
     - 7
   * - Output colour converter
     - 8
     - 9
   * - Video input formatter
     - 10
     - 11
   * - Output controller
     - 12
     - 13
   * - Daughtercard bridge
     - 14
     - 15

These positions are a *software expectation* (:re:`chips
devices/xthd/registers.md#register-fpga_prog @feee5ba940e5; software
expectation; software`).

**GIF configuration** (:re:`chips devices/xthd/start-up.md#fpga-loading-library
@fc5e5113b600; software expectation; software`):

1. Store ``0x300``, ``0x100`` and ``0x300`` to ``0x120000``. That bit 9 is
   the programming pin, pulsed low, is *inferred*.
2. DONE must read 0. Poll INIT, up to 1000 times, until it reads 1.
3. Store ``0x200`` and ``0x300``. Then send each byte with eight pairs of
   stores, the byte unshifted in bits 7:0: ``byte | 0x200`` then
   ``byte | 0x300``. Nothing is read during the bytes. The kernel offers a
   byte-at-a-time request that does the same eight pairs.
4. INIT must read 1. Store ten more clock pairs, then poll DONE up to 10
   times with no further clocks.

**The other FPGAs** (:re:`chips devices/xthd/start-up.md#fpga-loading-library
@fc5e5113b600; software expectation; software`):

1. GIF DONE must read 1. Write the select to ``0x80000c`` with bit 7 set,
   clear and set.
2. The FPGA's DONE must read 0. Poll its INIT, up to 1000 times, until it
   reads 1.
3. Write the bytes. Before the last byte INIT must read 1.
4. Poll DONE up to 10 times.

So a model raises DONE after the last byte: the library reads it before the
first, where it must be 0, and not again until the last is written. Before
each byte of a handshaked FPGA the loader polls bit 7 at ``0x800004`` +
offset, up to 10 times, until it reads 1, then writes the byte to
``0x880004`` + offset. A colour converter byte is one store to
``0x800004`` + offset, with no poll
(:re:`chips devices/xthd/start-up.md#byte-ports-and-ready
@fc5e5113b600; software expectation; software`).

.. list-table::
   :header-rows: 1
   :widths: 28 16 28 28

   * - FPGA
     - Offset
     - Byte stored to
     - Ready poll
   * - Packer
     - ``0x0800``
     - ``0x880804``
     - ``0x800804``
   * - Unpacker
     - ``0x1000``
     - ``0x881004``
     - ``0x801004``
   * - VIF
     - ``0x1800``
     - ``0x881804``
     - ``0x801804``
   * - HDOC
     - ``0x2000``
     - ``0x882004``
     - ``0x802004``
   * - iXCC
     - ``0x2800``
     - ``0x802804``
     - none
   * - oXCC
     - ``0x3000``
     - ``0x803004``
     - none
   * - Daughtercard bridge
     - ``0x3800``
     - ``0x883804``
     - ``0x803804``

The FPGAs have to stay configured across the widget reset of the first board
reset, since the GIF is loaded before it and GIF initialisation later
requires GIF DONE. That is *inferred*, and a model that clears DONE on a
widget reset breaks the library's start (:re:`chips devices/xthd/start-up.md#fpga-loading-library
@fc5e5113b600; inferred; software`).

.. _sgi-xt-hdio-gif-init:

GIF initialisation
------------------

The kernel runs this from the board reset request, not at attach, a
*software expectation* (:re:`chips
devices/xthd/start-up.md#gif-initialisation-kernel @feee5ba940e5; software
expectation; software`):

1. Require GIF DONE, and ``GIF`` in bits 31:8 of ``0x800064``.
2. Read ``0x6c`` and report a non-zero value, store 0 to ``0x2c``, then write
   the value read back to ``0x6c``.
3. Set widget control bit 17.
4. For each pipe, store 0 to DMA control, map the status ring, store 0 to the
   ring pointer word, zero the ring and store the initial shadow.
5. Store 0 to the time counter at ``0x80006c`` and, when asked, 0 to
   ``0x800004``.

Reset and detach
----------------

A full board reset stores 0 to both DMA control words of a loaded GIF,
resets the widget, repeats XG initialisation, invalidates ``0x8000`` map RAM
entries, clears the video enable shadows and runs GIF initialisation. The
request's flags can leave out parts of this. Detach stores ``0x10`` then 0
to each DMA control word and clears control bit 17 (:re:`chips
devices/xthd/start-up.md#reset-and-detach @feee5ba940e5; software
expectation; software`). After a full start software expects every DONE bit
set, no slot valid, both video enables clear and an error cause of 0, which
is *inferred* from the sequence.

.. _sgi-xt-hdio-vs-dm3:

Differences from the DM3
========================

The :doc:`dm3` has the same XG front end and a GIF of the same design: map
RAM, status ring, slot valid and done bits and FPGA loading. A model may
share them if the offsets and flags below are parameters. Matching software
use does not show the same silicon (:re:`chips
devices/xthd/dm3-comparison.md#xg-map-ram-and-fpga-loading @feee5ba940e5;
software expectation; software`).

.. list-table::
   :header-rows: 1
   :widths: 40 34 26

   * - Item
     - DM3
     - XT-HDIO
   * - Widget control constant
     - ``0x4200``
     - ``0x3200``
   * - After an XG error
     - Leaves the interrupt masked.
     - Resets the widget first and re-enables it.
   * - Pipe 1 DMA control
     - ``0x80003c``
     - ``0x80002c``
   * - Start address
     - Two for each pipe.
     - One: ``0x80001c``, ``0x800034``.
   * - Raster word
     - ``0x80002c``, ``0x800054``, bits 25:0, and a second word.
     - ``0x800024``, ``0x80003c``, bits 26:0, no second word.
   * - Ring pointer word, pipe 1 / 0
     - ``0x800064`` / ``0x800074``
     - ``0x800044`` / ``0x800054``
   * - Start word, pipe 1 / 0
     - ``0x80006c`` / ``0x80007c``
     - ``0x80004c`` / ``0x80005c``
   * - GIF identity
     - ``0x800084``
     - ``0x800064``
   * - Time counter
     - ``0x80008c``
     - ``0x80006c``
   * - Field parity flag used for the counter
     - bit 6
     - bit 1
   * - Output error flag
     - bit 4
     - bit 4, or bit 2 without bit 3
   * - Breakout box link flags, bits 18 and 19
     - Present.
     - Absent.
   * - Software watchdog for a lost input signal
     - Present.
     - Absent.
   * - The eighth FPGA
     - Control link.
     - Genlock daughtercard bridge.
   * - Output words ``0x80207c``, ``0x802084``
     - Not written.
     - Written.
   * - Input active line words, ``0x801884`` to ``0x801894``
     - Written by the library (:ref:`sgi-dm3-registers`).
     - Never written.
   * - Colour converter words
     - The library uses another layout.
     - Four words each, as the DM3 diagnostic uses.

All rows are a *software expectation* (:re:`chips
devices/xthd/dm3-comparison.md#gif-dma-block @feee5ba940e5; software
expectation; software`,
:re:`chips devices/xthd/dm3-comparison.md#status-ring @feee5ba940e5; software expectation; software`,
:re:`chips devices/xthd/dm3-comparison.md#fpga-registers @feee5ba940e5; software expectation; software`).
That the DM3's library writes its active line words is from the DM3 page's
register map (:re:`chips devices/dm3/registers.md#register-vif_f0_actvid
@feee5ba940e5; software expectation; software`).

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
@feee5ba940e5; inferred; spec page`).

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

.. _sgi-xt-hdio-genlock:

The genlock daughtercard
------------------------

Every row is what the HD I/O 1.2 video library, or where said its calibration
tool, does with the card. Nothing
was read from a board, and the library reads only some registers, so what the
others hold is *unknown*.

.. list-table::
   :header-rows: 1
   :widths: 24 56 20

   * - Item
     - What the library does
     - Rating
   * - Use
     - Without the card the library refuses genlock as the output's sync, and
       refuses the board's E-E control. With it, any register, I2C or EEPROM
       value is accepted: only a failed driver call stops the node set-up.
     - *software expectation* (:re:`chips devices/xthd/genlock.md#1-what-makes-the-library-accept-the-card @5e06a8adcc05; software expectation; software`)
   * - One-wire part
     - ``Part:030-1382-004`` and ``Name:HDTV_GENLOCK``. Suffix 1 is a card
       without the EEPROM.
     - *software expectation* (:re:`chips devices/xthd/genlock.md#1-what-makes-the-library-accept-the-card @5e06a8adcc05; software expectation; software`)
   * - Index ``0x80380c``
     - A write selects the register ``0x803804`` reaches. A read is a status:
       bit 0 is 1 when index 128 or 129 can be read, bit 1 when index 13 can.
       The library writes the index, reads the data word once and drops it,
       polls the status, and then reads the data.
     - *software expectation* (:re:`chips devices/xthd/genlock.md#3-the-indirect-register-file @5e06a8adcc05; software expectation; software`)
   * - Initialisation
     - Writes indexes 1 and 2 (``0x000a``), 3 and 4 (1), 5 and 6 (1), 19
       (``0x28``) and 20 and 21 (2), low byte first, then sets bit 3 of
       index 0.
     - *software expectation* (:re:`chips devices/xthd/genlock.md#4-genlock-initialisation-in-order @5e06a8adcc05; software expectation; software`)
   * - Indexes 128 and 129
     - Data and control of an I2C controller, set up with ``0x80``, ``0x55``,
       ``0xa0``, ``0x14`` and ``0xc1`` as a PCF8584 is. It is ready when bit 7
       of 129 reads 0 and the bus free when bit 0 reads 1. That the card's
       part is a PCF8584 is *inferred*.
     - *software expectation* (:re:`chips devices/xthd/genlock.md#5-i2c-through-the-controller @5e06a8adcc05; software expectation; software`)
   * - I2C address ``0x50``
     - An EEPROM of big-endian words: twelve bits of value, and above them
       the sum of their three digits modulo 16. The words at 8, 10 and 12 are
       the addresses of the calibration for 74.18, 74.25 and 27 MHz. The
       library takes 1996 (``0xf7cc``) when a word is not valid. Bytes 0 to 5
       are the card's serial number, which only the calibration tool reads.
     - *software expectation* (:re:`chips devices/xthd/genlock.md#6-eeprom-contents @5e06a8adcc05; software expectation; software`)
   * - I2C address ``0x26``
     - A clock chip that takes nine bytes from register 0, the last
       ``0x5a``. That it is an ICS1523 is *inferred*.
     - *software expectation* (:re:`chips devices/xthd/genlock.md#5-i2c-through-the-controller @5e06a8adcc05; software expectation; software`)
   * - Genlock sync
     - Writes indexes 7 to 12 and 15 to 18, and the pixel clock in index 0
       bits 1:0: 0 for 74.18 MHz and 1 for 74.25 MHz.
     - *software expectation* (:re:`chips devices/xthd/genlock.md#7-the-genlock-sync-path @5e06a8adcc05; software expectation; software`)
   * - Indexes 13 and 14
     - The signed phase difference. Above 32 the library prints a warning.
     - *software expectation* (:re:`chips devices/xthd/genlock.md#3-the-indirect-register-file @5e06a8adcc05; software expectation; software`)
   * - Index 12, read
     - Bit 2 is a reference present and bit 3 locked. Only the calibration
       tool reads them: the library learns of a lost lock from the status
       ring.
     - *software expectation* (:re:`chips devices/xthd/genlock.md#8-lock-and-reference-as-software-learns-of-them @5e06a8adcc05; software expectation; software`)
   * - Sync gained
     - At the start of an output in genlock the library reports sync lost to
       the application, unless the output's ring has had flag bits 2 and 3
       together since the sync was set. When a board posts them is *unknown*.
     - *software expectation* (:re:`chips devices/xthd/genlock.md#sync-lost-at-output-start @b2144e00c780; software expectation; software`)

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

Open questions
==============

.. list-table::
   :header-rows: 1
   :widths: 55 45

   * - Unknown
     - What would settle it
   * - Reset values of every register.
     - Reads on a board before firmware runs.
   * - The widget revision, configuration word bits 31:8 and what status bit 5
       encodes.
     - Reads on a board in a known slot.
   * - The constant bits of widget control and of the DMA control shadows, and
       raster word bits 24 and 26.
     - Reading how the video library builds the raster for bits 24 and 26; the
       rest needs a board.
   * - The one-wire port layout, and whether ``0x98`` and ``0x9c`` are one
       register.
     - Reading the IRIX kernel's one-wire routine, or accesses on a board.
   * - Error cause bit 24, and whether the word is write-one-to-clear.
     - Provoked errors on a board.
   * - What ring word 0 counts, its bits 31:24 and entry bytes 8 to ``0x7f``.
     - A capture of a ring during a transfer.
   * - When the board writes ring entries and sets done bits, and how many
       fields one slot holds.
     - Ring captures at an interlaced and a progressive timing.
   * - Whether a 0 written to a slot valid bit cancels that slot, and whether
       bit 16 gates the interrupt.
     - Loopback transfers on a board.
   * - What the start and ring pointer words reset.
     - Loopback transfers with and without the store.
   * - When a board raises DONE, and the GIF identity's version byte, which no
       software read for this page compares.
     - A capture of the port during a load, and a read on a board.
   * - What main board suffix shipped boards carry, and whether an earlier
       software release has the images without ``.xla``.
     - A one-wire read from a board, or the HD I/O 1.0 or 1.1 software.
   * - The order of video enable and first slot, slot holding in
       repeat-one-field mode, and the time a buffer is stamped with.
     - A reviewed reading of the driver's DMA and completion paths.
   * - When a board raises DONE during a load, and what the programming pulses
       do to the FPGAs.
     - A capture of the port during a load on a board.
   * - Video register values, colour converter and lookup table arithmetic and
       timing formulas.
     - A reading of the video library.
   * - What the daughtercard's indexes 1 to 11 and 15 to 21 and index 0 bits
       7:2 do, its reset values, a real card's EEPROM, and what makes the
       board report sync lost or gained.
     - Reads of a card, or the parts' data sheets once the parts are known.
   * - What the FPGA images do to pixel byte order.
     - A known pattern through loopback on a board.
   * - Whether the widget reset unconfigures the FPGAs, and whether it is safe
       on every :ref:`sgi-ip35` compute node.
     - A reading of the reset callers and a run on an Origin 3000.
   * - How the board steps from line to line: the stride, and the direction under
       DMA control bit 12 (vertical flip) and bit 9 (interleave).
     - Loopback transfers of numbered lines, or a reading of the library's
       raster set-up.
   * - The one-wire part's family and memory layout.
     - A reading of the kernel's one-wire routines, or a read of the part on a
       board.
   * - The rate of the time counter at ``0x80006c`` and what it reads back.
     - A reading of the driver's time synchronisation and its use of ring word
       0.
   * - Which slot the board takes first, and whether it clears valid bits
       itself.
     - Loopback transfers with the ring captured.
   * - When the board sends a pipe's interrupt, as distinct from when it writes
       the ring entry.
     - A capture of both during a transfer.
   * - What an access to the GIF window does before the GIF is loaded, the IP35
       PROM's store to ``0x800024`` included.
     - Accesses on a board before the load.
   * - XIO slot rules of the Onyx2, Origin 2000 and GIGAchannel.
     - A hardware guide with a table of XIO option slots.
   * - How the controller number is assigned.
     - A ``hinv`` listing from a second system with the board.

.. _sgi-xt-hdio-model:

Model
=====

``sgi-xt-hdio`` shares ``hw/misc/sgi-xt-digvid.c`` with the DM2 and the
:doc:`dm3`, whose XG front end and GIF design it has. It presents the identity
above with part ``030-1282-002`` revision A, loads and reports the eight FPGAs,
translates through the map RAM, completes slots, writes the status rings and
sends the three interrupts. Each row below is the model's choice where the
hardware is unknown, an *approximation*.

.. list-table::
   :header-rows: 1
   :widths: 30 70

   * - Subject
     - What the model does
   * - Reset values
     - Every register reads 0 until it is written. The configuration word reads
       ``0x09``, as on the DM3. A widget reset clears the map RAM and the XG
       block except the error cause and the failing entry's address, and
       leaves the FPGAs configured.
   * - Undefined register bits
     - Stored and read back. The start addresses keep bits 23:3 and the raster
       words bits 26:0.
   * - FPGA loading
     - DONE rises with the last byte of an image, counted from the programming
       pulse. The lengths are those the library accepts
       (:ref:`sgi-xt-hdio-fpga`). An image's contents are not examined.
   * - GIF window before the load
     - Writes are dropped and logged, the PROM's store to ``0x800024`` included.
   * - Entries and interrupts
     - One entry, then one interrupt, when a field ends. A buffer of
       interleaved fields ends with the frame and has one entry, which is what
       the driver's counting by 2 implies.
   * - Flag bit 1
     - Set for the first field of a frame and for a whole frame.
   * - Slots
     - Taken in the order they were armed; the valid bit clears when the slot
       is done. A 0 leaves a slot armed.
   * - Start and ring pointer words
     - A 0 restarts the field count, or returns the ring to entry 0.
   * - Repeat-one-field mode
     - Not modelled, and logged once: each field completes a slot.
   * - Time counter and ring word 0
     - One tick in 80 ns, the DM3's rate.
   * - Output rate
     - The raster at ``0x802014`` over 74.25/1.001 MHz, or over 74.25 MHz when
       a line has 2640 samples, which only the 25 and 50 Hz formats have.
       ``x-integer-rate=on`` selects 74.25 MHz for the rest. A raster that
       would give more than 120 frames a second, no raster included, runs at
       30/1.001.
   * - Lines in memory
     - One after the other, a line length apart, for interleaved fields too. A
       start address at the last line, or for interleaved fields also the
       last but one, reads and writes the frame upwards, the picture's first
       line last.
   * - Pixel format
     - ``x-packing`` names it, as on the DM2, since the packer and unpacker
       images are not run. The picture's width is the format width that packs
       to the line length. Colour converters and lookup tables do nothing.
       Separate fields are shown and recorded as half-height pictures at the
       field rate.
   * - Input signal
     - From ``in-source`` (:ref:`sgi-video-io`), or from the output with
       ``x-loopback=on``, a cable between the connectors that copies each
       buffer's lines; a source has priority. A source narrower than 1280
       samples is no signal. Separate fields from a source are not modelled:
       each field gets the top of the next source frame, so the source plays
       at twice its speed, which is logged. A signal that comes or goes is
       posted as flag bit 5.
   * - Genlock
     - The daughtercard is fitted, a ``030-1382-004`` revision A, unless
       ``other-identity-parts`` is an empty list. It answers whether or not
       its FPGA is loaded. Indexes 0 to 31 read back what is written, except
       13 and 14, always 0, and 12, a reference always present and locked.
       Higher ones are dropped and logged, except 128 and 129, which are the
       model's PCF8584: the first read after a write to either port runs the
       bus cycle, and later ones repeat its result. The index word always
       reads 3. The EEPROM has its three calibrations, all 1996, at
       ``0x40``, ``0x60`` and ``0x80`` and the one-wire record's serial
       number at 0, and the part at ``0x26`` stores its registers, through a
       reset too. Limitation: no reference signal is modelled. The output
       runs at its own rate whatever the sync, and never loses lock.
   * - Sync gained
     - 2 ms after the last of a run of writes to the daughtercard's indexes 7
       to 12 and 15 to 18, flag bits 2 and 3 are posted once on the output's
       ring. It needs no transfer, and is lost if the ring page is not
       mapped. Limitation: when a board reports it is unknown, so the event
       and the time are an approximation.
   * - Error causes
     - Only bit 13 is raised. A slot whose first page is invalid is reported
       aborted; an invalid page after it ends the buffer there.

The output is a console of the machine, and ``out-sink`` records it
(:ref:`sgi-video-io`).

With SGI's HD I/O 1.2 software, and before the model had the daughtercard,
IRIX 6.5.30 on an Onyx2 attached the board:
``hinv`` prints ``XT-HDIO Video: controller 0, unit 0, version 0x0``, the video
library loads the FPGAs and lists the board's five nodes. With
``x-loopback=on`` a program that uses the library played 8-bit RGB at
1920x1080 in the library's 59.94 Hz interlaced timing, and captured 30 frames
that matched what it sent in every word. The library starts no board whose part suffix is below
``-002``, which is why the model is a ``-002``.

Tests
=====

``tests/qtest/sgi-xt-hdio-test.c`` runs the board on an Origin 2000: the identity,
each FPGA's load (to its last byte for the bridge, and for all eight in a
thorough run), the daughtercard's one-wire part, registers, I2C parts and sync
gained report, and a board without it, the registers whose offsets are not the
DM3's, a looped-back interleaved transfer with both pipes' interrupts and
bytes, flipped and offset buffers, separate fields, the field rates, a raster
no format has, an invalid map RAM entry, and the size and rate of a recorded
720p picture. The code it shares with the DM2 is tested by ``octane-xt-digvid-test.c`` and
``octane-xt-digvid-video-test.c``.
