.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-vice:

========================================
VICE: video and image compression engine
========================================

Used in :ref:`sgi-ip32`, unless given ``vice=off``. Its CRIME memory controller
(:doc:`crime`) is the chip VICE talks to. VICE is a
media processor on the
processor's system bus (SysAD), which it shares with the CPU
(:src:`099-0123-003 p. 20, 97`), *established*. It talks to CRIME over
handshake pins. It holds a scalar and vector signal processor (the MSP), a
bitstream processor (the BSP) and two DMA channels that move image data
between its own memories and main memory
(:src:`099-0123-003 p. 15-21`), *established*. QEMU models it as the
``sgi-vice`` sysbus device in ``hw/misc/sgi-vice.c``, with the MSP in
``hw/misc/sgi-vice-msp.c`` and the BSP in ``hw/misc/sgi-vice-bsp.c``.

Every O2 has the chip, and so does the O2 machine; ``-M o2,vice=off``
leaves it out. IRIX records VICE in its hardware inventory
when the chip answers at start-up
(:re:`crime devices/vice/vice.md#irix-identity-probe @c351165918d1;
software expectation; software`), and its media libraries load programs
into a chip they find. So do 121 signal processor programs of O2 OpenGL
(:re:`crime devices/vice/microcode.md#openg-ls-signal-processor-programs
@59c88a6f04f5; software expectation; software`). By the RE page's instruction tables
neither those programs nor the codecs' use an instruction the model lacks,
*inferred*.

.. _sgi-vice-performance:

In IRIX the codec programs' JPEG, MPEG-1 and DV output is right, and IRIX's
MPEG-1 decoder crashes on a machine without the chip. Of 41 OpenGL image
tests, 35 match IRIX's software paths within 2 levels, and the other six
differ through :ref:`SGI's own code <sgi-vice-gl-differences>`. The limits
are in speed. The model runs several times slower than the chip: on an idle host,
decoding 13 frames of DV takes 3.5 s against 0.9 s with IRIX's software
decoder, and JPEG takes somewhat longer than in software. IRIX gives a job
one second and then reports ``hw timeout``. The longest codec job on an idle
host took 0.38 s, but on a heavily loaded one (load 234) one 640x480 JPEG
job in 11 failed. OpenGL's 7x7 convolutions pass the limit from 512x512
pixels up even on an idle host, and IRIX then draws them correctly on the
processor. ``vice=off`` gives IRIX's software converters.

Unless ``vice=off``, the machine maps the device at ``0x17000000``, sets
``part-id`` 227 (TRE), 66 MHz clocks and ``stable-reference``, and drives
CRIME's VICE input. Real O2s carry a DX or a TRE, and the variant cannot
be derived from the CPU module
(:re:`crime devices/vice/vice.md#reported-behaviour-from-software-users
@c351165918d1; observed; measurement`), so the fixed TRE is an
*approximation*. CRIME gives its DMA two 1 GiB windows of RAM, at
``0x40000000`` and ``0x80000000``, and the CRIME 1.5 specification reserves
the range below them (:src:`sgi-crime-1.5-spec PDF p. 49`), *established*.
The machine also gives VICE the first 256 MiB at address zero, against the
specification. DMA addresses are physical: IRIX 6.5.30 writes translation
entries with the processor's low-memory page numbers, such as
``0x04c00000`` (:re:`crime devices/vice/jobs.md#the-addresses-in-the-entries-are-processor-physical-addresses @ff968881d553; software expectation; software`). That VICE sees those 256 MiB at
address zero, as the processor does, is *inferred*.

.. seealso::

   Platform pages: :ref:`sgi-ip32`.

The model follows the *VICE Design Specification*. It covers the host
register file, the six local memories, the address translation buffer,
both DMA channels, the interrupt block, the MSP's scalar and vector units
and the BSP's instruction set apart from the H.261 pack load. An engine asked for something the
model cannot perform hangs instead of returning a made-up result, and the
machine runs on (`Model limits`_).

Facts are rated as described in :ref:`sgi-ratings`.

.. _sgi-vice-sources:

Sources
=======

- The *VICE Design Specification*, document 099-0123-003, version 1.0,
  17 April 1997, :src:`099-0123-003`. It describes the third VICE
  revision, C. Citations on this page give the printed page
  number, which equals the page number of the PDF. The specification is
  marked proprietary and confidential in its own header. This page uses
  its prose, tables and field diagrams only.
- The CRIME 1.5 specification, :src:`sgi-crime-1.5-spec`, for the CRIME
  interrupt bit that carries VICE.
- Linux ``arch/mips/include/asm/ip32/crime.h`` at ``db2ddb871435``, which
  names that bit, as a software expectation. No public Linux, NetBSD or
  OpenBSD driver for VICE was found.
- This page uses no measurement of a physical machine.

.. _sgi-vice-identity:

Identity and placement
======================

The chip has a read-only ID register at offset ``0x08``. IRIX reads the
32-bit word at ``0x0c``, and ``hinv`` prints ``Vice: EN`` for ``0xe1``,
``Vice: DX`` for ``0xe2`` and ``Vice: TRE`` for ``0xe3``
(:re:`crime devices/vice/vice.md#irix-identity-probe @c351165918d1;
software expectation; software`). The specification numbers revisions B, "DX", and
C, "TRE", 2 and 3 in bits 3:0 (:src:`099-0123-003 p. 44`),
*established*. Its register table gives the reset value ``0xe1``
(:src:`099-0123-003 p. 40`) although the document describes revision C;
reading that as a value left over from revision A is *inferred*. The model
returns the ``part-id`` property, which must be 225, 226 or 227
(``0xe1`` to ``0xe3``). The three differ in nothing else in the model, an
*approximation*: shipped microcode differs between DX and TRE. The upper
word of the doubleword reads zero, *unknown* on hardware.

Two pins, ``VICE_ID(1:0)``, select one of four 1 MiB windows from
``0x17000000`` to ``0x173fffff`` on the system bus
(:src:`099-0123-003 p. 22-23`; :re:`crime
devices/vice/vice.md#address-map-and-translation @c351165918d1;
established; spec page`), *established*. The window of a lone VICE
is ``0x17000000``. The specification says several VICE chips on one bus
were never tested. The model has no fixed address. It exposes one
1 MiB memory region, ``vice-host``, and the creator maps it. The qtests
map it at ``0x17000000``.

CRIME collects the VICE interrupt in bit 31 of its interrupt status,
routed to processor line IP2 (:src:`sgi-crime-1.5-spec PDF p. 106`),
*established*. Linux names that bit ``CRIME_VICE_INT``, *software
expectation*. The ``sgi-vice`` device has one output interrupt line,
which the O2 machine connects to the ``vice`` input of :doc:`crime`.

The device has these properties:

``part-id``
  225, 226 or 227. Default 0, which fails realize.
``device-clock-hz``
  Clock of the DMA engine and the MSP pipeline. Required, nonzero. The
  specification gives the internal VICE clock as 66 MHz
  (:src:`099-0123-003 p. 97`), *established*, but the model has no
  built-in default.
``msp-clock-hz``
  Clock of the free-running counter. Required, nonzero. The
  specification assumes 66 MHz (:src:`099-0123-003 p. 53`),
  *established*.
``stable-reference``
  Boolean, default off. Declares that ``device-clock-hz`` is a stable
  reference, so the model can measure the 16-clock minimum reset
  (`Reset`_). With it off the model never admits a reset release, so no
  DMA or MSP program can start.
``dma-memory``
  Link to a ``MemoryRegion``. The DMA engine reads and writes system
  memory through it. Default: the system memory region.

The device also has one named input line, ``external-reset``, for the
chip's reset pin (`Reset`_).

.. _sgi-vice-access:

Host access
===========

All registers sit on doubleword (8-byte) boundaries whatever their
width, and each register uses the low-order bytes of its slot
(:src:`099-0123-003 p. 39, 44`), *established*. The model is big-endian.
A 16-bit register is in bytes 6 and 7 of its slot, a 32-bit register in
bytes 4 to 7.

The model acts on 1, 2, 4 and 8-byte accesses that are naturally aligned
and stay inside one slot. Reads of bytes beyond the register's width
return zero. A partial write merges into the old value. A write that
touches none of the register's bytes is ignored. Four things need the
whole register in one write: descriptor words (16 bits), translation
entries (32 bits) and the two software-interrupt strobes (at least
4 bytes). Local memories take only writes of their publication unit
(`Local memories`_). A misaligned, slot-crossing or otherwise refused
access changes nothing and reads zero (`Model limits`_).

The specification says reads beyond the implemented part of an address
range return zeros so memory can grow later
(:src:`099-0123-003 p. 22`), *established*. The model does this for the
gaps in the memory map (`Local memories`_) and for the offsets from
``0x200`` to ``0xfff``. Writes to the memory-map gaps are discarded and log
``LOG_GUEST_ERROR``. Writes to ``0x200`` to ``0xfff`` are discarded
(`Model limits`_).

.. _sgi-vice-registers:

Register map
============

Offsets are from the mapped base. Widths are the specification's. "Reset"
is the value after a device reset in the model. The specification page
column gives the page of the field table.

.. sgi-registers: base=0x17000000 access=64
   skiprow="Local memories:memories"
   skip=0x008:part-id-property,0x110:see-BSP,0x118:see-BSP,0x120:see-BSP,0x128:see-BSP,0x130:see-BSP,0x138:see-BSP,0x140:see-BSP,0x148:see-BSP,0x150:see-BSP,0x158:see-BSP,0x168:see-BSP,0x170:see-BSP,0x178:see-BSP
   map=/machine/peripheral/vice:0:0x17000000
   qemu="-M none -m 32M -cpu R10000 -device sgi-vice,id=vice,part-id=225,device-clock-hz=50000000,msp-clock-hz=66000000,stable-reference=on"

