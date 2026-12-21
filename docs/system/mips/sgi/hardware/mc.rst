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
runs the graphics DMA engine, which the :term:`PROM` uses to clear memory and
boards use through a GIO port. Facts are rated as described in :ref:`sgi-ratings`.

.. _sgi-mc-sources:

Sources
=======

- The *MC Chip Specification*, revision 1.15, :src:`sgi-mc-1.15-spec`. It
  describes revisions A and B of the chip, names the Indigo in several
  register notes, and does not describe the graphics DMA registers: its DMA
  section points at a separate document that no source held for this page
  contains. Its pages 3, 12, 24 and 25 name the engine, its slave side and
  its registers.
- The IRIX 6.5 kernel's virtual-DMA object and graphics driver for the IP20, and
  the 4.0.5D and 4.0.5G PROMs, as a *software expectation*: the registers
  they write, in which order and with which values, and what they read back.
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
     - GIO error address and status. A GIO time-out sets bit 10 of the status
       and latches the address (:ref:`sgi-mc-errors`); any write to the status
       clears it.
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
     - DMA cause bits (:ref:`sgi-mc-dma`). A write stores the low six bits.
   * - ``0x16c``
     - ``dma_ctl``
     - 32
     - not specified; model 0
     - read/write
     - Stored whole. Only the interrupt-enable (4), translate (8) and, with
       translate, the entry-size and page-size bits (0, 1) act
       (:ref:`sgi-mc-dma`).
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
     - DMA memory address; advances as a transfer runs and holds the faulting
       address after a stop.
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
     - Signed stride between lines (15:0) and zoom (25:16, *inferred*; bits
       31:26 are not described).
   * - ``0x2024``
     - ``dma_gio_adr``
     - 32
     - not specified; model 0
     - read/write
     - GIO address, or the constant of a fill. A write does not start a
       transfer.
   * - ``0x202c``
     - ``dma_gio_adrs``
     - 32
     - n/a
     - write
     - Stores the GIO address or constant and starts the DMA.
   * - ``0x2034``
     - ``dma_mode``
     - 32
     - not specified; model 0
     - read/write
     - Transfer mode; direction (bit 1), fill (bit 3) and increment (bit 4)
       act.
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
     - A zero stops a running transfer, a one resumes a stopped one or starts
       one from the registers (:ref:`sgi-mc-dma`).
   * - ``0x204c``
     - ``dma_run``
     - 32
     - not specified; model 0
     - read
     - The cause bits and, in bit 6, a running bit. A write is ignored and
       logged.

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
     - Four DMA TLB entries (:ref:`sgi-mc-dma`).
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
other one sets the address-error bit of ``cpu_err_stat``
(*established*, :src:`sgi-mc-1.15-spec section 5.15`). That the access does
not reach the register and that it bus-errors like an unmapped address are
both *inferred*, from the shared bit; what a read returns is *unknown*
(:re:`chips
platforms/ip22/reset-byte-order.md#6-the-byte-mapping-when-the-cpu-runs-little-endian
@8a54a1a03168; inferred; spec page`). The model bus-errors the access, an
*approximation*. The ``little``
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
``0xbfc00a24`` to ``0xbfc00ff0``). The stock PROM's own probe has not been
traced on the ``indigo`` machine, so only the qtest covers this decode. A model with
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
parity, SysCmd and bad-data bits are never set, since the model has no parity.
A DMA access to memory no bank covers sets only the DMA cause
(:ref:`sgi-mc-dma`).

A GIO access that no board answers times out. The controller sets bit 10
(``time``) of ``gio_err_stat`` and latches the address in ``gio_err_addr``
(*established*, :src:`sgi-mc-1.15-spec section 5.17`), and raises its
bus-error interrupt. A write to ``gio_err_stat`` with any value clears the
status (*software expectation*: the PROM stores zero to it at
:src:`ip20-prom-4.0.5` address ``0xbfc0042c``). The specification says
accesses to unused regions bus-error on a read and raise only the interrupt on a
write (:src:`sgi-mc-1.15-spec section 4`); the machine applies that to the
empty option slots (*inferred*: the specification states it for unused
regions of the physical map, not for a GIO time-out). The model latches on
every such access whether or not ``abort_en`` is set. With it clear the chip
hangs instead (*established*, :src:`sgi-mc-1.15-spec section 5.2`), which the
model does not reproduce (*approximation*). A second time-out overwrites the
address and keeps the status; whether the chip does is *unknown*. A time-out
writes no log line, so a guest that probes in a loop cannot flood the log.
The machine calls ``sgi_mc_gio_timeout()``; the graphics window never does
(:ref:`sgi-ip20-gio`). The other ``gio_err_stat`` bits, for parity errors and
for a write to the PROM, are never set.

