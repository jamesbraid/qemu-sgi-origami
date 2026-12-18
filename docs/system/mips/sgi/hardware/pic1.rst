.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-pic1:

=================================
PIC1: memory and bus controller
=================================

Used in :ref:`sgi-ip12`: the R3000 Indigo (``indigo`` with ``-cpu R3000A``). The R4000 Indigo
uses the MC instead (:doc:`mc`).

.. seealso::

   Platform pages: :ref:`sgi-ip12`. Related parts: :doc:`mc`, the R4000
   board's controller, :doc:`int2`, which takes the processor's other
   interrupt inputs, and :doc:`r3000`, the processor.

The PIC1 is the one chip between the R3000, the main-memory banks and the GIO
bus on the first-generation Indigo CPU board and on the Personal IRIS 4D/30
and 4D/35 board that shares its design. It takes the place of the R4000
Indigo's MC (:doc:`mc`): it decodes memory, sizes banks, checks parity,
arbitrates the GIO bus, runs a graphics DMA channel and raises the bus-error
interrupt. It is not the Altix PCI bridge (:doc:`pic`). QEMU models it as
``sgi-pic1``, a Rust sysbus device in ``rust/hw/misc/sgi-pic1``. Facts are rated
as described in :ref:`sgi-ratings`.

.. _sgi-pic1-sources:

Sources
=======

No PIC1 specification is held, and nothing was measured on a board. The
register map and its meaning come from the reverse-engineering notes read at
commit ``a1ba8d285dd83eee8f0959f08eed0fbd30ef4331`` of the chips
repository, ``devices/pic1`` (the page and the register file
``registers.toml``) and
``platforms/ip12``. The graphics DMA (:ref:`sgi-pic1-gdma`) follows a later
reading, at commit ``1d577dac`` of the chips repository (``devices/pic1`` and
``platforms/ip12``) and commit ``d7a6775`` of the newport repository
(``platforms/lg1``, the section on the R3000 Indigo). The start state follows
the notes' page on reset values, ``devices/pic1/reset-values.md`` at chips
commit ``427ee50cccad``. The notes read the
board's published schematic, the public NetBSD ``sgimips`` driver, and the
software the board ran: the IRIX 5.3 kernel, its field diagnostic and the
:term:`PROM`. The model takes the register offsets and field positions from the
notes' generated definitions (``rust/hw/misc/sgi-pic1/src/regs.rs``), with
their descriptive text left out.
The grades in that file's comments are the notes' own, so its *established*
reads as *software expectation* here.

- The stock PROM 4.0.1 Rev C, :src:`ip12-prom-4.0.1c`, as a *software
  expectation*: the order and values of its stores to the chip and what it
  expects to read back. The notes' grade *established* from a shipped binary
  or header is a *software expectation* here, since neither measures the
  hardware.
- NetBSD ``sys/arch/sgimips/dev/picreg.h``, :src:`netbsd
  sys/arch/sgimips/dev/picreg.h`, for register and bit names and the
  board's quirks.
- The GIO bus specification, release 1.1, chapter 2, for the two slot
  configuration registers (not registered here).

.. _sgi-pic1-identity:

Identity and placement
======================

The register page is at physical ``0x1fa00000``, where the R4000 board has the
MC (*software expectation*: the PROM, the kernel and the diagnostic use
``0xbfa0xxxx``). The registers lie in the first ``0xb0000`` bytes. Every
register is a 32-bit word, and a big-endian processor addresses its byte
lanes as the lanes of a big-endian word (*software expectation*: the PROM
stores ``0xf`` to ``dabr`` and requires the byte at the register's own
address to read zero). The model answers byte, half-word and word accesses and
merges a narrow store into the word.

An access to an offset in that page that no register uses is *unknown*: the
model reads zero, drops a write and logs it. The device logs 32 lines in its
life, then one more saying that it will log no more (*approximation*).

.. _sgi-pic1-registers:

Register map
============

Offsets are from the base. No reset value is established or inferred for any
register (*software expectation*: no PROM or kernel path reads a writable PIC1
register and uses the value before writing it, :ref:`sgi-pic1-start`), so every
reset value is *unknown*. The model's choice is given where it has one and is
an *approximation*.