.. list-table::
   :header-rows: 1

   * - Offset
     - Name
     - Width
     - Reset
     - Access
     - Notes
     - Spec page
   * - ``0x000``
     - Reserved
     - 64
     - 0
     - read zero
     - Writes ignored.
     - 24
   * - ``0x008``
     - VICE_ID
     - 8
     - ``part-id``
     - read
     - Writes ignored.
     - 44
   * - ``0x028``, ``0x030``
     - HST_BSP_IN_BOX, OUT_BOX
     - 16
     - 0
     - read
     - The mailboxes without the read side effect. See `BSP`_.
     - 58
   * - ``0x040``
     - MSP_CTL_STAT
     - 32
     - 0
     - read/write
     - Bit 0 go/running, bit 1 out of reset. See `MSP`_.
     - 49
   * - ``0x048``
     - MSP_ExcpFlag
     - 32
     - 0
     - read/write
     - Low 8 bits, one per exception.
     - 52
   * - ``0x050``
     - MSP_PC
     - 32
     - 0
     - read/write
     - Bits 15:2. Write sets the fetch PC, read returns the decode PC.
     - 50
   * - ``0x058``
     - MSP_BadAddr
     - 32
     - 0
     - read
     - Writes ignored.
     - 50
   * - ``0x060``
     - MSP_WatchPoint
     - 32
     - 0
     - read/write
     - Bits 31:3.
     - 50
   * - ``0x068``
     - MSP_EPC
     - 32
     - 0
     - read
     - Writes ignored.
     - 51
   * - ``0x070``
     - MSP_CAUSE
     - 32
     - 0
     - read
     - Writes ignored.
     - 51
   * - ``0x078``
     - BSP_RPAGE
     - 16
     - 0
     - read/write
     - See `BSP`_.
     - 40
   * - ``0x080``
     - BSP_SW_INT
     - 0
     - none
     - write
     - Sets interrupt bit 4. Reads zero.
     - 47
   * - ``0x100``
     - MSP_D_RAM
     - 32
     - 0
     - read/write
     - Bits 2:0 grant the MSP data banks A to C. The specification
       defines only bits 2:0 (p. 48); the model keeps all 32 bits.
     - 48
   * - ``0x108``
     - VICEMSP_COUNT
     - 32
     - 0
     - read
     - Counts ``msp-clock-hz`` ticks. Writes ignored. The specification
       makes it read/write (p. 53); this is a model difference.
     - 53
   * - ``0x110`` to ``0x158``, ``0x168`` to ``0x178``
     - BSP registers
     - 16 or 32
     - see `BSP`_
     - see `BSP`_
     - See `BSP`_.
     - 54
   * - ``0x160``
     - VICE_INT
     - 9
     - 0
     - read
     - Writes ignored.
     - 46
   * - ``0x180``, ``0x1c0``
     - DMA_CTL_CH1, CH2
     - 16
     - ``0x10``
     - read/write
     - See `DMA control and status`_.
     - 64
   * - ``0x188``, ``0x1c8``
     - DMA_STAT_CH1, CH2
     - 16
     - ``0x11``
     - read
     - Writes ignored.
     - 65
   * - ``0x190``, ``0x1d0``
     - DMA_DATA_CH1, CH2
     - 16
     - 0
     - read/write
     - Fill pattern.
     - 66
   * - ``0x198``, ``0x1d8``
     - DMA_MEM_PT_CH1, CH2
     - 32
     - 0
     - read
     - Last system address, word aligned.
     - 66
   * - ``0x1a0``, ``0x1e0``
     - DMA_VICE_PT_CH1, CH2
     - 32
     - 0
     - read
     - Last local address. The specification's register table gives 16
       bits and its field table 32 (Y low, C high). The model stores 32
       bits, with the C half always 0.
     - 66
   * - ``0x1a8``, ``0x1e8``
     - DMA_COUNT_CH1, CH2
     - 16
     - 0
     - read
     - Bytes left in the current descriptor.
     - 67
   * - ``0x1b8``
     - MSP_SW_INT
     - 0
     - none
     - write
     - Sets interrupt bit 2. Reads zero.
     - 47
   * - ``0x1f0``, ``0x1f8``
     - BSP_IN_BOX, BSP_OUT_BOX
     - 16
     - 0
     - read, read/write
     - See `BSP`_.
     - 56
   * - ``0x1000`` to ``0x11f8``
     - DMA descriptors
     - 16
     - 0
     - read/write
     - Two channels of four sets of eight words.
     - 42
   * - ``0x2000`` to ``0x9fff``
     - Local memories
     - n/a
     - 0
     - see below
     - See `Local memories`_.
     - 24
   * - ``0xe000``
     - VICE_CFG
     - 16
     - 0
     - read/write
     - Bit 1 only.
     - 44
   * - ``0xe008``
     - VICE_INT_RESET
     - 9
     - none
     - write
     - Write one to clear. Reads zero.
     - 45
   * - ``0xe010``
     - VICE_INT_EN
     - 9
     - 0
     - read/write
     - Bits 8:0.
     - 47
   * - ``0xf000`` to ``0xf3f8``
     - Translation buffer
     - 32
     - 0
     - read/write
     - 128 entries, one per slot. See `Address translation`_.
     - 38

The register offsets, widths and names are *established*
(:src:`099-0123-003 p. 39-43`), and so are the access types except in two
rows where the model differs from the specification: ``MSP_D_RAM`` keeps
bits the specification does not define, and ``VICEMSP_COUNT`` refuses
writes the specification allows. Both are *approximation*. The specification gives some reset
values as "unknown" or leaves them undefined: the PC, bad address and
EPC (:src:`099-0123-003 p. 50-51`), the descriptor words and the
translation entries (:src:`099-0123-003 p. 38, 42`). The model resets
all of them to zero, an *approximation*.

Registers the model does not implement are listed under `Model limits`_.

.. _sgi-vice-config:

Configuration
-------------

VICE_CFG has two fields. Bit 0, ``check_data_sysad``, enables checking of
the system bus data identifier. Bit 1 lets a DMA channel bypass address
translation when that channel also sets its own bypass bit
(:src:`099-0123-003 p. 44`), *established*. The model stores bit 0 and
does nothing with it, because it has no SysAD protocol. Bits above bit 1
read zero, as unused register bits do (:src:`099-0123-003 p. 39, 44`),
*established*.

.. _sgi-vice-memories:

Local memories
--------------

The host and the MSP see VICE's memories in this layout
(:src:`099-0123-003 p. 24`), *established*. The model implements the
physical sizes below and returns zeros for the rest of each window, as
the specification says.

.. list-table::
   :header-rows: 1

   * - Offset
     - Size
     - Memory
     - Write unit
   * - ``0x2000``
     - 4 KiB
     - MSP instruction RAM
     - 4 bytes
   * - ``0x4000``
     - 2 KiB
     - BSP instruction RAM
     - 2 bytes
   * - ``0x5000``
     - 5 KiB
     - BSP table RAM, 1280 words of 22 bits
     - 4 bytes
   * - ``0x7000``
     - 2 KiB
     - BSP output buffer
     - 2 bytes
   * - ``0x7800``
     - 2 KiB
     - BSP input buffer
     - 2 bytes
   * - ``0x8000``
     - 2 KiB
     - Data RAM bank A
     - 1 byte
   * - ``0x8800``
     - 2 KiB
     - Data RAM bank B
     - 1 byte
   * - ``0x9000``
     - 2 KiB
     - Data RAM bank C
     - 1 byte

Gaps in the table read zero and discard writes with ``LOG_GUEST_ERROR``:
``0x3000`` to ``0x3fff``, ``0x4800`` to ``0x4fff``, ``0x6400`` to
``0x6fff``, ``0x9800`` to ``0xdfff`` and everything from ``0x10000``. The
2-byte unit of the BSP buffers is *inferred* from the BSP's width.

Writes must be a multiple of the write unit and must not cross the end of
the memory. Reads may use any width. Table words keep only bits 21:0, so
a stored ``0xffffffff`` reads back ``0x003fffff``. The sizes of the
instruction RAMs and the table follow the specification's entry counts
(1K x 16 for the BSP instructions, 1280 x 22 for the table,
:src:`099-0123-003 p. 24`). That the 4 KiB MSP instruction RAM holds
1K 32-bit words is *inferred* from the 4-byte fetch width. A host read of
the MSP instruction RAM while the MSP is running is refused, which fits
the specification: the host and DMA may read that RAM only while the MSP
is halted (:src:`099-0123-003 p. 115`), *established*. A host write while
the MSP is running is refused as well, but the specification allows the
host and DMA to write that RAM at any time (:src:`099-0123-003 p. 115`),
*established*, so the model's write refusal is narrower than the hardware,
an *approximation*. Both refusals are pinned by ``active-ports``.

.. _sgi-vice-interrupts:

Interrupts
==========

``VICE_INT`` (``0x160``) latches nine causes. Hardware sets them. Software
clears them by writing ones to ``VICE_INT_RESET`` (``0xe008``). Writes of
zero change nothing. ``VICE_INT_EN`` (``0xe010``) gates only the output
pin, not the status bits
(:src:`099-0123-003 p. 45-47`), *established*. The two software
interrupts latch whatever the enable bit says, *established*.

.. list-table::
   :header-rows: 1

   * - Bit
     - Cause
     - Set by the model when
   * - 0
     - DMA complete, channel 1
     - A descriptor with the halt bit finishes and the channel's
       interrupt enable (control bit 1) is set.
   * - 1
     - DMA error, channel 1
     - The channel faults. Not gated by control bit 1.
   * - 2
     - MSP software interrupt
     - Any write of at least 4 bytes to ``0x1b8``.
   * - 3
     - MSP exception
     - The MSP stops on an exception.
   * - 4
     - BSP software interrupt
     - Any write of at least 4 bytes to ``0x80``.
   * - 5
     - BSP exception
     - The BSP runs ``BREAK``, or takes an address or instruction address
       exception (`BSP`_).
   * - 6
     - Bad system-bus data
     - Never. There is no system-bus protocol.
   * - 7
     - DMA complete, channel 2
     - As bit 0, for channel 2.
   * - 8
     - DMA error, channel 2
     - As bit 1, for channel 2.

The bit assignments are from :src:`099-0123-003 p. 45-46`, *established*.
The specification names the pin ``Vice_Int_n`` (p. 18) and requires it
to be 1 in reset (p. 26), so the pin is active low, *established*. The
model's output line is high while ``VICE_INT & VICE_INT_EN`` is not zero
and is updated on every change to either register, to a status bit and
on a restore from a migration stream. That polarity is a model choice,
*approximation*, and differs from the pin. CRIME sees a registered
signal.

A cause raised while a channel is moving data to or from memory shows, in
``VICE_INT`` and on the line, when that transfer ends, or after four
descriptor sets of a chain that goes on. A transfer through a BSP FIFO,
which software must finish, holds nothing. This is an *approximation*.
The chip is taken to set its cause at once, *software expectation*, and
``mpeg1dec`` relies on its DMA being faster than the processor: it starts a
picture's last macroblock and runs ``BREAK`` 22 instructions later without
reading the channel's status. The model's engine and processor keep no such
order, so the driver unmapped or read the buffer first. A test
(``interrupt-after-dma``) pins the model's order; only a timed measurement
of the chip would show how long its transfer takes. A processor that polls
the BSP's registers instead is not held back.

