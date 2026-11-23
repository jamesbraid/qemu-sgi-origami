.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-mc:

=====================
MC: memory controller
=====================

Used in :ref:`sgi-ip20`: the R4000 Indigo (``indigo``). The R3000 Indigo does
not use it (:ref:`sgi-mc-ip12`).

.. seealso::

   Platform pages: :ref:`sgi-ip20`.

The MC is the memory and bus controller of the R4000 workstations of the
Indigo generation. It joins the processor's system bus, the main-memory
SIMMs, the GIO bus and the I/O controller, and it holds the CPU control,
watchdog, refresh, arbitration, error, semaphore and graphics DMA registers
(*established*, :src:`sgi-mc-1.15-spec`). QEMU models it as the
``sgi-mc`` device (``rust/hw/misc/sgi-mc``). The device decodes main memory
from its bank registers, runs the counters from the virtual clock and
implements the DMA engine's memory fill that the :term:`PROM` uses to clear
memory. Facts are rated as described in :ref:`sgi-ratings`.

.. _sgi-mc-sources:

Sources
=======

- The *MC Chip Specification*, revision 1.15, :src:`sgi-mc-1.15-spec`. It
  describes revisions A and B of the chip, names the Indigo in several
  register notes, and does not describe the graphics DMA registers: its DMA
  section points at a separate document that no source held for this page
  contains.
- The stock Indigo PROM 4.0.5D Rev A, :src:`ip20-prom-4.0.5`, as a *software
  expectation*: the order and values of its stores to the controller, and what
  it expects to read back.
- NetBSD ``sys/arch/sgimips/dev/imcreg.h``, :src:`netbsd
  sys/arch/sgimips/dev/imcreg.h`, which agrees with the specification on the
  CPU control bits.
- Reverse-engineering notes, read for this page at commit
  ``05015b924a741539de09d5c940bfc309b2574e0b`` of the chips repository:
  ``devices/mc/README.md`` and the register
  definitions generated from ``devices/mc/registers.toml``, which the device
  and its tests import unchanged (those of commit
  ``a56bc4467f41a4a499600586b920fd1530f3d15a``). Each fact below keeps the rating those notes
  give it, restated in this page's terms: a fact the notes grade *established*
  from a vendor header or a PROM listing is a *software expectation* here,
  since neither measures the hardware.

No Indigo has been measured. Every reset value, size and timing below comes
from those sources.

.. _sgi-mc-identity:

Identity
========

``sysid`` holds the chip revision in its low four bits and an EISA-present bit.
The specification gives revision A as 0 and revision B as 1 (*established*,
:src:`sgi-mc-1.15-spec section 5.4`). Boards in the field carried A, B and C
parts; which one an Indigo has is *unknown*, and a revision C part is at least
3 (*inferred*, from how the IRIX kernel tests the revision). The PROM never
reads ``sysid`` (*software expectation*). The model reports revision C as 3
with the EISA bit clear, since the Indigo has no EISA bus (*approximation*).

.. _sgi-mc-registers:

Register map
============

The registers sit in a 1 MiB window at physical ``0x1fa00000``. Offsets below
are the big-endian view; each register also answers at the address four bytes
lower (:ref:`sgi-mc-access`). All registers are 32 bits wide. Names follow the
generated register definitions. Reset values come from the specification's
reset columns (*established*, :src:`sgi-mc-1.15-spec section 5`); where it
gives none, the model's value is shown (*approximation*). A value the
specification leaves to the EEPROM loaded at reset, such as the little-endian
select, is the big-endian value here (*inferred*).

