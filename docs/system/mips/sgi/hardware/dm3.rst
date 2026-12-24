.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-dm3:

==================================
DM3: DMediaPro XIO video board
==================================

Used in :ref:`sgi-ip53`: the ``tezro`` and ``onyx350`` machines take the
board with ``-device sgi-dm3`` (:ref:`sgi-dm3-model`), and no catalogue entry
or default fits it. The guides name the Onyx 350 and the Tezro as the board's
hosts (:src:`007-4647-001 xiii`, *established*). An earlier guide names the
Onyx 3000 and the Origin 3000 (:src:`007-4317-001 xiii`, *established*),
whose platform is :ref:`sgi-ip35`; the model places the board in the X-brick of
an Origin 3000 (:ref:`sgi-dm3-model`).

.. seealso::

   Platform pages: :ref:`sgi-ip35`, :ref:`sgi-ip53`.

   Related parts: :doc:`xt-digvid` (the Octane2 board of the same design,
   whose register contract this board shares), :doc:`xt-hdio` (the earlier
   high-definition board), :doc:`pic` (the host bridge the Tezro and Onyx 350
   attach the board behind), :doc:`xbridge` (the Origin 3000 option brick's
   bridge).

The DM3 is SGI's uncompressed high-definition and standard-definition video
input and output board. It is an :term:`XIO` board with no video connector of
its own: two low-voltage differential signalling (LVDS) cables join it to the
SGI Video Breakout Box (VBOB), which carries the serial digital, analogue and
genlock connectors (:src:`007-4647-001 2`, :src:`007-4647-001 9`,
*established*). The DMediaPro DM2 guide describes the "DM2 and DM3" as one
design, built around an SGI "XG" ASIC on the :term:`Crosstalk` side and a "GIF"
FPGA that holds the DMA engines, the local bus controller and the
programmed-I/O unit (:src:`007-4317-001 6`, *established*). The DM3 guide draws
the same blocks (:src:`007-4647-001 6`, *established*).

This page is the hardware reference for the board. The board has no published
register map. Everything below the block diagram comes from the shipped IRIX
software, the stock :term:`PROM` and published inventories, so most facts are a
*software expectation*, and where software never reads a value the page says it
is *unknown* and what would settle it. Facts are rated as described in
:ref:`sgi-ratings`. Nothing was read from a running board.

The Octane2 version of the design, the DMediaPro DM2, has its own page,
:doc:`xt-digvid`, which covers its model and the VBOB endpoint the model
supplies. The shipped drivers of the two boards carry the same register
constants (:ref:`sgi-dm3-vs-dm2`), so a register on this page is the register
that page describes unless this page says otherwise.

.. _sgi-dm3-sources:

Sources
=======

- *SGI DMediaPro DM3 Board User's Guide*, :src:`007-4647-001`. It gives the
  hosts, the block diagram, the timings, packings, controls and genlock rules
  and the VBOB cabling. It has no register map.
- *SGI DMediaPro DM2/DM3 Board Owner's Guide*, :src:`007-4317-001`, the guide
  that describes both boards as one design.
- *Tezro Visual Workstation Hardware User's Guide: Tower Configuration*,
  :src:`007-4564-001`, for the slots, and *SGI Onyx 350 Visualization System
  User's Guide*, :src:`007-4632-001`, for the Onyx 350 slot.
- The kernel driver objects of SGI's DMediaPro DM2 and DM3 software 1.1.3 for
  the IP35, IP30 and IP27 platforms, :src:`dm2-driver-ip35-1.1.3`,
  :src:`dm2-driver-ip30-1.1.3` and :src:`dm2-driver-ip27-1.1.3`, as software
  expectations of what the board has to accept. The set carries one kernel
  object per platform, so the IP35 object is the one an IP35-platform host
  loads, *inferred*; no source lists the hosts. The same
  set's user-space media module :src:`dm2-library-1.1.3` and its register
  diagnostic :src:`dm2-diagnostic-1.1.3` give the accesses the module makes
  and the diagnostic's read-back masks.
- The IRIX 6.5.30 kernel object for the IP35, :src:`ip35-kernel-6.5.30`, and
  the IP35 PROM, :src:`ip35-prom-6.210`, for how the PROM recognises the
  board and what the kernel derives about its host.
- Published inventories of Tezro and Onyx 350 systems that list the board:
  :src:`graphica-tezro-hinv`, :src:`graphica-onyx350-hinv` and
  :src:`irixnet-thread-3009`.

An address after a driver or kernel citation is an offset into the object's
text section, unless the citation names another section, as ``.data+0x1c0``
does. An address after a media module citation is a virtual address in
the linked library. An address after a PROM citation is the address the PROM
runs at. The page names no function or symbol of the shipped software, only the
addresses.

.. _sgi-dm3-identity:

Identity
========

.. list-table::
   :header-rows: 1
   :widths: 24 46 30

   * - Field
     - Value
     - Rating
   * - Product
     - DMediaPro DM3, called the "DM3 board" by its guide: an XIO board for
       the Onyx 350 dual-head graphics system and the Tezro, deskside and
       rackmount, on IRIX 6.5.21 or later, installed by a trained service
       engineer.
     - *established*, :src:`007-4647-001 xiii`
   * - Connectors
     - Two LVDS connectors and two link LEDs, A and B, on the board. All
       serial digital, analogue and genlock connectors are on the VBOB.
     - *established*, :src:`007-4647-001 2`, :src:`007-4647-001 9`
   * - Link rates
     - The LVDS links run at seven times the video link rate, 189 MHz for a
       27 MHz link and 519.75 MHz for a 74.25 MHz link.
     - *established*, :src:`007-4647-001 6`
   * - Widget part and manufacturer
     - Part ``0xc102``, manufacturer 682 (``0x2aa``). The driver registers
       these two numbers in all three builds.
     - *software expectation*, :src:`dm2-driver-ip35-1.1.3 0xb8-0xc0`
   * - Widget identification word
     - Not read by the driver. No inventory prints it. A board that did not
       return part ``0xc102`` could not attach.
     - *unknown*; one read of the word at ``0x04`` would settle it
   * - Widget revision
     - Not read by any software.
     - *unknown*
   * - Inventory entry
     - ``hinv`` prints ``XT-DIGVID Multi-standard Digital Video: controller 0,
       unit 0, version 0x0``. The version is the inventory state word, not
       the widget revision.
     - *observed* in :src:`graphica-tezro-hinv` and
       :src:`graphica-onyx350-hinv`; *inferred* for the version field
   * - Board assemblies
     - Part ``030-1927-003`` revision B on a Tezro, ``030-1927-004`` revision
       A on an Onyx 350 module. No capture registered here shows part
       ``030-1928-004``. Whether it is a DM3 assembly, and what separates the
       1927 and 1928 assemblies, is unknown.
     - *observed* for 1927 (:src:`graphica-tezro-hinv`,
       :src:`irixnet-thread-3009`); *unknown* for 1928
   * - Identity text
     - The driver requires the board's one-wire identity text to contain
       ``Name:XT-DIGVID``, or the reader's own text ``page A data not
       available``, which it accepts as a reading workaround. The text has the
       fields ``Part``, ``Name``, ``Serial``, ``Revision``, ``Group``,
       ``Capability``, ``Variety`` and ``Laser``. No software checks the
       serial or the revision.
     - *software expectation*, :src:`dm2-driver-ip35-1.1.3`; the field list
       is *observed* in the inventories and *inferred* to be the reader's
       layout for this board
   * - Identity port
     - The window offset ``0x9c`` register, reached through the shared one-wire
       accessor. The PROM drives the word before it, ``0x98``, with 32-bit
       stores and loads (:ref:`sgi-dm3-onewire`).
     - *software expectation* for the offsets and the access width; whether
       the board treats the two words as one register is *unknown*
   * - Subsystem field
     - The configuration word at ``0x64`` bits 2:0 read 1. See
       :ref:`sgi-dm3-recognition`.
     - *software expectation*

.. _sgi-dm3-placement:

Placement
=========

.. list-table::
   :header-rows: 1
   :widths: 22 44 34

   * - Host
     - Slot and widget
     - Rating
   * - Tezro tower, 2 or 4 processors
     - The interface board has two XIO slots, one for the VPro board and one
       for the DM3-to-VBOB board. PCI bus 4 slot 2 shares a chassis opening
       with the second XIO slot, so a board in that PCI slot and the DM3
       exclude each other.
     - *established*, :src:`007-4564-001 29`, :src:`007-4564-001 38`
   * - Tezro tower, 1 processor
     - One XIO slot, taken by the VPro board. The DM3-to-VBOB board is listed
       for 2- and 4-processor workstations only.
     - *established*, :src:`007-4564-001 29`, :src:`007-4564-001 42`
   * - Tezro tower, VBOB
     - The VBOB is included with the board.
     - *established*, :src:`007-4564-001 43`
   * - Tezro tower, widget number
     - Widget 13, with the V12 at widget 12 and the two :term:`PIC` widgets at
       11 and 15. The board is a direct widget on crossbar port 13, with no
       PCI bridge, no PCI function and no PCI interrupt line.
     - widget 13 *observed* on one board, in :src:`graphica-tezro-hinv`; port 13
       and no bridge *inferred*
   * - Onyx 350
     - The slot on the back of the PCI riser, the slot that otherwise holds
       an InfinitePerformance graphics board or optional digital media
       boards. Digital media options may substitute for graphics pipes.
     - *established*, :src:`007-4632-001 59`, :src:`007-4632-001 6`
   * - Onyx 350, widget number
     - Widget 12 of the module's PIC side, with the module's interface board
       at 15. A module that holds the board has no graphics pipe of its own.
       No bridge is in the path.
     - widget 12 and the missing graphics pipe *observed* on one board, listed
       in :src:`irixnet-thread-3009` and :src:`graphica-onyx350-hinv`; no
       bridge *inferred*
   * - Tezro rackmount
     - The DM3 guide names the rackmountable Tezro as a host, with the
       deskside one. The rackmount's slot and widget number are unknown, and
       no inventory lists the board in one.
     - host support *established* (:src:`007-4647-001 xiii`); slot and widget
       *unknown*
   * - Origin 350
     - No source places the board.
     - *unknown*
   * - Origin 3000, Onyx 3000
     - The DM2/DM3 guide names these hosts and says the board is installed by
       an SGI field installer, but names no brick or slot. No inventory,
       manual, software package configuration or PROM path names a DM3 brick
       there, and the PROM recognises the board by the widget configuration
       word in any brick (:ref:`sgi-dm3-recognition`). The only option brick
       on these systems with a free XIO position that any shipped text names
       is the X-brick, whose :term:`XBridge` takes the four slots with no
       PCI bridge in the path. The IRIX kernel's widget-to-slot table names
       XIO slots only for the X-brick and its sibling row, as widgets 8, 9,
       12 and 13, slots 1, 3, 2 and 4.
     - host names *established* (:src:`007-4317-001 xiii`); the X-brick
       *inferred*; the four candidate widgets a *software expectation*
       (:src:`ip35-kernel-6.5.30 .data+0x1c0`); the slot and widget a DM3
       takes *unknown*

A widget number is the crossbar port the board sits on, so the number a guest
sees is the port the model attaches it to, *inferred*.

.. _sgi-dm3-recognition:

Recognition by the PROM and the kernel
======================================

The PROM walks the crossbar's links 8 to 15 and dispatches on the widget part.
For part ``0xc102`` it clears bits 15:12 and 3:0 of the control word at
``0x24``, writes the widget's own number to bits 3:0 and sets bits 13:12,
then reads the configuration word at ``0x64``. A subsystem field (bits 2:0) of
0 builds a graphics board record. A field of 1 builds a second kind of board
record: the PROM reads the identity text through the port at ``0x98``
(:ref:`sgi-dm3-onewire`), allocates the record, stores board type ``0x69`` in
it, copies at most 31 characters of the name and adds a component of
structure type 31. Any other value prints a message that a graphics widget of
unknown subsystem was found and builds nothing. The handler starts at
``0x1fc4adf4`` and the record is built at ``0x1fc4ae38-0x1fc4af38``
(:src:`ip35-prom-6.210 0x1fc4adf4-0x1fc4af38`, *software expectation*).
Published OpenBSD defines structure type 31 as its ``xthd`` component
(:src:`openbsd-sgi 2df91d80c104 sys/arch/sgi/include/mnode.h`, *software
expectation*).