.. _sgi-vice-reset:

Reset
=====

The chip resets all internal state when ``ViceReset_n`` is held low for at
least 16 clocks, after the PLL has settled. The MSP and each DMA channel
have their own reset control that also needs at least 16 clocks
(:src:`099-0123-003 p. 26`), *established*. The host interface is not
resettable that way.

The model reproduces this with the device clock:

- A device reset clears the interrupt registers, the bank grants, the
  translation buffer, the descriptors, the DMA channels, every local
  memory and the counter. It resets the MSP and holds it in reset. The
  model clears the memories, which the specification does not say; this
  is an *approximation*.
- With ``stable-reference`` on, a device reset ends with the chip ready,
  as a machine reset releases the pin. A high level on the
  ``external-reset`` input puts it in external reset until the input is
  driven low again. The release is admitted only when the input stayed high
  for at least 16 device clocks; a shorter release is ignored. During
  external reset DMA, MSP and BSP starts are ignored and the engines stand
  still.
- With ``stable-reference`` off the chip is always in external reset.
- A DMA channel reset starts when control bit 3 is written as one. The
  model's channel then reads control ``0x18`` and status ``0x11``. The next write
  with bit 3 clear ends the reset, however soon, and the model's control then
  reads ``0x10``. A write of GO together with the release is refused. IRIX 6.5.30
  writes the release in the store after the reset
  (:re:`crime devices/vice/boot.md#stopping-and-resetting-the-dma-channels @ff968881d553; software expectation; software`), so the model does not wait the
  specification's 16 clocks. The least time the chip needs is *unknown*
  (``reset-duration``).
- The MSP is held in reset at device reset. Writing ``MSP_CTL_STAT`` to
  release it before 16 device clocks have passed is a refusal. Writing it
  with bit 1 clear resets the MSP again and clears its registers, its
  watchpoint and its flags.

The 16-clock count is *established* for the specification's clock. The
choice to measure it in device clocks, and for the MSP and the external reset
to refuse short releases instead of resetting incompletely, is the model's.

.. _sgi-vice-dma:

DMA
===

Each of the two channels walks a list of four descriptor sets. It copies
a rectangle of bytes between system memory and one of VICE's local
memories, one direction per descriptor
(:src:`099-0123-003 p. 33, 64-72`), *established*.

.. _sgi-vice-dma-registers:

DMA control and status
----------------------

``DMA_CTL`` bits, as the model treats them (:src:`099-0123-003 p. 64`):

.. list-table::
   :header-rows: 1

   * - Bits
     - Name
     - Model
   * - 0
     - GO
     - A write of one starts the channel. The model clears it when the
       list completes. Writing zero never stops a transfer.
   * - 1
     - IE
     - Raises the completion interrupt for this channel.
   * - 2
     - STOP
     - Halts the channel at the next unit boundary with status code 1.
       It cannot be cleared without a channel reset.
   * - 3
     - RESET
     - See `Reset`_.
   * - 7:4
     - DESCR_PT
     - One-hot first descriptor set. A GO with zero or several bits set
       is refused.
   * - 8
     - TLB_BYP
     - Bypass translation, only if ``VICE_CFG`` bit 1 is also set.
   * - 9
     - FLUSH_BUF
     - Ends a BSP FIFO output: once the FIFO and the write buffer are empty
       the channel sets done, whatever is left of its count. Draining the
       buffer's remainder is an *approximation*. Bits above 9 read zero.

A control write that changes a bit other than GO, IE, STOP or FLUSH_BUF
while the channel is active is refused. So is a second GO while active. A
write with STOP or FLUSH_BUF set ignores its set pointer while the channel
is active: IRIX 6.5.30 stops a channel by writing ``0x4`` alone
(:re:`crime devices/vice/boot.md#stopping-and-resetting-the-dma-channels @ff968881d553; software expectation; software`), and the shipped JPEG encoder ends
its output by writing ``0x200`` alone over ``0x11``
(:re:`crime devices/vice/microcode.md#the-bitstream-output-drain @ff968881d553; software expectation; software`). The specification does not say
what the other bits of such a write do, so keeping them is an
*approximation* (``stop-recovery``, ``flush-drain``).

The encoder's output count is a capacity of several 64 KB lines, which the
transfer is not expected to run out. That flush ends the channel, halt bit
or not, is *inferred*. So is what the flush guarantees: every packed halfword
is in memory by the time ``DMA_STAT`` bit 0 reads 1 after it
(:re:`crime devices/vice/bsp.md#stream-output-and-flush @7adbbc910994;
inferred; software`; ``flush-drain``). Whether the chip writes anything past
the last packed halfword is *unknown*; the model leaves that memory alone, an
*approximation*.

Bit 0 of ``DMA_STAT`` reads one whenever no transfer is in progress: from
power-on, after a reset release, a halt or a stop. It is clear only while a
started transfer runs. The shipped ABGR decoder waits for it before it has
started channel 1
(:re:`crime devices/vice/microcode.md#dma-stat-bit-0-before-any-start
@39a447f3fb06; inferred; software`; ``dma-done``). The specification prints
a reset value of ``0x10``
(:src:`099-0123-003 p. 40-41`); bit 4 follows it, and the programs say
nothing about that bit.

Bit 2 reads 1 while a transfer is outstanding, *inferred*: OpenGL's programs
wait only while bit 2 is set and bit 0 is clear
(:re:`crime devices/vice/microcode.md#dma_stat-after-an-error
@7adbbc910994; inferred; software`). A channel halted by an error clears bit 2
and keeps bit 0 clear, so those programs go on; what the chip does with bit 0
there is *unknown*, an *approximation*. A channel the model holds for an
unmodelled access keeps bit 2 set until IRIX stops or resets it.

``DMA_STAT`` holds the state: bit 0 done, bit 1 error, bit 2 active,
bit 3 reading, bits 7:4 the current descriptor set, bits 11:8 a status
code (:src:`099-0123-003 p. 65`). The model reports these codes:

.. list-table::
   :header-rows: 1

   * - Code
     - Meaning
     - When the model shows it
   * - 0
     - Idle
     - Reset.
   * - 1
     - Halted by STOP
     - After STOP drains, or at once on an idle or stalled channel.
   * - 2
     - Halted by the descriptor's halt bit
     - A list finished. Done is set, active clear.
   * - 3
     - Computing addresses
     - After GO and when a new descriptor is fetched.
   * - 6
     - Moving data on the internal bus
     - While a unit is staged.
   * - 7
     - Halted by a TLB miss or an out-of-range address
     - A fault. Error is set, active clear.
   * - 8
     - Halted by a write to a read-only translation
     - A fault.

IRIX stops any channel whose done bit is clear, idle or not, and polls
until bits 11:8 read 1
(:re:`crime devices/vice/boot.md#stopping-and-resetting-the-dma-channels @ff968881d553; software expectation; software`; ``stop-status``).

Codes 4 and 5, which wait on CRIME, never appear because there is no
CRIME transaction.

.. _sgi-vice-dma-descriptors:

Descriptors
-----------

A set has eight 16-bit words: control, upper and lower system address,
width in bytes, stride in bytes, number of lines, local Y address and
local C address (:src:`099-0123-003 p. 42, 68-72`). The set starts at
``0x1000 + channel * 0x100 + set * 0x40`` and the words are 8 bytes
apart. Writing a word of the set that the channel is using is refused; the
model copies a set when it loads it. Whether a running transfer on the chip
sees such a write is *unknown*
(:re:`crime devices/vice/microcode.md#rewriting-the-set-in-use
@ff968881d553; unknown; software`).

The model acts on these control bits: bit 2 chroma only, bit 7 field
mode, bits 11:10 the Y/C split, bit 12 fill, bit 13 read (system memory to
VICE), bit 14 skip and bit 15 halt. A skip moves to the next set without a
transfer. Skip together with halt transfers nothing and ends the chain on
that set, as a halted list does (``skip-halt``); the JPEG and MPEG
decoders write it when a length is an exact multiple of 64 KB
(:re:`crime devices/vice/microcode.md#skip-with-halt @ff968881d553;
inferred; software`). The half-pel flags and
enable (bits 0, 1, 3 and 9:8) are not implemented in the chip, and the
address inside VICE comes from the Y and C address words
(:re:`crime devices/vice/vice.md#dma-channels @c351165918d1; established;
spec page`). The location field (bits 6:4) is ignored: an address in
``0x7000`` to ``0x7fff`` names a BSP FIFO (:ref:`sgi-vice-bsp`), whether
the field holds 6, as most programs write it, or 0, as ``dfjpeg.mex``
does. A fill to those addresses goes to the buffer memory instead; no
program issues one. The chroma address is unused in block mode,
*established*.

A split transfer keeps the bytes in memory order
(:re:`crime devices/vice/vice.md#what-the-shipped-software-programs
@d5db1809a80b; inferred; software`). For the ``CbYCrY`` order the converters use, the luma block at
the Y address takes the odd bytes, half the strip to a row, and the chroma
block at the C address the even ones, ``Cb Cr Cb Cr``. A 4:2:2 block
(``0x800``) has a chroma row for every luma row, a 4:2:0 block
(``0x400``) one for every two, where the second row's chroma overwrites the
first, and a write gives both rows the same chroma. Luma only (``0xc00``)
and chroma only (bit 2) leave the other block alone. The shipped JPEG
decoder writes luma only, which the specification allows for reads only;
the program wins (``split``). Split and chroma transfers need a width,
system address and stride that are multiples of 16, an *approximation*.
The address arithmetic of field mode (bit 7) is *unknown*: such a
descriptor hangs its channel (`Model limits`_) rather than running as a
block transfer (``held-descriptors``).

The register table gives bit 13 as 1 for a read, system memory to VICE
(:src:`099-0123-003 p. 69`). The descriptor figure labels the two values
the other way round (:src:`099-0123-003 p. 111`). The model follows the
table, an *approximation* where the two sources disagree. ``transfer``
pins the table's reading in both directions.

The stride is described as the number of bytes from the start of one strip
to the start of the next (:src:`099-0123-003 p. 71`), *established*,
although the register map labels the field "# Bytes to Skip"
(:src:`099-0123-003 p. 42`), which reads as a gap, so the meaning is
*inferred* from the page-71 text and its 1440-byte example. A stride
smaller than the width then makes strips overlap, and the model
places row *r* at the descriptor's system address plus *r* times the
stride, pinned by ``stride`` with a width of 8 and a stride of 4.