.. list-table::
   :header-rows: 1

   * - Offset
     - Name
     - Width
     - Reset
     - Access
     - Notes
   * - ``0x04``
     - ``cpuctrl0``
     - 32
     - ``0x100012``
     - read/write
     - CPU control: refresh, parity reporting, watchdog enable, system and
       graphics reset, interrupt enable, byte order and the warm resets.
       Every field is stored except reserved bit 17 and the three reset
       strobes, which read back as zero (:ref:`sgi-mc-reset`).
   * - ``0x0c``
     - ``cpuctrl1``
     - 32
     - ``0xc``
     - read/write
     - FIFO high-water mark, GIO timeout enable and the fixed-endianness
       selects. Bits outside the defined fields read as zero,
       *approximation*: the specification does not say.
   * - ``0x14``
     - ``dogc``
     - 32
     - ``0``
     - read/write
     - Watchdog counter, 20 bits, counting refresh bursts. A write clears
       it (:ref:`sgi-mc-counters`).
   * - ``0x1c``
     - ``sysid``
     - 32
     - not specified; model 3
     - read
     - Revision (:ref:`sgi-mc-identity`). A write is ignored and logged.
   * - ``0x2c``
     - ``rpss_divider``
     - 32
     - ``0x104``
     - read/write
     - Divider and increment of the RPSS counter. The PROM relies on the reset
       value, *inferred*.
   * - ``0x34``
     - ``eerom``
     - 32
     - ``0``
     - read/write
     - Bit-banged EEPROM pins. The model stores chip select, clock, data out
       and the pre pin; data in reads zero. Not modelled further
       (:ref:`sgi-mc-limits`).
   * - ``0x44``
     - ``ctrld``
     - 32
     - ``0xc30``
     - read/write
     - Refresh counter preload, 16 bits.
   * - ``0x4c``
     - ``ref_ctr``
     - 32
     - n/a
     - read
     - Refresh counter (:ref:`sgi-mc-counters`).
   * - ``0x84``
     - ``gio64_arb``
     - 32
     - ``0x400``
     - read/write
     - GIO arbitration; the 16 defined bits are stored and read back. The
       specification warns that silicon can return corrupt data on a read; the
       model does not, *approximation*.
   * - ``0x8c``, ``0x9c``
     - ``cpu_time``, ``lb_time``
     - 32
     - ``0x100``, ``0x200``
     - read/write
     - Arbitration slot lengths, 16 bits each.
   * - ``0xc4``, ``0xcc``
     - ``memcfg0``, ``memcfg1``
     - 32
     - not specified; model 0
     - read/write
     - Bank words of banks 0 and 1, and 2 and 3 (:ref:`sgi-mc-banks`). The
       specification gives only the valid bits a reset value, 0.
   * - ``0xd4``
     - ``cpu_memacc``
     - 32
     - ``0x1454333``
     - read/write
     - CPU DRAM timing. Bits 28 to 0 are stored; the revision D alias bit
       is not.
   * - ``0xdc``
     - ``gio_memacc``
     - 32
     - ``0x4333``
     - read/write
     - GIO DRAM timing. Bits 17 to 0 are stored.
   * - ``0xe4``
     - ``cpu_err_addr``
     - 32
     - ``0``
     - read
     - Address of the last CPU error (:ref:`sgi-mc-errors`).
   * - ``0xec``
     - ``cpu_err_stat``
     - 32
     - ``0``
     - read/write
     - CPU error status; any write clears it.
   * - ``0xf4``, ``0xfc``
     - ``gio_err_addr``, ``gio_err_stat``
     - 32
     - ``0``
     - read; read/write
     - GIO error address and status. Nothing sets them in the model.
   * - ``0x104``
     - ``sys_semaphore``
     - 32
     - ``0``
     - read/write
     - A read returns the bit and sets it; a write stores bit 0.
   * - ``0x10c``, ``0x114``
     - ``lock_memory``, ``eisa_lock``
     - 32
     - ``0x1``
     - read/write
     - Bit 0 is stored and has no further effect in the model.
   * - ``0x154``, ``0x15c``
     - ``dma_gio_mask``, ``dma_gio_sub``
     - 32
     - not specified; model 0
     - read/write
     - Stored; their bit layout is *unknown* and they have no effect.
   * - ``0x164``
     - ``dma_cause``
     - 32
     - not specified; model 0
     - read/write
     - DMA cause bits (:ref:`sgi-mc-dma`). Any write clears them.
   * - ``0x16c``
     - ``dma_ctl``
     - 32
     - not specified; model 0
     - read/write
     - Stored whole. Only the translate and interrupt-enable bits act.
   * - ``0x1004``
     - ``rpss_ctr``
     - 32
     - ``0``
     - read
     - RPSS counter (:ref:`sgi-mc-counters`). A write is ignored and logged.
   * - ``0x2004``
     - ``dma_memadr``
     - 32
     - not specified; model 0
     - read/write
     - DMA memory address; advances as a fill runs.
   * - ``0x200c``, ``0x2074``
     - ``dma_memadrd``, ``dma_memadrds``
     - 32
     - n/a
     - write
     - "Set defaults" registers: a write is logged and ignored.
   * - ``0x2014``
     - ``dma_size``
     - 32
     - not specified; model 0
     - read/write
     - Line width in bytes (15:0) and line count (31:16).
   * - ``0x201c``
     - ``dma_stride``
     - 32
     - not specified; model 0
     - read/write
     - Signed stride between lines (15:0) and zoom (31:16).
   * - ``0x2024``
     - ``dma_gio_adr``
     - 32
     - not specified; model 0
     - read/write
     - GIO address, or the constant of a fill.
   * - ``0x202c``
     - ``dma_gio_adrs``
     - 32
     - n/a
     - write
     - Stores the constant and starts the DMA.
   * - ``0x2034``
     - ``dma_mode``
     - 32
     - not specified; model 0
     - read/write
     - Transfer mode; fill (bit 3) and increment (bit 4) act.
   * - ``0x203c``
     - ``dma_count``
     - 32
     - not specified; model 0
     - read/write
     - Stored whole; its layout is *unknown*.
   * - ``0x2044``
     - ``dma_stdma``
     - 32
     - not specified; model 0
     - read/write
     - Resume or stop of a virtual DMA: stored, and the write is logged.
   * - ``0x204c``
     - ``dma_run``
     - 32
     - not specified; model 0
     - read
     - The cause bits and a running bit that always reads clear. A write is
       ignored and logged.

