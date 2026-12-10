.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-sonic-usp:

=======================
Sonic USP: audio board
=======================

Used in no machine: a user adds the partial model, ``sgi-sonic-usp``
(:ref:`sgi-sonic-usp-model`), to a PCI slot. The Sonic USP (Ultra
Sonic Processor) is a PCI audio board from Sonic Solutions, installed in
the Octane, Octane2 and Onyx2 systems that Discreet sold with audio
hardware. The
shipped software expects four DSPs on it, and the maker's guide shows
dynamic RAM in three SIMM sockets, a SCSI port for the sound disk and a
serial port. No Sonic datasheet or schematic is held or found in the public record. Almost everything
below is what the shipped Sonic driver and library expect of the board, a
*software expectation*, which shows what software needs and not what the
hardware is. The page also lists what is not settled and what would
settle it. Facts are rated as described in :ref:`sgi-ratings`.

.. seealso::

   Related parts: :doc:`sonic-hdsp` (a different Sonic Solutions audio
   board, which does have a model).

.. _sgi-sonic-usp-sources:

Sources
=======

- The public PCI ID list, :src:`pci-ids-20261001 line 17985`. It is
  community identification data, not a specification of the board.
- The *DSP56000/DSP56001 User's Manual*,
  :src:`motorola-dsp56000-dsp56001-users-manual-1990`, for the host
  interface and bootstrap of the DSP56001, cited as a reference in case
  the board's processors are that part. Page numbers are printed pages.
  What a board's firmware and wiring do with that interface is not in it.
- The *NCR 53C90A, 53C90B Advanced SCSI Controller* data sheet,
  :src:`ncr-53c90a-53c90b-datasheet-1991`, for the register set the
  board's SCSI controller resembles. Page numbers are printed pages.
- The *Discreet Audio Hardware Configuration Guide* of the Flame 7.0
  release, :src:`discreet-audio-hardware-guide-flame-7.0`, an installation
  guide that names what the board holds. Page numbers are printed pages.
  No PCI identifier, address map or register is taken from it.
- The shipped software that drives the board, read as software
  expectations and cited by registry entry and address: the IRIX kernel
  driver, :src:`sonic-usp-driver-ip30-9.2.5`, and its IP27 build,
  :src:`sonic-usp-driver-ip27-9.2.5`; the user-space audio library,
  :src:`sonic-usp-library-9.2.5`; and the DSP program resource file of the
  later HDSP generation, :src:`sonic-dsp-programs-5.0`. The checked
  analysis found the two driver builds' code and read-only data to match,
  so a driver offset below applies to both. The resource file holds no
  program for this board's DSPs; the library carries those itself, in an
  embedded resource fork.

No board, board photograph or captured PCI configuration space was
available, and no measurement of one exists. Nothing on this page is a
hardware measurement. The software writes each register before it reads
it, so the reset value of every register is *unknown*.

.. _sgi-sonic-usp-board:

Board contents
==============

.. list-table::
   :header-rows: 1
   :widths: 40 14 46

   * - Fact
     - Rating
     - Source
   * - The board holds its dynamic RAM in three SIMM sockets. How much
       RAM the software supports was not read.
     - *established*
     - :src:`discreet-audio-hardware-guide-flame-7.0 p. 14`.
   * - The board has a SCSI port and a serial port, reached through one
       cable that plugs into the board's cable port.
     - *established*
     - :src:`discreet-audio-hardware-guide-flame-7.0 p. 15`.
   * - The board carries four DSPs. The library builds four host-port
       blocks for each board.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5df7dac`.

.. _sgi-sonic-usp-identity:

Identity
========

.. list-table::
   :header-rows: 1
   :widths: 40 14 46

   * - Fact
     - Rating
     - Source
   * - PCI vendor ``0x1263`` is Sonic Solutions.
     - *established*
     - :src:`pci-ids-20261001 line 17985`.
   * - The public list has no device under that vendor, so it does not
       publish the USP's device ID.
     - *established*
     - :src:`pci-ids-20261001 line 17985`.
   * - The driver registers for vendor ``0x1263`` and device ``0x00c9``.
       That is the device ID the software expects, not a read of the
       board.
     - *software expectation*
     - :src:`sonic-usp-driver-ip30-9.2.5 0x2304`,
       :src:`sonic-usp-driver-ip30-9.2.5 0x2308`.
   * - The driver asks the PCI layer for one memory window of ``0x100000``
       bytes, requested as space number 9.
     - *software expectation*
     - :src:`sonic-usp-driver-ip30-9.2.5 0x15e4`,
       :src:`sonic-usp-driver-ip30-9.2.5 0x15e8`.
   * - Space number 9 is base address register 1. It follows if space 8,
       which :doc:`sonic-hdsp` reads as base address register 0, and 9
       number consecutive registers. No public source defines the
       numbering.
     - *inferred*
     - :src:`sonic-usp-driver-ip30-9.2.5 0x15e4`.
   * - The driver maps no other base address register: no other map
       request appears in either driver build.
     - *software expectation*
     - :src:`sonic-usp-driver-ip30-9.2.5 0xe18-0x1810`.
   * - The driver requests one interrupt, passing argument 1 to the PCI
       layer.
     - *software expectation*
     - :src:`sonic-usp-driver-ip30-9.2.5 0xbd8`.
   * - Interrupt argument 1 selects interrupt line A. No public source
       confirms the numbering.
     - *inferred*
     - :src:`sonic-usp-driver-ip30-9.2.5 0xbd8`.
   * - The library also tries vendor ``0x1263`` with devices ``0x0065`` and
       ``0x012d``, but only when a key is held at start-up, and no driver
       for either ships.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5df8dc0`,
       :src:`sonic-usp-library-9.2.5 0x5df8e34`,
       :src:`sonic-usp-library-9.2.5 0x5df8ee8`
   * - What devices ``0x0065`` and ``0x012d`` are. Nothing else names them.
     - *unknown*
     - A board or a Sonic hardware document that lists them.
   * - The class code, subsystem IDs, the size of base address register 0,
       the type and size of base address register 1, and the interrupt
       pin value. Neither the driver nor the library reads configuration
       space.
     - *unknown*
     - A read-only configuration-space dump of a real board.