All 16 bits of the stride are the unsigned line pitch, *inferred*
(``stride``, ``bsp/fifo-long-stride``): the shipped constants with bit 15 set
are the DV decoders' input pitches ``0xf1e0`` and ``0xc000``, each reading a
packed buffer upward
(:re:`crime devices/vice/microcode.md#stride-bit-15 @7adbbc910994; inferred;
software`). *unknown*: whether OpenGL ever passes a negative row step.

A descriptor is refused when:

- the line count is zero, or the width is zero outside the FIFO case below;
- the local Y address is not a multiple of 8, or does not fall in one of
  the six local memories;
- a split or chroma transfer has a fill, a width, system address or stride
  that is not a multiple of 16, or a target that is not a data bank;
- fill is set without read, or the width is odd;
- the target is an instruction RAM or table RAM and the width, or for
  the MSP instruction RAM the system address or stride, is not a
  multiple of the memory's unit (8 bytes for the MSP instruction RAM, 2
  for the BSP instruction RAM, 4 for the table RAM).

The local address and the system address advance in raster order: row
times stride plus column. In fill mode the 16-bit ``DMA_DATA`` value is
repeated, high byte first, to fill the local memory
(:src:`099-0123-003 p. 66`). Fill never targets system memory, matching
the specification.

A descriptor of a BSP FIFO with a width and a stride of zero moves lines
of 65536 bytes, one after the other. The specification does not say what
zero means. The JPEG decoders split a length into such lines, so a width of
zero is 65536 bytes, *established*; that a stride of zero then means
contiguous lines is *inferred*
(:re:`crime devices/vice/microcode.md#zero-width-and-zero-line-count @ff968881d553; software expectation; software`; ``bsp/fifo-zero-width``). What zero
means outside a FIFO transfer is unknown, and the model refuses it.

When a channel completes a set without the halt bit it moves to the next
set. The specification tells software to set the halt bit in the last
valid set (:src:`099-0123-003 p. 68`), *established*. It does not say what
follows the fourth; wrapping to the first is *inferred*.

.. _sgi-vice-dma-timing:

Transfer steps
--------------

The model moves data in units of at most 8 bytes. A unit is first staged
(read from the source) and then committed (written to the destination),
each on its own device clock. The two channels alternate, channel 1 first
after reset, and an idle channel is skipped. The specification gives no
arbitration order between the channels, so the alternation is an
*approximation*. Units bound for
the instruction RAMs and the table RAM are cut to their write unit. The
unit also stops at a row end, at a 64 KiB translation page end or at a
512-byte tile row end. System bytes are placed independently of the local
unit size. A source byte that reaches local memory is written in order.

``DMA_MEM_PT`` holds the last calculated physical address, rounded down
to a multiple of 4 (:src:`099-0123-003 p. 66`), *established*. The model
updates it after translation, for both directions, and before it checks
that the target is populated RAM, so a request refused there still
updates it. A translation fault returns earlier and does not. The
refused-request update is an *approximation*. The 32-bit width of
``DMA_VICE_PT`` is *established* (:src:`099-0123-003 p. 66`) and its C
half is an *approximation*. ``DMA_VICE_PT`` holds the local address of the latest unit.
For a read into local memory the model updates it when the unit is
committed, and for a write to system memory when the unit is fetched from
local memory. The specification describes progress for reads only, so
the write-direction rule and the update points are each an
*approximation*. Neither register shows the contents of a real FIFO.
Data RAM and instruction RAM writes during the commit step become visible
to host reads on that clock. Words written to the table RAM are masked to
22 bits.

The specification updates the system pointer once data has moved from
system memory into the channel's buffer, and the local pointer and the
count once it has moved from the buffer into local memory
(:src:`099-0123-003 p. 66`), *established*. For a read the model follows
that order: after the first source fetch ``DMA_MEM_PT`` shows the source
address, ``DMA_COUNT`` still holds the whole width and no local byte has
changed, and the count falls as each unit commits. ``boundaries`` pins
this for a read from system memory, and ``fill-progress`` pins the count
and the local pointer for a fill.

STOP lets the unit already staged finish and then halts. The bytes
committed stay, ``DMA_COUNT`` keeps what is left, done stays clear and
``VICE_INT`` gets no completion bit (``boundaries``,
``typed-stop-reset``). A channel reset instead discards the staged unit
and writes nothing more (``boundaries``, ``typed-stop-reset``). The
specification says STOP stops a DMA in progress and RESET resets the
state machine and the FIFOs (:src:`099-0123-003 p. 64`), *established*,
and does not say whether a unit in flight completes, *unknown*. The
model's choice is an *approximation*. A channel reset leaves the
descriptor words and the fill value as they were, and an external reset
clears the fill value (``reset-duration``, ``reset-restart``). The
specification names only the state machine and the FIFOs for a channel
reset, so keeping the descriptors and the fill value is an *approximation*.

If every set in the ring is skipped and none halts, the channel keeps
walking the ring. It stays active, never sets done or error and raises no
interrupt, and the model spends one step on each skipped set
(``chain``, ``skip-progress``). The specification says a skipped set
passes to the next (:src:`099-0123-003 p. 70`), so the endless walk
follows from it, *inferred*. The one-step cost is an *approximation*.

With both channels running, a unit of channel 2 can read local memory
before channel 1's unit has committed to it. Overlapping transfers
therefore see ordered unit traffic, not one snapshot and not a
``memmove``: in ``concurrent`` channel 2 writes out the old bytes of the
area channel 1 is filling. The ordering follows from the alternation
above, an *approximation*.

For the instruction RAMs and the table RAM, the write unit is also the
unit of visibility. When the system source of one unit splits into
several requests at a memory boundary, no byte of the unit reaches local
memory, and ``DMA_COUNT`` does not fall, until the model has fetched
every source byte of the unit and committed it (``typed-assembly``,
``typed-small-units``). A permission or mapping change after the last
source request does not undo a staged unit. The unit commits and the next
request faults (``typed-staged-grant``). In the write direction the
destination bytes accepted before a fault stay, and the count falls by
their number (``typed-revocation``). The specification describes no
such buffering, *unknown*. These unit rules are an *approximation*.

An MSP load or store to a data bank reserves that bank for one MSP clock.
A DMA unit that would touch the bank in that clock waits for the next
one; a Y/C split beat touches the banks of both its blocks and waits for
either (``split-contention``). Only the bank the access used is reserved, even when all three grant
bits are set, so a unit for a bank the MSP has not touched goes ahead
(``msp-first-contention``). A reservation already accepted survives a
write to ``MSP_D_RAM`` that revokes the grant (``initial-dma-deferral``).
The specification describes bank arbitration between the MSP and DMA
(:src:`099-0123-003 p. 48`), *established*. The model's clock-level
ordering is an *approximation*: the specification gives no cycle table for
it.

The specification says DMA runs at the full internal bus rate
(:src:`099-0123-003 p. 66`). The model's rate of at most 8 bytes per
channel per device clock is an *approximation*, and there is no SysAD
transaction timing.

One timer pass runs the MSP, BSP and DMA steps that virtual time has
reached, never one ahead of it. It ends when the engine has caught up, when
the chip raises its interrupt, or after 400 microseconds of host time (1024
steps under ``-icount``). A pass that ends behind leaves 100 microseconds
before the next, and one ended by the limit also moves both engines' next
steps that far, keeping their order, so a looping program runs slower than
the chip. While the engine is behind, the gap leaves the rest of QEMU about a
fifth of the time, and a processor's register access can wait about half a
millisecond, an *approximation*. ``vice-busy`` in the O2 tests shows that the
monitor and processor are still answered; their latency is not measured. The
guest can see a late engine: ``VICEMSP_COUNT``, which counts virtual time,
advances past it, and a DMA the host starts afterwards is not held back with
the engines. A job that outlasts IRIX's driver timeout fails. The
``sgi_vice_msp_job`` and ``sgi_vice_pass`` trace events give each job's
cycles and time and each pass's length.

System memory is read and written through the ``dma-memory`` region. The
target must be populated RAM that is not a RAM device and not read-only
for a write. Anything else (ROM, MMIO, an unpopulated hole, a discarded
range) is a refusal, not a DMA error.

While the MSP is running, a DMA to or from the MSP instruction RAM is
refused. The specification says DMA may write that RAM while the MSP
executes (:src:`099-0123-003 p. 30`), so the model is narrower than the
hardware here.

.. _sgi-vice-translation:

Address translation
-------------------

The translation buffer has one entry per 64 KiB page. The specification
gives it 64 entries and a 4 MiB window (:src:`099-0123-003 p. 38`).
IRIX writes and uses 128, a *software expectation*, and puts a job's input, output
and settings at ``0x00800000``, ``0x00c00000`` and ``0x00fe0000``
(:re:`crime devices/vice/jobs.md#the-translation-buffer-has-128-entries-in-irixs-use
@c351165918d1; software expectation; software`). The RE page takes 128 as
established; this guide rates software evidence no higher than a *software
expectation*, against the specification's 64. The model has 128, at
slots ``0xf000`` to ``0xf3f8``. Bit 0 is valid, bit 1 allows writes, bits 31:16 are the physical
page number, and bits 15:2 are undefined and cannot be set
(:src:`099-0123-003 p. 38`), *established*. Bits 15:2 read zero. A write
narrower than 32 bits is ignored, an *approximation*.

A DMA system address selects one of two windows
(:src:`099-0123-003 p. 33-37`), *established*:

.. list-table::
   :header-rows: 1

   * - Window
     - Index
     - Offset
   * - ``0x00800000`` to ``0x00bfffff``, linear pages
     - Bits 21:16
     - Bits 15:0
   * - ``0x10800000`` to ``0x10bfffff``, frame-buffer tiles
     - Bits 21:19 then 11:9
     - Bits 18:12 then 8:0

The model's linear window runs on to ``0x00ffffff``, indexed by bits 22:16,
an *approximation*: the specification gives 4 MiB and halts a DMA beyond it
(:src:`099-0123-003 p. 38`), and what the chip does there with IRIX's 128
entries is *unknown*.

Addresses below ``0x00030000`` translate the same way, through entries 0 to
2, which is *inferred* (``translation-low``). The DV decode programs start
their input DMA at system address 0 and run to ``0x1e3bf`` (NTSC) or
``0x23fff`` (PAL), and the driver maps the input at entry 0
(:re:`crime devices/vice/microcode.md#addresses-below-0x00800000
@7adbbc910994; inferred; software`). What the chip does from ``0x00030000``
to ``0x007fffff`` is *unknown*: the model logs the access and leaves the
channel busy until its reset, with no status code and no interrupt.