The PROM's link walker (:src:`ip35-prom-6.210 0x1fc4c5e4`, with helpers at
``0x1fc4bdb4`` and ``0x1fc4d20c``) stores the widget control word at ``0x24``
and then stores it again at ``0x800024`` (``0x1fc4d2f0``), *software
expectation*. That it does this for every widget behind a crossbar of part
``0xd100``, a DM3 included, is *inferred*; :doc:`pic` rates the same
function's other control store *inferred* too. The second store is the one a
PIC's second register half would take there, *inferred*. The value is
``0x0f003200`` ORed with the link number, so ``0x0f00320d`` for a DM3 on link
13, and only the word at ``0x24`` is read back. A DM3 therefore sees one store
to ``0x800024`` at every PROM start, before any driver has loaded the GIF, at
the offset the register map below lists as ``pipe_start_addr2``. That a model
run's logged store at that offset is this code is *inferred*, because the run
logged neither the program counter nor the value. What the board does with a
GIF-window store before the load is *unknown*.

The IP35 driver refuses to attach unless the same field reads 1: it prints that
the widget is not a video device and unmaps the window
(:src:`dm2-driver-ip35-1.1.3 0x998-0x9e0`, *software expectation*). The
Octane2 build of the driver reads the field and prints it without testing it
(:src:`dm2-driver-ip30-1.1.3`, *software expectation*). The diagnostic of the
same set reports a fault unless the field reads 1
(:src:`dm2-diagnostic-1.1.3`, *software expectation*). A DM3 therefore reads 1
at ``0x64`` bits 2:0. Whether the field is a strap, a fuse or a register is
*unknown*.

After the match the IP35 driver maps the 16 MiB window at offset 0, creates a
character device on the widget's vertex, adds the inventory entry and reads the
identity text, then allocates the interrupts, the map RAM and the status rings
(:src:`dm2-driver-ip35-1.1.3`, *software expectation*). The minimum a board
needs to attach is the widget block, the identity text, an error cause word
that reads 0, the configuration word and a map RAM that accepts word stores.
The GIF window and the FPGAs are not touched at attach.

The board answers a 16 MiB window. Every access the software makes is a
32-bit word, and the driver's register ioctl refuses an offset at or above
``0xc00000`` (:src:`dm2-driver-ip35-1.1.3`, *software expectation*). What the
board does for an offset no software touches, and for a halfword or byte
access, is *unknown*.

.. _sgi-dm3-onewire:

The identity port as the PROM drives it
=======================================

The stock PROM's one-wire accessor makes only 32-bit accesses, to the word at
``0x98`` (:src:`ip35-prom-6.210 0x1fc061fc`, *software expectation*). For each
bit slot it stores a word with the pulse width in bits 19:10 and the sample
time in bits 9:2, then loads the word until bit 1 reads set. The loop has no
limit, so a board that never sets bit 1 stops the PROM at its first slot. When
bit 1 is set, bit 0 holds the level the wire showed at the sample, *software
expectation*. The fields are those of the :term:`Bridge`'s one-wire master
(:doc:`bridge`), so the layout is the same, *inferred*.

The first slot is a reset with pulse ``0x208``, sample ``0x41`` and delay
``0x1f4`` (:src:`ip35-prom-6.210 0x1fc2ab74`, *software expectation*). The
values are 520, 65 and 500 if each counts microseconds, *inferred*. A present
part pulls the wire low at the sample, so the bit reads as 0, *inferred* from
one-wire convention and the :doc:`bridge` master. After it the PROM reads the
part's 64-bit ROM and checks it with a CRC-8, returning an error on a
mismatch, and then reads the page A text that holds ``Name:XT-DIGVID``
(:ref:`sgi-dm3-identity`), *software expectation*. That the part is a
one-wire EPROM of the kind behind the Bridge's master
(:ref:`sgi-bridge-onewire`) is *inferred* from the command flow, which cannot
tell the DS250x family's members apart; the model's choice of a DS2505 is the
one :doc:`xt-digvid` rates.

The driver reaches the same part through ``0x9c``, the other word of the same
doubleword. That the board treats ``0x98`` and ``0x9c`` as one register is
*unknown*. The accessor is generic, so the Octane2's PROM may probe the DM2
the same way; this page does not say, and :doc:`xt-digvid` rates that board's
register at ``0x9c`` only.

.. _sgi-dm3-window:

Window map
==========

.. list-table::
   :header-rows: 1
   :widths: 22 18 40 20

   * - Window offset
     - Size
     - What it is
     - Rating
   * - ``0x000000`` to ``0x0000ff``
     - 256 bytes
     - The widget block and the XG's own words
       (:ref:`sgi-dm3-regs-xg`).
     - *software expectation*
   * - ``0x100000``
     - one word per 16 KiB page
     - The map RAM (:ref:`sgi-dm3-mapram`).
     - *software expectation*
   * - ``0x120000``
     - one word
     - FPGA programming and status (:ref:`sgi-dm3-regs-fpga`).
     - *software expectation*
   * - ``0x800000`` to ``0x803fff``
     - 16 KiB
     - The GIF register file: eight 2 KiB blocks, one for the GIF core and one
       for each FPGA behind it.
     - *software expectation*
   * - ``0x880004`` and block offsets
     - one word per block
     - The data port of each FPGA behind the GIF: the block's status word
       with bit 19 set.
     - *software expectation*; that the two addresses are one register is
       *unknown*

The GIF register file is a file of 64-bit slots at an 8-byte stride. Software
only reaches the low 32-bit word of a slot, at slot base plus 4, so the tables
below list every GIF register as ``0x800000`` plus the register number plus 4,
*software expectation*. The blocks, in offset order, are the GIF core and the
two DMA pipes at ``0x800000``, the packer at ``0x800800``, the unpacker at
``0x801000``, the video input formatter (VIF) at ``0x801800``, the
high-definition output controller (HDOC) at ``0x802000``, the input colour
converter at ``0x802800``, the output colour converter at ``0x803000`` and
the control link (CLINK) at ``0x803800``. Their names are those of the
DMediaPro guide's block diagram (:src:`007-4317-001 6`, *established*), and the
placement of each block in the file is a *software expectation*, *inferred*
from every offset sitting inside its block.

.. _sgi-dm3-registers:

Register map
============

Every register is one 32-bit word. Every reset value is *unknown*: no shipped
software reads a register before writing it, and a read taken after the driver
has initialised the board is not a reset value. The tables list every register
that shipped software touches, 95 registers and 163 fields. The Rating column
says how the offset or formula was obtained, not whether the hardware role is
known:

- *software expectation* means the offset, width and access order were read
  from the shipped IP35 driver, the IP30 and IP27 builds that carry the same
  constants, the media module or the diagnostic. For most registers the role
  is still unknown, and the notes say so.
- *inferred* means the register or field is reasoned from names or shape.
- *unknown* means nothing shipped settles the field.

The IP30 image addresses of the accesses to the same registers are in
:ref:`sgi-xt-digvid-xg`, :ref:`sgi-xt-digvid-fpga` and
:ref:`sgi-xt-digvid-gif`, which includes the colour converters; the two boards share every register on this
page, *inferred* from the identical constants of the driver builds.

The register names are this page's own labels. The shipped registers have no
published names, and an ``rNNNN`` in a name is the register number the software
uses (the offset minus ``0x800000`` minus 4). Every access listed is one the
IP35 driver, the media module or the diagnostic makes. The IP30 and IP27 builds
were compared with the IP35 build by their constants rather than read side by
side (:ref:`sgi-dm3-vs-dm2`). Where a note says the library writes a value, the
library is :src:`dm2-library-1.1.3`, and where it names a read-back mask the
diagnostic is :src:`dm2-diagnostic-1.1.3`.

**Image addresses.** The last sentence of a register's note gives the address
of the access that the note describes, for 76 of the 95 registers: 27 in the
IP35 driver (:src:`dm2-driver-ip35-1.1.3`), 48 in the media module
(:src:`dm2-library-1.1.3`) and one, ``vif_scratch``, in a debug build of the
module (:src:`dm2-library-debug-1.1.3`), which is the only place its accesses
were found. A driver address is the load or store that makes the access. A
module address is the call or store that performs the access, not the routine
around it, and a read is marked. Most module accesses go through the module's
exported word write and word read routines, at ``0x40d9e0`` and ``0x40dbe0``.
Each ORs ``0x800004`` into the register number it is given and issues a device
control request, number ``0x68647602`` for a write and ``0x68647601`` for a
read, so the address given is that of the call. The 12 packer and unpacker
registers are instead direct requests of the same kind in the module's
programmed-I/O send routine, and the address given is the request, whose offset
argument the instructions just before it build. ``gif_prog_control`` is stored
through the mapped window, not by a request. All of these are a *software
expectation*, or *inferred* where the register's own rating says so. The other
19 registers have no address: ``widget_id``, ``xg_nic``, the two CLINK message
blocks (``clink_tx_message`` and ``clink_rx_message``), ``hdoc_test_regs``,
the eight diagnostic registers of the two colour converters
(:ref:`sgi-dm3-regs-xcc-diag`) and six select registers
(``unpack_version_select``, ``unpack_data_select``,
``unpack_test_pattern_select``, ``hdoc_timecode_select``,
``hdoc_fifo_write_select`` and ``clink_sync_select``). The six select
registers appear only in the diagnostic's tables.

.. _sgi-dm3-regs-xg:

Widget block and XG
-------------------

The first 256 bytes hold the standard :term:`Crosstalk` widget words and the XG's own words.

.. list-table::
   :header-rows: 1
   :widths: 16 20 6 9 14 35

   * - Window offset
     - Register
     - Access
     - Reset
     - Rating
     - What software does
   * - ``0x4``
     - ``widget_id``
     - r
     - unknown
     - *software expectation*
     - Read by the PROM, which dispatches on the part, and by the
       diagnostic. The kernel does not read it. The value the
       board returns is unknown.
   * - ``0xc``
     - ``widget_status``
     - r
     - unknown
     - *software expectation*
     - Read once at attach. Bit 5 set makes the driver warn that the slot
       is the 400 MB/s kind. What the bit encodes is unknown.
       Image address: :src:`dm2-driver-ip35-1.1.3 0xaf0`.
   * - ``0x24``
     - ``widget_control``
     - rw
     - unknown
     - *software expectation*
     - Attach stores the widget number, the interrupt target widget and
       ``0x4200``, then sets bit 17 to enable the board error
       interrupt. The error handler clears bit 17 and only attach
       and the board reset set it again. Bits 25:22 are the only
       other place a target widget is stored, so they are inferred
       also to name the target of the board's own DMA requests;
       nothing states it. Bits 14 and 9 are constants of unknown
       role.
       Image address: :src:`dm2-driver-ip35-1.1.3 0x23d8`.
   * - ``0x34``
     - ``int_dest_hi``
     - w
     - unknown
     - *software expectation*
     - Upper interrupt destination: address bits 47:32 and the target
       widget. The driver asserts that all three interrupt objects
       share one address and target, so one destination serves
       them.
       Image address: :src:`dm2-driver-ip35-1.1.3 0x56a4`.
   * - ``0x3c``
     - ``int_dest_lo``
     - w
     - unknown
     - *software expectation*
     - Lower interrupt destination: the low 32 bits of the interrupt
       address.
       Image address: :src:`dm2-driver-ip35-1.1.3 0x5680`.
   * - ``0x2c``
     - ``xg_req_timeout``
     - w
     - unknown
     - *software expectation*
     - Only ever written, with 0, just before the error interrupt is
       enabled. The role is inferred from the same slot of the
       common widget block.
       Image address: :src:`dm2-driver-ip35-1.1.3 0x5454`.
   * - ``0x5c``
     - ``xg_int_vectors``
     - w
     - unknown
     - *software expectation*
     - The three vectors, one per interrupt, and two constant bits (8 and
       17) inferred to be per-source enables. Which constant
       belongs to which source is unknown. Nothing reads it.
       Image address: :src:`dm2-driver-ip35-1.1.3 0x575c`.
   * - ``0x64``
     - ``xg_config``
     - r
     - unknown
     - *software expectation*
     - Read at attach. Bits 2:0 must read 1 or the driver refuses the
       board. Bits 5:3 are a map-RAM size code, printed as the
       code times 32 kilobytes, and bits 7:6 a map-RAM type code. The
       diagnostic decodes the size code as 0 = 256K entries, 1 = 32K,
       2 = 64K (the only code it accepts), 3 = 96K, 4 = 128K and 6 = 192K,
       with 5 and 7 invalid (:re:`chips devices/dm3/dma.md#2-map-ram
       @a0754035dc21; software expectation; software`); the code a real
       board presents is *unknown*.
       Image address: :src:`dm2-driver-ip35-1.1.3 0x998`.
   * - ``0x6c``
     - ``xg_error_cause``
     - rw
     - unknown
     - *software expectation*
     - Bit per error condition, listed below. The error handler reads it
       and writes the same value back; that this clears the bits
       is inferred. Attach reads it, complains if non-zero, and
       writes it back, so it has to read 0 after reset.
       Image address: :src:`dm2-driver-ip35-1.1.3 0x3dcb4`.
   * - ``0x74``
     - ``xg_water_mark``
     - rw
     - unknown
     - *software expectation*
     - Attach keeps the two 6-bit fields, sets bits 15:0 to a constant
       and clears bits 31:28. The diagnostic treats bits 27:0 as
       plain storage. What the marks control is inferred. Not the
       pipe word at ``0x800074``.
       Image address: :src:`dm2-driver-ip35-1.1.3 0x5788`.
   * - ``0x94``
     - ``xg_mapram_err_addr``
     - r
     - unknown
     - *software expectation*
     - Address of the map-RAM entry that raised a parity or invalid-entry
       error, printed as five hex digits. Read-only is inferred.
       Image address: :src:`dm2-driver-ip35-1.1.3 0x3e260`.
   * - ``0x9c``
     - ``xg_nic``
     - rw
     - unknown
     - *software expectation* for the offset; *inferred* for the layout
     - One-wire register of the board's identity part, reached through
       the shared one-wire accessor; the PROM reaches it at ``0x98``. The
       bit layout is the one-wire master of :doc:`bridge`, described in
       :ref:`sgi-dm3-onewire`.
       The diagnostic stores bits 15:2 as plain storage.