.. _sgi-sonic-usp-window:

The memory window
=================

The driver's window is ``0x100000`` bytes. The library masks every
register address with ``0xfffff``, so only the offset in the window
matters.

.. list-table::
   :header-rows: 1
   :widths: 40 14 46

   * - Fact
     - Rating
     - Source
   * - Each register is one byte in bits 31:24 of a 32-bit word. The
       library reads a register as the word shifted right by 24 and
       writes it shifted left by 24.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5e2dd30`,
       :src:`sonic-usp-library-9.2.5 0x5e2de30`.
   * - The library reads the register back after most writes. The nearest
       write routine is at ``0x5e2de30``; whether the read is inside it
       was not checked. That the read flushes a posted write is
       *inferred* from that habit. The SCSI glue status read is in the
       control block table below.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5e2de30`
   * - What bits 23:0 of a read return, and whether the board or the host
       bridge swaps bytes on the way, since the library sees the word
       after any bridge swap.
     - *unknown*
     - A board capture, or the board's bus interface documented.
   * - The control and status block is ``0x80`` bytes at window offset
       ``0x80000``.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5dfe5b0-0x5dfe9c0`.
   * - The four DSP host-port blocks are ``0x20`` bytes each, DSP n at
       ``0xa0000 + 0x20 * n``. The library forms the base from the
       constant ``0xa0000`` plus a counter shifted left by 5. That the
       counter is the DSP index is not checked in the library and is
       *inferred* from the stride. The term the library also ORs in from
       its fourth argument, and the board models that take this branch,
       were not traced.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5df7da4`,
       :src:`sonic-usp-library-9.2.5 0x5df7dac`,
       :src:`sonic-usp-library-9.2.5 0x5df7dbc`.
   * - The SCSI controller's registers start at ``0xa0080``, one register
       per 32-bit word, so register n is at ``0xa0080 + 4 * n``.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5d4b090-0x5d4b9d0`.
   * - An EPROM window starts at ``0xe0000``, one byte per 32-bit word:
       the library takes byte n from bits 31:24 of the word at
       ``0xe0000 + 4 * n``. The EPROM's contents were not read, and
       whether the board decodes a ROM there is not established.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5`; the routine's address was not
       recorded.
   * - What lies at ``0x00000``, ``0x20000``, ``0x40000``, ``0x60000``
       and ``0xc0000``. The library records each region and no named
       routine uses any of them.
     - *unknown*
     - The library's board set-up
       (:src:`sonic-usp-library-9.2.5 0x5df7e74-0x5df7ed4`) shows only
       that they are recorded; a board capture is needed.
   * - What the window decodes between and after the blocks above.
     - *unknown*
     - A board capture.

.. _sgi-sonic-usp-control:

Control and status block
========================

The library reaches the block through accessors that add the offset to a
base held in the board record. Every register is a byte in bits 31:24.