A translation to an entry that is not valid, or any other address outside
both windows, stops the channel with status code 7 and the error interrupt
(:src:`099-0123-003 p. 38, 65`). The shipped code does not show what the chip
reports, and IRIX enables no DMA interrupt, so this rests on the
specification alone (``translation``). A write through an entry without the
write bit stops it with code 8. An address above 32 bits also gives code 7.
The model logs each of these. The fault keeps the bytes already committed and
the remaining count. A channel in the error state accepts a new GO only after
a channel reset.

With ``VICE_CFG`` bit 1 and the channel's bypass bit both set, the
descriptor's address is physical. The model still limits the range to
32 bits. If either bit is clear the channel translates. The specification
states that bit 1 gates bypass for DMA the MSP starts
(:re:`crime devices/vice/vice.md#conflicts-and-open-points @d5db1809a80b; established; spec
page`); whether it also gates DMA the host programs is *unknown*, and
gating it too is an *approximation*. The model reads ``VICE_CFG``
for each system-memory request. The channel's own bypass bit cannot change
while the channel is active, because such a control write is refused.
Clearing ``VICE_CFG`` bit 1 while a
transfer runs makes the next request translate, so it faults when no entry
is valid. A unit already fetched still reaches local memory, and a unit
staged for a write to system memory is not written when its translation
faults (``translation``, ``permission-changes``). The specification does
not say when the permission is sampled, *unknown*. The per-request check
is an *approximation*.

The specification lets the DMA engine write the translation buffer once a
permission bit set by the host allows it (:src:`099-0123-003 p. 25`),
*established*, and lists the translation RAM as a local destination in the
descriptor's location field (:src:`099-0123-003 p. 69`), where the same
table marks the field not implemented and says the local address comes from
the Y and C address words. The pages read here name no register for that
permission bit, so the permission is
*unknown*. The model refuses a descriptor whose local address falls in the
translation buffer (``held-descriptors``), which is narrower than the
hardware, an *approximation*.

.. _sgi-vice-msp:

MSP
===

The MSP runs a program from its 4 KiB instruction RAM at ``0x2000`` to
``0x2fff``. The host loads the program, writes ``MSP_PC`` and then
``MSP_CTL_STAT`` (:src:`099-0123-003 p. 30`), *established*. The PC of a halted MSP is
indeterminate, so a start with no PC write logs a guest error and runs
from where fetching stopped, an *approximation*. A release from reset
sooner than 16 device clocks after it is ignored.

``MSP_CTL_STAT`` bit 1 releases the MSP from reset and bit 0 starts it.
Reading bit 0 returns whether it is running and bit 1 whether it is out of
reset (:src:`099-0123-003 p. 49`), *established*. Writing bit 0 as zero
to a running MSP lets the instructions in flight finish and then stops
it. Writing bit 1 as zero resets it.

Writing ``MSP_CTL_STAT`` as zero halts and resets a running MSP
(:src:`099-0123-003 p. 49`), *established*. The reset takes effect at
once: an instruction that has not committed is dropped, where a halt lets
it finish (``host-reset-halt``). The specification does not say where in
the pipeline the cut falls, *unknown*, so the model's cut is an
*approximation*. While the MSP runs, a host write of ``MSP_PC`` or a
second GO is ignored with a guest-error log (``active-ports``), an
*approximation*. The specification says only
that the PC must be written before each start
(:src:`099-0123-003 p. 50`), *established*.

The PC is 14 bits wide: bits 31:16 and 1:0 are grounded
(:src:`099-0123-003 p. 29, 50`), *established*. Every value that reaches
it is cut to bits 15:2, so a jump-register target with high or low bits
set, and a branch whose target runs past 16 bits, land on the masked
address without an exception (:src:`099-0123-003 p. 117`), *established*.
The model does the same for a write to ``MSP_PC``, a jump-register target
and a branch target (``fetch-pc``, ``register-jumps``, ``branch-wrap``).
The fetch-range check uses the masked address. A jump or jump-and-link to
an address outside the instruction RAM raises the instruction fetch
exception with the target in EPC. In the model a jump-and-link still
writes its link register, an *approximation* because the specification does
not say (``jump-fetch-fault``).

Until the MSP runs, ``MSP_PC`` reads the decode PC, not the value
written. In the model it reads zero on a fresh device, where the
specification gives no reset value (:src:`099-0123-003 p. 50`), *unknown*,
so the zero is an *approximation*. After a halt the model keeps the PC of
the last decoded instruction (``fetch-pc``, ``partial-fetch-pc``). The
specification says a write to ``MSP_PC`` sets the fetch PC while a read
returns the decode PC (:src:`099-0123-003 p. 50`), *established*, and that
the PC is indeterminate while the MSP is halted
(:src:`099-0123-003 p. 31`), *established*. Reading back the last decode PC
is an *approximation*.

The model's scalar unit is a simplified version of the specification's
five-stage pipeline (:src:`099-0123-003 p. 124-143`). It fetches two
words at a time, issues one scalar instruction per device clock, with a
vector computation beside it when the two pair, and
models operand forwarding, load interlocks and a branch penalty. It
executes the MIPS integer subset listed in
:src:`099-0123-003 p. 122-124`: add, subtract, logic, shifts, set on less
than, load upper immediate, branches and jumps with a delay slot, byte,
half and word loads and stores, ``BREAK``, and the coprocessor register
moves that reach the host registers. Multiply, divide, system call and
coprocessor branches are not in the set and raise the reserved-instruction
exception.

The scalar unit has 32 general registers of 32 bits that the host cannot
address (:src:`099-0123-003 p. 30, 131`), *established*. Register 0 reads
zero and ignores writes (``gprs``). The specification does not say so, but
the instruction set is a MIPS subset (:src:`099-0123-003 p. 115`), so the
reading is *inferred*.

Loads and stores reach only the three data banks, ``0x8000`` to
``0x97ff``. The grant bits in ``MSP_D_RAM`` decide only whether the MSP may
use a bank. In the model, host accesses and DMA do not depend on them: the
DMA tests run with every grant clear, and a host read of a bank the MSP was
denied returns its contents (``contention-watch``), an *approximation*
because the specification does not say. The specification says that
denying the MSP a bank lets DMA and the BSP use it without waiting
(:src:`099-0123-003 p. 48, 119`), *established*.

The coprocessor moves reach the registers and descriptors over the chip's
common bus (:src:`099-0123-003 p. 39, 118`), *established*. ``CTC1`` and
``CFC1`` with selector *n* reach the register map slot at ``0x100`` plus
8 *n*. ``MTC3`` and ``MFC3`` reach the channel 1 descriptor words at
``0x1000`` plus 8 *n*, and ``CTC3`` and ``CFC3`` those of channel 2 at
``0x1100`` plus 8 *n* (:src:`099-0123-003 p. 40-43`), *established*.
``common-dma`` pins selectors 0, 1, 16, 23 and 24 of coprocessor 1 and the
descriptor selectors of both channels. The direction follows the
register's access type. The software-interrupt strobe is written with
``CTC1`` and cannot be read, and reads of the unnamed slots at selectors 6,
7 and 22, a write
of the counter at selector 1 and the move-from form ``MFC1`` all hang the
MSP (``common-directions``, ``held-words``). Three details differ
between sources. Table 6 gives ``MSP_SW_INT`` as ``CFC1`` selector 23,
while the register's own text says ``CTC1`` selector 31
(:src:`099-0123-003 p. 41, 47`); the model uses selector 23. The
overview says channel 2 descriptors use ``CTC1`` and ``CFC1``
(:src:`099-0123-003 p. 118`), where Table 7 gives ``CTC3`` and ``CFC3``;
the model follows Table 7. Table 7 prints selector 11 twice for channel 2,
at ``0x1150`` and ``0x1158`` (:src:`099-0123-003 p. 43`); the model uses 10
for the first. Each of these three model choices is an *approximation*.
Any other coprocessor operation or register is a refusal.

A taken branch or jump costs no extra cycle, and an untaken branch costs
one to refetch the straight-line stream
(:src:`099-0123-003 p. 125-126`), *established*. The instruction after a
branch, its delay slot, runs whether or not the branch is taken
(:src:`099-0123-003 p. 117, 131`), *established*. ``branch-penalty`` and
``branches`` pin both. A load, ``MFCz`` or ``CFCz`` result is not ready for
the next two instructions. A dependent instruction waits two cycles, an
independent instruction between them absorbs one, and two absorb both
(:src:`099-0123-003 p. 127`), *established*; ``load-interlocks`` pins this.
The hardware compares the load's destination with the ``rs`` field of
every scalar instruction and with the ``rt`` field of every one except
``LWC2``, ``SWC2`` and the immediate class (Table 70,
:src:`099-0123-003 p. 127`), *established*, so it can stall when no real
dependency exists. The table never says which opcodes the immediate class
holds. The model takes opcodes 8 to 15, *inferred* (``interlock-classes``,
``immediate-false-dependency``).

On both processors every register result is visible to the next
instruction, in a delay slot too; the chip forwards or interlocks, which
changes only timing. The specification tells the programmer not to use in
a delay slot a result of the two instructions before it
(:src:`099-0123-003 p. 131`), but the shipped programs do and need the new
value
(:re:`crime devices/vice/microcode.md#reading-a-result-soon-after-it-is-produced
@38e7274968d6; inferred; software`; ``early-reads``, ``bsp/early-reads``).
The programs never or hardly do the following, so what the chip does is
*unknown* and the model gives the new value: a BSP ``getBits`` or
``probeBits`` result read by the next instruction, an MSP load result used
as the next scalar load's address, and ``MFC2`` straight after the vector
computation it reads.

Vector loads are the exception. A vector computation in the instruction
after one can read the register's old value, which the one-channel and
general convolution programs need, while a store there, and the
computation in the ``L2RGBA`` programs, need the new one
(:re:`crime devices/vice/microcode.md#vector-loads-read-early
@99e02168b212; software expectation; software`). The chip issues one scalar
and one vector instruction as a pair (:src:`099-0123-003 p. 117`). The model
pairs adjacent instructions in program order, a vector computation with
anything else, and gives a computation the old value when it pairs with the
load before it. A delay slot pairs with nothing, a branch with nothing
after it, a stalled instruction starts a new pair, and ``VSAW`` pairs with
nothing. That rule is an *approximation*: it is the pairing found to give
every adjacent load and computation in the shipped programs the value their
results need (``vector-load-pairs``). That ``VSAW`` issues alone rests on
three programs
(:re:`crime devices/vice/microcode.md#vector-loads-read-early @99caab6be56a; inferred; software`).
Only the register an ``LTV`` names, not the other seven, is read old.