Fields of the registers above that have a bit layout:

.. list-table::
   :header-rows: 1
   :widths: 24 10 28 38

   * - Register
     - Bits
     - Field
     - Rating
   * - ``widget_id``
     - 31:28
     - ``revision``
     - *software expectation*
   * - ``widget_id``
     - 27:12
     - ``part``
     - *software expectation*
   * - ``widget_id``
     - 11:1
     - ``manufacturer``
     - *software expectation*
   * - ``widget_status``
     - 5
     - ``link_slow``
     - *software expectation*
   * - ``widget_control``
     - 3:0
     - ``widget_number``
     - *inferred*
   * - ``widget_control``
     - 9
     - ``const_bit9``
     - *unknown*
   * - ``widget_control``
     - 14
     - ``const_bit14``
     - *unknown*
   * - ``widget_control``
     - 17
     - ``xg_error_int_enable``
     - *software expectation*
   * - ``widget_control``
     - 25:22
     - ``int_target``
     - *inferred*
   * - ``int_dest_hi``
     - 15:0
     - ``addr_hi``
     - *inferred*
   * - ``int_dest_hi``
     - 19:16
     - ``target_id``
     - *inferred*
   * - ``int_dest_lo``
     - 31:0
     - ``addr_lo``
     - *software expectation*
   * - ``xg_int_vectors``
     - 7:0
     - ``video0_vector``
     - *software expectation*
   * - ``xg_int_vectors``
     - 8
     - ``const_bit8``
     - *inferred*
   * - ``xg_int_vectors``
     - 16:9
     - ``video1_vector``
     - *software expectation*
   * - ``xg_int_vectors``
     - 17
     - ``const_bit17``
     - *inferred*
   * - ``xg_int_vectors``
     - 25:18
     - ``error_vector``
     - *software expectation*
   * - ``xg_config``
     - 2:0
     - ``subsystem``
     - *software expectation*
   * - ``xg_config``
     - 5:3
     - ``mapram_size_code``
     - *software expectation*
   * - ``xg_config``
     - 7:6
     - ``mapram_type``
     - *software expectation*
   * - ``xg_water_mark``
     - 15:0
     - ``fixed_low``
     - *software expectation*
   * - ``xg_water_mark``
     - 21:16
     - ``mark_a``
     - *inferred*
   * - ``xg_water_mark``
     - 27:22
     - ``mark_b``
     - *inferred*
   * - ``xg_water_mark``
     - 31:28
     - ``forced_zero``
     - *software expectation*
   * - ``xg_mapram_err_addr``
     - 19:0
     - ``entry_addr``
     - *software expectation*
   * - ``xg_nic``
     - 1:0
     - ``onewire``
     - *inferred*
   * - ``xg_nic``
     - 15:2
     - ``storage``
     - *software expectation*

Each bit of the error cause word is one error condition, named below by what the driver prints for it. Every name is a *software expectation*, and the hardware meaning is the message's wording, *inferred*. The word has 32 fields; bit 22 prints two messages and bit 24 is never tested, so its assignment is *inferred* from the order of the messages, and bit 31 has no test, *unknown*.

.. list-table::
   :header-rows: 1
   :widths: 10 60 30

   * - Bit
     - Condition
     - Rating
   * - 0
     - internal bus overlap
     - *software expectation*
   * - 1
     - internal bus PIO data response overflow
     - *software expectation*
   * - 2
     - internal bus PIO command response overflow
     - *software expectation*
   * - 3
     - internal bus valid while idle
     - *software expectation*
   * - 4
     - internal bus bad command
     - *software expectation*
   * - 5
     - internal bus bad interrupt
     - *software expectation*
   * - 6
     - Crosstalk address
     - *software expectation*
   * - 7
     - Crosstalk bad command
     - *software expectation*
   * - 8
     - Crosstalk read request timeout
     - *software expectation*
   * - 9
     - Crosstalk response
     - *software expectation*
   * - 10
     - Crosstalk request
     - *software expectation*
   * - 11
     - graphics FIFO overflow
     - *software expectation*
   * - 12
     - map RAM parity (address in ``0x94``)
     - *software expectation*
   * - 13
     - map RAM invalid entry (address in ``0x94``)
     - *software expectation*
   * - 14
     - internal bus command parity
     - *software expectation*
   * - 15
     - internal bus data parity
     - *software expectation*
   * - 16
     - internal bus parity
     - *software expectation*
   * - 17
     - Crosstalk request credit overflow
     - *software expectation*
   * - 18
     - Crosstalk request credit underflow
     - *software expectation*
   * - 19
     - Crosstalk response credit overflow
     - *software expectation*
   * - 20
     - Crosstalk response credit underflow
     - *software expectation*
   * - 21
     - graphics cache-line credit overflow
     - *software expectation*
   * - 22
     - graphics cache-line credit underflow (the handler also prints a double-word credit underflow message)
     - *software expectation*
   * - 23
     - graphics double-word credit overflow
     - *software expectation*
   * - 24
     - graphics double-word credit underflow (never tested)
     - *inferred*
   * - 25
     - command FIFO overflow
     - *software expectation*
   * - 26
     - output DMA FIFO overflow
     - *software expectation*
   * - 27
     - input DMA response size
     - *software expectation*
   * - 28
     - input DMA response invalid tag
     - *software expectation*
   * - 29
     - internal bus write too few
     - *software expectation*
   * - 30
     - Crosstalk write to a full input FIFO
     - *software expectation*
   * - 31
     - untested
     - *unknown*

.. _sgi-dm3-regs-fpga:

FPGA programming
----------------

One word at ``0x120000`` carries the programming handshake of all eight FPGAs.

.. list-table::
   :header-rows: 1
   :widths: 16 20 6 9 14 35

   * - Window offset
     - Register
     - Access
     - Reset
     - Rating
     - What software does
   * - ``0x120000``
     - ``fpga_prog``
     - rw
     - unknown
     - *software expectation*
     - Reads give a DONE bit and an INIT bit for each FPGA. Writes
       program the GIF bit-serially: bits 7:0 data, bit 8 clock,
       bit 9 strobe. The pair for each FPGA is in the order GIF,
       packer, unpacker, input converter, output converter, VIF,
       HDOC, CLINK.
       Image address: :src:`dm2-driver-ip35-1.1.3 0x587c`.

Fields of the registers above that have a bit layout:

.. list-table::
   :header-rows: 1
   :widths: 24 10 28 38

   * - Register
     - Bits
     - Field
     - Rating
   * - ``fpga_prog``
     - 0
     - ``gif_done``
     - *software expectation*
   * - ``fpga_prog``
     - 1
     - ``gif_init``
     - *software expectation*
   * - ``fpga_prog``
     - 2
     - ``packer_done``
     - *software expectation*
   * - ``fpga_prog``
     - 3
     - ``packer_init``
     - *software expectation*
   * - ``fpga_prog``
     - 4
     - ``unpacker_done``
     - *software expectation*
   * - ``fpga_prog``
     - 5
     - ``unpacker_init``
     - *software expectation*
   * - ``fpga_prog``
     - 6
     - ``ixcc_done``
     - *software expectation*
   * - ``fpga_prog``
     - 7
     - ``ixcc_init``
     - *software expectation*
   * - ``fpga_prog``
     - 8
     - ``oxcc_done``
     - *software expectation*
   * - ``fpga_prog``
     - 9
     - ``oxcc_init``
     - *software expectation*
   * - ``fpga_prog``
     - 10
     - ``vif_done``
     - *software expectation*
   * - ``fpga_prog``
     - 11
     - ``vif_init``
     - *software expectation*
   * - ``fpga_prog``
     - 12
     - ``hdoc_done``
     - *software expectation*
   * - ``fpga_prog``
     - 13
     - ``hdoc_init``
     - *software expectation*
   * - ``fpga_prog``
     - 14
     - ``clink_done``
     - *software expectation*
   * - ``fpga_prog``
     - 15
     - ``clink_init``
     - *software expectation*

.. _sgi-dm3-regs-gif:

GIF core and DMA pipes
----------------------

The GIF register file starts at ``0x800000``. The first block holds the core words and the two DMA pipes. Pipe 0 is the output pipe and pipe 1 the input pipe.