.. list-table::
   :header-rows: 1
   :widths: 10 44 12 34

   * - Offset
     - What the software does
     - Rating
     - Source
   * - ``+0x00``, ``+0x04``
     - Two frame registers. Board test and monitor start-up write them and
       read them back. The meaning of the value is not read.
     - *inferred*
     - :src:`sonic-usp-library-9.2.5 0x5dfe5b0-0x5dfe9c0`
   * - ``+0x08``
     - Interrupt status, read only. Bit 4 means a SCSI controller
       interrupt is pending: the library tests it to learn whether a
       board interrupt came from the controller.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5de5ba0`,
       :src:`sonic-usp-library-9.2.5 0x5de5bf4`
   * - ``+0x08``
     - The other bits of interrupt status. No routine names them.
     - *unknown*
     - Reads of the register on a board.
   * - ``+0x40``
     - The word the library's serial-EEPROM routines read and write, with
       a 150 ns pause between accesses. That it is the EEPROM's serial
       interface is *inferred* from those routines. The bit meanings were
       not read.
     - *inferred*
     - :src:`sonic-usp-library-9.2.5`; the routines' addresses were not
       recorded.
   * - ``+0x48``
     - Audio clock selection. The library keeps a shadow byte and writes
       it whole. Bits 1:0 hold the source number; selecting any source
       also sets bits 6 and 2; the drive setting uses bits 2 or 3; board
       test sets bit 7; the library's reset path leaves it at 2. What each
       source number selects was not read.
     - *inferred*
     - :src:`sonic-usp-library-9.2.5 0x5da8990`,
       :src:`sonic-usp-library-9.2.5 0x5da88e0`
   * - ``+0x4c``
     - SCSI glue control, write only in the library's use. Written 0 at
       start-up and 8 while the library recovers a hung SCSI bus. That
       bit 3 is a bus-recovery strobe is *inferred* from that use.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5d6a744`
   * - ``+0x50``
     - SCSI glue status. The library reads it after every SCSI controller
       register write and prints it in a diagnostic. That the read
       flushes a posted write is *inferred*. The bit meanings were not
       read.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5d4b610`
   * - ``+0x54``
     - Miscellaneous control. Bit 0 is the board interrupt enable: the
       library sets it to enable interrupts and clears it to disable
       them, and the kernel driver clears it in its interrupt handler.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5de3e64`,
       :src:`sonic-usp-library-9.2.5 0x5de3ff4`,
       :src:`sonic-usp-driver-ip30-9.2.5 0x3808`
   * - ``+0x54``
     - The driver's interrupt handler clears bit 0 with a 32-bit store of
       a value the library supplies, at the window offset the library
       supplies (``0x80054`` for this register). The library keeps that
       value as a raw byte in the low bits of the word, not in bits 31:24,
       so the store most likely writes zero to the whole register and not
       only to bit 0. Nothing was run on a board.
     - *inferred*
     - :src:`sonic-usp-driver-ip30-9.2.5 0x3808`,
       :src:`sonic-usp-library-9.2.5 0x5e2e080`,
       :src:`sonic-usp-library-9.2.5 0x5e2e0e0`
   * - ``+0x54``
     - Bit 3 is set while the library talks to the analog/digital I/O
       adapter in command mode, and bit 1 around transfers between
       on-board static RAM and dynamic RAM. The names are the use the
       library makes of the bits; the hardware effect is not known.
     - *inferred*
     - :src:`sonic-usp-library-9.2.5 0x5da8bf0`
   * - ``+0x7c``
     - Reset control. Board initialisation writes 7, waits two ticks and
       writes 0. The DSP reset path writes 1 then 0, and the hung-bus
       recovery writes 4 then 0.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5df79d8`,
       :src:`sonic-usp-library-9.2.5 0x5df2f40`,
       :src:`sonic-usp-library-9.2.5 0x5d6a744`
   * - ``+0x7c``
     - Bit 0 resets the DSPs and bit 2 the SCSI controller, from the
       values the paths above write.
     - *inferred*
     - The same addresses.
   * - ``+0x7c``
     - Bit 1: what it resets, if anything.
     - *unknown*
     - Reads and writes of the register on a board.
   * - all
     - The reset value of every register, and whether a read has a side
       effect the software does not show.
     - *unknown*
     - A board read after power-on, before any software, for registers
       no firmware writes.

.. _sgi-sonic-usp-dsp-host-port:

Processor host interface
========================

Each DSP is reached through a byte-wide host port with eight slots, four
bytes apart. The slots follow the DSP56001's host interface, whose eight
host addresses are ICR, CVR, ISR, IVR, one unused address and the three
bytes of the 24-bit transmit and receive word, high, middle and low
(:src:`motorola-dsp56000-dsp56001-users-manual-1990 printed p. 10-18`,
*established* for the chip). In ISR, bit 0 is RXDF, bit 1 is TXDE and
bit 2 is TRDY
(:src:`motorola-dsp56000-dsp56001-users-manual-1990 printed pp. 10-23 to 10-24`,
*established* for the chip). In CVR, bit 7 is HC, the host command bit:
the host sets it to request a host-command exception and the host
interface clears it when the DSP accepts the exception
(:src:`motorola-dsp56000-dsp56001-users-manual-1990 printed pp. 10-22 to 10-23`,
*established* for the chip). In ICR, bit 4 is HF1, a flag the host sets
and the DSP cannot change
(:src:`motorola-dsp56000-dsp56001-users-manual-1990 printed p. 10-20`,
*established* for the chip).

.. list-table::
   :header-rows: 1
   :widths: 40 14 46

   * - Fact
     - Rating
     - Source
   * - Within one DSP's block, ICR is at ``+0x00``, CVR at ``+0x04``, ISR
       at ``+0x08``, IVR at ``+0x0c``, nothing at ``+0x10``, and the
       transmit and receive bytes high, middle and low at ``+0x14``,
       ``+0x18`` and ``+0x1c``. Each is a byte in bits 31:24.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5dfe370-0x5dfebb0`
   * - The library and the driver use the bits RXDF, TXDE, TRDY and the
       host command bit (HC) by those names, and the library writes
       ICR bit 4 (HF1). The port is the byte-wide DSP56000-family one,
       not the 32-bit port of the DSP56301 on the HDSP board.
     - *software expectation*
     - :src:`sonic-usp-driver-ip30-9.2.5 0xc0-0x170` (read-only section),
       :src:`sonic-usp-library-9.2.5 0x5dfe370-0x5dfebb0`
   * - The DSPs are DSP56001-family parts. They accept a 512-word host
       bootstrap with the low byte last, their programs use the DSP56001
       vector layout, and the resident monitor sets the peripheral
       registers at ``X:0xffe0`` to ``X:0xffe5``, ``X:0xffe8`` and
       ``X:0xfffe``.
     - *inferred*
     - The load sequence below; the vector table is
       :src:`motorola-dsp56000-dsp56001-users-manual-1990 printed p. 6-4`.
       In it ``P:0x20`` and ``P:0x22`` are the host receive and transmit
       data vectors, ``P:0x24`` the default host command and ``P:0x26`` to
       ``P:0x3c`` further host commands, so the monitor's vectors (below)
       follow that layout.
       The monitor image is in the library's embedded resource fork at
       file offset ``0x530248``
       (:src:`sonic-usp-library-9.2.5 0x530248`).
   * - The part is likely a DSP56002 rather than a plain DSP56001. The monitor
       of this board's generation, and not the older generation's, writes
       ``0x050001`` to ``X:0xfffd`` and ``0x001111`` to ``X:0xfffe`` at
       start-up, and the DSP56001 manual lists no register at
       ``X:0xfffd``. The evidence is weak, and no DSP56002 manual is
       held.
     - *inferred*
     - The monitor image's words at ``P:0x4e`` to ``P:0x52``, in the
       resource fork at :src:`sonic-usp-library-9.2.5 0x530248`.
   * - The DSPs' clock rate and whether the four share a clock.
     - *unknown*
     - The chip marking and a clock measurement on a board.
   * - Each DSP's interrupt request is bit 2 of ``X:0xffe5``. The library
       finds which DSP interrupted by reading that bit through the host
       port, and clears it with a DSP-side bit clear. ``X:0xffe5`` is the
       DSP56001's port C data register, and the monitor makes port C pin
       2 an output at start-up.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5de5cb0`;
       :src:`motorola-dsp56000-dsp56001-users-manual-1990 printed p. 11-1`.
   * - The DSP drives the board's host interrupt from that pin.
     - *inferred*
     - The row above.

Loading a DSP
-------------

.. list-table::
   :header-rows: 1
   :widths: 40 14 46

   * - Fact
     - Rating
     - Source
   * - The library resets the board first: reset control 1 then 0, then a
       10 ms pause.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5df2f40`
   * - Before the load it writes ICR with ``0x10`` (HF1) on the library's
       board generations numbered 4 and above, and ``0`` on older ones.
       That the USP is generation 4 or above is *inferred*, because the
       library picks its DSP images by generation number. Why HF1 is set
       was not read.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5dff738-0x5dff75c`
   * - First stage. The library sends the monitor image's program-memory
       segments, in the image's order and skipping other memory spaces,
       one 24-bit word at a time. For each word it reads ISR of each of
       the board's four DSPs, requires exactly ``0x06`` (TXDE and TRDY
       set, RXDF clear) or marks that DSP dead and fails, then writes the
       high, middle and low bytes in that order. The same word goes to
       all four DSPs, so all four get the same first-stage image.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5dff4d0`,
       :src:`sonic-usp-library-9.2.5 0x5dff534`,
       :src:`sonic-usp-library-9.2.5 0x5dff894-0x5dffac4`
   * - After the image the library sends zero words until 512 have gone.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5dff9bc`,
       :src:`sonic-usp-library-9.2.5 0x5dffa94`,
       :src:`sonic-usp-library-9.2.5 0x5dffae0`
   * - The first stage is the DSP56001's host bootstrap. After reset the
       chip loads exactly 512 words into program memory from address 0,
       three bytes each with the low byte written last, and starts at
       ``P:0``. The library's 512-word count, byte order and status check
       match; it does not use the bootstrap's early-termination flag
       (HF0). The bootstrap ROM is not in any held file.
     - *inferred*
     - :src:`motorola-dsp56000-dsp56001-users-manual-1990 printed pp. 3-9 to 3-10, 10-43`
   * - Whether the board selects the host bootstrap or a load from an
       EPROM. The chip chooses by bit 23 of ``P:0xc000`` at reset, which
       depends on how the board wires its external memory.
     - *unknown*
     - A schematic, or a power-on probe of a DSP.
   * - Every statement here about the monitor image was read from a
       disassembly made with a decoder for the later DSP56300 family, which
       accepts the DSP56000 instruction subset. It is not a DSP56001
       decoder, so a rare encoding could be misread. The read-through of
       the monitor found nothing inconsistent, and the words that do not
       decode in it are its handler table, which is data.
     - *inferred*
     - The monitor image, :src:`sonic-usp-library-9.2.5 0x530248`.
   * - Second stage. The first-stage image is a resident monitor of 466
       words in two program-memory segments covering ``P:0x0000`` to
       ``P:0x01d1``, with its reset entry at ``P:0x40``. It enables the
       host interface and waits for host commands. The library then loads
       the real DSP program and data through the monitor's host commands,
       not through another bootstrap. The programs exceed 512 words (the
       first 8-channel program has about 2,200), so they cannot come
       through the first stage.
     - *inferred*
     - The monitor image, :src:`sonic-usp-library-9.2.5 0x530248`. The
       call chain from the first stage to the program load was not traced
       in full.
   * - The monitor's memory-move command is host command ``0x13``, vector
       ``P:0x26``, requested by writing ``0x93`` to CVR. The host first
       queues a word count, then an address word, then for a write that
       many data words. Address bit 23 selects program memory, bit 22
       Y memory, bit 21 a long (X and Y) pair and none of them X memory;
       bit 20 set means write. For a read the DSP queues the words (twice
       as many for a long read) for the host to read from the receive
       bytes. The host writes CVR last and waits for CVR bit 7 to clear.
     - *software expectation*
     - The monitor image, and the library's DSP-memory write routine
       (:src:`sonic-usp-library-9.2.5 0x5dc52c0`). Both were read, not
       run.
   * - The monitor's other host command is ``0x12``, vector ``P:0x24``,
       the DSP56001's default host-command vector. The CVR value that
       requests it is ``0x92``, which is derived and not read: the library
       writes ``0x93`` for ``0x13`` (HC set, vector in bits 4:0), and the
       manual makes the vector address twice the vector number
       (:src:`motorola-dsp56000-dsp56001-users-manual-1990 printed p. 10-22`).
       The next word the host queues indexes a table of 32 handlers at
       ``P:0xeb``. They include a software reset (the DSP reset
       instruction, then a jump to ``P:0``), clearing the DSP's own
       interrupt request (bit 2 of ``X:0xffe5``), setting and clearing
       bits in a memory word, a fill and an interleave. The monitor also
       serves the host interface's receive and transmit interrupts,
       vectors ``P:0x20`` and ``P:0x22``, through a queue in X memory.
     - *software expectation*
     - The monitor image, :src:`sonic-usp-library-9.2.5 0x530248`.
   * - Whether the library issues host command ``0x12``. It was not
       traced.
     - *unknown*
     - The library's writes to CVR, traced from the DSP-memory routines.
   * - The kernel driver's own use of the same command reads two 24-bit
       values: it waits for TXDE and writes ``0x000001``, waits for TXDE
       and writes ``0x200002``, waits for TRDY and writes ``0x93`` to
       CVR, waits for CVR bit 7 to clear, then reads two words, each after
       RXDF. Each wait polls for up to 200 ms.
     - *software expectation*
     - :src:`sonic-usp-driver-ip30-9.2.5 0x27e4`; the routine's address
       was not recorded.
   * - The pair the driver reads is the DSP's X and Y word at address 2,
       and it counts samples.
     - *inferred*
     - The command's address word above.

.. _sgi-sonic-usp-scsi:

SCSI controller
===============

The library talks to the controller as an NCR 53C90-family part through
the window at ``0xa0080``. The registers it accesses, as the register
number n at ``0xa0080 + 4 * n``, are below (*software expectation*,
:src:`sonic-usp-library-9.2.5 0x5d4b090-0x5d4b9d0`). Registers 0 to ``0xb``
carry the names of the 53C90A and 53C90B register set
(:src:`ncr-53c90a-53c90b-datasheet-1991 printed p. 11`, *established*
for that part).

.. list-table::
   :header-rows: 1
   :widths: 8 14 40 38

   * - n
     - Offset
     - Software access
     - Datasheet name
   * - 0
     - ``0xa0080``
     - Read and write
     - Transfer count low byte
   * - 1
     - ``0xa0084``
     - Read and write
     - Transfer count middle byte
   * - 2
     - ``0xa0088``
     - Read and write
     - FIFO
   * - 3
     - ``0xa008c``
     - Read and write
     - Command
   * - 4
     - ``0xa0090``
     - Read status, write destination bus ID
     - Status, destination bus ID
   * - 5
     - ``0xa0094``
     - Read interrupt status, write select timeout
     - Interrupt, select and reselect timeout
   * - 6
     - ``0xa0098``
     - Read only
     - Sequence step (the same address writes the synchronous period)
   * - 7
     - ``0xa009c``
     - Read only
     - FIFO flags (the same address writes the synchronous offset)
   * - 8
     - ``0xa00a0``
     - Read and write
     - Configuration 1
   * - 9
     - ``0xa00a4``
     - Write only
     - Clock conversion factor
   * - ``0xb``
     - ``0xa00ac``
     - Read and write
     - Configuration 2
   * - ``0xc``
     - ``0xa00b0``
     - Read and write
     - None: configuration 3
   * - ``0xe``
     - ``0xa00b8``
     - Read and write
     - None: third transfer-count byte

.. list-table::
   :header-rows: 1
   :widths: 40 14 46

   * - Fact
     - Rating
     - Source
   * - The part is not a plain 53C90A or 53C90B. The library uses a third
       transfer-count byte and a configuration 3 register, and the data
       sheet has a 16-bit counter and no configuration 3 in its register
       set.
     - *inferred*
     - :src:`ncr-53c90a-53c90b-datasheet-1991 printed p. 11`;
       :src:`sonic-usp-library-9.2.5 0x5d43010`,
       :src:`sonic-usp-library-9.2.5 0x5d471e0`
   * - Which controller is fitted. A 53C94 or similar part has the extra
       registers, and no data sheet for one is held.
     - *unknown*
     - The chip marking, or that part's data sheet checked against the
       library's register use.
   * - The library probes configuration 3 by writing 1 and reading it
       back, and takes a second initialisation path when the read is
       nonzero.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5d40e74-0x5d40ea0`
   * - Initialisation writes command 0, waits 100 microseconds, writes
       command 2, waits 100 microseconds, writes command 0, then probes
       configuration 3. Without configuration 3 it writes clock
       conversion 5, select timeout 134 and configuration 1 with bit 7
       set. With configuration 3 it writes clock conversion 0,
       configuration 1 from its controller record, select timeout 24,
       configuration 3 value 3 and configuration 2 value ``0x40``. It
       may then reset the SCSI bus, and ends by writing command ``0x44``.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5d40df0-0x5d40fac`
   * - Command 2 is the 53C90A and 53C90B's reset chip and command
       ``0x44`` their enable selection and reselection. For this part the
       same codes mean the same.
     - *inferred*
     - :src:`ncr-53c90a-53c90b-datasheet-1991 printed p. 24`
   * - A clock conversion factor of 5 is the data sheet's value for a
       clock of 20.01 to 25 MHz, so the controller's clock is at most 25
       MHz on the path without configuration 3. The factor 0 on the other
       path is outside the data sheet.
     - *inferred*
     - :src:`ncr-53c90a-53c90b-datasheet-1991 printed p. 21`;
       :src:`sonic-usp-library-9.2.5 0x5d40ea8`,
       :src:`sonic-usp-library-9.2.5 0x5d40f70`
   * - The controller's clock frequency.
     - *unknown*
     - The chip marking and a clock measurement.
   * - The host's SCSI ID is 6: the library stores 6 and writes it to the
       low three bits of configuration 1, the data sheet's bus ID field.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5d5f9a8`;
       :src:`ncr-53c90a-53c90b-datasheet-1991 printed p. 21`
   * - A SCSI bus reset sets configuration 1 bit 6 (the data sheet's
       reset-reporting disable), writes command 3 (reset SCSI bus), waits
       2 s and clears bit 6.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5d40930`;
       :src:`ncr-53c90a-53c90b-datasheet-1991 printed pp. 20, 24`
   * - The controller's interrupt appears as bit 4 of the interrupt
       status register.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5de5ba0`,
       :src:`sonic-usp-library-9.2.5 0x5de5cb0`
   * - The controller's interrupt reaches the host through the board's
       one interrupt line.
     - *inferred*
     - The row above, and the board having one interrupt.