The two instructions of a pair take one MSP cycle between them, and a load's
value is ready two cycles after the load's own, however many instructions
those cycles hold (``pair-cycles``). That the chip issues pairs is
*established* (:src:`099-0123-003 p. 117`); which instructions it pairs is
*unknown*, so the cycle count is an *approximation* by the rule above. In
particular the model pairs a computation with an instruction that reads or
stores its result, and charges nothing for that.

.. _sgi-vice-gl-differences:

Six OpenGL image tests still differ from the software paths in IRIX, all
through SGI's own library and programs
(:re:`crime devices/vice/microcode.md#three-more-results-from-sgis-filter-chains @1c02f2d624f9; inferred; software`).

Exceptions are imprecise: the MSP stops issuing, completes what is in
flight, then halts and latches ``VICE_INT`` bit 3
(:src:`099-0123-003 p. 27`), *established*. The model sets these codes in
``MSP_CAUSE`` bits 6:2, with the branch-delay flag in bit 31, and the
matching bit in ``MSP_ExcpFlag`` (:src:`099-0123-003 p. 27-29, 51-52`):

.. list-table::
   :header-rows: 1

   * - Code
     - Name
     - Model raises it for
   * - 0, 1
     - Load and store address error
     - An address outside ``0x8000`` to ``0x97ff`` or a misaligned one.
       ``MSP_BadAddr`` keeps the address.
   * - 2
     - Breakpoint
     - ``BREAK`` with any code field (``ri-break-payload``). The
       model ignores the code, an *approximation* because the
       specification does not describe it.
   * - 3
     - Watchpoint
     - A load or store whose address, ignoring the low 3 bits, equals a
       nonzero ``MSP_WatchPoint``. The access completes.
   * - 4
     - Scalar reserved instruction
     - An undefined opcode or SPECIAL function.
   * - 5
     - Vector reserved instruction
     - A vector function code no page places (46 to 49, 54 to 63), our
       choice (``vector-reserved``).
   * - 6
     - Contention
     - A load or store to a bank not granted in ``MSP_D_RAM``. A load
       reads zero and a store is dropped.
   * - 7
     - Instruction fetch error
     - A PC outside ``0x2000`` to ``0x2ffc``. ``MSP_BadAddr`` is not
       updated.

When several exceptions fire at once the model reports the highest by the
specification's priority order (fetch, breakpoint, scalar and vector
reserved, contention, load, store, watchpoint). The cause and EPC
registers are updated only while every flag is clear
(:src:`099-0123-003 p. 29`), *established*.

EPC is the instruction that was the direct cause of the exception
(:src:`099-0123-003 p. 50`), *established*, and the branch-delay flag, bit
31 of ``MSP_CAUSE``, says the exception was taken in a delay slot
(:src:`099-0123-003 p. 51`), *established*. The specification does not say
what EPC holds then. The model reports the delay-slot instruction's own
address with the flag set (``delay-fault``), an *approximation*. For a
fetch exception the specification says EPC points to the instruction that
causes it (:src:`099-0123-003 p. 29`), so the failed fetch address is
*inferred*, and the model reports it (``fetch-pc``).

``MSP_BadAddr`` changes only when an address error wins the priority
order. When a breakpoint and a load fault arise together, the flags show
both, EPC and cause describe the breakpoint, and ``MSP_BadAddr`` keeps its
old value (``simultaneous-faults``). The specification gives the register
the address of the load or store that caused the exception
(:src:`099-0123-003 p. 27`), *established*, and says nothing about this
case, *unknown*. The model's rule is an *approximation*.

``MSP_ExcpFlag`` is read/write and software clears it explicitly
(:src:`099-0123-003 p. 52`), *established*. That it is not
write-one-to-clear is *inferred*. In the model writing a one sets a bit and
writing zero clears it, events keep setting flags while the capture
registers are frozen, clearing the ``VICE_INT`` bit does not touch the
flags, and clearing every flag re-arms capture for the next exception
(``capture-rearming``). The specification does not describe the last
three, so they are an *approximation*.

A load that faults on an address error, or on a bank the MSP was denied,
writes zero to its register. A store that faults writes nothing
(``address-faults``, ``contention-watch``). For a denied bank the
specification says the load reads unknown data and the store does not
write (:src:`099-0123-003 p. 48`), *established*, so only the zero is the
model's choice. For an address error the specification says a load returns
undefined data and a store writes undefined data
(:src:`099-0123-003 p. 27`), *established*. The model's zero and its
missing store are each an *approximation*.

The model sets ``VICE_INT`` bit 3 when the MSP halts after an exception.
A MSP that halts on request does not.

Vector transfers
----------------

The vector encodings are recovered from shipped programs
(:re:`crime devices/vice/microcode.md#vector-loads-and-stores @59c88a6f04f5;
inferred; software`). The model has 32 registers of 16 bytes, as many as
the five-bit register fields reach, *inferred*, with byte 0 the first
byte of element 0. The offset is the
unsigned field, 0 to 127, scaled by the size
(:re:`crime devices/vice/microcode.md#the-offset-field @1742c863aa58; software expectation; software`; ``vector-offset``). An address that leaves the
base register's 2 KB bank is logged: no shipped program does that, and
what the chip does there is *unknown*. ``MTC2``,
``MFC2``, ``CTC2`` and ``CFC2`` move a halfword or the control registers
``VCC``, ``VCO`` and ``VCE``; ``MFC2`` sign-extends.

The byte, half, word, double and quad loads and stores copy bytes from the
element offset on (``vector-transfers``). The packed types move one lane at
a time: ``LPV`` and ``SPV`` the high byte, ``LUV`` and ``SUV`` bits 14:7,
``LXV`` sign-extended and ``SXV``, ``LZV`` and ``SZV`` the low byte,
``LHV`` and ``SHV`` every other byte, ``LFV`` and ``SFV`` every fourth and
``LAV`` and ``SAV`` alternate halfwords. Stores do not clamp
(``vector-lanes``).

Store type 15 is a quadword store with the two bytes of each halfword
swapped, an *approximation* (``vector-lanes``, ``vector-page-offsets``).
The specification prints no such type. Only OpenGL's ``vcopy.mex`` and
``vrgb.mex`` use it, and they need a lane ``0x00p0``, with p from 0 to 15,
stored as ``0xp000``
(:re:`crime devices/vice/microcode.md#store-type-15
@153e9b79206a; software expectation; software`). A shift left by 8 would
serve them equally well; what the chip does with any other lane is
*unknown*.

``LQV`` at an unaligned address loads the bytes up to the next quadword
boundary, and ``LRV`` loads the bytes of the quadword below its address
into the end of the register, so that the pair loads an unaligned
quadword. ``LTV`` puts halfword *k* = (element/2 + *i*) mod 8 of the line
into lane *i* of register ``vt`` + *k*, and ``SWV`` stores one register
rotated left by the element (``vector-blocks``). The specification
describes ``SWV`` and ``LRV`` otherwise (:src:`099-0123-003 p. 149`), so
these rules are an *approximation*.

``STV`` takes halfword *i* of the line from lane *i* of register
``b`` + (element/2 + *i*) mod 8, where ``b`` is ``vt`` rounded down to a
multiple of 8; ``LTV`` uses the same group. It is the reading under which
the shipped encoder's and DV programs' ``STV`` and ``LTV`` transpose a block
between two transform passes
(:re:`crime devices/vice/microcode.md#ltv-and-stv @b2443596d2d4; inferred;
software`; ``vector-transpose``). The programs build only line starts, so
taking an unaligned address as its line's start, with a log line, is an
*approximation*.

A transfer of up to 8 bytes moves in one access from any address, across a
quadword boundary too, and ``SQV`` at an unaligned address stores the bytes
up to the boundary
(:re:`crime devices/vice/microcode.md#vector-loads-and-stores
@b0f276656387; established; spec page`; ``vector-unaligned``).

An address outside the data banks raises the address error and leaves the
register or memory as it was. The model hangs the MSP on any other
unaligned address and on a transfer that runs past byte 15. It hangs only
once no older instruction can still raise an exception
(``vector-faults``).

.. _sgi-vice-vector:

Vector arithmetic
-----------------

Each lane has a 48-bit accumulator, and a byte operation uses two 18-bit
accumulators per lane
(:re:`crime devices/vice/microcode.md#accumulator @59c88a6f04f5;
established; spec page`). Element 2 and 3 select lane 0 or 1 of each pair,
4 to 7 a lane of each group of four and 8 to 15 one lane for all. The
arithmetic, rounding and clamping of each operation follow the page
(:re:`crime devices/vice/microcode.md#arithmetic-of-each-operation
@59c88a6f04f5; established; spec page`): clamping applies to ``vd`` only,
``VMULF`` rounds at bit 15, ``VADD``, ``VSUB``, ``VSUT``, ``VACC`` and ``VSUC``
take the carries in ``VCO`` and clear it, and the compares set ``VCC``.
``VMULQ`` and ``VMACQ`` write a 12-bit value times 16, and the flag bit of
lane *i* is bit 7 - *i*, both *inferred* from the programs. ``VMULQ`` adds 31
to a negative product in the accumulator, where ``VMACQ`` reads it
(:re:`crime devices/vice/microcode.md#multiply-forms-as-the-programs-use-them
@d5db1809a80b; inferred; software`; ``vector-compute``). ``VMACF``
adds no rounding term of its own, an *approximation*: the chip's term is
*unknown*
(:re:`crime devices/vice/microcode.md#multiply-forms-as-the-programs-use-them
@7abaafcb5e16; unknown; software`; ``alu-forms``). A term for each
accumulation biased the forward DCT's low frequencies against the software
encoder's.
The function codes are *inferred* from
shipped programs and the order of the specification's lists
(:re:`crime devices/vice/microcode.md#arithmetic-of-each-operation
@59c88a6f04f5; inferred; software`). Each choice below is an
*approximation*, logged once for each MSP start:

- ``VSUM`` clears the other seven lanes;
- a byte add or subtract with an element of 8 or more, which no shipped
  program uses (:re:`crime devices/vice/microcode.md#accumulator
  @d5db1809a80b; software expectation; software`), is refused
  (``held-words``);
- element selector 1 selects nothing, and a ``VSAW`` or ``VSUM`` third
  above 2 is the low one;
- the byte accumulators are kept apart from the 48-bit one, and byte
  operands are unsigned;
- an ``ACC[15:0]`` result that overflows clamps to ``0x8000`` or
  ``0x7fff``;