The DMA TLB has four entries and there are sixteen user semaphores, one in
each 4 KiB page.

.. list-table::
   :header-rows: 1

   * - Offset
     - Name
     - Width
     - Reset
     - Access
     - Notes
   * - ``0x184 + 0x10 * n``
     - ``dma_tlb_hi[n]``
     - 32
     - not specified; model 0
     - read/write
     - Four DMA TLB entries, stored with no effect.
   * - ``0x18c + 0x10 * n``
     - ``dma_tlb_lo[n]``
     - 32
     - not specified; model 0
     - read/write
     - As above.

.. list-table::
   :header-rows: 1

   * - Offset
     - Name
     - Width
     - Reset
     - Access
     - Notes
   * - ``0x10004 + 0x1000 * n``
     - ``semaphore[n]``
     - 32
     - ``0``
     - read/write
     - Sixteen user semaphores, one per 4 KiB page; read-and-set as
       ``sys_semaphore``.

.. _sgi-mc-access:

Access
======

Every register answers at two addresses four bytes apart: a big-endian
processor uses the higher and a little-endian one the lower. Using the
other one sets the address-error bit of ``cpu_err_stat`` and bus-errors the
access (*established*, :src:`sgi-mc-1.15-spec section 5.15`). The ``little``
bit of ``cpuctrl0`` selects which address is the right one; it resets to
big-endian (*inferred*, see above). The model's processor is always
big-endian, so setting the bit only moves the registers.

The model takes 32-bit accesses only. QEMU's memory core refuses other widths.
Three further kinds of access are refused with ``LOG_GUEST_ERROR`` and a bus
error, each an *approximation* because the specification does not say what the
chip does: a read of an offset that is no register, a write to one, and a read
of a write-only register. A write to a read-only register is ignored and
logged without a bus error, which is the same *approximation*.

The PROM follows every store to the controller with a read of ``cpuctrl0`` to
flush the write path (*software expectation*, :src:`ip20-prom-4.0.5` address
``0xbfc01048``). The model has no write buffer, so the read has no effect.