Moving data
-----------

.. list-table::
   :header-rows: 1
   :widths: 40 14 46

   * - Fact
     - Rating
     - Source
   * - The host touches the controller's FIFO only for selection,
       messages and short command data. A data phase starts with a
       three-byte transfer count, a DMA-style command and a status check,
       and then runs without the host.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5d43010`,
       :src:`sonic-usp-library-9.2.5 0x5d471e0`
   * - The DSPs move the data between the controller, a block of on-board
       static RAM and the dynamic RAM, with no host DMA. The DSP side is
       read from routine names and messages in the DSP programs, not from
       their code.
     - *inferred*
     - The DSP program images in the library's embedded resource fork,
       :src:`sonic-usp-library-9.2.5 0x530248`.
   * - Which DMA request and acknowledge lines connect the controller to
       the DSP bus, and the sizes of the static and dynamic RAM.
     - *unknown*
     - A schematic, or the DSP programs' SCSI routines decoded against a
       data sheet of the fitted part.
   * - The driver maps only the window and performs no DMA, and the
       library maps only the window, so the software shows no use of PCI
       bus mastering. Whether the board can master the bus is not
       settled.
     - *unknown*
     - A bus trace of a running board, or a schematic.

.. _sgi-sonic-usp-model:

The model
=========

``sgi-sonic-usp`` is a PCI device with no properties and one function. It
carries the identity, the memory window and the control block above, and
nothing behind them: the four DSPs, the SCSI controller and the EPROM are
not modelled, so the board cannot yet load a DSP or reach a disk. Every
choice the model makes where the page above leaves a fact *unknown* is an
*approximation*, listed here with what would settle it.

.. list-table::
   :header-rows: 1
   :widths: 46 14 40

   * - Model choice
     - Rating
     - What would settle it
   * - The device presents vendor ``0x1263`` and device ``0x00c9``, the
       pair the driver registers for.
     - *software expectation*
     - A configuration-space dump of a real board.
   * - The class code is ``0x048000`` (multimedia, other), the revision
       and both subsystem IDs are zero, and the header is type 0 with one
       function. QEMU's default subsystem IDs are cleared. Neither the
       driver nor the library reads any of them. The model chose
       ``0x0480`` to stay out of the classes a generic driver binds by
       class, which is reasoning and not evidence.
     - *approximation*
     - A configuration-space dump of a real board.
   * - Base address register 1 is a 1 MiB, 32-bit, non-prefetchable memory
       window. The size is the length the driver requests; a real register
       may be larger, and its type is not known. Base address register 0
       is not implemented and sizes to zero, so a guest finds no memory
       there.
     - *approximation*
     - A configuration-space dump of a real board.
   * - The interrupt pin register reads 1 (interrupt line A). The model
       never asserts the line: no DSP or SCSI interrupt source exists, so
       the board interrupt enable has nothing to gate.
     - *approximation*
     - A configuration-space dump, and the DSP and SCSI models.
   * - The window accepts 32-bit accesses only, the width the driver and
       library use. A narrower access is refused, and the :term:`Bridge` logs it.
       The board's response to a narrower access is not known.
     - *approximation*
     - A board capture.
   * - A register is the byte in bits 31:24 of the 32-bit word the PCI
       model sees. Bits 23:0 of a read are zero and bits 23:0 of a write
       are dropped and logged. How the board and the Bridge place the
       lanes is not known.
     - *approximation*
     - A board capture.
   * - The control block registers at ``+0x00``, ``+0x04``, ``+0x48``,
       ``+0x4c``, ``+0x54`` and ``+0x7c`` hold the byte last written and
       read it back. Nothing acts on a bit: the interrupt enable, clock
       source and reset bits have no effect. A write to reset control with
       bit 0 or bit 2 set is logged as unimplemented, since it would
       reset DSPs or the SCSI controller that the model does not have.
       The library and the driver write each register before reading it,
       so the model's read-back of a written byte follows their use, but a
       register that does not read back is not excluded.
     - *approximation*
     - Reads of the registers on a board.
   * - Every register in the block resets to zero, as does a system
       reset.
     - *approximation*
     - A board read after power-on, before any software.
   * - Interrupt status (``+0x08``) reads zero and ignores writes, which
       are logged as a guest error. The SCSI bit (bit 4) never sets, since
       no controller exists to raise it.
     - *approximation*
     - The SCSI model, and reads of the register on a board.
   * - The EEPROM word (``+0x40``), the SCSI glue status (``+0x50``), every
       other control block offset, the DSP host ports, the SCSI controller
       registers, the EPROM window and the regions the page leaves
       unknown read zero, keep no write and are logged as unimplemented.
       A DSP's status register reads zero, so the library's check that a
       DSP is ready (status ``0x06``) fails and the board reports its DSP
       dead, rather than looking ready.
     - *approximation*
     - The DSP and SCSI models, and a capture of the window.

.. _sgi-sonic-usp-limits:

Model limits
============

What the model lacks is below. The facts needed to build it are listed
with it, each with what would settle it.

.. list-table::
   :header-rows: 1
   :widths: 36 14 50

   * - Needed
     - Rating
     - What would settle it
   * - A model of the four DSPs: the byte-wide host port, the bootstrap,
       the monitor's host commands and the processor cores themselves. The
       tree has no DSP56001-family model.
     - *unknown*
     - The processor facts below, and a core and host port written from
       the DSP56001 manual.
   * - A SCSI controller on the board, and the interrupt it raises.
     - *unknown*
     - The controller facts below. The existing 53C9x model is not
       independent evidence for a part not yet identified.

.. list-table::
   :header-rows: 1
   :widths: 36 14 50

   * - Needed
     - Rating
     - What would settle it
   * - Whether the board is a PCI device with the device ID the driver
       matches, its class code, base address register types and sizes,
       subsystem IDs and interrupt pin.
     - *unknown*
     - A configuration-space dump of a real board, or a Sonic hardware
       document that lists them.
   * - What the window's other regions are, and the EPROM's contents.
     - *unknown*
     - A read of the window on a real board.
   * - The meaning of each bit of the control and status block: the
       reset bit 1, the clock source numbers and the other clock bits,
       the SCSI glue bits, the other interrupt status and miscellaneous
       control bits, the frame registers and the EEPROM word, and every
       register's reset value.
     - *unknown*
     - Reads of the registers on a board. A program's use shows only the
       bits it touches, and a read may have a side effect.
   * - Which processor the board carries, its clock and whether the first
       stage is the host bootstrap or an EPROM load.
     - *unknown*
     - The chip marking, a DSP56002 manual, and a schematic or a power-on
       probe for the bootstrap choice.
   * - Which SCSI controller is fitted, its clock, and how the DSPs reach
       its FIFO.
     - *unknown*
     - The chip marking or data sheet, and the DSP programs' SCSI
       routines decoded against it.
   * - How the AudioStore disk the Discreet programs name is laid out and
       formatted and, if the board has its own SCSI controller, how a
       disk shared with a separate host adapter on one cable is addressed
       by each.
     - *unknown*
     - A Sonic disk format description, or an image of a formatted
       AudioStore disk from a real system. Each QEMU SCSI bus is created
       by one controller, so a disk with two initiators is a design
       question as well.
   * - Which Discreet releases accept this board, and which can use the
       HDSP instead.
     - *unknown*
     - Booting each release with and without the board and recording the
       audio initialisation messages; this is a guest observation, not a
       hardware fact.

.. _sgi-sonic-usp-tests:

Tests
=====

The register-contract tests restate the values above from this page and
use no vendor file. ``sgi-sonic-usp-test`` starts the board on a Bridge
test head and checks that:

- the vendor and device IDs, class code, revision, header type,
  subsystem IDs and interrupt pin read as the model section states, and
  only function 0 answers;
- base address register 0 sizes to zero, base address register 1 sizes to
  1 MiB of 32-bit memory, and the other registers size to zero;
- each stored control block register keeps its own byte in bits 31:24 and
  does not alias another, bits 23:0 of a read are zero, and a write to
  them is dropped and logged;
- interrupt status, the EEPROM word, the SCSI glue status and the other
  control block offsets read zero and keep nothing, and a write to
  interrupt status is a logged guest error;
- a reset-control write with bit 0 or bit 2 set is logged as
  unimplemented, and one without them is not;
- the DSP host ports, the SCSI controller registers, the EPROM window and
  the unknown regions read zero, keep nothing and are logged;
- a byte or halfword access is refused and leaves the register alone;
- a system reset clears the control block and the subsystem IDs stay
  zero, and the control block and the device ID survive a migration.

The ``sonic-usp`` cases of ``octane-pci-boards-test`` place the board in
the first slot of the Octane PCI module and of the PCI-XTALK adapter, on
an Octane and an Octane2. They check the identity, class code, header
type and interrupt pin through the Bridge's configuration window, the
sizing of the two base address registers, a stored control block register
and a zero DSP register read through the Bridge's device window, no
second function, and no interrupt pending at the Bridge. The USP case of
``sn0-pci-shoehorn-test`` repeats the identity and window checks behind
the adapter in an Origin 2000.