- ``VABS`` of a zero ``vs`` lane gives zero;
- the clips: ``VCL``, ``VCH`` and ``VCR`` set ``VCC``'s low byte where the
  signs of the operands differ and the high byte where ``vs`` was out of
  range, ``VCR``'s lower bound is ``~vt`` and the others' ``-vt``, ``VCH``
  also records ``VCO`` and ``VCE``, and ``VCL`` does not read them, so a
  double-precision clip is not modelled;
- a double-precision compare follows the related RSP vector unit;
- ``VMUDN`` reads ``vt`` as unsigned;
- accumulator contents no page states: a halfword operation other than
  ``VADD`` and ``VACC``, whose places the programs settle, leaves its result
  at bits 31:16, a logical operation in bits 15:0, and compares and carries
  leave it alone;
- a function code no page places (46 to 49, 54 to 63) raises the vector
  reserved instruction exception. No shipped program uses one.

A repeated vector load, as revision B's programs make, runs as two loads.
``vector-compute`` pins the rules against their nearest wrong neighbours,
except ``VCH`` and the ``SBV``, ``SRV``, ``SHV``, ``SFV`` and ``SAV`` stores.

The multiply rules the shipped programs depend on are ``VMULF`` rounding,
signed clamping with headroom in the accumulator, ``VMUDH`` and ``VMADH``
placing the product at bits 31:16, and ``VADD`` and ``VACC`` sharing that
place with ``VMACF``
(:re:`crime devices/vice/microcode.md#multiply-forms-as-the-programs-use-them
@7abaafcb5e16; inferred; software`).

.. _sgi-vice-bsp:

BSP
===

The BSP executes the four 16-bit instruction formats from its
instruction RAM at ``0x4000``
(:re:`crime devices/vice/vice.md#bitstream-processor-instruction-set
@59c88a6f04f5; established; spec page`), with the bit positions of the
shipped programs
(:re:`crime devices/vice/microcode.md#bitstream-processor-instruction-fields
@59c88a6f04f5; inferred; software`): loads, stores and immediates against ``rPage``,
compares and branches with one delay slot, three-register arithmetic, and
the stream instructions (`Lookups and parses`_). Conditions 4 to 6 test EXT0 to
EXT2. Condition 6, EXT2, tests ``BSP_CTL_STAT`` bit 9
(:re:`crime devices/vice/microcode.md#ext-conditions @2a9efea3ca1c;
software expectation; software`; ``bsp/conditions``). EXT1 as bit 10 and EXT0
as bit 11 continue that order; no shipped program tests either
(:re:`crime devices/vice/microcode.md#ext-conditions @2a9efea3ca1c; inferred;
software`). It runs while ``BSP_HALT_RESET``
leaves it neither reset nor halted, one instruction for each MSP cycle
budget, an *approximation*. ``BREAK`` sets cause bit 2, records its
address, halts and raises the BSP exception interrupt. A misaligned load or
store does the same with cause bit 0 or 1, and a program counter past the
2 KB of instruction RAM with cause bit 5 (``bsp-faults``). Exceptions do
not vector into the program.

Loads and stores reach the data banks, the FIFO buffers and, as a halfword
at its slot address, a register below ``0x200`` or a DMA descriptor. Any
other load reads zero and any other store, including one to a read-only
register, is dropped and logged. The shipped programs use registers at
their slot addresses and data RAM
(:re:`crime devices/vice/microcode.md#bitstream-processor-instruction-fields
@59c88a6f04f5; inferred; software`); the rest of this is an
*approximation*.

``ADDI`` takes an unsigned immediate, *established* (``bsp-addi``): the DV
decoders step a block pointer with an ``ADDI`` of ``0x80`` and their MSP
programs read the blocks upward. ``CMPI``'s immediate is zero-extended,
*established* (``bsp-compare``): the MPEG decoders take a start code below
``0xb0`` as a slice
(:re:`crime devices/vice/bsp.md#cmpi-and-ordering @7a48da8a0242; software expectation;
software`). The model compares the register's low byte, as the specification
says, and orders ``lt`` and ``ge`` unsigned. Whether the chip orders them as
signed or unsigned is *unknown* and no shipped program is seen to depend on
it, so this is an *approximation*. ``ANDI`` sets the
flags and writes no register, *established* (``bsp-compare``): the MPEG-1
decoder counts macroblocks in ``r5``, tests its parity with ``ANDI`` and then
compares the whole count with the picture's
(:re:`crime devices/vice/bsp.md#andi-writes-no-register @7a48da8a0242;
software expectation; software`).

``generic_lookup_pack`` emits the entry at ``16 * root_tbl_ptr``, end of
block, whatever ``rT`` holds, an *approximation* (``bsp-end-of-block``): how
``rT`` enters the index is *unknown*. ``cjpeg.bex`` passes 1 on its Cb blocks,
where end of block is wanted
(:re:`crime devices/vice/microcode.md#encode-table @7a48da8a0242; unknown;
software`). A program that wanted another entry would get end of block.

``LDI`` writes
one byte with no extension, *established*
(:re:`crime devices/vice/bsp.md#eight-bit-immediates @7adbbc910994;
software expectation; software`).

``NEG`` does not take its operand from ``rS``, unlike the shifts and the
copies, *established* (``bsp-alu``): the DV escape handler takes a sign bit
into ``r0`` and an amplitude into ``r1`` and runs ``0x6c41``, ``rS`` 0, when
the sign is set. The model reads ``rT``; every shipped ``NEG`` has ``rD``
equal to ``rT``, so no program tells those two apart
(:re:`crime devices/vice/bsp.md#neg-and-abs @84291ec8aa51; software expectation;
software`). ``ARSHIFT``, ``XLATE`` and ``COPYTO`` take ``rS``, as does
``LSHIFT``'s value, with its count in ``rT``, and ``COPYFROM``'s ``rS`` field
names the alternate register, all *inferred* from the programs' words. No
program uses ``ABS``; that it reads ``rT`` is *inferred* from ``NEG``.

The pages do not settle these, so each is our choice, an *approximation*:
``MULT`` is signed; ``ANDI`` zero-extends its immediate, and whether the
chip does is *unknown*, as is the sign of a load or store offset of ``0x80``
or more, which no program uses; ``ADD``,
``SUB``, ``CMP``, ``ABS``, ``NEG``, the logical operations, the shifts,
``CMPI``, ``ANDI`` and ``ADDI`` set flags and ``MULT``, loads and copies do
not; ``byte_align`` skips input to the next byte (it pads output with the top
bits of ``cmp_h``); and ``load_code_pack`` of an invalid entry appends no
code. A transfer's
completion cause latches only when the channel's interrupt enable bit is
set.

Bits come from the input FIFO, which DMA channel descriptors at address
``0x7800`` fill, and leave through the output FIFO, which descriptors at
``0x7000`` drain
(:re:`crime devices/vice/vice.md#dma-channels @59c88a6f04f5; inferred;
software`). The input FIFO holds 16 words, the parser's window 64 bits
refilled 32 at a time, and the encode side writes through a buffer of four
halfwords that drains only when full (``BSP_CTL_STAT`` bit 8 reports it
empty)
(:re:`crime devices/vice/vice.md#conflicts-and-open-points @b0f276656387;
established; spec page`). The output FIFO is taken to be 64 bytes,
*inferred*. An instruction waits, taking no time, while its FIFO has too
little data or room. ``DMA_CTL`` bit 9, flush, ends an output transfer once
the FIFO has drained (``bsp-stream``, ``flush-drain``).

Lookups and parses
------------------

Decode tables are 16-entry nodes of the table RAM, walked four bits at a
time from node ``root_tbl_ptr``
(:re:`crime devices/vice/microcode.md#bitstream-processor-table-formats
@b0f276656387; inferred; software`). On them the model runs
``generic_leaf_parse``, the run level parses of MPEG and the run size parse
of JPEG, with their stop, escape (``0x010``, left by ``RESUME``) and invalid
code (``0x00c``) exits
(:re:`crime devices/vice/microcode.md#bitstream-processor-lookups-and-parses
@b0f276656387; inferred; software`). It also runs ``getBits``,
``probeBits``, ``ShiftStream``, ``code_search``, ``XLATE``,
``pack_bitstream``, ``byte_align``, ``generic_lookup_pack`` and
``load_code_pack``, whose encode table entries are on the same page
(``bsp-jpeg``, ``bsp-mpeg``, ``bsp-lookups``, ``bsp-encode``).

``XLATE`` and the parses place a coefficient column-major: horizontal
frequency u and vertical v is index 8u + v, so zigzag position 1 is index
8. The alternate scan is the MPEG-2 one with u and v exchanged, *inferred*
(:re:`crime devices/vice/microcode.md#coefficient-block-order @e2eeea633485; software expectation; software`; ``bsp-jpeg``, ``bsp-lookups``).

An MPEG run-level leaf holds the run in bits 4:0 and the level in bits 10:5
(:re:`crime devices/vice/microcode.md#bitstream-processor-table-formats
@2a9efea3ca1c; software expectation; software`; ``bsp-mpeg``).

These are our choices where the pages are silent, each an *approximation*:

- a walk that finds no leaf in 32 bits is an invalid code;
- an invalid code sets cause bit 6, consumes the code and raises no
  interrupt;
- a run past position 63 ends the parse with nothing stored;
- a JPEG symbol of size zero with a run other than 15 ends the parse, stop
  leaf or not;
- a JPEG size above 16 is an invalid code;
- the encode side counts at most 63 zeros into a run;
- ``RESUME`` has no delay slot;
- ``code_search`` with ``p`` set, and the JPEG parse, turn on the swallowing
  of the zero byte after ``0xff`` until the next ``code_search`` or reset,
  and ``code_search`` never raises its code-not-found interrupt.

``load_code_pack_H261`` is not modelled: no shipped program uses it. The BSP
logs the name and address once, stops there, and stays busy until
``BSP_HALT_RESET`` resets it; the machine runs on (``bsp-refused``).

.. list-table::
   :header-rows: 1

   * - Offset
     - Name
     - Reset
     - Writable bits
   * - ``0x078``
     - BSP_RPAGE
     - 0
     - 15:0
   * - ``0x110``
     - BSP_CTL_STAT
     - ``0x1c5``
     - 11:9 and 7:1
   * - ``0x118``
     - BSP_WatchPoint
     - 0
     - 15:1
   * - ``0x120``, ``0x128``
     - BSP_IN_COUNT, BSP_OUT_COUNT
     - 0
     - none
   * - ``0x140``
     - BSP_PC
     - 0
     - 15:0
   * - ``0x148``, ``0x158``
     - BSP_EPC, BSP_CAUSE
     - 0
     - none
   * - ``0x150``
     - BSP_HALT_RESET
     - 2
     - 1:0
   * - ``0x168``
     - BSP_FIFO_CTL_STAT
     - 1
     - 4:2
   * - ``0x170``, ``0x178``
     - BSP_AVALID_BITS, BSP_FVALID_BITS
     - 0
     - none: they report the pipeline