.. list-table::
   :header-rows: 1
   :widths: 16 20 6 9 14 35

   * - Window offset
     - Register
     - Access
     - Reset
     - Rating
     - What software does
   * - ``0x800004``
     - ``gif_reset``
     - rw
     - unknown
     - *software expectation*
     - Stored 0 when the GIF is initialised again. The bits are unknown.
       Image address: :src:`dm2-driver-ip35-1.1.3 0x6f90`.
   * - ``0x80000c``
     - ``gif_prog_control``
     - rw
     - unknown
     - *software expectation*
     - Per-FPGA programming control for the seven FPGAs behind the GIF: a
       one-hot select in bits 6:0 and a strobe level in bit 7. The
       names are inferred from the values.
       Image addresses, in the media module's routine that starts programming
       the other FPGAs: :src:`dm2-library-1.1.3 0x416e8c, 0x416ebc, 0x416ecc`.
   * - ``0x800014`` to ``0x80003c``, step ``0x28``
     - ``pipe_dma_control``
     - rw
     - unknown
     - *software expectation*
     - 2 registers. One word per pipe. Bits 3:0 are slot valid bits and
       bit 4 aborts; software ORs both into each store and never
       keeps them. Bit 16 is the pipe interrupt enable (inferred).
       Bits 12, 10 and 9 are set and cleared by the raster setup,
       roles inferred. The valid bits are inferred to be write-
       one-to-set latches. Software stores ``0xea040`` as the
       initial shadow of pipe 0 and ``0xa040`` of pipe 1.
       Software stores the shadow with the abort bit ORed in, except that the
       de-initialisation routine stores a bare ``0x10`` and then 0 (see
       :ref:`sgi-dm3-dma`).
       Image addresses of the abort stores: the bare ``0x10`` of the
       de-initialisation routine is :src:`dm2-driver-ip35-1.1.3 0x2388`, and
       the ``shadow | 0x10`` stores are :src:`dm2-driver-ip35-1.1.3 0x14b54`
       and :src:`dm2-driver-ip35-1.1.3 0x21de4`.
   * - ``0x80001c`` to ``0x800044``, step ``0x28``
     - ``pipe_start_addr1``
     - rw
     - unknown
     - *software expectation*
     - 2 registers. Raster start address 1 of the pipe, an offset inside
       the active slot window. The driver refuses a value of 16
       MiB or more.
       Image address: :src:`dm2-driver-ip35-1.1.3 0x79f8`.
   * - ``0x800024`` to ``0x80004c``, step ``0x28``
     - ``pipe_start_addr2``
     - rw
     - unknown
     - *software expectation*
     - 2 registers. Raster start address 2, with the same limit. That it
       addresses the second field of an interlaced frame is
       inferred.
       Image address: :src:`dm2-driver-ip35-1.1.3 0x7a10`.
   * - ``0x80002c`` to ``0x800054``, step ``0x28``
     - ``pipe_vid_control``
     - rw
     - unknown
     - *software expectation*
     - 2 registers. Two counts of the raster geometry in bits 11:0 and
       23:12 and two flags in bits 24 and 25. What the counts and
       flags mean in the video path is unknown.
       Image address: :src:`dm2-driver-ip35-1.1.3 0x79c0`.
   * - ``0x800034`` to ``0x80005c``, step ``0x28``
     - ``pipe_vid_control2``
     - rw
     - unknown
     - *software expectation*
     - 2 registers. Low 12 bits of a raster argument. The meaning is
       unknown.
       Image address: :src:`dm2-driver-ip35-1.1.3 0x79e0`.
   * - ``0x800064``
     - ``pipe1_ring_ptr_reset``
     - w
     - unknown
     - *inferred*
     - Stored 0 when the pipe's status ring is set up and when a control-
       link send times out. That it restarts the board's ring
       write index is inferred. Never read.
       Image address: :src:`dm2-driver-ip35-1.1.3 0x609c`.
   * - ``0x80006c``
     - ``pipe1_reset_word``
     - w
     - unknown
     - *software expectation*
     - Stored 0 at the start of a stream. The meaning is unknown.
       Image address: :src:`dm2-driver-ip35-1.1.3 0x16ba0`.
   * - ``0x800074``
     - ``pipe0_ring_ptr_reset``
     - w
     - unknown
     - *inferred*
     - As the pipe 1 word at ``0x800064``. Not the widget-block register
       at ``0x74``.
       Image address: :src:`dm2-driver-ip35-1.1.3 0x609c`.
   * - ``0x80007c``
     - ``pipe0_reset_word``
     - w
     - unknown
     - *software expectation*
     - Stored 0 at the start of a stream. The meaning is unknown.
       Image address: :src:`dm2-driver-ip35-1.1.3 0x16ba0`.
   * - ``0x800084``
     - ``gif_ident``
     - r
     - unknown
     - *software expectation*
     - Read by the GIF initialisation, after the GIF reports DONE. Bits
       31:8 must read the text "GIF" (``0x474946``) or that
       initialisation fails; bits 7:0 are the GIF version. The
       version a DM3 returns is unknown.
       Image address: :src:`dm2-driver-ip35-1.1.3 0x5b40`.
   * - ``0x80008c``
     - ``ust_msc_counter``
     - rw
     - unknown
     - *inferred*
     - Stored 0 at every transfer start, just before the driver samples
       the host clock. That it is the board's timestamp counter is
       inferred from the pattern.
       Image address: :src:`dm2-driver-ip35-1.1.3 0x9f58`.

Fields of the registers above that have a bit layout:

.. list-table::
   :header-rows: 1
   :widths: 24 10 28 38

   * - Register
     - Bits
     - Field
     - Rating
   * - ``gif_prog_control``
     - 6:0
     - ``fpga_select``
     - *inferred*
   * - ``gif_prog_control``
     - 7
     - ``prog_strobe``
     - *inferred*
   * - ``pipe_dma_control``
     - 3:0
     - ``slot_valid``
     - *software expectation*
   * - ``pipe_dma_control``
     - 4
     - ``abort``
     - *software expectation*
   * - ``pipe_dma_control``
     - 9
     - ``cfg_bit9``
     - *inferred*
   * - ``pipe_dma_control``
     - 10
     - ``cfg_bit10``
     - *inferred*
   * - ``pipe_dma_control``
     - 12
     - ``cfg_bit12``
     - *inferred*
   * - ``pipe_dma_control``
     - 16
     - ``int_enable``
     - *inferred*
   * - ``pipe_start_addr1``
     - 23:0
     - ``start_addr``
     - *software expectation*
   * - ``pipe_start_addr2``
     - 23:0
     - ``start_addr``
     - *software expectation*
   * - ``pipe_vid_control``
     - 11:0
     - ``count_lo``
     - *software expectation*
   * - ``pipe_vid_control``
     - 23:12
     - ``count_hi``
     - *software expectation*
   * - ``pipe_vid_control``
     - 24
     - ``flag_zero``
     - *software expectation*
   * - ``pipe_vid_control``
     - 25
     - ``flag_nonzero``
     - *software expectation*
   * - ``pipe_vid_control2``
     - 11:0
     - ``value``
     - *software expectation*
   * - ``gif_ident``
     - 31:8
     - ``magic``
     - *software expectation*
   * - ``gif_ident``
     - 7:0
     - ``version``
     - *software expectation*

.. _sgi-dm3-regs-pack:

Packer and unpacker
-------------------

The packer block is at ``0x800800`` and the unpacker block at ``0x801000``. The library writes a constant to most of these words once per pipe and no shipped software reads any of them back.

.. list-table::
   :header-rows: 1
   :widths: 16 20 6 9 14 35

   * - Window offset
     - Register
     - Access
     - Reset
     - Rating
     - What software does
   * - ``0x800804``
     - ``pack_r0800``
     - rw
     - unknown
     - *software expectation*
     - Initialised by the library once per pipe to a constant. The role
       is unknown.
       Image address, in the media module's PIO send routine:
       :src:`dm2-library-1.1.3 0x408adc`.
   * - ``0x80080c``
     - ``pack_r0808``
     - rw
     - unknown
     - *software expectation*
     - Initialised to a constant. The role is unknown.
       Image address, in the media module's PIO send routine:
       :src:`dm2-library-1.1.3 0x408b24`.
   * - ``0x800814``
     - ``pack_r0810``
     - rw
     - unknown
     - *software expectation*
     - Initialised to a constant. The role is unknown.
       Image address, in the media module's PIO send routine:
       :src:`dm2-library-1.1.3 0x4089d4`.
   * - ``0x800824``
     - ``pack_select``
     - rw
     - unknown
     - *software expectation*
     - The library stores 1 at initialisation. The diagnostic can store
       bits 2 and 0 only. The role is unknown.
       Image address, in the media module's PIO send routine:
       :src:`dm2-library-1.1.3 0x408a50`.
   * - ``0x800844``
     - ``pack_r0840``
     - rw
     - unknown
     - *software expectation*
     - Initialised to ``0x1000`` for pipe 1. The role is unknown.
       Image address, in the media module's PIO send routine:
       :src:`dm2-library-1.1.3 0x408844`.
   * - ``0x80084c``
     - ``pack_r0848``
     - rw
     - unknown
     - *software expectation*
     - Initialised to a constant. The role is unknown.
       Image address, in the media module's PIO send routine:
       :src:`dm2-library-1.1.3 0x4088d8`.
   * - ``0x800854``
     - ``pack_r0850``
     - rw
     - unknown
     - *software expectation*
     - Initialised to a constant. The role is unknown.
       Image address, in the media module's PIO send routine:
       :src:`dm2-library-1.1.3 0x408958`.
   * - ``0x801004``
     - ``unpack_r1000``
     - rw
     - unknown
     - *software expectation*
     - Initialised to a constant. The role is unknown.
       Image address, in the media module's PIO send routine:
       :src:`dm2-library-1.1.3 0x40891c`.
   * - ``0x80100c``
     - ``unpack_r1008``
     - rw
     - unknown
     - *software expectation*
     - Initialised to a constant. The role is unknown.
       Image address, in the media module's PIO send routine:
       :src:`dm2-library-1.1.3 0x408a14`.
   * - ``0x801014``
     - ``unpack_version_select``
     - rw
     - unknown
     - *software expectation*
     - The diagnostic names it; its read-back mask is 0, so it is
       untested rather than known read-only. The role is unknown.
   * - ``0x80101c``
     - ``unpack_select``
     - rw
     - unknown
     - *software expectation*
     - The library stores ``0x0fffe0f9`` with a flag in bit 28. The
       diagnostic can store bits 11:2 and 0 only. The role is
       unknown.
       Image address, in the media module's PIO send routine:
       :src:`dm2-library-1.1.3 0x408a9c`.
   * - ``0x801024`` to ``0x80102c``, step ``0x8``
     - ``unpack_data_select``
     - rw
     - unknown
     - *software expectation*
     - 2 registers. Two registers named by the diagnostic, read-back mask
       0. The role is unknown.
   * - ``0x801034`` to ``0x80103c``, step ``0x8``
     - ``unpack_test_pattern_select``
     - rw
     - unknown
     - *software expectation*
     - 2 registers. Two registers named by the diagnostic, read-back mask
       0. The role is unknown.
   * - ``0x801044``
     - ``unpack_r1040``
     - rw
     - unknown
     - *software expectation*
     - Initialised to ``0x1200`` for pipe 0. The role is unknown.
       Image address, in the media module's PIO send routine:
       :src:`dm2-library-1.1.3 0x408890`.
   * - ``0x80104c``
     - ``unpack_r1048``
     - rw
     - unknown
     - *software expectation*
     - Initialised to a constant. The role is unknown.
       Image address, in the media module's PIO send routine:
       :src:`dm2-library-1.1.3 0x408994`.

Fields of the registers above that have a bit layout:

.. list-table::
   :header-rows: 1
   :widths: 24 10 28 38

   * - Register
     - Bits
     - Field
     - Rating
   * - ``pack_select``
     - 0
     - ``storage_bit0``
     - *software expectation*
   * - ``pack_select``
     - 2
     - ``storage_bit2``
     - *software expectation*
   * - ``unpack_select``
     - 11:2
     - ``diag_storage_hi``
     - *software expectation*
   * - ``unpack_select``
     - 0
     - ``diag_storage_lo``
     - *software expectation*
   * - ``unpack_select``
     - 28
     - ``flag28``
     - *inferred*

.. _sgi-dm3-regs-vif:

Video input formatter
---------------------

The video input formatter block is at ``0x801800``.

.. list-table::
   :header-rows: 1
   :widths: 16 20 6 9 14 35

   * - Window offset
     - Register
     - Access
     - Reset
     - Rating
     - What software does
   * - ``0x801804``
     - ``vif_control``
     - rw
     - unknown
     - *software expectation*
     - Fourteen bits built from a format row; no bit has a known meaning.
       Bit 6 is the standard-definition flag, bits 10:8 are always
       7. A debug build of the library pulses bit 7 high then low
       at the start of an input transfer, which is inferred to
       clear the sticky flag in ``0x801814``.
       Image address, in the media module's path commit routine:
       :src:`dm2-library-1.1.3 0x40a698`.
   * - ``0x80180c``
     - ``vif_enable``
     - rw
     - unknown
     - *software expectation*
     - The kernel stores the input pipe's second shadow word here; abort
       clears bit 0. That bit 0 enables video, and that this is
       the input pipe's enable, are inferred.
       Image address: :src:`dm2-driver-ip35-1.1.3 0x21fa8`.
   * - ``0x801814``
     - ``vif_scratch``
     - rw
     - unknown
     - *inferred*
     - The diagnostic writes it between the other VIF accesses. A debug
       build of the library reads it at the start of an input
       transfer and, with bit 5 set, pulses bit 7 of the VIF
       control word. That bit 5 is a sticky input error flag is
       inferred.
       Image addresses, in the transfer routine of the media module's debug
       build: :src:`dm2-library-debug-1.1.3 0x410ecc (read), 0x411878 (read)`.
   * - ``0x80182c``
     - ``vif_dmux``
     - rw
     - unknown
     - *software expectation*
     - Bits 2:0 select (0 on the path read), bits 4:3 a mode of 2 or 3 by
       format class, bit 5 set when a path field is 10, bit 7 set
       except in one special case. The meaning is unknown.
       Image address, in the media module's path commit routine:
       :src:`dm2-library-1.1.3 0x40a784`.
   * - ``0x801884``
     - ``vif_f0_actvid``
     - rw
     - unknown
     - *software expectation*
     - Two 11-bit line numbers computed from the format row and the path
       offsets, for field 0. What each line is, is unknown.
       Image address, in the media module's path commit routine:
       :src:`dm2-library-1.1.3 0x40a8e8`.
   * - ``0x80188c``
     - ``vif_f1_actvid``
     - rw
     - unknown
     - *software expectation*
     - Same layout, for field 1.
       Image address, in the media module's path commit routine:
       :src:`dm2-library-1.1.3 0x40aaf4`.
   * - ``0x801894``
     - ``vif_lines_per_frame``
     - rw
     - unknown
     - *software expectation*
     - Total lines of the format minus 1 (1124 for the 1125-line rows).
       Image address, in the media module's path commit routine:
       :src:`dm2-library-1.1.3 0x40ad98`.