.. list-table::
   :header-rows: 1

   * - Offset
     - Name
     - Reset
     - Access
     - What
   * - ``0x00000``
     - ``cpuctrl``
     - not specified; model 0
     - read/write
     - Board control, sixteen bits: refresh, endianness, block refill,
       graphics DMA interrupt and sync enables, two refresh-rate bits, the
       GR2 mode bit, the VME reset, parity check on reads (bit 10), slave
       access (bit 11), the VME arbiter, write bad parity, the watchdog and
       the graphics reset (bit 15, active low). The model stores all sixteen
       bits (*software expectation*). The PROM sets the GR2 mode bit (bit 8) when
       INT2 local 1 bit 1 reads zero; what it does is *unknown*, and the model
       only keeps it.
   * - ``0x00004``
     - ``mode``
     - not specified; model 0
     - read
     - The reset-configuration straps of the processor's cache and bus
       options. A write is refused and logged (*software expectation*). The
       model has no straps, so it reads zero (*approximation*). The PROM
       prints the data cache's refill width from it, ``4 << (~mode & 3)``
       words (:ref:`sgi-pic1-mode`).
   * - ``0x00008``
     - ``sysid``
     - not specified; model 2 in bits 8:6
     - read
     - Bit 0 is the FPPRES pin, set when there is no FPU; bit 2 a graphics
       DMA error; bit 3 graphics DMA done; bits 8:6 the chip revision
       (:ref:`sgi-pic1-identity-bits`). Bits 2 and 3 are the graphics DMA's
       outcome (:ref:`sgi-pic1-gdma`).
   * - ``0x10000``, ``0x10004``
     - ``memcfg0``, ``memcfg1``
     - not specified; model 0
     - read/write
     - The four bank descriptors (:ref:`sgi-pic1-memory`).
   * - ``0x10100``
     - ``refresh_timer``
     - n/a
     - write
     - Write-only refresh timer; no code writes it. A write is logged as not
       modelled (*inferred*).
   * - ``0x10200``
     - ``parity_error``
     - not specified; model 0
     - read
     - Who saw a parity error and in which byte lane. The model never sets
       it (:ref:`sgi-pic1-errors`).
   * - ``0x10204``, ``0x10208``
     - ``parity_addr_cpu``, ``parity_addr_dma``
     - not specified; model 0
     - read
     - Addresses latched with an error. Whether they hold a full address or
       a 4 MiB unit is *unknown*. The model reads zero.
   * - ``0x10210``
     - ``parity_clear``
     - n/a
     - write
     - Any write, of any width, clears the error registers and drops the
       bus-error interrupt (:ref:`sgi-pic1-errors`).
   * - ``0x20000``, ``0x20004``
     - ``gio_slot0``, ``gio_slot1``
     - not specified; model 0
     - read/write
     - GIO slot configuration, the registers the GIO specification names for
       its two option slots. Bits 1:0 are stored and the rest read zero
       (*software expectation*: the diagnostic's pattern test).
   * - ``0x20008``, ``0x2000c``
     - ``gio_burst``, ``gio_delay``
     - not specified; model 0
     - read/write
     - Arbiter burst and bus-grant periods. Eight bits are stored
       (*software expectation*). What the arbiter does with them is
       *unknown*, and the model does nothing.
   * - ``0x70000``, ``0x80000``-``0x8000c``
     - ``tw_trig``, ``tw_status``, ``tw_start``, ``tw_mask``, ``tw_subs``
     - not specified; model 0
     - write, read, read, read/write, read/write
     - The three-way transfer. The mask and substitute registers store a
       word, which is what the diagnostic tests (*software expectation*);
       status and start read zero; a write of the trigger is logged as not
       modelled. No held software uses the facility, so its behaviour is
       *unknown*.
   * - ``0x90000``
     - ``vme_rmw``
     - n/a
     - read (byte)
     - Starts a locked read-modify-write cycle on the VME bus, which the
       Indigo does not have. The model returns zero and does nothing.
   * - ``0xa0000``
     - ``dabr``
     - not specified; model 0
     - read/write
     - Physical address of the first graphics DMA descriptor. The model
       stores the word (:ref:`sgi-pic1-gdma`).
   * - ``0xa0004``-``0xa0014``
     - ``gdma_bufadr`` to ``gdma_nextdesc``
     - not specified; model 0
     - read
     - The descriptor as the chip holds it (*inferred*). The model reads
       zero.
   * - ``0xa0100``
     - ``gdma_start``
     - n/a
     - write
     - Starts the graphics DMA, whatever the value written
       (:ref:`sgi-pic1-gdma`).

.. _sgi-pic1-identity-bits:

Identity bits
-------------

``sysid`` bits 8:6 are the chip revision, which the PROM and the kernel copy
into their hardware inventory (*software expectation*). The PROM turns
refresh on when the field is non-zero, and chooses a refresh-rate bit by
value 1 or 2. Which value belongs to which chip revision is *unknown*. The
model reports 2, which makes the PROM set refresh and the fast-refresh bit
(*approximation*).

Bit 0 is the level of the R3010's FPPRES pin, so a set bit means no FPU. Two
shipped programs read it that way, against the comment in the header the notes
cite (*software expectation*; the pin's active-low name on the schematic
agrees). The model has the R3010 fitted, so the bit is clear. Bit 3 is
set when a graphics DMA chain finishes and bit 2 when one stops on an error;
each start replaces both with its outcome (:ref:`sgi-pic1-gdma`).

.. _sgi-pic1-memory:

Memory banks
============

Each bank has a 16-bit descriptor: the high half of ``memcfg0`` is bank 0
and its low half bank 1, and ``memcfg1`` holds banks 2 and 3. Bits 5:0 of a
descriptor are the bank's base address in 4 MiB units and bits 11:8 its size
minus one in 4 MiB units, so a size field of 0, 1, 3, 7 and 15 is 4, 8, 16,
32 and 64 MiB. A descriptor equal to ``0x003f`` means no memory
(*software expectation*: the PROM and the kernel's helpers read it so, and the
public NetBSD macros agree). Other bits of a word are not kept
(*approximation*: no software uses them, and the model reads them zero).

The PROM sizes memory in this order (*software expectation*, :src:`ip12-prom-4.0.1c`
address ``0xbfc00730``). It programs all four banks as 64 MiB windows at 0, 64,
128 and 192 MiB. It probes each by writing the pattern ``0x3366cc99`` at the
window's base and reading it back, then writes ``0xcc993366`` at 4, 8, 16 and
32 MiB above the base and takes the first offset at which the base no longer
holds the first pattern as the size. A bank with no memory is one whose read
back differs. It then writes the descriptors again, placing the banks
largest first from physical zero, with no alias elsewhere, and the sizes it
finds are at most 32 MiB each. Three banks have sockets; bank 3 has none.

The model places the RAM the same way. A valid descriptor claims its window,
clipped below 256 MiB where the VME windows begin (*software expectation*).
Where SIMMs are fitted behind the window the model repeats them: an address
past the fitted size wraps onto the bank's start, which is how the PROM's probe
finds a bank's size (*software expectation*). A valid window with no SIMMs
fitted reads zero and drops writes, which the probe takes as no memory
(*inferred*: what such an access returns is *unknown*, and only that it
differs from the pattern, with no exception, is expected). An absent descriptor
claims nothing, and an address nothing claims is not decoded, so the
processor takes a bus error exception (*approximation*). Where two
windows overlap, the lower bank answers (*approximation*: nothing states it).

The descriptors reset to zero (*approximation*: the reset value is *unknown*,
and the PROM writes both words before it reads them), which claims 4 MiB at
physical zero for the first bank until the PROM programs the banks. The machine fits the banks as three
properties, ``bank0-mib``, ``bank1-mib`` and ``bank2-mib``, each 0, 4, 8, 16 or
32, which add up to the RAM given with ``-m``.

.. _sgi-pic1-errors:

Bus error interrupt
===================

PIC1 drives the processor's interrupt 5 (Cause bit 15) with parity and bus
errors that are not synchronous (*software expectation*: the kernel's
dispatch table binds that bit to its bus-error handler). The kernel's probe
for an absent GIO address runs the access in two rounds and then tests that
Cause bit; its probe for a write runs one round, then reads kseg1
``0xa0000000`` and tests the bit (*software expectation*). So an
access to an absent address has to raise it. Whether the access is also reported
at once as a bus error exception is *unknown*, and the model raises none.

The model has one input line for a GIO access nothing answered. A rising edge
latches the interrupt, which stays high until a write to ``parity_clear``
(*inferred*: no code shows that the write drops it, and the kernel's wait for
the interrupt writes the register first and then polls). The machine's
empty option slots and second HPC1 slot raise the line on a read or a write
and complete the access, a read as zero, without an exception; the empty
graphics window does not raise it (:ref:`sgi-ip12-gio`) (*approximation*).
The interrupt is the only effect: ``parity_error`` and the address registers
stay zero, so a handler that reads them learns nothing (*approximation*).

.. _sgi-pic1-gdma:

Graphics DMA
============

The chip has one DMA channel between memory and the graphics board. Software
writes the physical address of a chain of descriptors to ``dabr`` and then
any value to ``gdma_start``, and polls ``sysid`` bit 3 (*software
expectation*: the PROM's routine at ``0xbfc06e64``, :src:`ip12-prom-4.0.1c`,
writes the address with its top bits masked off and zero to ``gdma_start``,
then polls up to 100 times, and is reached only from the diagnostic of an
Express board, not an Entry board, :ref:`sgi-ip12-model-limits`; the reviewed
notes read the same sequence in the IRIX 5.3 kernel's graphics drivers and in
the field diagnostic's two DMA tests).
The chip is the memory master: descriptor and data addresses are physical.

A descriptor is five big-endian words, 20 bytes (*software expectation*: the
IRIX descriptor builders, the PROM's builder at ``0xbfc06d08``
(:src:`ip12-prom-4.0.1c`) and the order of the chip's read-only descriptor
registers agree; :re:`chips devices/pic1/README.md#graphics-dma
@e11ddacbf4b8; software expectation; software`). What bits 12, 14 and 31 and
the stride do is *inferred*:

.. list-table::
   :header-rows: 1

   * - Word
     - Meaning
   * - 0
     - Physical address of the data in memory: page frame in bits 31:12,
       offset in bits 11:0.
   * - 1
     - Bits 11:0 the byte count of a line. Bit 13 set means graphics to
       memory, clear memory to graphics. Bit 15 marks the last descriptor.
       Bit 30 with a zero count stands for a 4096-byte line. Bits 12
       (accumulate), 14 (line increment) and 31 (stride increment) are set by
       no software.
   * - 2
     - The graphics-side address, in the board's GIO window.
   * - 3
     - Bits 31:16 a signed stride, bits 15:0 the number of lines less one.
   * - 4
     - Physical address of the next descriptor.

The meaning of the count, address and chaining fields is the notes' reading
of that software; the rest is *inferred*, and more so where the software
shows no effect: the model moves
``count`` bytes for each of ``lines`` lines, memory addresses advancing by
``count`` plus the stride from line to line, a negative stride stepping back,
and the graphics side taking the lines as one contiguous run
(*inferred*; the notes say only that the memory address advances by the count
plus the stride and the graphics side is contiguous). Each descriptor makes
one call to the board with the graphics address, the whole run and the
direction, not one access for each word (*inferred*: that suits both a board
with a single data port, as the Entry board's host-data port is, and one that
looks like RAM). The chain ends after the descriptor with bit 15 set; ``sysid``
bit 3 then reads set and bit 2 clear.

The model runs the whole chain inside the store to ``gdma_start``, so the
first poll finds it done (*approximation*: the chip's speed is *unknown*). The
chain stops with bit 2 set, bit 3 clear and a log line, moving nothing more,
when:

- a descriptor or data address is not backed by memory;
- no board answers the graphics address, or the board refuses the run. The
  empty graphics window stays silent: the bus-error interrupt is not raised
  (*inferred*; what a real chip does is *unknown*);
- a descriptor sets bit 12, 14 or 31, which no software does (*unknown*:
  what they do);
- the count is zero without bit 30, or bit 30 comes with a count (*unknown*:
  what the chip does);
- a chain passes 4096 descriptors or 16 MiB, or a descriptor 1 MiB
  (*approximation*: the bounds keep a loop in memory from holding the host and
  are not hardware limits).

Whether the chip stops at a page boundary, what ``gdma_bufadr`` to
``gdma_nextdesc`` return while a chain runs, what ``parity_error`` and the
address registers hold after an error, how the DMA interacts with the CPU's
cached data, and the completion interrupt's source (``cpuctrl`` bit 4 enables
it and the schematic wires a chip output to INT2; no shipped driver uses it) are
*unknown*; the model drives no interrupt.

The graphics board registers its window with the chip as the MC's boards do
(:ref:`sgi-mc-dma`). The Express board answers at its ``gedma`` port,
``0x1f06a068``, to runs of whole words (*inferred*, from the port the MC's
transfers use on the R4000 board, :ref:`sgi-gr2-dma`); a descriptor's
count holds at most 4095 bytes, so a long context save is several
descriptors. The Entry board answers at the physical address of its
host-data port, ``0x1f3f0870`` on the first head, with the board's
``CONFIGMODE`` holding the value the kernel sets before the transfer
(:ref:`sgi-lg1-pixel-dma`). The chip does not touch ``CONFIGMODE``: software
writes it, and the model's ``CONFIGMODE`` bit 0, which the PROM and kernel poll,
reads clear.

.. _sgi-pic1-graphics-reset:

Graphics reset
==============

``cpuctrl`` bit 15 is the graphics subsystem's reset, active low. Software
clears it, waits 5 to 10 microseconds and sets it (*software expectation*:
the PROM and the board drivers). The model drives an output line high while
the bit is clear and low while it is set; the ``indigo`` machine with ``-cpu R3000A`` connects
it to every Entry board (:ref:`sgi-lg1-reset`) and to an Express board.

.. _sgi-pic1-reset:

Reset
=====

A reset returns every register to the model's start state
(:ref:`sgi-pic1-start`) and places the banks from the zero descriptors. The
interrupt and graphics reset lines follow the registers.

.. _sgi-pic1-start:

Start state and what software expects
=====================================

No reset value is established or inferred for any PIC1 register, and nothing
depends on one before its first write (*software expectation*, the notes'
scan of the three R3000-board PROMs, the IRIX 5.3 kernel and the field
diagnostic for the first access to each register, chips
``devices/pic1/reset-values.md``). A read taken after firmware initialisation
is not a reset value. The model starts every register at zero, apart from the
chip revision that ``sysid`` reports (*approximation*).

The limitation of that start is that a guest which read an unwritten register
would see zero where the hardware's value is *unknown*. The evidence is the
scan above: the stock PROMs write or clear ``cpuctrl``, ``memcfg0``,
``memcfg1``, ``parity_error``, ``parity_addr_cpu``, ``parity_addr_dma``,
``dabr``, ``gio_burst`` and ``gio_delay`` before any read that uses them
(*software expectation*), so a guest running the PROM never sees their start
values. The kernel stores ``gio_slot0`` and ``gio_slot1`` and never reads them,
and nothing held touches ``refresh_timer``, the ``tw_`` registers or the
``gdma_`` descriptor registers (*software expectation*); only the field
diagnostic reads ``gio_slot1``. ``mode`` and ``sysid`` are board straps, not
reset values (*inferred*: which pins feed them is *unknown*). What no held
software can tell apart from another start is therefore every register but the
three expectations below; the tests in :ref:`sgi-pic1-tests` pin those three,
and the model requirement after them, and do not pin a start value as a fact.

The PROMs expect three things of a register file they have not written
(*software expectation*, :src:`ip12-prom-4.0.1c` at the addresses given, and
the notes' reading of the other PROM images):

- A word store of ``0xf`` to ``dabr`` at ``0x1faa0000`` followed by a byte load
  of the register's own address reads 0. The 4.0.1 Rev C PROM makes that check
  before any ``cpuctrl`` store (``0xbfc00214``) and otherwise stores ``0x200``
  to ``cpuctrl`` and loops (``0xbfc0023c``, ``0xbfc00244``). The model's byte
  lanes are those of a big-endian word, so the first byte is the high one. The
  reason for the check is *inferred*.
- A load of ``cpuctrl`` before any store to it completes with no bus error,
  and its value is discarded: ``0xbfc00258`` after the first ``parity_clear``,
  and ``0xbfc00234`` first of all on the path that follows a non-zero byte.
- ``sysid`` bits 8:6, the chip revision, are not zero: the PROM turns refresh
  on when they are (:ref:`sgi-pic1-identity-bits`).

The model also has to survive the other access order, which is a requirement
on the model and not an expectation of software: the image of part
070-8086-002, which the notes file as the Personal IRIS 4D/35's and which may
or may not have served the R3000 Indigo (*unknown*), makes no ``dabr`` check.
It starts with a ``parity_clear`` store, a flush load and a ``0x0c00`` store to
``cpuctrl``, and its first ``dabr`` access is a store of a descriptor address.

``dabr`` is at ``0x1faa0000``, offset ``0xa0000`` of a register file that ends
below ``0xb0000`` (*software expectation*: the PROM, the kernel and the
diagnostic use ``0xbfaa0000``).

.. _sgi-pic1-migration:

Migration
=========

Every register and the pending interrupt migrate as words. After a load the
bank map and both output lines are rebuilt from them.

.. _sgi-pic1-limits:

Model limits
============

- Parity is neither generated nor checked: ``cpuctrl`` bit 13 (write bad
  parity) and bit 10 (check reads) are stored, and a store with bit 13 set is
  logged. ``parity_error`` and the address registers never change
  (*approximation*).
- The graphics DMA runs a chain at once and not at any rate, and the cases
  in :ref:`sgi-pic1-gdma` that stop it are refusals, not hardware
  behaviour. The completion interrupt is not driven.
- The three-way transfer, the VME locked cycle, the refresh timer and the
  watchdog (``cpuctrl`` bit 14, whose period and expiry are *unknown*) do
  nothing. The VME system reset bit (bit 9) does not reset the processor.
- The graphics DMA interrupt (the chip's second output, which the schematic
  wires to an INT2 input) is not driven.
- Timing: the arbiter's burst and delay registers have no effect, and no
  access is slowed.

.. _sgi-pic1-mode:

The mode register and the cache refill width
============================================

The PROM prints "Data refill size: N words" from bits 1:0 of ``mode``, as
``4 << (~mode & 3)`` (``0xbfc15a88`` to ``0xbfc15b30`` in
:src:`ip12-prom-4.0.1c`, *software expectation*), and the instruction refill
size the same way from bits 3:2. The model's ``mode`` reads zero, so the PROM
prints 32 words for both. A second-hand note says real boards print 8 words;
it was not checked against a capture, so what a real board reads is *unknown*.
The IRIX 5.3 kernel never reads ``mode`` and assumes 32-byte cache lines
(*software expectation*), and no cache routine in the kernel or the PROM uses a
byte or halfword access, so nothing depends on what a partial-word store that
misses does to the cache (*software expectation*: the scan covers those
routines only). The R3000 manual is not held, so that behaviour itself is
*unknown*.

.. _sgi-pic1-tests:

Tests
=====

``tests/qtest/sgi-pic1-test.c`` runs the machine with its processor stopped
and checks what the PROM needs of a register file it has not written
(:ref:`sgi-pic1-start`), ``cpuctrl`` and the read-only registers, the byte
lanes, the GIO registers, the split of the RAM into banks, the placement and
wrapping of banks as the PROM programs them, the interrupt and the graphics
reset line, the log of what is not modelled, and migration.
``tests/qtest/sgi-indigo-r3000-test.c`` runs a small program in place of the
PROM that makes the first accesses of each of the three orders of
:ref:`sgi-pic1-start`, on the processor, and checks the byte of ``dabr``, that
no exception or interrupt follows, and the chip revision.
``tests/qtest/sgi-pic1-dma-test.c`` runs the graphics DMA against the test
board ``sgi-mc-gdma-test``: a chain both ways, strides in both directions, the
whole-page count, each refusal, the bounds at their last size taken, a stride
below zero, the limits on registered windows, the unanswered cases and the
status bits across a migration and a reset.