The bit positions are from the field descriptions on the RE page
(:re:`crime devices/vice/vice.md#bitstream-processor-and-mailboxes
@c351165918d1; established; spec page`). The specification contradicts
itself on reset values; the model takes its register text and tables rather
than its register map, and resets ``BSP_CTL_STAT`` to ``0x1c4`` (read as
``0x1c5`` with the empty pipeline), an *approximation*
(:re:`crime devices/vice/vice.md#conflicts-and-open-points @59c88a6f04f5;
unknown; spec page`). ``BSP_HALT_RESET`` bit 0 is reset, bit 1 halt and
bit 2 halt acknowledge
(:re:`crime devices/vice/vice.md#bitstream-processor-and-mailboxes
@c351165918d1; software expectation; software`); that reset and halt are
active high is *inferred*. Clearing ``BSP_CTL_STAT`` bit 2 from one empties
the buffer's valid-bit count, *established*; the model clears the bit
window, an *approximation*.

After that pulse, or ``BSP_HALT_RESET``, the first 32 bits the BSP reads are
not stream data, which is *inferred* (``bsp-window``): the shipped JPEG
decoder pulses the bit and then discards two 16-bit reads, and the DV
decoders discard two reads after the driver's resets, the next being the
first halfword of their input
(:re:`crime devices/vice/bsp.md#the-input-window-after-a-reset
@7adbbc910994; inferred; software`). The model supplies zeros, a choice, at
the first read, so ``BSP_AVALID_BITS`` still reads 0 until then. What the
window really holds is *unknown*, and so is which of the two resets empties
it: the driver gives both before every job.

The encode side holds the last four packed halfwords in a stage: they reach
neither the write buffer nor ``BSP_OUT_COUNT`` until more push them out,
and clearing ``BSP_CTL_STAT`` bit 2 empties the stage and drops any partial
halfword. A flush drains the write buffer and then the stage, without
counting them, an *approximation*. The shipped JPEG encoder
pushes its data out with ones, pulses bit 2, pads by ``BSP_OUT_COUNT`` and
packs four zero halfwords after the end marker; the size it returns then
ends at the marker, which IRIX requires to decode the result
(:re:`crime devices/vice/microcode.md#padding-before-the-end-marker
@f1c8e538c099; inferred; software`; ``bsp/encode-ending``). This is one
rule that fits the program; how the chip keeps the zeros uncounted is
*unknown*. ``BSP_IN_COUNT`` counts words taken in, buffered ones included.

Each mailbox holds a 15-bit message and a signal in bit 15. A write sets
the signal and a read of the mailbox clears it; the host's shadow at
``0x028`` or ``0x030`` reads without clearing
(:src:`099-0123-003 p. 56-58`), *established*. The host writes the output
box and the MSP writes the input box, through ``CTC1`` selector 30; host
writes to the input box are ignored, following the register map's
read-only mark where the register's own text differs, an
*approximation*. ``mailboxes`` in both test programs pins this.

.. _sgi-vice-counter:

Counter
-------

``VICEMSP_COUNT`` counts ticks of ``msp-clock-hz`` from the last reset as
a 32-bit value. The specification makes it writable for diagnostics
(:src:`099-0123-003 p. 53`), *established*. The model refuses writes.

.. _sgi-vice-migration:

Migration
=========

The device migrates as ``sgi-vice`` version 3 and loads no older stream.
The stream carries the
registers, the causes still waiting for a transfer, the translation buffer,
both channels with their staged bytes,
the MSP's scalar and vector registers and pipeline stages, the BSP's
registers, pipeline and FIFOs, the pending timer and both
clocks, and each local memory. It requires the same ``part-id`` and clock
properties on both sides. On load the model shifts its stored times by the
difference between the two virtual clocks, rejects a stream whose channel
state is inconsistent and re-evaluates the interrupt line. Migration works
only between identical builds. The MSP part is the subsection
``sgi-vice-msp``.

.. _sgi-vice-limits:

Model limits
============

- **Refusals.** When the model meets an access or state it does not
  implement, it logs ``LOG_UNIMP`` as ``sgi-vice: unsupported <reason> at
  <address>``. A host access of this kind reads zero or is ignored, with no
  bus error. A DMA channel that meets one stays active without moving more
  data until a channel reset, and an MSP that meets one stays running until
  an MSP reset. The other engines carry on and so does the machine. This
  stands in for behaviour no source gives, an *approximation*.
- **Registers and ports that are not implemented**: ``0x010`` to
  ``0x020``, ``0x038``, ``0x130``, ``0x138``, ``0x1b0``, ``0x1200`` to
  ``0x1fff`` and the unassigned ranges from ``0xe018`` on that are not
  memory. Reads from ``0x200`` to ``0xfff`` return zero. Writes there are
  discarded.
- **FLUSH_BUF on a memory descriptor** does nothing. The specification has
  it empty the SysAD buffer and report completion; the model has no such
  buffer, and no shipped program is known to use it.
- **BSP**: the H.261 pack load stops the BSP. Only the escape and invalid
  code exits vector into the program; other exceptions halt it (`BSP`_).
- **MSP vector unit**: the choices in `Vector arithmetic`_.
- **MSP scalar details**: a start at ``0x2ffc``, where the second word of
  the fetch pair lies outside the instruction RAM, hangs the MSP
  (``held-data-cases``). The specification checks the fetch range on bits
  15:3 only and does not say what the pair does there
  (:src:`099-0123-003 p. 29`), *unknown*. ``ADD``, ``ADDI`` and ``SUB``
  wrap on signed overflow. The hardware's behaviour is *unknown*
  (:re:`crime devices/vice/microcode.md#signed-overflow @ff968881d553;
  unknown; software`), and the JPEG decoder's counter arithmetic can
  overflow, so this is an *approximation* (``overflow-wraps``). The MSP also
  hangs on noncanonical encodings, on a branch whose target cannot be fetched, on
  a branch or ``BREAK`` in a delay slot, and on the other cases in the
  qtest.
- **MSP halfwords**: ``LH``, ``LHU`` and ``SH`` take any even address, as
  in MIPS. The specification asks for halfwords on a word boundary
  (:src:`099-0123-003 p. 27`), but shipped microcode stores to ``0x8002``
  and reads it back with ``LQV``, *established*
  (:re:`crime devices/vice/microcode.md#halfword-access-at-addresses-2-mod-4 @ff968881d553; software expectation; software`; ``halfwords``).
- **JPEG decode to RGB** differs from the software decoder because the
  shipped ``djpeg.mex`` loads ``v31`` twice and never reloads ``v30``, so
  chroma columns 2 and 6 are dequantised with luma values, *inferred* from the
  program. The model runs it as written.
- **DMA**: a field-mode descriptor hangs its channel. Codes 4 and 5 are
  never reported.
- **System side**: no SysAD protocol, no CRIME transaction, no system-bus
  error interrupt (bit 6), no multi-chip ID decoding.
- **Timing**: the rates in `Transfer steps`_ and the MSP's cycle counts
  are each an *approximation*. The specification's pipeline description and the
  qtests agree on what happens, not on how many nanoseconds it takes.
- **Speed**: several times slower than the chip, so a job on a loaded host
  can pass IRIX's one-second limit (:ref:`measured speeds <sgi-vice-performance>`).

.. _sgi-vice-tests:

Tests
=====

``tests/qtest/sgi-vice-test.c`` runs ``-M none`` with the device mapped
at ``0x17000000`` and a ``memory-transaction-test`` device to observe
refused accesses. Some cases add the ``sgi-dma-word-test`` fixture. It
covers:

- identity, read-only registers, the padding rules and the partial-write
  rules (``identity``, ``read-only``, ``padding``, ``padding-pending``);
- the memory map, the write units, the gaps and the table masking
  (``memories``, ``ram-views``);
- the interrupt block, the software strobes and the output pin
  (``interrupts``, ``completion-enable``);
- DMA in both directions, chaining, wrap, skip, stride, fill and the
  address bounds (``transfer``, ``chain``, ``stride``, ``skip-progress``,
  ``fill-progress``, ``address-bounds``, ``local-dma``);
- translation, the linear and tiled indices, permission changes and
  bypass (``translation``, ``translation-indices``,
  ``permission-changes``);
- STOP, reset durations at three clocks, peer reset and recovery
  (``boundaries``, ``reset-duration``, ``other-clocks``,
  ``reset-restart``, ``peer-reset``);
- the Y/C split modes and the BSP's program and FIFOs (``split``,
  ``bsp-registers``, ``bsp-stream``, ``bsp-branch``, ``bsp-refused``,
  ``bsp-reach``, ``bsp-faults``, ``bsp-wait``, ``bsp-alu``, ``bsp-coding``,
  ``bsp-copyto``, ``bsp-migration``, ``long-descriptor``), and its parses
  and encode side (``bsp-jpeg``, ``bsp-parse-resume``, ``bsp-mpeg``,
  ``bsp-lookups``, ``bsp-encode``);
- refusals, late faults and held descriptors (``unsupported``,
  ``late-fault``, ``held-descriptors``, ``descriptor-edits``);
- the counter, concurrent channels and the typed-unit and odd-address
  cases (``counter``, ``concurrent``, ``typed-*``, ``odd-*``,
  ``msp-system-alignment``);
- migration at several points (``migration``, ``typed-migration``,
  ``typed-write-migration``).

``tests/qtest/sgi-vice-msp-test.c`` covers the scalar unit with assembled
programs: arithmetic, ALU forms, registers, branches and jumps with delay
slots, load interlocks, local memory, address, contention and watchpoint
exceptions, imprecise drain and priority, the fetch PC, reserved
and breakpoint instructions, coprocessor moves, reset and halt, branch
penalties, DMA and MSP bank contention, and migration with the pipeline
full, waiting on a target or between slices. It also pins the
refused word forms (``held-words``, ``held-data-cases``), faults ahead of
a vector word (``vector-faults``), the vector operations
(``vector-compute``) and the packed transfers (``vector-lanes``).

``/mips64/o2/vice`` in ``tests/qtest/sgi-o2-test.c`` covers the machine
wiring: the ID word, IRIX's presence probe through CRIME and a transfer
through the RAM window. ``/mips64/o2/vice-busy`` runs a looping program
and a looping descriptor ring beside a transfer.

Both tests run only when ``CONFIG_SGI_VICE`` is set in the device
configuration, which the qtest fixture build selects.