Fields of the registers above that have a bit layout:

.. list-table::
   :header-rows: 1
   :widths: 24 10 28 38

   * - Register
     - Bits
     - Field
     - Rating
   * - ``vif_control``
     - 0
     - ``bit0``
     - *software expectation*
   * - ``vif_control``
     - 5:4
     - ``mode_sel``
     - *software expectation*
   * - ``vif_control``
     - 6
     - ``sd_flag``
     - *software expectation*
   * - ``vif_control``
     - 7
     - ``err_clear``
     - *inferred*
   * - ``vif_control``
     - 10:8
     - ``const_7``
     - *software expectation*
   * - ``vif_control``
     - 11
     - ``row_word1``
     - *software expectation*
   * - ``vif_control``
     - 12
     - ``nonzero_test``
     - *software expectation*
   * - ``vif_enable``
     - 0
     - ``enable``
     - *inferred*
   * - ``vif_enable``
     - 1
     - ``bit1``
     - *unknown*
   * - ``vif_scratch``
     - 5
     - ``err_flag``
     - *inferred*
   * - ``vif_dmux``
     - 2:0
     - ``selector``
     - *software expectation*
   * - ``vif_dmux``
     - 4:3
     - ``mode``
     - *software expectation*
   * - ``vif_dmux``
     - 5
     - ``path_is_10``
     - *software expectation*
   * - ``vif_dmux``
     - 7
     - ``bit7``
     - *software expectation*
   * - ``vif_f0_actvid``
     - 10:0
     - ``line0``
     - *software expectation*
   * - ``vif_f0_actvid``
     - 21:11
     - ``line1``
     - *software expectation*
   * - ``vif_f1_actvid``
     - 10:0
     - ``line0``
     - *software expectation*
   * - ``vif_f1_actvid``
     - 21:11
     - ``line1``
     - *software expectation*

.. _sgi-dm3-regs-hdoc:

High-definition output controller
---------------------------------

The output controller block is at ``0x802000``. The library derives most words from the video timing it is asked to run.

.. list-table::
   :header-rows: 1
   :widths: 16 20 6 9 14 35

   * - Window offset
     - Register
     - Access
     - Reset
     - Rating
     - What software does
   * - ``0x802004``
     - ``hdoc_status``
     - rw
     - unknown
     - *software expectation*
     - The library sets bit 24 as a hold-off while it writes the other
       HDOC words and clears it afterwards. The constant part is
       ``0xc8008``, or ``0x2c8008`` by a path flag. Bit 17 is set
       last, except on a board whose assembly number has middle
       group 1653 and last group 3 or more, where it is cleared. A
       DM3 gets it set. The field meanings are unknown.
       Image addresses, in the media module, in the HDOC timing routine:
       :src:`dm2-library-1.1.3 0x408c00 (read), 0x408c4c, 0x409254`; in the
       path commit routine: :src:`dm2-library-1.1.3 0x40ac24, 0x40b078`.
   * - ``0x80200c``
     - ``hdoc_enable``
     - rw
     - unknown
     - *software expectation*
     - The kernel stores the output pipe's second shadow word here; abort
       clears bit 0. That bit 0 enables video is inferred.
       Image address: :src:`dm2-driver-ip35-1.1.3 0x22454`.
   * - ``0x802014``
     - ``hdoc_format``
     - rw
     - unknown
     - *software expectation*
     - Samples per line minus 1 in bits 11:0 and lines per frame minus 1
       in bits 22:12 (2200 and 1125 for 1080i at 59.94 Hz).
       Image address, in the media module's HDOC timing routine:
       :src:`dm2-library-1.1.3 0x408cb8`.
   * - ``0x80201c``
     - ``hdoc_converter_read_a``
     - rw
     - unknown
     - *software expectation*
     - Active width plus 41 in bits 11:0 and constant bits 17, 15 and 12.
       The meaning is unknown.
       Image address, in the media module's HDOC timing routine:
       :src:`dm2-library-1.1.3 0x408d84`.
   * - ``0x802024``
     - ``hdoc_blanking``
     - rw
     - unknown
     - *software expectation*
     - Two 12-bit fields: active width plus 4 (standard definition) or 8,
       and 2 or 4 by the same flag. The meaning is unknown.
       Image address, in the media module's HDOC timing routine:
       :src:`dm2-library-1.1.3 0x408ea0`.
   * - ``0x80202c`` to ``0x80204c``, step ``0x8``
     - ``hdoc_line_regs``
     - rw
     - unknown
     - *software expectation*
     - 5 registers. Five words of one layout: two 11-bit line numbers
       computed from the format row and the path. The fifth is
       forced to 0 when the first two operands are equal. The
       meaning is unknown.
       Image addresses, in the media module's HDOC timing routine:
       :src:`dm2-library-1.1.3 0x408f30, 0x408fdc, 0x409074, 0x409114,
       0x4091c0`.
   * - ``0x802054``
     - ``hdoc_converter_read_b``
     - rw
     - unknown
     - *software expectation*
     - Two 12-bit fields: normally active width plus 41 and 41, and
       samples per line minus 41 for both when the path fills the
       raster. The meaning is unknown.
       Image address, in the media module's HDOC timing routine:
       :src:`dm2-library-1.1.3 0x408e28`.
   * - ``0x80205c``
     - ``hdoc_timecode_select``
     - rw
     - unknown
     - *software expectation*
     - Named by the diagnostic with a 23-bit mask. The library does not
       write it.
   * - ``0x802064``
     - ``hdoc_resync``
     - rw
     - unknown
     - *software expectation*
     - Read at initialisation and passed to the kernel as the resync
       value; the resync routine writes the pair back. Sample in
       bits 11:0, line in bits 22:12.
       Image addresses, in the media module, in the init routine:
       :src:`dm2-library-1.1.3 0x408174 (read)`; in the HDOC resync routine:
       :src:`dm2-library-1.1.3 0x4094e4`.
   * - ``0x80206c``
     - ``hdoc_resync_wndw``
     - rw
     - unknown
     - *software expectation*
     - The resync position advanced by 7 samples with carry into the line
       and wrap at the line total. That it is a window is inferred
       from its name.
       Image address, in the media module's HDOC resync routine:
       :src:`dm2-library-1.1.3 0x409588`.
   * - ``0x802074``
     - ``hdoc_data_read``
     - rw
     - unknown
     - *software expectation*
     - Active width plus 1 or 2 in bits 11:0 and ``0x1000`` or ``0x2000``
       in bits 13:12, by the standard-definition flag.
       Image address, in the media module's HDOC timing routine:
       :src:`dm2-library-1.1.3 0x408d28`.
   * - ``0x80207c`` to ``0x802084``, step ``0x8``
     - ``hdoc_fifo_write_select``
     - rw
     - unknown
     - *software expectation*
     - 2 registers. Two registers named by the diagnostic with 24-bit
       masks. The library does not write them.
   * - ``0x8020b4`` to ``0x8020ec``, step ``0x8``
     - ``hdoc_test_regs``
     - rw
     - unknown
     - *inferred*
     - 8 registers. Eight registers only the diagnostic touches, at
       ``0x8020b4`` to ``0x8020ec`` in steps of 8. Only the last
       two are tied to names (default Y at ``0x8020e4``, default C
       at ``0x8020ec``); the assignment of the other six is
       inferred from listing order. Read-back mask 0.

Fields of the registers above that have a bit layout:

.. list-table::
   :header-rows: 1
   :widths: 24 10 28 38

   * - Register
     - Bits
     - Field
     - Rating
   * - ``hdoc_status``
     - 1:0
     - ``sel_1_0``
     - *software expectation*
   * - ``hdoc_status``
     - 6:5
     - ``sel_6_5``
     - *software expectation*
   * - ``hdoc_status``
     - 9:7
     - ``sel_9_7``
     - *software expectation*
   * - ``hdoc_status``
     - 10
     - ``flag10``
     - *software expectation*
   * - ``hdoc_status``
     - 11
     - ``flag11``
     - *software expectation*
   * - ``hdoc_status``
     - 12
     - ``flag12``
     - *software expectation*
   * - ``hdoc_status``
     - 17
     - ``flag17``
     - *software expectation*
   * - ``hdoc_status``
     - 24
     - ``hold_off``
     - *software expectation*
   * - ``hdoc_enable``
     - 0
     - ``enable``
     - *inferred*
   * - ``hdoc_format``
     - 11:0
     - ``samples_minus_1``
     - *software expectation*
   * - ``hdoc_format``
     - 22:12
     - ``lines_minus_1``
     - *software expectation*
   * - ``hdoc_converter_read_a``
     - 11:0
     - ``width_plus_41``
     - *software expectation*
   * - ``hdoc_blanking``
     - 11:0
     - ``mode``
     - *software expectation*
   * - ``hdoc_blanking``
     - 23:12
     - ``hblank_end``
     - *software expectation*
   * - ``hdoc_line_regs``
     - 10:0
     - ``line0``
     - *software expectation*
   * - ``hdoc_line_regs``
     - 21:11
     - ``line1``
     - *software expectation*
   * - ``hdoc_converter_read_b``
     - 11:0
     - ``width_field``
     - *software expectation*
   * - ``hdoc_converter_read_b``
     - 23:12
     - ``blank_field``
     - *software expectation*
   * - ``hdoc_resync``
     - 11:0
     - ``sample``
     - *software expectation*
   * - ``hdoc_resync``
     - 22:12
     - ``line``
     - *software expectation*
   * - ``hdoc_resync_wndw``
     - 11:0
     - ``sample``
     - *software expectation*
   * - ``hdoc_resync_wndw``
     - 22:12
     - ``line``
     - *software expectation*
   * - ``hdoc_data_read``
     - 11:0
     - ``end``
     - *software expectation*
   * - ``hdoc_data_read``
     - 13:12
     - ``mode``
     - *software expectation*

.. _sgi-dm3-regs-xcc:

Colour converters, library layout
---------------------------------

The input converter block is at ``0x802800`` and the output converter block at ``0x803000``. This layout is the one the media library programs.