.. _sgi-mc-banks:

Main memory
===========

Four banks of four identical SIMMs hold main memory. ``memcfg0`` holds banks 0
(bits 31 to 16) and 1 (bits 15 to 0); ``memcfg1`` holds banks 2 and 3. Each 16-bit
bank word has the base address in 4 MiB units (bits 7:0), the SIMM size code
(12:8), the valid bit (13) and the two-sub-bank bit (14) (*established*,
:src:`sgi-mc-1.15-spec section 5.12`; the PROM's use of the same fields,
:src:`ip20-prom-4.0.5` address ``0xbfc01000``, a *software expectation*).
A bank's window is the size code plus one, times 4 MiB, from its base. A base
is compared with address bits 29:22. Larger SIMMs go at lower bases, a base is
a multiple of the window, and two valid banks that overlap raise a bus error
and complete neither access (*established*, same section). A bank word of
zero means no memory.

The size codes are 0, 1, 3, 7, 15 and 31 for 256Kx36 (4 MiB), 512Kx36 (8 MiB, two
sub-banks), 1Mx36 (16 MiB), 2Mx36 (32 MiB, two sub-banks), 4Mx36 (64 MiB) and
8Mx36 (128 MiB, two sub-banks) SIMMs (*established*, same section).

The physical map has two memory windows, ``0x08000000`` to ``0x17ffffff`` and
``0x20000000`` to ``0x2fffffff`` (*established*, :src:`sgi-mc-1.15-spec
section 4`; the PROM places banks in them, :src:`ip20-prom-4.0.5` address
``0xbfc00f64``, a *software expectation*). The model maps a bank only inside
the window that holds its base and cuts it off at that window's end
(*approximation*: a bank that crosses the hole at ``0x18000000`` has no
defined behaviour in any source).

What a window shows
-------------------

The model fits one bank, bank 0, with the machine's RAM size, which the
catalogue limits to 4, 8, 16, 32, 64 or 128 MiB (*approximation*: no source
gives the memory of a shipped board). Each size is the SIMM size that makes
it, with sub-banks of 4, 16 or 64 MiB and one or two of them. A window of
a valid bank shows those SIMMs as follows.

- With the two-sub-bank bit clear only the first sub-bank answers, and an
  address beyond it wraps to the start of it. With the bit set, the window's
  halves select the sub-banks, and a half with no sub-bank behind it shows
  nothing. These are what the PROM's probe relies on: it looks for the wrap
  with stores 4 MiB and 16 MiB up, and for a second sub-bank 64 MiB up
  (*software expectation*, :src:`ip20-prom-4.0.5` addresses ``0xbfc00d1c`` to
  ``0xbfc00f64``). Where the second sub-bank lies for each size code, and that
  addresses wrap rather than fault, are *inferred* from that probe.
- A valid window with no SIMM behind it reads zero and discards writes, which
  is enough for the PROM to find the bank empty (*software expectation*).
  What the hardware returns there is *unknown*; the model's zero is an
  *approximation*.
- An access to a main-memory address that no valid bank covers is refused
  with a bus error and sets the address-error bit of ``cpu_err_stat``
  (*established*, :src:`sgi-mc-1.15-spec section 5.15`). The overlap error
  of two valid banks sets no status bit in the model, because the
  specification does not say which one it sets (*unknown*).

The qtest reproduces the PROM's sizing probe against this decode and reads
back the words the PROM expects: the probe word for each bank, the
sized-but-unplaced word and the placed words ``0x7f207f40`` and
``0x7f807fa0`` (*software expectation*, :src:`ip20-prom-4.0.5` addresses
``0xbfc00a24`` to ``0xbfc00ff0``). The stock PROM has not reached sizing on
the ``indigo`` machine: it passes its HPC1 tests and then waits on the serial
controller, which has no model. A model with
flat memory that never wraps would instead size every bank at 128 MiB with two
sub-banks.