.. _sgi-mc-dma:

Graphics DMA
============

The engine moves a rectangle of bytes between main memory and one GIO
address, the graphics board's DMA port. The processor describes the transfer,
starts it, and reads a status bit or takes an interrupt when it ends; the
memory address may be virtual, translated by a TLB in the controller and the
page tables in memory (*established*, :src:`sgi-mc-1.15-spec section 1.1`).
The specification gives only register names and offsets
(:src:`sgi-mc-1.15-spec` pages 24 and 25) and refers to a programmer's guide
no source holds, so everything below on how the registers behave is a
*software expectation* of the IRIX 6.5 kernel's virtual-DMA object, its GR2
driver and the two PROMs, except where marked.

**Programming.** The kernel clears ``dma_cause``, writes ``dma_ctl``,
``dma_memadr``, ``dma_mode``, ``dma_size`` and ``dma_stride``, and writes
``dma_gio_adrs`` last, which starts the transfer; it then polls bit 6 of
``dma_run`` up to 500000 times at one microsecond, restarting the count after
each repaired fault. The PROM's memory clear does the same with mode ``0x5a``,
a fill constant of zero and 32 KiB lines. A write to ``dma_gio_adr`` alone
does not start anything; a one in ``dma_stdma`` after it does.

**Geometry.** ``dma_size`` holds the width in bytes in bits 15:0 and the
number of lines in bits 31:16. ``dma_stride`` holds a signed stride in bits
15:0, counted from the end of one line to the start of the next, so a
negative one walks bottom to top and zero is contiguous; the kernel writes 1 to
the zoom field in bits 25:16 (*inferred*; bits 31:26 are not described) and a
stride of zero for a single line. Software
splits a transfer over 65535 bytes into lines of 32 KiB. The model walks
exactly that. A zoom above one is refused and logged (*approximation*: what
the zoom and ``dma_count`` do is not in any binary), and ``dma_count`` is only
stored. The memory side has byte granularity and any start address.