.. list-table::
   :header-rows: 1
   :widths: 16 20 6 9 14 35

   * - Window offset
     - Register
     - Access
     - Reset
     - Rating
     - What software does
   * - ``0x802804``
     - ``ixcc_prog_lut_control``
     - rw
     - unknown
     - *software expectation*
     - Per component the library writes 8, then 2, 4 or 1 for component
       0, 1 or 2, then 8192 data words, then 0. The meaning of the
       control values is unknown.
       Image addresses, in the media module's colour table download routine:
       :src:`dm2-library-1.1.3 0x407158, 0x4071c4, 0x4072cc`.
   * - ``0x80280c``
     - ``ixcc_prog_lut_data``
     - rw
     - unknown
     - *software expectation*
     - Each of the 8192 entries is one 32-bit store with no index.
       Whether the entry index advances by itself is unknown.
       The table download routine ORs ``0x80000`` into the register number, so
       its stores land at the data-port alias ``0x88280c`` and not at the
       listed offset. That the alias is the same register as the listed offset
       is *unknown* (:ref:`sgi-dm3-window`). Image addresses, in the media
       module's colour table download routine: :src:`dm2-library-1.1.3
       0x407238, 0x407270`.
   * - ``0x802814`` to ``0x80282c``, step ``0x8``
     - ``ixcc_prog_offset``
     - rw
     - unknown
     - *software expectation*
     - 4 registers. Red, green, blue and alpha offsets from words 10 to
       13 of the format row, whole 32 bits.
       Image addresses, in the media module's path commit routine:
       :src:`dm2-library-1.1.3 0x40af80, 0x40b024, 0x40b108, 0x40b278`.
   * - ``0x802834``
     - ``ixcc_prog_misc``
     - rw
     - unknown
     - *software expectation*
     - Bit 0 set when the conversion mode is 0; bit 8 is the mode's bit
       0. The meaning is unknown.
       Image address, in the media module's path commit routine:
       :src:`dm2-library-1.1.3 0x40b308`.
   * - ``0x80283c`` to ``0x802844``, step ``0x8``
     - ``ixcc_prog_alpha``
     - rw
     - unknown
     - *software expectation*
     - 2 registers. Two words: 4 for standard definition, else the path
       mode; and 0 when a table index matches a path field, else 3
       or the path mode. The meaning is unknown.
       Image addresses, in the media module's path commit routine:
       :src:`dm2-library-1.1.3 0x40b38c, 0x40b42c`.
   * - ``0x80284c``
     - ``ixcc_prog_coeflo``
     - rw
     - unknown
     - *software expectation*
     - Coefficient low 16 bits, written before the high bit and the
       index.
       Image addresses, in the media module's path commit routine:
       :src:`dm2-library-1.1.3 0x40b4e4, 0x40b5a4`.
   * - ``0x802854``
     - ``ixcc_prog_coefhi``
     - rw
     - unknown
     - *software expectation*
     - Coefficient bit 16.
       Image addresses, in the media module's path commit routine:
       :src:`dm2-library-1.1.3 0x40b4cc, 0x40b588`.
   * - ``0x80285c``
     - ``ixcc_prog_coefind``
     - rw
     - unknown
     - *software expectation*
     - Five-bit coefficient index, written last. That the write latches
       the coefficient is inferred from the order.
       Image addresses, in the media module's path commit routine:
       :src:`dm2-library-1.1.3 0x40b534, 0x40b690`.
   * - ``0x803004``
     - ``oxcc_prog_lut_control``
     - rw
     - unknown
     - *software expectation*
     - Same sequence as the input converter.
       Image addresses, in the media module's colour table download routine:
       :src:`dm2-library-1.1.3 0x407158, 0x4071c4, 0x4072cc`.
   * - ``0x80300c``
     - ``oxcc_prog_lut_data``
     - rw
     - unknown
     - *software expectation*
     - Same behaviour as the input converter.
       The table download routine ORs ``0x80000`` into the register number, so
       its stores land at the data-port alias ``0x88300c`` and not at the
       listed offset. That the alias is the same register as the listed offset
       is *unknown* (:ref:`sgi-dm3-window`). Image addresses, in the media
       module's colour table download routine: :src:`dm2-library-1.1.3
       0x407238, 0x407270`.
   * - ``0x803014`` to ``0x803034``, step ``0x10``
     - ``oxcc_prog_offset_lo``
     - rw
     - unknown
     - *software expectation*
     - 3 registers. Red, green and blue offsets, low 16 bits, from words
       10 to 12 of the format row; each is followed by a register
       holding bit 16.
       Image addresses, in the media module's path commit routine:
       :src:`dm2-library-1.1.3 0x40b210, 0x40b348, 0x40b468`.
   * - ``0x80301c`` to ``0x80303c``, step ``0x10``
     - ``oxcc_prog_offset_bit16``
     - rw
     - unknown
     - *software expectation*
     - 3 registers. Bit 16 of each offset.
       Image addresses, in the media module's path commit routine:
       :src:`dm2-library-1.1.3 0x40b2bc, 0x40b3d0, 0x40b5ec`.
   * - ``0x803044``
     - ``oxcc_prog_around``
     - rw
     - unknown
     - *software expectation*
     - Word 13 of the format row.
       Image address, in the media module's path commit routine:
       :src:`dm2-library-1.1.3 0x40b714`.
   * - ``0x80304c``
     - ``oxcc_prog_pack8``
     - rw
     - unknown
     - *software expectation*
     - 1 when the component size is 8 bits.
       Image address, in the media module's path commit routine:
       :src:`dm2-library-1.1.3 0x40b7e0`.
   * - ``0x803054``
     - ``oxcc_prog_dec``
     - rw
     - unknown
     - *software expectation*
     - 0, or 3, or the pipe mode, by path. The offset is read; the
       formula is unknown.
       Image address, in the media module's path commit routine:
       :src:`dm2-library-1.1.3 0x40b87c`.
   * - ``0x80305c``
     - ``oxcc_prog_coeflo``
     - rw
     - unknown
     - *software expectation*
     - Coefficient low 16 bits.
       Image addresses, in the media module's path commit routine:
       :src:`dm2-library-1.1.3 0x40bb0c, 0x40bbcc`.
   * - ``0x803064``
     - ``oxcc_prog_coefhi``
     - rw
     - unknown
     - *software expectation*
     - Coefficient bit 16.
       Image addresses, in the media module's path commit routine:
       :src:`dm2-library-1.1.3 0x40baf4, 0x40bbb0`.
   * - ``0x80306c``
     - ``oxcc_prog_coefind``
     - rw
     - unknown
     - *software expectation*
     - Five-bit coefficient index, written last.
       Image addresses, in the media module's path commit routine:
       :src:`dm2-library-1.1.3 0x40bb5c, 0x40bcd4`.

Fields of the registers above that have a bit layout:

.. list-table::
   :header-rows: 1
   :widths: 24 10 28 38

   * - Register
     - Bits
     - Field
     - Rating
   * - ``ixcc_prog_misc``
     - 0
     - ``mode_zero``
     - *software expectation*
   * - ``ixcc_prog_misc``
     - 8
     - ``mode_bit0``
     - *software expectation*
   * - ``ixcc_prog_coeflo``
     - 15:0
     - ``value``
     - *software expectation*
   * - ``ixcc_prog_coefhi``
     - 0
     - ``bit16``
     - *software expectation*
   * - ``ixcc_prog_coefind``
     - 4:0
     - ``index``
     - *software expectation*
   * - ``oxcc_prog_offset_lo``
     - 15:0
     - ``value``
     - *software expectation*
   * - ``oxcc_prog_offset_bit16``
     - 0
     - ``bit16``
     - *software expectation*
   * - ``oxcc_prog_coeflo``
     - 15:0
     - ``value``
     - *software expectation*
   * - ``oxcc_prog_coefhi``
     - 0
     - ``bit16``
     - *software expectation*
   * - ``oxcc_prog_coefind``
     - 4:0
     - ``index``
     - *software expectation*

.. _sgi-dm3-regs-xcc-diag:

Colour converters, diagnostic layout
------------------------------------

The two blocks have a second register layout, for the converter images that only the diagnostic loads. Each offset below also appears in the library layout, so the two never apply to one loaded image.

.. list-table::
   :header-rows: 1
   :widths: 16 20 6 9 14 35

   * - Window offset
     - Register
     - Access
     - Reset
     - Rating
     - What software does
   * - ``0x802804``
     - ``ixcc_diag_control0``
     - rw
     - unknown
     - *software expectation*
     - First control word of the layout of the second input image, which
       only the diagnostic loads; nine bits store. That the layout
       belongs to that image is inferred from who loads it.
   * - ``0x80280c``
     - ``ixcc_diag_control1``
     - rw
     - unknown
     - *software expectation*
     - Eight bits store.
   * - ``0x802814``
     - ``ixcc_diag_lut_control``
     - rw
     - unknown
     - *software expectation*
     - Five bits store.
   * - ``0x80281c``
     - ``ixcc_diag_lut_data``
     - rw
     - unknown
     - *software expectation*
     - Read-back mask 0: untested, not known read-only.
   * - ``0x803004``
     - ``oxcc_diag_control0``
     - rw
     - unknown
     - *software expectation*
     - First control word of the second output image; nine bits store.
   * - ``0x80300c``
     - ``oxcc_diag_control1``
     - rw
     - unknown
     - *software expectation*
     - Ten bits store.
   * - ``0x803014``
     - ``oxcc_diag_lut_control``
     - rw
     - unknown
     - *software expectation*
     - Five bits store.
   * - ``0x80301c``
     - ``oxcc_diag_lut_data``
     - rw
     - unknown
     - *software expectation*
     - Read-back mask 0: untested, not known read-only.

Fields of the registers above that have a bit layout:

.. list-table::
   :header-rows: 1
   :widths: 24 10 28 38

   * - Register
     - Bits
     - Field
     - Rating
   * - ``ixcc_diag_control0``
     - 8:0
     - ``storage``
     - *software expectation*
   * - ``ixcc_diag_control1``
     - 7:0
     - ``storage``
     - *software expectation*
   * - ``ixcc_diag_lut_control``
     - 4:0
     - ``storage``
     - *software expectation*
   * - ``oxcc_diag_control0``
     - 8:0
     - ``storage``
     - *software expectation*
   * - ``oxcc_diag_control1``
     - 9:0
     - ``storage``
     - *software expectation*
   * - ``oxcc_diag_lut_control``
     - 4:0
     - ``storage``
     - *software expectation*

.. _sgi-dm3-regs-clink:

Control link
------------

The control-link block is at ``0x803800``.

.. list-table::
   :header-rows: 1
   :widths: 16 20 6 9 14 35

   * - Window offset
     - Register
     - Access
     - Reset
     - Rating
     - What software does
   * - ``0x803804`` to ``0x80385c``, step ``0x8``
     - ``clink_tx_message``
     - w
     - unknown
     - *software expectation*
     - 12 registers. Twelve halfword registers that the control-link send
       fills from a 24-byte message, byte 2k in the high half and
       byte 2k+1 in the low half, before the doorbell. That it is
       a transmit buffer is inferred from the next store.
   * - ``0x803864``
     - ``clink_pgen_lo``
     - rw
     - unknown
     - *software expectation*
     - Pattern-generator divider, low. Written only when the library runs
       without a breakout box. The role is inferred.
       Image address, in the media module's init routine:
       :src:`dm2-library-1.1.3 0x407fe8`.
   * - ``0x80386c``
     - ``clink_pgen_hi``
     - rw
     - unknown
     - *software expectation*
     - Pattern-generator divider, high. Same condition. The role is
       inferred.
       Image address, in the media module's init routine:
       :src:`dm2-library-1.1.3 0x4081b4`.
   * - ``0x803874``
     - ``clink_sync_select``
     - rw
     - unknown
     - *software expectation*
     - Named by the diagnostic with a 9-bit mask. The library does not
       write it.
   * - ``0x803884`` to ``0x8038dc``, step ``0x8``
     - ``clink_rx_message``
     - r
     - unknown
     - *software expectation*
     - 12 registers. Twelve halfword registers the status-ring service
       reads on a message-received flag, keeping bits 15:0 of each
       as two bytes.
   * - ``0x8038e4``
     - ``clink_uart_reset``
     - rw
     - unknown
     - *software expectation*
     - The library writes 1 then 0 at initialisation and when an input
       path opens while the output pipe is idle.
       Image addresses, in the media module, in the init routine:
       :src:`dm2-library-1.1.3 0x407f1c, 0x407f60`; in the path open routine:
       :src:`dm2-library-1.1.3 0x409bec, 0x409c00`.
   * - ``0x8038ec``
     - ``clink_tx_doorbell``
     - w
     - unknown
     - *software expectation*
     - Stored 1 after the transmit message is filled; the board then
       answers with a transmit-done flag in a status ring, within
       about 250 host ticks.
       Image address: :src:`dm2-driver-ip35-1.1.3 0xbc90`.
   * - ``0x8038f4``
     - ``clink_rx_release``
     - w
     - unknown
     - *software expectation*
     - Stored 1 after a received frame is copied. The event routine also
       stores a value here in two places that were not traced.
       Image address: :src:`dm2-driver-ip35-1.1.3 0x11680`.

Fields of the registers above that have a bit layout:

.. list-table::
   :header-rows: 1
   :widths: 24 10 28 38

   * - Register
     - Bits
     - Field
     - Rating
   * - ``clink_tx_message``
     - 15:0
     - ``halfword``
     - *software expectation*
   * - ``clink_pgen_lo``
     - 15:0
     - ``divider_lo``
     - *inferred*
   * - ``clink_pgen_hi``
     - 7:0
     - ``divider_hi``
     - *inferred*
   * - ``clink_sync_select``
     - 8:0
     - ``storage``
     - *software expectation*
   * - ``clink_rx_message``
     - 15:0
     - ``halfword``
     - *software expectation*
   * - ``clink_uart_reset``
     - 0
     - ``reset``
     - *software expectation*
   * - ``clink_tx_doorbell``
     - 0
     - ``ring``
     - *software expectation*
   * - ``clink_rx_release``
     - 0
     - ``release``
     - *software expectation*

.. _sgi-dm3-mapram:

Map RAM
=======

The board does not use host addresses directly. It has its own flat address
space in 16 KiB pages, and a map RAM translates it. The map RAM is an array
of 32-bit words at ``0x100000 + 4 * (board address >> 14)``. The driver writes
each entry with one 32-bit store followed by a ``sync``, and no byte swap
(:src:`dm2-driver-ip35-1.1.3`, *software expectation*). The driver writes no
register that holds a buffer address or a descriptor.

.. list-table::
   :header-rows: 1
   :widths: 20 14 66

   * - Entry
     - Bits
     - Value written
   * - valid
     - 29
     - 1
   * -
     - 28
     - 0
   * -
     - 27:2
     - Host DMA address bits 39:14
   * -
     - 31:30, 1:0
     - 0
   * - invalid
     - 31:0
     - ``0x10000000 | i``, where ``i`` counts down from the run length minus
       1 to 0 over a run, so a single invalid page is ``0x10000000``

Each row is a *software expectation*, and the driver asserts that the page
address has no bit in 31:28. What the hardware reads from an entry beyond the
bits stored, which pattern it treats as invalid and what byte order it applies
are *unknown*, because no software reads an entry back. A map RAM entry names
no target widget, *software expectation*.

Attach and the board-reset ioctl invalidate ``0x8000`` entries
(:src:`dm2-driver-ip35-1.1.3`, *software expectation*). The configuration word
at ``0x64`` carries a size code in bits 5:3, which the driver prints times 32,
and a type code in bits 7:6: 0 for 32K words of 36 bits, 1 for 64K of 18 bits
and 2 for 128K of 9 bits, 3 invalid, in the order of the diagnostic's string
table (:src:`dm2-diagnostic-1.1.3`, *software expectation*). The table from
size code to real size is *unknown*, and the driver never bounds its use by the
code. A model that supplies entries up to board address ``0x9004000`` covers
every page the driver writes, an *approximation*.

The driver lays the board's address space out as follows
(:src:`dm2-driver-ip35-1.1.3`, *software expectation*):

.. list-table::
   :header-rows: 1
   :widths: 40 30 30

   * - Region
     - Board address
     - Map RAM entries
   * - Pipe 1 (input) slot ``k`` window, 16 MiB each
     - ``k * 0x1000000``
     - ``k * 1024`` up
   * - Pipe 0 (output) slot ``k`` window, 16 MiB each
     - ``0x4000000 + k * 0x1000000``
     - ``4096 + k * 1024`` up
   * - Pipe 0 status ring, one page
     - ``0x8000000``
     - the entry at window offset ``0x108000``
   * - Pipe 1 status ring, one page
     - ``0x9000000``
     - the entry at window offset ``0x109000``
   * - Guard pages around each ring
     - ``0x7ffc000``, ``0x8004000``, ``0x8ffc000``, ``0x9004000``
     - invalidated

There are four slots per pipe, and a slot maps at most 1024 pages. After it
maps a buffer the driver invalidates the page before it and the page after
it. It counts pages as ``(size + 16383) >> 14``, so it is correct only for
buffers aligned to 16 KiB, a *software expectation*; whether the media layer
guarantees that is *unknown*. The raster start addresses of the pipes are
offsets inside the active slot's 16 MiB window, *inferred*.

On an IP35 host the DMA address the driver puts in a map RAM entry is the
host physical address unchanged (:src:`dm2-driver-ip35-1.1.3`, *software
expectation*). Which widget the board's DMA requests target is *unknown*;
control word bits 25:22 are the only stored candidate, *inferred*. The
:term:`Bedrock` checks a per-node inbound access mask for the widget, which
the kernel sets before the driver attaches, *software expectation*.

.. _sgi-dm3-dma:

DMA pipes and the status ring
=============================

The board reads host memory for the output pipe, writes host memory for the
input pipe and writes a status ring into host memory for each pipe. The host
never reads a board register to learn that a transfer progressed
(:src:`dm2-driver-ip35-1.1.3`, *software expectation*). Pipe 0 is the output
pipe and pipe 1 the input pipe, *inferred* from the driver's own paths and
labels. The diagnostic labels pipe 0 the input DMA engine and pipe 1 the output
DMA engine (:src:`dm2-diagnostic-1.1.3`, *software expectation*). Read as the
board's own direction, with host memory as the source, that agrees with the
assignment; read as the video direction it conflicts with it. Which reading the
labels carry is *unknown*, so the assignment stays *inferred*.

A slot is armed by raising its valid bit in the pipe's DMA control word
(:ref:`sgi-dm3-regs-gif`). For each buffer the driver builds the map RAM
entries, then writes the control word with the slot's valid bit, the shadow
and the interrupt enable bit. The first buffer of an input stream sets the
video enable bit before it arms the slot. The first buffer of an output stream
arms the slot and then sets the enable bit. Replicating one field into both
fields of a frame arms two slots with two stores. Up to five buffers are
outstanding per pipe. All of this is a *software expectation*
(:src:`dm2-driver-ip35-1.1.3`).

The abort store is a read-modify-write: the driver loads the shadow, ORs in
``0x10`` and stores the result, so the word written is ``shadow | 0x10``, not
a bare ``0x10``. The IP35 build does it in two places. In the abort routine the
load of the shadow is at ``0x14b48``, the ``ori`` at ``0x14b50`` and the ``sw``
at ``0x14b54``. The same three instructions, a load at ``0x21dd4``,
the ``ori`` at ``0x21de0`` and the ``sw`` at ``0x21de4``, are also in the DMA
path itself, on a path that was not traced. The IP30 build has the ``ori`` at
``0x14bcc`` and the IP27 build at ``0x150b8``, each in that build's abort
routine (:src:`dm2-driver-ip35-1.1.3 0x14b48, 0x14b50, 0x14b54`,
:src:`dm2-driver-ip30-1.1.3 0x14bcc`, :src:`dm2-driver-ip27-1.1.3 0x150b8`,
*software expectation*). It is the same on the
Octane2 and the IP35 hosts and is therefore not a difference between the DM2
and the DM3. The driver then expects an aborted flag for each armed, incomplete
slot in arming order instead of a done flag, *inferred*. Whether the board
posts one entry per armed or per started slot is *unknown*.

The only bare ``0x10`` store is in the IP35 build's de-initialisation routine
(:src:`dm2-driver-ip35-1.1.3 0x2388`, *software expectation*). For each pipe it
stores ``0x10`` to the control word, then 0 to the same word at ``0x23a4``.
The pipe 0 word is at window offset ``0x800014`` and the pipe 1 word at
``0x80003c``, chosen by a conditional move on the pipe number. What the board
does with the bit in this store is *unknown*, as for the other abort stores.

**Ring layout.** Each pipe has one ring in host memory of 16 entries of
``0x80`` bytes, 2048 bytes, at the board address above. The driver writes no
register that carries the address, so the ring addresses are *inferred* to be
built into the board. At GIF initialisation the driver zeroes the ring and its
tail index and stores 0 to the pipe's ring pointer word, which is *inferred*
to restart the board's write index at entry 0. Word 0 of an entry carries a
24-bit counter in bits 23:0, which the driver extends to 64 bits; that works
only if bits 31:24 read 0, *inferred*. Word 1 is the flag word, with bit 0
the valid flag. Bytes ``0x08`` to ``0x7f`` are copied and never read, *unknown*
(:src:`dm2-driver-ip35-1.1.3`, *software expectation* for the layout and the
use).

**Ring protocol.** The board writes an entry, sets the valid flag last and raises the
pipe's video interrupt. The host clears the valid flag with an atomic AND, copies the
entry, decodes it, advances its tail modulo 16 and repeats until it finds an
entry without the valid flag. No register is written to acknowledge the interrupt and
none is read to learn the cause. The wrap of the board's write index, and what
happens when the next entry still has the valid flag set, are *unknown*
(:src:`dm2-driver-ip35-1.1.3`, *software expectation*).

**Flag word.** The driver's own debug dump names these bits; what each does in
the service routine is read from the code, and what each means in hardware is
*inferred* from its name:

.. list-table::
   :header-rows: 1
   :widths: 12 20 68

   * - Bit
     - Name
     - What the service routine does
   * - 0
     - valid
     - Entry present; the host clears it first.
   * - 1
     - F
     - Passed to the completion routine and compared with the field counter's
       parity. Its video meaning is *unknown*.
   * - 2
     - input off
     - Pipe 1 only. With input change, the input signal went away.
   * - 3
     - TRS error
     - Pipe 1 only. Logged and ignored.
   * - 4
     - overflow
     - Pipe 0: a transfer error. Pipe 1: logged, no event.
   * - 5
     - input change
     - Pipe 1 only. The input state changed.
   * - 6
     - FIF
     - With field interrupt, the device's field parity, compared with the low bit of
       the field counter.
   * - 7
     - field interrupt
     - Field interrupt: counters, host timestamp, watchdog re-arm and the
       timestamp event.
   * - 8 to 11
     - done 0 to 3
     - Slot completion.
   * - 12 to 15
     - aborted 0 to 3
     - Slot aborted: a transfer-error event, then completion.
   * - 16, 17
     - current valid 0 and 1
     - Never tested by the service routine.
   * - 18
     - control-link transmit done
     - Acknowledge of a control-link message.
   * - 19
     - control-link receive done
     - A control-link message was received.

Bits 20 to 31 have no name and no test (:src:`dm2-driver-ip35-1.1.3`,
*software expectation*). On the input pipe only input off and input change
describe the signal: both set while a transfer runs counts as a transfer
error, input change alone is logged, and there is no sync flag for the output
pipe. A software watchdog on the input pipe re-arms on each field interrupt and
posts a sync-lost event when none arrives in time (:src:`dm2-driver-ip35-1.1.3`,
*software expectation*).

.. _sgi-dm3-interrupts:

Interrupts
==========

The board has three interrupt sources, all connected through the widget
(:src:`dm2-driver-ip35-1.1.3`, *software expectation*):

.. list-table::
   :header-rows: 1
   :widths: 30 30 40

   * - Source
     - Field of the vector word at ``0x5c``
     - What it serves
   * - Video 0
     - bits 7:0
     - Pipe 1, the input pipe
   * - Video 1
     - bits 16:9
     - Pipe 0, the output pipe
   * - Board error
     - bits 25:18
     - The error cause word at ``0x6c``

The driver asserts that the three interrupt objects have the same address and
the same target, so one destination serves all three, and that the two video
interrupts run on the same processor as the error interrupt. Attach stores the
control word, the two destination words and the vectors (:ref:`sgi-dm3-regs-xg`),
then sets the error enable. The board is *inferred* to raise an ordinary
:term:`Crosstalk` interrupt packet toward that destination with the vector of
the source; no register write deasserts it.

The error handler prints a message, reads the cause word, clears the error
enable in the control word, records the cause for both pipes, writes the value
it read back to the cause word, prints one message per set bit, and for the map
RAM errors prints the entry address from ``0x94``. The error interrupt then
stays masked until attach or, on a node of type 0, the board reset enables it
again. That masked errors are lost rather than queued is *inferred*. An access
to an invalid map RAM entry is reported only by cause bit 13; whether the board
also completes the slot is *unknown*.

.. _sgi-dm3-reset:

Reset
=====

The board-reset request of the driver takes a bit mask (:src:`dm2-driver-ip35-1.1.3`,
*software expectation*). Bit 0 stops both pipes' DMA control words, zeroes the
pipe counters, resets the widget and rewrites the board's widget words as attach
does, and invalidates the whole map RAM. Bit 1 clear initialises the GIF: it
requires the GIF to report DONE, requires bits 31:8 of the identification word
to read ``0x474946``, then for each pipe sets up the status ring and its map
RAM entries and stores the initial DMA control shadows.

On an IP35-platform node whose node type is nonzero, the widget reset and the
rewrite of the widget words are skipped, so a reset leaves the control word,
the interrupt vectors and the error enable as attach left them
(:src:`dm2-driver-ip35-1.1.3 0xd56c-0xd5ac`, :src:`dm2-driver-ip35-1.1.3
0xec54-0xedd4`, *software expectation*). What a widget reset does
to the XG block and whether it unconfigures the FPGAs are *unknown*; the load
sequence of the media module needs the GIF to stay configured across it,
*inferred*.

The node type is a per-node number the kernel fills at start-up from the
:term:`L1` controller's brick-type character, skipping nodes whose local block
word has one of three values; a character it does not test leaves the initial
value (:src:`ip35-kernel-6.5.30 0x13d0-0x14f8`, *software expectation*). Types 1 to 5
come from five brick-type characters. Which type a given product reports is
*inferred* for the Tezro (3) and *unknown* for an Onyx 350 module with a DM3.
The initial value is not set by the routine that fills the table, so that an
unclassified node has type 0 is *inferred*.

.. _sgi-dm3-ust:

Timestamps
==========

Each completed buffer carries a field counter and a timestamp, which the media
module copies unchanged from the driver's completion event
(:src:`dm2-library-1.1.3`, *software expectation*). The counter increments once
per status entry that carries the field-interrupt flag. The timestamp comes from one of two places
(:src:`dm2-driver-ip35-1.1.3`, *software expectation* unless marked):

- On a node of type 0 or 3, the 24-bit counter in word 0 of the status entry,
  extended to 64 bits, plus the host timestamp sampled when the driver stores 0
  to the counter register at ``0x80008c`` at each transfer start, converted to
  nanoseconds (``0x10c78-0x10d84``, ``0x11cb4``, ``0x12a64``,
  ``0x34f28-0x34fdc``, ``0x35a70-0x35b50``). The IP30 build multiplies the
  extended counter by 12 first (:src:`dm2-driver-ip30-1.1.3 0x316e0`,
  :src:`dm2-driver-ip30-1.1.3 0x3559c`). The IP35 and IP27 builds have no such
  multiply, found by constant and pattern search and not by a full trace.
  Whether the board's counter rate or the host's timestamp unit differs
  between the Octane2 and the IP35 hosts is *unknown*.
- On a node of any other type, the interrupt service samples the host clock
  after two node-type tests rather than at entry, and the event is expected to
  report that sample with no scale and no board offset
  (:src:`dm2-driver-ip35-1.1.3 0x34f28-0x34fdc`; the sample is loaded at
  ``0x3bc80`` and stored at ``0x3bc88``). The link from that store to the
  posted event is *inferred*; it was not traced.

The counter register at ``0x80008c`` and its relation to word 0 of the ring
entry are *inferred*. The rate of the board's counter is *unknown*.

.. _sgi-dm3-vs-dm2:

Differences from the DM2 driver
===============================

The IP35 driver build was compared with the Octane2 build function by function
by the set of immediate and displacement constants each function uses, and by
reading the places the sets differ. Identical sets mean the same hardware
constants, not proven identical behaviour. The sets of the routines that attach
the board, set up the XG, GIF and UST, write the map RAM, check the GIF, set the
raster, and the two video interrupt handlers and the error handler are identical
except for structure offsets and string addresses (:src:`dm2-driver-ip35-1.1.3`,
:src:`dm2-driver-ip30-1.1.3`, *software expectation*). The differences that
touch hardware are:

- **Attach test.** The IP35 build tests the configuration word at ``0x64`` bits
  2:0 for 1 and refuses to attach otherwise (``0x998-0x9e0``). The IP30 build
  prints the field only. The IP27 build carries the same refusal message
  (:src:`dm2-driver-ip27-1.1.3`).
- **Crossbar arbitration.** The IP30 build writes two :term:`Crossbow` arbitration words and
  has a tunable for it. The IP35 build has no such write and no such tunable,
  found by constant and pattern search, not a full trace. The IP27 build has two
  :term:`Hub` tunables (an I/O credit workaround) that the IP35 build lacks.
- **Board reset.** The IP35 build skips the widget reset and the XG rewrite when
  the node type is nonzero (:ref:`sgi-dm3-reset`).
- **Timestamps.** See :ref:`sgi-dm3-ust`.

The shipped software cannot tell the DM2 and the DM3 apart beyond the board's
assembly number, which the media module reads from the identity text. Whether
the hardware differs between the two is *unknown*.

.. _sgi-dm3-video:

Video path
==========

The video data path is *unknown* as hardware behaviour. No shipped code reads
a picture back. The guide draws capture as LVDS-B receive, control link, video
input formatter, input colour converter, packer and the input DMA engine, and
playback as the output DMA engine, unpacker, output colour converter,
high-definition output controller, control link and LVDS-A transmit, and draws
the genlock and field-start input on the A side (:src:`007-4647-001 7`,
*established* as drawn). The packer and unpacker follow the module's use of the
file names, *software expectation*. The supported video timings are in Table 1-1
of the guide (:src:`007-4647-001 3`, *established*), the supported packings and
samplings in Table 1-2 (:src:`007-4647-001 5`, *established*) and the genlock
rules in its chapter 4 (:src:`007-4647-001 48`, *established*). There is no
register that selects a pixel format. The format is chosen by the FPGA images
the host loads, and the only registers that follow it are the output converter's
8-bit flag and the converter coefficients, *software expectation*.

.. _sgi-dm3-model:

The model
=========

``-device sgi-dm3,slot=widget-13`` fits the board in the second XIO
connector of a Tezro, and ``-device sgi-dm3,slot=widget-12`` in the XIO
connector of an Onyx 350 module (:ref:`sgi-dm3-placement`), on the crossbar of
the PIC that owns widget 0. The ``tezro-ip53`` and ``tezro-ip59`` topologies
take it at widget 13, beside the optional V12 at widget 12, and the
``onyx350-ip53`` and ``onyx350-ip59`` topologies at widget 12, where it
excludes a V12. The IP59 topologies reuse the IP53 widgets, an
*approximation*: no capture shows a DM3 with an IP59 node board.

On the Origin 3000, ``-device sgi-dm3,slot=widget-8``, ``widget-9``,
``widget-12`` or ``widget-13`` fits the board in a port of the X-brick's
:term:`XBridge` (the ``origin3200-xbrick`` topology). Those are the four
widgets the kernel's slot table names, and the X-brick is the brick the page
rates *inferred* (:ref:`sgi-dm3-placement`). The model takes any of the four
and has no default, because no source says which one a DM3 takes: the slot is
an *approximation*. A processor of the node whose cable reaches the X-brick reads
the board at that widget through the node's own widget decode, and the node
decodes no other slot widget. The machine refuses the X-brick's cable port and
its other Crosstown2 port, a second board, any other widget or spelling of
one (``widget-08`` is not a slot), and the one-processor Tezro, the Tezro rack, the
Origin 350, every Origin 3000 topology without an X-brick, the Onyx 3000 (the
catalogue has no Onyx 3000 with an X-brick) and every other machine, because no
source places the board there.

The model is ``hw/misc/sgi-xt-digvid.c``, whose ``sgi-dm3`` type is the DM2's
(:doc:`xt-digvid`) with one change: the identity text names a DM3 board
assembly. Every register, the map RAM, the FPGA programming handshake, the GIF
register file, the status ring and the interrupts are the DM2's, so a model
choice of that page holds here unless the table below says otherwise. That the
DM3 has the DM2's registers is *inferred* from the driver builds' identical
constants (:ref:`sgi-dm3-vs-dm2`). The two boards' register-contract tests are
``tests/qtest/octane-xt-digvid-test.c`` for the shared file and
``tests/qtest/sgi-dm3-test.c`` for the DM3's recognition, identity, placement
and interrupt path.

.. _sgi-dm3-choices:

Model choices
-------------

Every value below is the model's choice where no source gives one. Each is
an *approximation*; the last column says what would settle it.

.. list-table::
   :header-rows: 1
   :widths: 28 42 30

   * - Choice
     - Model value
     - What would settle it
   * - Reset value of every register
     - zero, except the identification word, the configuration word and the
       one-wire register
     - a power-on capture of the register file
   * - Widget identification word ``0x04``
     - revision 0, part ``0xc102``, manufacturer 682
     - a capture of ``0x04``
   * - Configuration word ``0x64``
     - ``0x09``: subsystem 1, size code 1, map RAM type 0
     - a capture of ``0x64``
   * - Widget status ``0x0c`` bit 5
     - clear, so the driver does not warn of a 400 MB/s slot
     - a capture of ``0x0c``
   * - Board assembly
     - ``030-1927-003`` revision B on a Tezro and ``030-1927-004`` revision A
       on an Onyx 350, the assemblies the inventories list for each. An
       explicit ``board-part`` replaces the part, and any part other than
       ``030-1927-004`` gets revision B
     - the assembly of each board in more inventories, and what the 1927
       and 1928 assemblies are
   * - Slot of the DM3 in an X-brick
     - any of widgets 8, 9, 12 and 13, named by ``slot=``, with no default
     - a DM3 in an inventory or a capture of an Origin 3000 naming its slot
       and widget
   * - Board assembly on an Origin 3000
     - ``030-1927-003`` revision B, the Tezro's: no inventory lists a DM3 in
       an Origin 3000
     - an Origin 3000 inventory that lists the board's assembly
   * - Identity port ``0x9c`` and ``0x98``
     - the :term:`Bridge`'s one-wire master layout, a DS2505 part whose record
       names ``XT-DIGVID`` and a marked synthetic serial and barcode. The
       words at ``0x98`` and ``0x9c`` are one register, so the PROM and the
       driver see the same slots
     - the accessor's bit layout, whether the board decodes the two words as
       one register, and a captured read of the text
   * - PROM store at ``0x800024`` before the GIF load
     - dropped, with one log line per reset naming it a known PROM write.
       The board is not required to answer. After the load the offset is the
       plain ``pipe_start_addr2`` register
     - what a board does with a GIF-window store before the load, from a
       capture of that access
   * - Map RAM
     - 32768 entries, reset zero, valid when bit 29 is set and bit 28
       clear, stores read back as written, size and type not tied to
       ``0x64``
     - a forced map RAM error and a read of an entry
   * - Interrupt and DMA target widget
     - the widget in bits 19:16 of ``0x34``, for the three interrupts and
       the board's DMA requests alike
     - the widget a DM3's DMA requests target (:ref:`sgi-dm3-mapram`)
   * - Timestamp counter rate (:ref:`sgi-dm3-ust`)
     - one tick per 80 ns, the IP30 host's figure reused for an IP35 host
       (:ref:`sgi-xt-digvid-ust`)
     - the host timestamp rate of an IP35 node
   * - Breakout box behind the control link
     - the DM2's virtual VBOB endpoint
     - the DM3 box's control messages and firmware
   * - Unimplemented offsets
     - read zero, write ignored, logged as unimplemented
     - a capture of a stray access
   * - Halfword, byte and 64-bit accesses
     - refused: a processor access of another width than 32 bits faults
       (the DM2's model does the same, :doc:`xt-digvid`)
     - a capture of a stray access

.. _sgi-dm3-limits:

Model limits
============

The model does not place the board on the one-processor Tezro, the Tezro
rack, the Origin 350, the Onyx 3000 or an Origin 3000 without an X-brick,
where no source gives a slot or widget (:ref:`sgi-dm3-placement`). In an
Origin 3000's X-brick a processor reads the board's identification and
configuration words, but no test writes its registers or drives its interrupts
or DMA through the XBridge, as the Tezro's and the Onyx 350's tests do through
the PIC. The model also does not exclude a
board in the Tezro's PCI bus 4 slot 2, which shares a chassis opening with the
DM3's slot. The model's video path, the FPGA images and the LVDS links are the
DM2's (:ref:`sgi-xt-digvid-model`): a frame
moves only between the model's host-side sources and sinks.

Tests
=====

``tests/qtest/sgi-dm3-test.c`` checks, on the Tezro and the Onyx 350, the
widget part and manufacturer, the subsystem field, the cause word, the control
word the PROM writes, the map RAM stores, the identity text the driver
requires with each machine's default assembly, the link state across a reset and the error interrupt's arrival in
the Bedrock; the V12 beside the board on the Tezro; each refusal above; and
that the Octane2, the Onyx2, the Origin 300 and an Origin 3000 without an
X-brick refuse the board, and that no property lets a user claim it. On the
``origin3200-xbrick`` topology it checks that a processor reads the board's
identification at each of the four widgets, and that the cable's port, the
other Crosstown2 port, a second board and a slot name that is no widget are
refused.