The machine, not the controller, maps the first 512 KiB of RAM again at
physical zero (*approximation*: the specification's map gives the alias, and
what it does when no bank is valid is *unknown*).

.. _sgi-mc-counters:

Counters
========

The counters derive from the virtual clock. Reading one needs no timer.

The RPSS counter adds the increment field of ``rpss_divider`` every time the
clock has been divided by the divider field plus one (*established*,
:src:`sgi-mc-1.15-spec section 5.21`). The clock is 20 ns, 50 MHz
(*inferred*: the specification's clock for the DRAM timing, and the PROM's
625-tick wait that its listing makes 62.5 microseconds at the reset divider,
:src:`ip20-prom-4.0.5` address ``0xbfc004e8``). Writing the divider keeps the
count reached so far. The counter wraps without an interrupt and a write to it
is ignored.

The model fixes this clock at 50 MHz whatever processor clock the catalogue
gives the board (100 MHz), an *approximation*: the sources do not say how the
controller's clock derives from the processor's, and the 50 MHz rests on the
*inferred* reading above.

The watchdog counter counts refresh bursts, one every ``ctrld`` clocks, and
a write clears it (*established*, :src:`sgi-mc-1.15-spec section 5.3`). The
refresh counter counts down from ``ctrld`` in clocks (*established*,
:src:`sgi-mc-1.15-spec section 5.8`); the model's phase, which is the
virtual time modulo the period, is an *approximation*. Watchdog expiry is not
modelled.

.. _sgi-mc-errors:

Errors
======

``cpu_err_stat`` bit 10 is set, and ``cpu_err_addr`` latches the physical
address, when the CPU uses the wrong byte-order address of a register or
reads or writes memory no valid bank covers. Writing the register with any
value clears every bit (*established*, :src:`sgi-mc-1.15-spec section 5.15`).
That a write to unmapped memory is an error as well is *inferred*. The
parity, SysCmd and bad-data bits are never set, since the model has no parity,
and the GIO error registers are never set either. A DMA access to memory no
bank covers sets only the DMA cause (:ref:`sgi-mc-dma`).

.. _sgi-mc-dma:

Graphics DMA fill
=================

The PROM clears memory after sizing it with the DMA engine in fill mode: it
stores the translate-off control, a zero cause, the start address, the mode
(long burst, incrementing, fill, graphics to host), the count and the stride
(zoom 1, stride 0), the size (32 KiB lines, total over 32 KiB of them) and a
zero fill constant in the start register, then polls the running bit of
``dma_run`` until it clears (*software expectation*, :src:`ip20-prom-4.0.5`
addresses ``0xbfc00b28`` to ``0xbfc00bb8``).

The model runs that fill. A store to ``dma_gio_adrs`` writes the 32-bit
constant, repeated as big-endian words, over each line of ``dma_size`` and
steps by the stride between lines; ``dma_memadr`` ends at the byte after the
last line. The fill finishes within the store, so ``dma_run`` never reads
running. On success the complete bit (3) of the cause register is set; on an
access to memory no bank covers the DMA stops and sets the bad-memory bit (4).
The cause bits, the translate and interrupt-enable bits of ``dma_ctl`` and the
fill and increment bits of ``dma_mode`` are a *software expectation* of the
notes' sources; that a fill needs those bits and ignores the rest, and that
any write clears the cause, are an *approximation*.

Anything else is logged with ``LOG_UNIMP`` and changes no memory: a transfer
with virtual addresses, one that is not an incrementing fill, a zoom other than
one, a resume or stop through ``dma_stdma``, and a write to either "set
defaults" register. What the hardware does for them is *unknown* here.

.. _sgi-mc-interrupts:

Interrupt lines
===============

Six INT2 lines enter the controller, which forwards each to the CPU while the
interrupt-enable bit of ``cpuctrl0`` is set (*established*,
:src:`sgi-mc-1.15-spec section 2.8`). The model has six input lines and six
output lines, line *n* to line *n*, so the output follows the input only
while the bit is set. Which processor interrupt each line reaches, and so
this numbering, is *inferred* from the interrupt routing the Indigo software
uses.