**Mode.** The values in use are ``0x54`` (host to board), ``0x56`` (board to
host) and ``0x5a`` (the PROM's fill). The model reads bit 1 as the direction,
bit 3 as fill and bit 4 as incrementing addresses (*inferred*, from which
values the PROM, the kernel and the GR2 driver write for which job), so a
value that differs only in the sync, snoop and long-burst bits, such as
``0x50`` and ``0x52``, runs the same way. Fill writes the 32-bit constant in ``dma_gio_adrs`` to memory with each byte taking
the lane of its own address; with zero, the only value any held code writes, the
lanes do not matter (*approximation* otherwise). A clear increment bit,
which no held code uses, is refused and logged, and so is a set bit 9 of
``dma_ctl`` (*approximation*). The sync bit is taken as always satisfied,
and snoop and long burst change nothing, since the model has no cache to keep
coherent (*approximation*).

**Translation.** With bit 8 of ``dma_ctl`` set the address is virtual. The
four pairs of ``dma_tlb_hi`` and ``dma_tlb_lo`` each cover one 4 MiB segment:
the high word, masked with ``0xffc00000``, is the segment's address, and the low
word is the physical address of its page of 4-byte entries divided by 64 with
the valid bit at bit 1. The engine reads the entry for each 4 KiB page from
memory as a big-endian word with the page frame number in bits 25:6, valid at
bit 1 and dirty at bit 2, and adds the offset in the page. The kernel keeps its
own flags in the bits above the frame, which the engine ignores. The GR2
driver's entries on IRIX 5.3 carry them in bits 31:27, such as ``0xf823aa5e``
(*software expectation*), and its transfers succeed on a board, so the
hardware ignoring bits above 25 is *inferred*: no board measurement exists. The
kernel always
fills the segment after the last one it uses with a low word of 2, which the
model needs no special case for. A segment with no valid pair stops the
transfer with ``tlb_miss``; an entry with valid clear with ``pte_invalid``; a
table or frame with no memory behind it with ``table_not_memory`` or ``phys_not_memory``; a write to
memory through an entry without dirty with ``pte_not_dirty``, which the kernel's fault
handler also refuses for a board-to-host fault (all *software
expectation*). Whether a read of memory needs dirty is *unknown*; the model
does not ask for it, and treats a fill as a write. 8-byte entries, which the
diagnostics and the 4.0.5G PROM program with a layout nothing shows, and
16 KiB pages, are refused and logged (*approximation*). A stopped transfer
leaves the faulting address in ``dma_memadr``, where the kernel looks for
it. After the repair, a zero to ``dma_cause`` and a one to ``dma_stdma`` resume
at the line that stopped; the model restarts that line (*approximation*: the
working registers that hold a real engine's place are *unknown*), and a
write of zero to ``dma_stdma`` stops a running transfer without setting
``complete``. A write to ``dma_gio_adrs`` always starts afresh.

**Status.** ``dma_cause`` bits 0 to 5 are ``pte_invalid``, ``tlb_miss``,
``pte_not_dirty``, ``complete``, ``phys_not_memory`` and ``table_not_memory``, and ``dma_run`` shows the same
bits and the running bit in bit 6 (*software expectation*: the shipped
diagnostics print a message for each). ``dma_cause`` stores what software
writes to its low six bits, so it can clear one at a time. A transfer sets
``complete`` when its last line moves; a stop for a fault leaves ``complete``
clear.

**The board side.** A board registers a window of the GIO address space
with ``sgi_mc_gdma_register_target()`` and two callbacks. Each line is one
transaction at the programmed address, carrying all the line's bytes in memory
order: ``write`` for host to board, ``read`` to fill a board-to-host line, and a
false return means the board did not answer. The GR2 driver programs the
address of the board's DMA port and never advances it, and the model does not
either (*software expectation*; whether the register advances for a slave
that counts addresses is *unknown*). With no board at the address the
access is a GIO time-out (:ref:`sgi-mc-errors`): the error is latched and the
transfer ends with no cause bit. A board that answers and refuses a line ends
the transfer with no cause bit as well but latches no time-out
(*approximation*: what a real engine does is *unknown*). Changing
``dma_size`` or ``dma_ctl`` while a transfer runs makes the next slice read the
new values, since each slice re-reads the registers; this is memory-safe and
not a hardware claim (*approximation*). The test board
``sgi-mc-gdma-test`` implements the callbacks over a window of RAM.

**Time.** A transfer moves at most 64 KiB, in whole lines, and then lets the
machine run: the next slice comes after 4 nanoseconds a byte of virtual time,
the specification's peak of 266 MB/s (:src:`sgi-mc-1.15-spec section 2.4`).
The first slice follows the start by a microsecond, so ``running`` is set
when the start store returns and a transfer does not hold the host
however large the guest asks for (*approximation*: the real rate depends on
the GIO clock and the memory timing registers). The PROM's 128 MiB memory
clear therefore takes about half a second of virtual time. Everything the
engine touches is main memory behind a valid bank, so a table entry or frame
aimed at a register window is a bad-memory stop, not an access to the
device. Log lines for refused features stop after 16.

**Not modelled, and stored.** ``dma_gio_mask`` and ``dma_gio_sub``, the cache
line, slave limit and TLB limit fields of ``dma_ctl``, ``dma_count`` and the two
"set defaults" registers (a write is logged and ignored; the specification's
page 25 calls ``dma_memadrds`` a GIO address, which its name contradicts, and
nothing settles which). Every register
resets to zero, which is an *approximation*: no source gives a reset value and
the PROM and kernel write every register they use.

The engine's state is migrated and a running transfer carries on after the
load. A reset stops it.

.. _sgi-mc-interrupts:

Interrupt lines
===============

Six INT2 lines enter the controller, which forwards each to the CPU
(*established*, :src:`sgi-mc-1.15-spec section 2.8`). The specification ties
the forwarding to the interrupt-enable bit of ``cpuctrl0``, but the IRIX 5.3
graphics start-up clears that bit and still expects INT2's graphics-DMA
interrupt in the processor's Cause register (*software expectation*: the
shipped Entry board graphics library, per newport ``cd06ff3``
``platforms/lg1/prototype-hp2-warning.md``).
The model has six input lines and six output lines, line *n* to line *n*, and
forwards them whether the bit is set or not (*approximation*: the two sources
disagree and the bit is taken to gate only the controller's own bus-error
interrupt; the question is open for the RE owner). Which processor interrupt each line reaches, and so
this numbering, is *inferred* from the interrupt routing the Indigo software
uses.

The ``indigo`` machine with ``-cpu R4000`` feeds INT2's four outputs to input
lines 0 to 3 and connects output lines 0 to 3 to the processor's IP2 to IP5;
lines 4 and 5 are left unconnected (:ref:`sgi-ip20-interrupt-wiring`).

A seventh output follows the cause bits of the DMA engine while ``dma_ctl``
enables its interrupt, for INT2's graphics-DMA input (*software expectation*);
the machine connects it to INT2's local 0 bit 4. An error stop raises it too
(*approximation*: no binary shows that it does). The GR2 driver runs the engine
with the interrupt off and polls.

The ninth output is the bus-error interrupt. It is high while any bit of
``gio_err_stat`` is set and the interrupt-enable bit of ``cpuctrl0`` is set,
and falls when the status is cleared (*inferred*: the specification names
``gio_err_stat`` as the cause of the bus-error interrupt and the enable bit
as the gate for every interrupt the controller writes to the processor,
:src:`sgi-mc-1.15-spec sections 5.1 and 5.17`). The machine connects it to
IP6 (:ref:`sgi-ip20-interrupt-wiring`). Errors in ``cpu_err_stat`` do not
raise it yet, which is an *approximation*.

.. _sgi-mc-graphics-reset:

Graphics reset
==============

Bit 10 of ``cpuctrl0`` (``grr``) is low to hold the graphics system in reset
(*established*, :src:`sgi-mc-1.15-spec section 5.1`). It is low after
reset, the PROM's first store leaves it low, and before it probes for a board
the PROM clears the bit, waits and sets it, which releases the reset
(*software expectation*, :src:`ip20-prom-4.0.5` addresses ``0xbfc03674`` and
``0xbfc0f5ec``). The tenth output is that line, high while the reset is
asserted. It changes only when the bit does, so a store that leaves the
bit alone does not assert it again. A board connected to it resets itself on
the rising edge. How long the line must be low for a board to reset, and
what each board does in reset, is *unknown*: the model acts on the edge.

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
address). That part's registers and bank encoding are on :doc:`pic1`.

