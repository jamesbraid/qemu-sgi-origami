.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-pic1:

=================================
PIC1: memory and bus controller
=================================

Used in :ref:`sgi-ip12`: the R3000 Indigo (``indigo-r3000``). The R4000 Indigo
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
``platforms/ip12``. The notes read the board's published schematic, the public
NetBSD ``sgimips`` driver, and the software the board ran: the IRIX 5.3
kernel, its field diagnostic and the :term:`PROM`. The model takes the register
offsets and field positions from the notes' generated definitions
(``rust/hw/misc/sgi-pic1/src/regs.rs``), with their descriptive text left out.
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

Offsets are from the base. Reset values are *unknown* for every register,
since no PROM or kernel reads one before writing it; the model's choice is
given where it has one and is an *approximation*.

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
       bits (*software expectation*).
   * - ``0x00004``
     - ``mode``
     - not specified; model 0
     - read
     - The reset-configuration straps of the processor's cache and bus
       options. A write is refused and logged (*software expectation*). The
       model has no straps, so it reads zero (*approximation*).
   * - ``0x00008``
     - ``sysid``
     - not specified; model 2 in bits 8:6
     - read
     - Bit 0 is the FPPRES pin, set when there is no FPU; bit 2 a graphics
       DMA error; bit 3 graphics DMA done; bits 8:6 the chip revision
       (:ref:`sgi-pic1-identity-bits`).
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
       stores the word.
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
     - Starts the graphics DMA. Not modelled (:ref:`sgi-pic1-limits`).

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
agrees). The model has the R3010 fitted, so the bit is clear. Bit 3 stays
clear because the DMA never completes.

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
empty GIO windows raise the line on a read or a write and complete the access,
a read as zero, without an exception (*approximation*). The interrupt is the
only effect: ``parity_error`` and the address registers stay zero, so a
handler that reads them learns nothing (*approximation*).

.. _sgi-pic1-graphics-reset:

Graphics reset
==============

``cpuctrl`` bit 15 is the graphics subsystem's reset, active low. Software
clears it, waits 5 to 10 microseconds and sets it (*software expectation*:
the PROM and the board drivers). The model drives an output line high while
the bit is clear and low while it is set.

.. _sgi-pic1-reset:

Reset
=====

A reset clears every register to the values in :ref:`sgi-pic1-registers`
and places the banks from the zero descriptors. The interrupt and graphics
reset lines follow the registers.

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
- The graphics DMA is not modelled. The notes give a descriptor of five
  words, a physical address, a control word with a byte count, a mode and
  last-entry bit, a graphics-side address, a stride and line count, and a next
  pointer, but not what the chip does for a zero count, an accumulate
  transfer or a stride, and no board to move data to (*unknown*). A write
  to ``gdma_start`` is logged and nothing runs, so ``sysid`` bit 3 never
  sets. The PROM's graphics DMA routine (:src:`ip12-prom-4.0.1c` address
  ``0xbfc06e64``) writes ``dabr`` and ``gdma_start`` and then polls that bit up
  to 100 times, so it gives up (*software expectation*).
- The three-way transfer, the VME locked cycle, the refresh timer and the
  watchdog (``cpuctrl`` bit 14, whose period and expiry are *unknown*) do
  nothing. The VME system reset bit (bit 9) does not reset the processor.
- The graphics DMA interrupt (the chip's second output, which the schematic
  wires to an INT2 input) is not driven.
- Timing: the arbiter's burst and delay registers have no effect, and no
  access is slowed.

.. _sgi-pic1-tests:

Tests
=====

``tests/qtest/sgi-pic1-test.c`` runs the machine with its processor stopped
and checks the reset values, ``cpuctrl`` and the read-only registers, the byte
lanes, the GIO registers, the split of the RAM into banks, the placement and
wrapping of banks as the PROM programs them, the interrupt and the graphics
reset line, the log of what is not modelled, and migration.