The ``indigo`` machine feeds INT2's four outputs to input lines 0 to 3 and
connects output lines 0 to 3 to the processor's IP2 to IP5; lines 4 and 5 are
left unconnected (:ref:`sgi-ip20-interrupt-wiring`).

A seventh output follows the cause bits of the DMA engine while ``dma_ctl``
enables its interrupt, for INT2's graphics-DMA input (*software expectation*);
the machine connects it to INT2's local 0 bit 4.
The model does not raise the bus-error interrupt.

.. _sgi-mc-reset:

Reset
=====

A system reset restores every register to its reset value, invalidates all
banks and keeps RAM contents. Three bits of ``cpuctrl0`` start a reset:
the warm restart (16), the warm reset of the processor (19) and the system
initialisation (9). The specification says the warm restart starts a
processor reset sequence without resetting the other chips or most of the
controller, that the warm reset leaves the EEPROM unread, and that system
initialisation resets the whole machine as if power were cycled
(*established*, :src:`sgi-mc-1.15-spec section 5.1`). The model asks the machine for a full system reset for all
three, an *approximation*: the difference matters only to the controller's
own state. The bits read back as zero after the write, an *approximation* too.

.. _sgi-mc-migration:

Migration
=========

Every register, the DMA parameters, the semaphores, the RPSS and watchdog
bases and the input line levels are migrated. After a load the bank map and the
output lines are rebuilt from them.

.. _sgi-mc-ip12:

The R3000 Indigo
================

The R3000 Indigo has no MC. Its CPU board schematic shows a different part,
the processor interface controller, with three memory banks, and no MC
(*established*, the published board schematic; the MC specification's change
log also records the removal of R3000 support). The R3000 PROM touches a few
offsets in the ``0x1fa00000`` page that do not match any register here, so none
of this page applies to that board (*inferred*: the schematic names no
address). That part's registers, bank encoding and sizing sequence are
*unknown*.

.. _sgi-mc-limits:

Model limits
============

- The serial EEPROM behind ``eerom`` is not modelled: its data-in bit reads
  zero, and a write is logged with ``LOG_UNIMP``. The byte-order flip the PROM
  makes through it never runs, because the model's processor starts big-endian.
- Watchdog expiry, the PROM-write bus error, GIO errors and parity errors do
  not occur. A write to the PROM window is dropped by the machine whatever
  ``prom_wr_en`` says, without a log line.
- Only the incrementing, untranslated fill of the DMA engine runs.
- ``lock_memory``, ``eisa_lock``, ``gio64_arb``, the timing registers and the
  DMA mask, substitution and TLB registers are stored and have no effect.
- Memory is one bank. A second bank in the model is a property of the device
  that no machine sets.
- The controller does not set the processor's bus-error interrupt.

.. _sgi-mc-tests:

Tests
=====

``tests/qtest/sgi-mc-test.c`` starts the ``indigo`` machine with its processor
stopped and checks, from the values on this page, the reset values, both byte-order
addresses, what each register stores, the refused accesses, the semaphores,
the counters against stepped virtual time, the PROM's bank probe for every
RAM size, the bank windows and overlap, the DMA fill, the interrupt lines and a
migration round trip. ``tests/qtest/sgi-indigo-test.c`` runs a stand-in PROM
that programs bank 0 and uses the RAM it maps. Neither test runs the stock PROM.

.. _sgi-mc-unknowns:

Open questions
==============

- Which MC revision an Indigo carries.
- What a valid bank window with no SIMM behind it returns, and which status
  bit an overlap of two banks sets.
- The layout of ``dma_count``, ``dma_gio_mask`` and ``dma_gio_sub``, the
  other fields of ``dma_ctl``, what the "set defaults" registers set, and how
  a virtual DMA behaves.
- Whether a bad register offset, or a write to a read-only register, bus-errors.
- Whether the write-only registers can be read.
- How an EEPROM-programmed ``cpuctrl0`` little-endian bit and ``gio64_arb``
  width bit read at reset on a real board.