.. _sgi-mc-limits:

Model limits
============

- The serial EEPROM behind ``eerom`` is not modelled: its data-in bit reads
  zero, and a write is logged with ``LOG_UNIMP``. The byte-order flip the PROM
  makes through it never runs, because the model's processor starts big-endian.
- Watchdog expiry, the PROM-write bus error and parity errors do not occur,
  and the only GIO error is the time-out. A write to the PROM window is dropped by the machine whatever
  ``prom_wr_en`` says, without a log line.
- The DMA engine runs incrementing transfers with 4-byte, 4 KiB-page entries and
  no zoom (:ref:`sgi-mc-dma`).
- ``lock_memory``, ``eisa_lock``, ``gio64_arb``, the timing registers and the
  DMA mask and substitution registers are stored and have no effect.
- Memory is one bank. A second bank in the model is a property of the device
  that no machine sets.
- Errors in ``cpu_err_stat`` do not raise the bus-error interrupt.

.. _sgi-mc-tests:

Tests
=====

``tests/qtest/sgi-mc-test.c`` starts the ``indigo`` machine with its processor
stopped and checks, from the values on this page, the reset values, both byte-order
addresses, what each register stores, the refused accesses, the semaphores,
the counters against stepped virtual time, the PROM's bank probe for every
RAM size, the bank windows and overlap, the DMA fill, the interrupt lines, the
GIO time-out and its interrupt, the graphics window that latches nothing, a
flood of guest-chosen option-slot accesses, the graphics reset line and the
three GIO lines into INT2, and a migration round trip.
``tests/qtest/sgi-indigo-r4000-test.c`` runs a stand-in PROM that programs
bank 0 and uses the RAM it maps. ``tests/qtest/sgi-mc-dma-test.c`` drives the
DMA engine against the ``sgi-mc-gdma-test`` board: lines both ways with strides,
translation across scattered pages, every stop and the repair, stop and
resume, a missing or refusing board, the interrupt, a 4 GiB transfer that
must stay a slice at a time, random registers and tables aimed at the
controller's own registers, reset and migration. None of them runs the
stock PROM.

.. _sgi-mc-unknowns:

Open questions
==============

- Which MC revision an Indigo carries.
- What a valid bank window with no SIMM behind it returns, and which status
  bit an overlap of two banks sets.
- The layout of ``dma_count``, ``dma_gio_mask`` and ``dma_gio_sub``, the
  other fields of ``dma_ctl``, what the "set defaults" registers set, the
  layout of an 8-byte table entry, and the reset values of the DMA registers.
- Whether a second GIO time-out overwrites the latched address, and whether
  a write that times out latches the status as a read does.
- Whether a bank whose base lies below ``0x08000000`` takes memory at the
  bottom of the map, and whether it wins over the 512 KiB alias there
  (:ref:`sgi-ip20-address-map`).
- Whether a bad register offset, or a write to a read-only register, bus-errors.
- Whether the write-only registers can be read.
- How an EEPROM-programmed ``cpuctrl0`` little-endian bit and ``gio64_arb``
  width bit read at reset on a real board.
