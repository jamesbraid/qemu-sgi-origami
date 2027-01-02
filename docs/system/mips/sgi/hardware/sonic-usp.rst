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
- The *DSP56002 User's Manual*, :src:`motorola-dsp56002-users-manual-1993`,
  for the serial port's frame sync flag and the on-chip timer, in case
  the board's processors are that part. Page numbers are printed pages.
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
- The Smoke 4.0.3 builds of the driver and libraries,
  :src:`sonic-usp-driver-smoke-4.0.3` and
  :src:`sonic-usp-library-smoke-4.0.3`, compared in
  :ref:`sgi-sonic-usp-releases`.

No board, board photograph or captured PCI configuration space was
available, and no measurement of one exists. Nothing on this page is a
hardware measurement. The software writes each register before it reads
it, so the reset value of every register is *unknown*, with one exception:
the library tests the four host-port registers of each DSP after a reset
pulse (:ref:`sgi-sonic-usp-bringup`).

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

.. _sgi-sonic-usp-releases:

Releases
========

The Smoke 4.0.3 IP30 software (Octane, 2000 era) was compared with the Flame
9.2.5 files this page cites.

.. list-table::
   :header-rows: 1
   :widths: 40 14 46

   * - Fact
     - Rating
     - Source
   * - The DSP program resources embedded in the two releases' libraries are
       identical, so every behaviour of the DSP programs on this page holds for
       4.0.3. What the host patches into them depends on board code, which
       the rows below say differs or is unknown. In 4.0.3 the images are in
       the resource library, the board code is in two other libraries and
       there is no separate USP library.
     - *software expectation*
     - :src:`sonic-usp-library-smoke-4.0.3 0x45f60`,
       :src:`sonic-usp-library-9.2.5 0x530248`
   * - Both drivers print ``USP Driver (2.4)`` and every function is the same
       size except the attach routine: 9.2.5 adds a slot adjustment when the
       machine name is the IP35 platform's. The probe,
       window mapping, interrupt handler and ioctls are the same.
     - *software expectation*
     - :src:`sonic-usp-driver-smoke-4.0.3`,
       :src:`sonic-usp-driver-ip30-9.2.5`
   * - The DSP configure, build and transfer-launcher routines are larger in
       9.2.5 (2948 against 2932, 724 against 712 and 1748 against 1744
       bytes) and the call-procedure routine is smaller (436 against 444).
       Of the 1267 functions in both libraries, 163 are larger and 370
       smaller in 9.2.5. Whether the two use the same constants was not
       checked. The 4.0.3 configure routine has the six-slot path: it reads
       the board record at ``+0xfc`` and, for a DSP index below 2 and model 4
       or higher, calls a helper (``0x5ffca0e0``) that sets ``0x200`` in
       control register B (``0x5ffca164``), as 9.2.5 does.
     - *software expectation*
     - :src:`sonic-usp-ssp-library-smoke-4.0.3 0x5ffca4f4 0x5ffcaa4c 0x5ffcab98`,
       :src:`sonic-usp-library-9.2.5 0x5e03030`
   * - Neither release's driver or library reads the EPROM window at
       ``0xe0000``; the library's EPROM routine has no caller in either.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5de3da0`,
       :src:`sonic-usp-ssp-library-smoke-4.0.3 0x5ffabe60`
   * - Which configure-routine patches 4.0.3 does not make, and what the
       Flame 7.0 files hold.
     - *unknown*
     - The names each configure routine passes to its patch calls, and the
       Flame 7.0 driver and library.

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
   * - Each register is one byte at the first address of a 32-bit word,
       PCI byte lane 0, which is bits 7:0 of the little-endian word a
       device model decodes. The big-endian host library reads a register
       as the word shifted right by 24 and writes it shifted left by 24.
       The byte sits at the first address only when the :term:`Bridge`
       keeps this window's bytes in address order, which with control bit
       9 set means the window's programmed-I/O swap bit (Device(*n*) bit
       13) is set (:doc:`bridge`). The shifts are a software expectation; the lane is
       *inferred* from the CPU's byte order and that placement. A Smoke
       4.0.3 run on an emulated Octane delivered the reset writes as 7, 1
       and 0 in bits 7:0, which fits the swap bit being set; the run did
       not record Device(*n*), so the setting is *unknown*.
     - *software expectation*; lane *inferred*
     - :src:`sonic-usp-library-9.2.5 0x5e2dd30`,
       :src:`sonic-usp-library-9.2.5 0x5e2de30`.
   * - The common window write routine returns without reading anything
       back, and the flush helper beside it returns at once. The library's
       DSP host-port setters read the register back at once when a
       global PCI flag is nonzero, and whether the USP path sets that
       flag was not traced. Every SCSI controller register write is
       followed by a read of the SCSI glue status register. That the
       reads flush a posted write is *inferred* from that habit.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5e2de30`,
       :src:`sonic-usp-library-9.2.5 0x5e2e510`,
       :src:`sonic-usp-library-9.2.5 0x5dfe9c0-0x5dfebb0`,
       :src:`sonic-usp-library-9.2.5 0x5d4b090-0x5d4b9d0`
   * - What bits 31:8 of a read return, and whether the board drives
       the other three lanes.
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
       the library takes byte n from the first address of the word at
       ``0xe0000 + 4 * n``. Nothing calls that routine
       (:ref:`sgi-sonic-usp-bringup`). Whether the board decodes a ROM
       there is not established.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5de3da0`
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
base held in the board record. Every register is a byte at the first address of its word (bits 7:0 of the little-endian word).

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
       board interrupt came from the controller. The register read is the
       control block word at ``+0x08``, not the ISR of a DSP host port,
       which sits at ``0xa0008 + 0x20 * n``.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5de5ba0`,
       :src:`sonic-usp-library-9.2.5 0x5de5bf4`,
       :src:`sonic-usp-library-9.2.5 0x5dfe5b0`,
       :src:`sonic-usp-library-9.2.5 0x5dfe5c8-0x5dfe5d4`
   * - ``+0x08``
     - The other bits of interrupt status. No routine names them.
     - *unknown*
     - Reads of the register on a board.
   * - ``+0x40``
     - The word the library's serial-EEPROM routines read and write, with
       a 150 ns pause between accesses. That it is the EEPROM's serial
       interface is *inferred* from those routines.
     - *inferred*
     - :src:`sonic-usp-library-9.2.5`; the routines' addresses were not
       recorded.
   * - ``+0x40``
     - The serial interface is in the register's byte (the library's bits
       31:24): bit 0 is data to the part, bit 1 data from it, bit 2 the
       clock and bit 4 chip select; bit 3 is unused. Bits go most
       significant first. The part takes a bit on each rising clock edge
       and changes its output after the falling edge, and the clock idles
       high after a received byte.
     - *software expectation*
     - :src:`sonic-usp-ssp-library-smoke-4.0.3 0x5ffa8648` to ``0x5ffa86b4``
   * - ``+0x40``
     - The library's set-up selects the part, polls the status with command
       ``0xc8``, sends ``0x84`` and then ``0x86``, polls again and
       deselects. If the second poll does not read ready, it never sends a
       read. What ``0x84`` and ``0x86`` do is *unknown*. A read is ``0xc9``,
       the address high byte, the address low byte and then one data byte
       back, followed by ``0xc8`` and a status byte; a write is ``0xc1``,
       the address and the data byte, then ``0xc8``. The ready status is
       ``0xa0``.
     - *software expectation*
     - :src:`sonic-usp-ssp-library-smoke-4.0.3 0x5ffa8648` to ``0x5ffa86b4``
   * - ``+0x40``
     - The library reads four bytes at ``0x1cc`` (``48 44 4c 41``), a serial
       number at ``0x1fc``, big-endian and valid from 1010 to 99999, a
       revision letter at ``0x1d0`` (``0x41``, for example) and a revision
       number at ``0x1d1``, and tests bit 19 of the word at ``0x1f8`` for
       the 66 MHz clock; a word of all ones is accepted. A failed read is
       tolerated, as a row above says.
     - *software expectation*
     - The readers at :src:`sonic-usp-ssp-library-smoke-4.0.3 0x5ffc0ea8`
       (serial number), ``0x5ffc1104`` (revision) and ``0x5ffc1dd8`` and
       ``0x5ffc1e04`` (clock flag)
   * - ``+0x48``
     - Audio clock selection. The library keeps a shadow byte and writes
       it whole. The library takes source numbers 0 to 3 and ORs the
       shadow byte with ``0x44``, ``0x45``, ``0x02`` and ``0x47``
       respectively, so bits 1:0 hold the source number and sources 0, 1
       and 3 also set bits 6 and 2 while source 2 sets neither. For sources
       0, 1 and 3 it also clears bits 5:4 of the serial port control
       register of the board's third DSP. The drive setting uses bits 2 or
       3; board test sets bit 7; the library's reset path leaves the byte
       at 2. What each source number selects was not read.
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
       value as a raw byte in the low bits of the big-endian word, so,
       when the window's swap bit is set (see the lane row above), the
       value lands in PCI lane 3 and lane 0, the register byte, is written
       0. That clears the whole register and not only bit 0. Nothing was
       run on a board.
     - *inferred*
     - :src:`sonic-usp-driver-ip30-9.2.5 0x3808`,
       :src:`sonic-usp-library-9.2.5 0x5e2e080`,
       :src:`sonic-usp-library-9.2.5 0x5e2e0e0`
   * - ``+0x54``
     - Bit 3 is set while the library talks to the analog/digital I/O
       adapter in command mode. Bit 1 is set before a SCSI data transfer
       that goes straight to dynamic RAM and cleared before one that goes
       through static RAM, before padding transfers and before the final
       step of a read. The SCSI data path does not touch bit 3. The names
       are the use the library makes of the bits; the hardware effect of
       bit 1 is not known. That bit 3 is the switch that makes the box
       link carry commands instead of audio is inferred from shipped-library
       behaviour.
     - *inferred*
     - :src:`sonic-usp-library-9.2.5 0x5da8bf0`; for bit 3, the routine at
       :src:`sonic-usp-ssp-library-smoke-4.0.3 0x5ff76c30` sets it at
       ``0x5ff76c58`` to ``0x5ff76c68`` and clears it at ``0x5ff76c98`` to
       ``0x5ff76ca8``, though the store to ``0x80054`` is in an indirect
       callee not identified
   * - ``+0x7c``
     - Reset control. Board initialisation writes 7, waits two ticks and
       writes 0. The DSP reset path writes 1 then 0, and the hung-bus
       recovery writes 4 then 0.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5df79d8`,
       :src:`sonic-usp-library-9.2.5 0x5df2f40`,
       :src:`sonic-usp-library-9.2.5 0x5d6a744`
   * - ``+0x7c``
     - Bit 0 resets the DSPs, from the values the paths above write.
     - *inferred*
     - The same addresses.
   * - ``+0x7c``
     - Bit 2 does not reset the SCSI controller. Smoke 4.0.3's library
       pulses it after it has selected a disk and seen the data phase, and
       then starts the transfer without selecting the disk again, which a
       controller that had been reset would refuse. The pulse comes before
       each transfer and while a hung bus is recovered, so it most likely
       empties the FIFO between the controller and DSP 0.
     - *inferred*
     - Smoke 4.0.3's SCSI library pulses it for a hung bus at
       ``0x5ffbc824`` and ``0x5ffe3a9c``. The pulse before a transfer:
       observed 2026-12-31, Smoke 4.0.3 reading a disk on the model, IRIX
       6.5 on an Octane. A board would settle it.
   * - ``+0x7c``
     - Bit 1 is written only as part of the value 7 and then 0 at board
       set-up, and the library never reads the register back.
     - *software expectation*
     - :src:`sonic-usp-ssp-library-smoke-4.0.3 0x5ffbf6d8` to ``0x5ffbf748``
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
       ``+0x18`` and ``+0x1c``. Each is a byte at the first address of its word.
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
       ``X:0xfffd``. The clocks above, 64, 66 and 80 MHz, also exceed the
       20.5 and 27 MHz versions of the DSP56001 that the manual's
       benchmark tables (B-1 and B-2) cover
       (:src:`motorola-dsp56000-dsp56001-users-manual-1990
       printed pp. 8-2 and 8-3`).
       The evidence is weak.
     - *inferred*
     - The monitor image's words at ``P:0x4e`` to ``P:0x52``, in the
       resource fork at :src:`sonic-usp-library-9.2.5 0x530248`.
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

.. _sgi-sonic-usp-host-reset:

.. list-table::
   :header-rows: 1
   :widths: 40 14 46

   * - Fact
     - Rating
     - Source
   * - After a reset pulse the library requires the four host-port
       registers of each DSP to read, byte by byte: ICR ``0x00``, CVR
       ``0x12``, ISR ``0x06`` and IVR ``0x0f``. It tests them in that
       order and the first mismatch fails the test. A failed test is
       repeated once after 10 ms.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5df2da0`,
       :src:`sonic-usp-library-9.2.5 0x5df2e20`,
       :src:`sonic-usp-library-9.2.5 0x5df2e50`
   * - The same four values are the DSP56001 host registers' reset state:
       no initialise, host mode and request bits clear in ICR, vector
       ``0x12`` in CVR, TRDY and TXDE set with RXDF clear in ISR, and
       ``0x0f`` in IVR.
     - *established* for the chip
     - :src:`motorola-dsp56000-dsp56001-users-manual-1990 printed p. 10-26`
   * - The first-stage monitor leaves those four bytes as they are, apart
       from ICR, which the library holds at ``0x10`` until it clears it
       after the load. The host cannot tell the monitor from a plain
       reset by them. The difference is behavioural: a word written to
       the transmit bytes is consumed (TXDE and TRDY come back), a host
       command written to CVR is accepted (bit 7 clears), and a command
       that queues data sets RXDF.
     - *inferred*
     - The monitor image, :src:`sonic-usp-library-9.2.5 0x530248`.
   * - The library keeps each board's clock as a halfword in the board
       record: 66 for a board found through the PCI path, which is the
       USP, 64 for a model 4 record built without that path, 80 when the
       serial EEPROM carries the 80 MHz flag, and 33, 27 or 20 for the
       older SSP-3. The PCI path hands the board builder the window base
       ``0xf0100000``, a nonzero base, and that selects 66.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5df7b5c`,
       :src:`sonic-usp-library-9.2.5 0x5df7e0c`,
       :src:`sonic-usp-library-9.2.5 0x5df7e1c`,
       :src:`sonic-usp-library-9.2.5 0x5df7e14`,
       :src:`sonic-usp-library-9.2.5 0x5df7f3c`,
       :src:`sonic-usp-library-9.2.5 0x5df7b10`,
       :src:`sonic-usp-library-9.2.5 0x5df7b20`,
       :src:`sonic-usp-library-9.2.5 0x5e21f70`,
       :src:`sonic-usp-library-9.2.5 0x5dfa2e8`,
       :src:`sonic-usp-library-9.2.5 0x5dfa2ec`,
       :src:`sonic-usp-library-9.2.5 0x5dc3170`
   * - The library divides the halfword by the serial port baud rate in
       the form of the DSP56001 serial port's asynchronous rate formula,
       so the value is the DSP clock in MHz.
     - *inferred*
     - :src:`motorola-dsp56000-dsp56001-users-manual-1990 printed p. 11-31`;
       :src:`sonic-usp-library-9.2.5 0x5dc3170`
   * - That the halfword is the oscillator frequency, and whether the four
       DSPs share one clock source or derive theirs through a PLL.
     - *unknown*
     - A schematic or the chip marking.

Loading a DSP
-------------

.. list-table::
   :header-rows: 1
   :widths: 40 14 46

   * - Fact
     - Rating
     - Source
   * - The library resets every board at the start of each image load:
       reset control 1 then 0, then a 10 ms pause, followed by the
       host-port test above.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5df2f40`
   * - Before the load it writes ICR with ``0x10`` (HF1) when the board
       record's model byte is 4 or more, and ``0`` below that. The model
       byte is 3 for the older SSP-3 and 4 for the USP. So the USP gets
       ``0x10``. The monitor never reads the host status register and the
       DSP cannot change ICR, so only the part's bootstrap ROM could read
       it, and why the library sets HF1 is not known.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5dff72c`,
       :src:`sonic-usp-library-9.2.5 0x5dff738-0x5dff75c`,
       :src:`sonic-usp-library-9.2.5 0x5dff788`,
       :src:`sonic-usp-library-9.2.5 0x5dff7e8`,
       :src:`sonic-usp-library-9.2.5 0x5dff848`,
       :src:`motorola-dsp56000-dsp56001-users-manual-1990 printed p. 10-20`
   * - Why HF1 is set before the load.
     - *unknown*
     - The part's bootstrap ROM listing, or a DSP56002 manual.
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
   * - A DSP that is marked dead is skipped when the words are sent. A
       word is refused with a library error when a live DSP's ISR is not
       ``0x06`` before it, and that DSP, and the board, are marked dead.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5dff528`,
       :src:`sonic-usp-library-9.2.5 0x5dff5d8-0x5dff5fc`
   * - After the image the library sends zero words until 512 have gone.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5dff9bc`,
       :src:`sonic-usp-library-9.2.5 0x5dffa94`,
       :src:`sonic-usp-library-9.2.5 0x5dffae0`
   * - After the 512th word the library waits one tick and then writes ICR
       with 0 on each live DSP, so the host-port flags return to the reset
       pattern. It does not read ISR at that point. Whether the loaded
       program answers is tested by the diagnostic phases below.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5dffa00-0x5dffa04`,
       :src:`sonic-usp-library-9.2.5 0x5dffb5c`,
       :src:`sonic-usp-library-9.2.5 0x5dffb9c`,
       :src:`sonic-usp-library-9.2.5 0x5dffbe4`,
       :src:`sonic-usp-library-9.2.5 0x5dffc24`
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
   * - The library writes every word of every segment of a program (program,
       X and Y memory alike) through the memory-move command, one word per
       command. The program's own vector table and code therefore
       overwrite the monitor while it runs. It then starts the program
       with the dispatch command's index 0 (the monitor's software reset),
       sleeps 20 ms and reads nothing back at that point.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5e002a0`,
       :src:`sonic-usp-library-9.2.5 0x5dffd00`,
       :src:`sonic-usp-library-9.2.5 0x5e009b0`,
       :src:`sonic-usp-library-9.2.5 0x5e007f0`,
       :src:`sonic-usp-library-9.2.5 0x5e00420-0x5e00464`,
       :src:`sonic-usp-library-9.2.5 0x5dc7c40`
   * - The first proof of life of a started program is a successful read
       of one of its own variables through the memory-move command. No
       fixed value at a fixed address marks a program as started. A
       program is also driven through a request word it polls: the library
       writes a routine's address to it and waits up to 100 ticks for the
       program to clear it.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5e02ca0`,
       :src:`sonic-usp-library-9.2.5 0x5e03030`,
       :src:`sonic-usp-library-9.2.5 0x5dfb540`
   * - The monitor's start-up, ``P:0x40`` to ``P:0x85``: mask interrupts,
       enable the host interface (bit 0 of ``X:0xffe0``), clear the stack
       pointer, test the operating-mode bits (the value 2 selects the
       older board's settings), write the bus control register
       (``0x1111`` on this board model together with a write of ``0x050001``
       to ``X:0xfffd``, an address the DSP56001 does not define, and ``1``
       on the older one), set the interrupt priority register to
       ``0x400``, set up port C with pin 2 an output, set two 16-word queues at
       ``0x3fc0`` in X and Y memory, write the host control register with
       5 (host receive and host command interrupts on, transmit
       interrupt off), unmask interrupts and idle. Vectors the monitor
       does not use return at once, and a stack error restarts the
       start-up.
     - *software expectation*
     - The monitor image, :src:`sonic-usp-library-9.2.5 0x530248`.
   * - The monitor's memory-move command is host command ``0x13``, vector
       ``P:0x26``, requested by writing ``0x93`` to CVR. The host first
       queues a word count, then an address word, then for a write that
       many data words. Address bit 23 selects program memory, bit 22
       Y memory, bit 21 a long (X and Y) pair and none of them X memory;
       bit 20 set means write. For a read the DSP queues the words (twice
       as many for a long read) for the host to read from the receive
       bytes. The host writes CVR last and waits for CVR bit 7 to clear.
       The address word's low 16 bits are the address. The write flags
       are ``0x100000`` for X, ``0x500000`` for Y, ``0x900000`` for P and
       ``0x300000`` for a long pair, and the read flags ``0``,
       ``0x400000``, ``0x800000`` and ``0x200000``. The monitor moves 1 to
       16 words. Its queues have no overflow check, so the library sends
       at most 8 words to a DSP and reads at most 12 from it per command.
     - *software expectation*
     - The monitor image, and the library's DSP-memory routines
       (:src:`sonic-usp-library-9.2.5 0x5dc52c0`,
       :src:`sonic-usp-library-9.2.5 0x5dc5300-0x5dc5324`,
       :src:`sonic-usp-library-9.2.5 0x5dc4fa0`,
       :src:`sonic-usp-library-9.2.5 0x5dc4ff0-0x5dc5024`).
       Both were read, not run.
   * - The monitor's other host command is ``0x12``, vector ``P:0x24``,
       the DSP56001's default host-command vector, requested by writing
       ``0x92`` to CVR. The host queues an index, then any arguments, waits
       for TRDY, writes CVR and waits for CVR bit 7 to clear. The monitor
       takes the index from the next word the host queues and jumps through
       a table of 32 entries at ``P:0xeb`` with no range check. Index 0 is
       a software reset (the DSP reset instruction, then a jump to
       ``P:0``). Index 6 clears the DSP's own interrupt request (bit 2 of
       ``X:0xffe5``). Index 27 reads, ANDs and ORs a memory word under a
       mask given in the arguments, and index 28 fills a range with a
       value. Every other entry returns without doing anything. The
       DSP programs that replace the monitor carry their own table of 35
       entries, and the library accepts an index below 35 and at most 64
       argument words. The monitor also serves the host interface's
       receive and transmit interrupts, vectors ``P:0x20`` and ``P:0x22``,
       through the two queues.
     - *software expectation*
     - The monitor image, :src:`sonic-usp-library-9.2.5 0x530248`, and the
       library's dispatch routine
       (:src:`sonic-usp-library-9.2.5 0x5dc41e0`,
       :src:`sonic-usp-library-9.2.5 0x5dc434c`).
   * - The other host commands the library sends are ``0x94`` to ``0x99``,
       ``0x9a``, ``0x9b`` and ``0x9d``. The monitor's handlers for them
       only return. They belong to the DSP programs that replace the
       monitor, and a command in ``0x9a`` or ``0x9b`` is a fast
       single-word write to X or Y that the library uses only when a
       program is running.
     - *software expectation*
     - The monitor image, :src:`sonic-usp-library-9.2.5 0x530248`; the
       senders were not all traced.
   * - What each DSP program's handler for ``0x94`` to ``0x9d`` does. The
       third diagnostic program's handlers for ``0x94`` to ``0x97`` are
       described under :ref:`the diagnostic phases
       <sgi-sonic-usp-bringup>`; the final programs' were not read.
     - *unknown*
     - Reading the handlers of those programs.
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
   * - Registers ``0xa``, ``0xd`` and ``0xf`` are never accessed.
       Configuration 2 is only written, and only on the path that has
       configuration 3. Configuration 3 is written with 1 and then, on
       that path, with 3, and read once, in the probe. The third count
       byte is used only on that path.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5d4b090-0x5d4b9d0`
   * - The part is not a plain 53C90A or 53C90B. The library uses a third
       transfer-count byte and a configuration 3 register, and the data
       sheet has a 16-bit counter and no configuration 3 in its register
       set.
     - *inferred*
     - :src:`ncr-53c90a-53c90b-datasheet-1991 printed p. 11`;
       :src:`sonic-usp-library-9.2.5 0x5d43010`,
       :src:`sonic-usp-library-9.2.5 0x5d471e0`
   * - The register use fits a later member of the 53C9x family, a 53C94
       or 53C96-class part. The library writes configuration 3 with 3 and
       a clock conversion factor of 0. In the later family's register
       layout, configuration 3 with 3 is the fast-clock and fast-SCSI
       bits, and conversion factor 0 stands for a 35 to 40 MHz clock.
       That layout is an inference from public driver register layouts
       that no held document defines. The older
       path's factor 5 is the plain 53C90 range. Its use of configuration
       2 bit 6 to enable the third count byte fits the same layout. No
       code reads a revision or family field, and the library calls its
       controller a "53C90".
     - *inferred*
     - :src:`ncr-53c90a-53c90b-datasheet-1991 printed p. 21`;
       :src:`sonic-usp-library-9.2.5 0x5d40ea4-0x5d40f00`
   * - Which controller is fitted. The probe decides at run
       time, so the software tolerates both families.
     - *unknown*
     - The chip marking, or a read of configuration 3 after writing 1.
   * - The library probes configuration 3 by writing 1 and reading it
       back, and takes the second initialisation path when the read is
       nonzero, with no mask and no comparison with 1. Both paths are
       accepted, so a controller with or without configuration 3 passes.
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
   * - The controller's interrupt appears as bit 4 of the board's
       interrupt status register at ``0x80008``. The library's interrupt
       handler asks for that bit first and, when it is set, runs the
       controller handler and returns. Otherwise it reads bit 2 of
       ``X:0xffe5`` of each DSP through the host port. The controller
       handler reads status, sequence step and then interrupt status,
       which releases the chip's interrupt, and with configuration 3
       present reads status again.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5de5ba0`,
       :src:`sonic-usp-library-9.2.5 0x5de5cb0`,
       :src:`sonic-usp-library-9.2.5 0x5de5d38`,
       :src:`sonic-usp-library-9.2.5 0x5d4ae80`,
       :src:`sonic-usp-library-9.2.5 0x5d4ae94-0x5d4af04`
   * - The host's view of a controller interrupt does not pass through a
       DSP. One with no data transfer armed (selection, disconnect,
       reselection, bus reset) happens with the DSP's interrupt request
       input masked and the host still sees bit 4.
     - *inferred*
     - The code paths above; strongly, but no board was run.
   * - Whether the controller's interrupt pin goes to a DSP interrupt
       input, to status bit 4, or to both. Both fits everything read.
       A pin to the DSP only, with glue copying it to bit 4, is not
       excluded.
     - *unknown*
     - A schematic, or a selection interrupt with the DSP input masked.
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
   * - Short transfers use the FIFO directly: a write puts up to 14 bytes
       less the current fill into the FIFO and starts command ``0x10``,
       and a read drains as many bytes as FIFO flags say.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5d471e0`,
       :src:`sonic-usp-library-9.2.5 0x5d42d90`
   * - Long transfers on the USP programme the controller from the host
       and then let a DSP feed it. The library sends command ``0x01``,
       the count bytes (the third byte first on the path with
       configuration 3, then the middle and low bytes) and command
       ``0x90``. On the controller's interrupt it reads the residual count;
       a nonzero residual, or bit ``0x10`` of the saved status clear,
       repeats the programming with the remainder, and zero with the bit
       set completes the transfer. A transfer is at most ``0x10000`` bytes
       with two count bytes and ``0x1000000`` with three. What bit
       ``0x10`` is has its own row below.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5d45390`,
       :src:`sonic-usp-library-9.2.5 0x5d45454-0x5d45514`,
       :src:`sonic-usp-library-9.2.5 0x5d47330`,
       :src:`sonic-usp-library-9.2.5 0x5d47e34`,
       :src:`sonic-usp-library-9.2.5 0x5d46cd4`,
       :src:`sonic-usp-library-9.2.5 0x5d42e60`
   * - The data path to memory is driven by software. No routine in the
       library or in the DSP programs programs a bus-master engine. In the
       final programs, only the first DSP's carries the SCSI, static RAM
       and dynamic RAM routines: it reaches the controller's data port at
       ``X:0xc000`` (two bytes per move, see below), a 4096-word static RAM at
       ``Y:0xc000`` to ``Y:0xcfff``, and dynamic RAM through a row
       address written to ``Y:0xd000 + row`` and column accesses at
       ``X:0xe000 + column`` and ``Y:0xe000 + column``, 16 words per slice.
       The slices are driven by a DSP interrupt that the host arms. The
       DRAM payload is inferred not to pass through DSP registers.
     - *software expectation*
     - The DSP program images in the library's embedded resource fork,
       :src:`sonic-usp-library-9.2.5 0x530248`, and the host set-up at
       :src:`sonic-usp-library-9.2.5 0x5d440d0`,
       :src:`sonic-usp-library-9.2.5 0x5d43ab0`,
       :src:`sonic-usp-library-9.2.5 0x5d44330`.
   * - That ``X:0xc000`` is the controller's FIFO, that the static RAM
       answers in both X and Y and that ``0xc000`` to ``0xcfff`` is one
       decode region.
     - *inferred*
     - The same images; the controller registers are reached only from
       the host.
   * - A page size of 512 to 2048 words from the board's DRAM type word,
       which fits 256 Kbit to 16 Mbit parts.
     - *inferred*
     - :src:`sonic-usp-library-9.2.5 0x5deac00`
   * - Which DMA request and acknowledge lines connect the controller to
       the DSP bus, and the sizes of the static and dynamic RAM.
     - *unknown*
     - A schematic, or a bus trace.
   * - The driver maps only the window and performs no DMA, and the
       library maps only the window, so the software shows no use of PCI
       bus mastering. Whether the board can master the bus is not
       settled.
     - *unknown*
     - A bus trace of a running board, or a schematic.
   * - P:, X: and Y: addresses in the rows from here to the end of this table
       are in the first DSP's final program for the eight-channel set. The
       transfer interrupt is that DSP's IRQA input, armed level sensitive.
       The routine at ``P:0xbe5e`` copies a twelve-word table into the
       program, sets the busy flag (``X:0x06`` bit 6) and writes the
       interrupt priority register with the IRQA field at level 1, level
       sensitive. The IRQA vector (``P:0x08`` and ``P:0x09``, two words the
       host rewrites at every launch) masks IRQA again and sets a
       slice-wanted flag (``X:0x06`` bit 7). A slice therefore starts only
       while the IRQA input is held asserted when the interrupt is armed.
       The field layout is the DSP56001's, which is *inferred* for the
       board's part.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x530248`, ``P:0xbe5e`` to
       ``P:0xbe87``, ``P:0x08``, ``P:0x09``;
       :src:`sonic-usp-library-9.2.5 0x5d43b64`,
       :src:`sonic-usp-library-9.2.5 0x5d44180`;
       :src:`motorola-dsp56000-dsp56001-users-manual-1990 printed p. 8-16`
   * - The audio loop tests the slice-wanted flag once per click
       (``P:0xc6``) and, when it is set, runs the routine whose address the
       table put at ``P:0xc7`` in place of its ordinary 16-step pass. One
       interrupt runs the routine on two consecutive clicks (a flag,
       ``X:0x03`` bit 17, toggles at the end of each; the slice-wanted flag
       stays set after the first), and the table's count word counts such
       pairs. A pair moves 64 words, 32 per slice. After the last pair the
       program restores its interrupt priority image from ``Y:0x3d`` and
       the default routine address from ``Y:0x3e``, clears busy and, if
       ``X:0x03`` bit 11 is set, sets bit 11 of the interrupt word
       ``Y:0x03``, which the click loop turns into the host interrupt. While
       pairs remain it arms IRQA again after each pair.
     - *software expectation*
     - The same program, ``P:0xc6``, ``P:0x143`` to ``P:0x16d``
   * - A slice reads or writes 32 words, in 16 passes of two, through the port at
       ``X:0xcfff`` for the static RAM routines (``X:0xc000`` for the
       host-command routines) and the static RAM through Y. The bus control
       register (``X:0xfffe``) is loaded from ``Y:0x39`` at the start of the
       slice and from ``Y:0x01`` (``0x1111``) at the end. The library's table
       gives ``0x4111`` when its direction flag is zero and ``0x2111`` when
       it is not. The top digit is the X-space wait-state field in the
       DSP56001's layout (*inferred* for the board's part): four wait states
       in one direction, two in the other. The dynamic-RAM-direct path
       stores the same pair. That a nonzero flag is a write toward the disk
       is *inferred* from the routine names.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5d43b50-0x5d43b70`,
       :src:`sonic-usp-library-9.2.5 0x5d43e20-0x5d43e34`; the same program,
       ``P:0x143``
   * - No slice routine and no launcher reads a controller or glue status bit
       between words. The program's only pacing is the wait-state field and
       the IRQA level before the slice. That the controller's own DMA
       request is what asserts IRQA is *inferred* from the level-sensitive
       arming and the lack of a poll; no software shows the wiring.
     - *inferred*
     - The same program and library ranges. A schematic, or a trace of the
       IRQA input, would settle it.
   * - The table words, by destination: 0 and 1 the two IRQA vector words
       (``0x0abf01`` and ``0x0a0627`` from the library); 2 the slice bus
       control value; 3 the routine entry, stored at ``P:0xc7``; 4 a
       row-increment count (``Y:0x1d`` and ``Y:0x1e``); 5 an address stride
       (``Y:0x29``); 6 a mask or modulus, -1 for a linear address; 7 the
       pair count; 8 the port register (``0xcfff``); 9 the static RAM address
       (``0xc000`` ORed with the offset); 10 a second address (zero); 11 a
       chain pointer. A nonzero chain pointer makes the program load the next
       four-word descriptor (count, row, column, second column) when the
       count reaches zero. The names of words 4, 5 and 10 are *inferred* from
       the use of their destinations.
     - *software expectation*
     - The same program, ``P:0xbe68`` to ``P:0xbe87``, ``P:0x158`` to
       ``P:0x16d``; :src:`sonic-usp-library-9.2.5 0x5d440d0`,
       :src:`sonic-usp-library-9.2.5 0x5d43ab0`
   * - The status bit the library tests after a data phase is bit 4 of the
       controller's status register. In the 53C90A and 53C90B register set
       that bit is terminal count: it is set when the transfer counter
       decrements to zero, cleared when the count is loaded (a DMA no-op also
       loads it), and not cleared by reading the interrupt register. So
       "residual zero and bit 4 set" means the controller consumed the whole
       count. A nonzero residual or a clear bit makes the library programme
       the controller again with the remainder. The register set is
       *established*; that the fitted part keeps it is *inferred*.
     - *inferred*
     - :src:`ncr-53c90a-53c90b-datasheet-1991 printed p. 13`;
       :src:`sonic-usp-library-9.2.5 0x5d45390`,
       :src:`sonic-usp-library-9.2.5 0x5d47330`
   * - A pair moves 64 words, 128 bytes, against the controller's own 16-byte
       FIFO, and nothing is polled between the words. A larger FIFO must
       therefore sit between the controller and the port, and its fill level
       is what can hold IRQA asserted.
     - *inferred*
     - The rows above. A schematic, or a trace of the IRQA input and the port
       across a pair, would settle it and give the FIFO's depth.

Register self-test
------------------

The diagnostic sequence tests the controller through the window before it
uses it. The test needs no disk and no bus activity, only a FIFO that
holds at least 15 bytes and a flags register that counts its fill in the
low five bits. Each row is *software expectation* from the library's test
routine (:src:`sonic-usp-library-9.2.5 0x5d5d310`), whose accessors are at
:src:`sonic-usp-library-9.2.5 0x5d4b090-0x5d4b9d0`.

.. list-table::
   :header-rows: 1
   :widths: 40 14 46

   * - Fact
     - Rating
     - Source
   * - The test first writes command ``0x45`` (the data sheet's disable
       selection and reselection), waits 10 ms, reads the interrupt
       status, sets configuration 1 bit 6 and writes command 1 (flush
       FIFO). Nothing is checked.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5d5d340-0x5d5d3b0`
   * - It reads status, then the sequence step, and only prints them if
       they are nonzero. It reads status again, and that second read must
       be zero. A nonzero second read fails the test, with a different
       result when status bit 7 is set. A failure without bit 7 is
       tolerated: the library notes it, resets the SCSI bus later and goes
       on. A failure with bit 7 set (the bus reset line asserted) ends the
       bring-up.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5d5d3dc`,
       :src:`sonic-usp-library-9.2.5 0x5d5d428-0x5d5d430`,
       :src:`sonic-usp-library-9.2.5 0x5d5d45c-0x5d5d488`,
       :src:`sonic-usp-library-9.2.5 0x5df9ed0-0x5df9f50`,
       :src:`sonic-usp-library-9.2.5 0x5df9d8c-0x5df9e08`
   * - It then runs up to 20 rounds. Each round after the first writes
       command 1 first, then reads the FIFO flags, whose low five bits
       must be zero. A nonzero value is an error. The rounds stop early
       when the error count passes 160. An error ends the bring-up.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5d5d4bc`,
       :src:`sonic-usp-library-9.2.5 0x5d5d4b0`,
       :src:`sonic-usp-library-9.2.5 0x5d5d4c4-0x5d5d500`
   * - The first FIFO loop writes 15 bytes, ``0xf0`` and then each value
       15 lower down to ``0x1e``, and reads the FIFO flags after every
       write. The low five bits must equal the number of bytes written so
       far, 1 up to 15. A wrong count is an error; the loop goes on.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5d5d524-0x5d5d594`,
       :src:`sonic-usp-library-9.2.5 0x5d5d53c`,
       :src:`sonic-usp-library-9.2.5 0x5d5d564`,
       :src:`sonic-usp-library-9.2.5 0x5d5d574`
   * - The second FIFO loop reads 15 bytes. Each must equal the byte
       written in the same position, ``0xf0`` first, so the FIFO is first
       in and first out. After each read the low five bits of the flags
       must equal the bytes left, 14 down to 0. A wrong byte or count is
       an error. Any error ends the bring-up.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5d5d598-0x5d5d608`,
       :src:`sonic-usp-library-9.2.5 0x5d5d5d4`,
       :src:`sonic-usp-library-9.2.5 0x5d5d5e4`,
       :src:`sonic-usp-library-9.2.5 0x5d5d5b0`,
       :src:`sonic-usp-library-9.2.5 0x5d5d5c0`
   * - That bits 7:5 of the flags register are not checked, and that the
       FIFO is 16 bytes deep, are not shown by the test: it writes 15
       bytes, which fits a 16-byte FIFO.
     - *inferred*
     - The test routine above; a controller data sheet that defines the
       flags register.
   * - Whether the board's controller powers up with status zero and the
       FIFO empty, so the first checks pass without a reset command.
     - *unknown*
     - A read of the controller on a board before any software. The test
       follows its own initialisation, so a model needs both.

.. _sgi-sonic-usp-bringup:

Audio path
==========

This section is what the four final programs set up and do with their serial
ports. All of it is read from the shipped programs; what the converter box and
the digital input send is not documented. The DSP56001 manual is cited to
decode the register layouts, with the caveat that the board's part is
unknown. P:, X: and Y: addresses in this section and the next are in the
eight-channel final program of the DSP named, or of the first DSP where none
is, in the images at :src:`sonic-usp-library-9.2.5 0x530248`.

.. list-table::
   :header-rows: 1
   :widths: 40 14 46

   * - Fact
     - Rating
     - Source
   * - The first and second final programs write the serial port's control
       registers once at start-up: control register A (``X:0xffec``)
       ``0x006000`` and control register B (``X:0xffed``) ``0x00f100``. The
       third and fourth write A ``0x004001`` and B ``0x003900`` instead
       (third ``P:0xa02e`` and ``P:0xa030``, fourth ``P:0xa01c`` and
       ``P:0xa01e``). For the first two, A is 24-bit words with no
       frame-rate divider and no prescaler. B is receive and transmit
       enabled with both interrupts enabled, normal (not network) mode,
       separate transmit and receive clocks (asynchronous), continuous
       clock, one-bit frame sync for both directions, most significant bit
       first, and clock and frame sync taken from the pins. The DSP is
       therefore a slave of the converter's bit clock and frame sync.
     - *software expectation*
     - First DSP ``P:0x401e`` to ``P:0x4025``, second DSP ``P:0x8017`` to
       ``P:0x801e``;
       :src:`motorola-dsp56000-dsp56001-users-manual-1990 printed pp. 11-75 to 11-81`
   * - On a board of model 4 or higher whose record has the six-slot flag (a
       nonzero word at ``+0xfc``), the library sets the synchronous bit
       (``0x200``) in control register B for the first two DSPs before the
       program runs, so transmit and receive share clock and frame sync.
       Other boards keep ``0x00f100``.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5e02f00-0x5e02f90`,
       :src:`sonic-usp-library-9.2.5 0x5e03318`,
       :src:`sonic-usp-library-9.2.5 0x5e03438`
   * - The serial communication interface is set to receive and transmit
       enabled, receive interrupt enabled and 11-bit asynchronous words (one
       start bit, eight data bits, odd parity, one stop bit), with the baud
       divider in ``X:0xfff2`` patched by the host from the board's clock
       figure. That it is a command channel to the I/O adapter is
       *inferred*.
     - *software expectation*
     - Start-up code from ``P:0x4000``
   * - The converter-side frame is a ring of the slot count in the shared Y
       memory: ``Y:0xffc0`` for the first DSP, ``Y:0xffc8`` for the second.
       The receive data interrupt stores the word at the ring pointer and the
       transmit data interrupt takes the next word from the same ring, in
       place. The slot count is 2 for program-set codes 4 and 12, 6 for codes
       1, 9 and 10 when the board record's ``+0xfc`` word is nonzero, and 5
       otherwise. The host patches the ring modulus to the count minus one
       for the DSPs whose index in the board is 0 or 1. Both rings fit in
       eight words.
     - *software expectation*
     - ``P:0x0c``, ``P:0x10``, ``P:0x401e``;
       :src:`sonic-usp-library-9.2.5 0x5dfdf00`,
       :src:`sonic-usp-library-9.2.5 0x5e02fa0`
   * - Audio words are 24-bit signed fractions, processed with fractional
       multiply-accumulate. The programs choose no sample rate: the clock and
       frame sync come from outside, so 44.1 kHz and 48 kHz are properties of
       the converter box or the digital input. The library measures the rate
       afterwards from the second DSP's click counter and the board's clock
       figure.
     - *software expectation*
     - The second DSP's program;
       :src:`sonic-usp-library-9.2.5 0x5ddef00`
   * - The audio loop waits once per pass for an IRQB event, seen as bit 14
       of the port B direction register that the IRQB vector (``P:0x0a``)
       sets, and once for port B pin 14 to read high, after the loop has
       cleared the direction register. After each wait the program writes to
       ``Y:0xffff``, an address outside the DSP56001 peripheral map.
     - *software expectation*
     - ``P:0x0a``, ``P:0xd0``, ``P:0xdb``, ``P:0x116`` to ``P:0x11a``
   * - What drives the two inputs and what ``Y:0xffff`` is.
     - *unknown*
     - A schematic.
   * - The first two DSPs take serial port interrupts with the rings above;
       the first also runs the disk and SCSI routines and the second the
       filters, levels and rate conversion. The third polls its serial port
       (transmit-empty and receive-full flags) for command words, and
       serves the digital interface: command words, a bit-banged programming
       word, resynchronisation and the digital-input status decode. Its
       port also carries the samples, with the transmit and receive
       interrupts enabled (next row). The fourth moves
       outputs through the shared ring and its output matrix, and what it
       does with the serial port it configures at start-up was not decoded.
       These roles by name are *inferred*.
     - *software expectation*
     - The four final program images and their symbol tables
   * - DSP 2's port carries eight output channels and eight input channels
       in network mode, ten 24-bit slots a frame: control A ``0x6900`` and
       control B ``0x3900`` (the DSP takes clock and frame sync from the pin)
       or ``0x3930`` (it drives them). Output slots 0 to 7 are channels 0 to
       7 in order, slots 8 and 9 carry meter and status words, and the input
       frame's first eight words are inputs 0 to 7 and the last two status.
       Once the host sets bit 5 of ``X:0x03``, the DSP waits before each
       16-sample block until the transmit interrupt is at least 18 frames
       ahead of its write pointer, so it needs a running frame clock; the
       other DSPs wait for it at a barrier, and without the clock the click
       counter stops. That the port reaches the converter box is *inferred*;
       which physical channel each slot drives is *unknown*.
     - *software expectation* for the layout and the need for the clock
     - DSP 2's final program, the resource at
       :src:`sonic-usp-library-smoke-4.0.3 0x45f60`
   * - The model runs a frame clock on DSP 2's port while it is in network
       mode with ten slots, transmit or receive enabled, and not in command
       mode: 480,000 slots a second from the virtual clock, one transmit and
       one receive interrupt per slot, a received word of zero, frame sync
       status in slot 0. A word the DSP has not written by a tick goes out
       as silence. The rate is 48 kHz a frame (*inferred*, since the board
       has no rate register for it) and frame sync in slot 0 is *inferred*.
       Limitation: the clock does not follow the clock source the host
       selects, and DSPs 0 and 1, which take an external clock and frame
       sync, are left unclocked.
     - *approximation*
     - The rows above.
   * - The board has one clock, and what happens on it (a serial word sent,
       a slot, the on-chip timer, a fall of the port B pin 14 line) happens
       in order and at its own time, however late the emulator is. Each DSP
       runs on its own, and one that waits keeps its next event until the
       others have come that far. When the board falls too far behind, its
       clock slips, so it then plays slower than real time.
       Limitation: a DSP may be up to 12 microseconds ahead of the slowest
       one, so it can see what another one signals that much late. When one
       has changed a shared word another waits on, its next write to that
       word comes after the other has looked, where it can, so that a word
       set and cleared again at once is not missed.
     - *approximation*
     - A board capture of the DSPs' shared RAM traffic.
   * - The model plays output slots 0 and 1 as the left and right channels
       of a stereo 48 kHz stream to the host audio backend, one 24-bit
       sample shifted into a 32-bit one, and ignores slots 2 to 9. Slot n
       standing for box channel n + 1 is *inferred*. Limitation: eight
       channels are not played, and the samples keep the virtual clock's
       time, so a guest that runs slower than real time is heard slowed.
     - *approximation*
     - The rows above.
   * - The third DSP changes its serial port per purpose. Command words use
       control A ``0x4001`` (16-bit words) and B ``0xb930`` (network mode,
       the DSP drives clock and frame sync, receive interrupt on), or
       ``0xb130`` for several words at once (normal mode). The programming
       word is built as 24 words whose bits 8 and 12, then 0 and 4, carry the
       word's bits. The digital buffer mode loads A from ``Y:0x9fb7`` and B
       from ``Y:0x57``. The library's resynchronise routine sets ``Y:0x57``
       to ``0x3930`` (the DSP drives clock and frame sync) for clock source 2
       and ``0x3900`` (clock and frame sync from the pin) for any other, on
       model 4 and higher boards.
     - *software expectation*
     - Third DSP ``P:0x57c8`` to ``P:0x58d5``;
       :src:`sonic-usp-library-9.2.5 0x5da9028`
   * - What receives the command and programming words: the converter box, an
       AES transceiver or a clock generator.
     - *unknown*
     - A schematic.
   * - Clock selection. The library writes a source number 0 to 3 to the
       clock register at ``+0x48`` (:ref:`sgi-sonic-usp-control`) and, for
       sources 0, 1 and 3, first clears bits 5:4 of the third DSP's serial
       port control register B, so that DSP takes clock and frame sync from
       the pin. The resynchronise routine writes ``0x3930`` to that register
       for source 2 and ``0x3900`` otherwise. Source 2 is therefore the board driving the
       digital interface's clock, and the library selects it for its
       internal-clock request and in command mode, so it is the board's own
       clock (*inferred* from those uses). Sources 4 and 5, which the
       library's clock setting maps to for the first board, leave the
       register unchanged. What 0, 1 and 3 select is *unknown*; a board that
       is not the first uses 3.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5da8990`,
       :src:`sonic-usp-library-9.2.5 0x5da9028`,
       :src:`sonic-usp-library-9.2.5 0x5d8df90`,
       :src:`sonic-usp-library-9.2.5 0x5d8dea0`
   * - The 44.1 or 48 kHz choice is made in the I/O box. The library builds a
       mode word for the box from a box clock source; the low three bits of
       its first byte are the source number, and the third DSP sends the word
       as a command word. The box's clock sources, in the library's list
       order, are word sync, internal 44.1 kHz, internal 48 kHz and digital
       inputs 1/2 to 7/8. That the source numbers follow that order is
       *inferred*, and the upper fields of the word are *unknown*.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5d90d60`
   * - The library numbers I/O channels as ``(DSP index & 1) * n + 2 * n *
       board number``, with ``n`` per DSP set by the program set: 8 for code
       0, 4 for the eight-channel sets (codes 1 and 11), 2 for the
       four-channel and DSSD sets (codes 2 and 16) and 1 for the two-channel
       sets (codes 4 and 12). The first DSP therefore carries the first ``n``
       channels and the second the next ``n``. That the board record's word at
       ``+0xc`` is the board number is *inferred*.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5e01fa0`,
       :src:`sonic-usp-library-9.2.5 0x5dfceb0`,
       :src:`sonic-usp-library-9.2.5 0x5dfcf90`
   * - How a ring slot maps to a channel inside a DSP, what ring slot 0 holds
       (and the fifth and sixth slots), and what the frame registers do with
       the slot count minus one.
     - *unknown*
     - A schematic, or the converter box's protocol.

Host control of the final programs
==================================

After start-up the programs have no play, record or stop command. The host
drives them through four general mechanisms: memory writes, the
call-procedure mailbox, the update queue and the interrupt word.

.. list-table::
   :header-rows: 1
   :widths: 40 14 46

   * - Fact
     - Rating
     - Source
   * - Memory writes. The host command ``0x93`` and the fast single-word
       commands ``0x9a`` and ``0x9b`` patch X, Y and P words at the program's
       addresses. Most control state (gain, matrix, click limits, the
       interrupt mask at ``X:0x05``, whose default is ``0x23ce04``) is changed
       this way.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5dc5160`,
       :src:`sonic-usp-library-9.2.5 0x5dc0430`,
       :src:`sonic-usp-library-9.2.5 0x5de4750`
   * - The call-procedure mailbox. The host writes a P address to ``Y:0xfd``
       and sends host command ``0x92``; the DSP calls the routine from its
       main loop. It starts the transfer launcher, the digital-mode and
       resynchronise routines and the I/O command routines.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5de48c0`,
       :src:`sonic-usp-library-9.2.5 0x5dfb540`
   * - The update queue. Host command ``0x9d`` sends the address of a node in
       Y memory, and the DSP inserts it into a list headed at ``Y:0xef``
       ordered by the 48-bit time in the node's first two words, with the
       next pointer in the third. A node already in the list makes the DSP
       store the node address at ``P:0xbc0b`` and empty the list. That start
       and stop of play and record are scheduled this way is *inferred* from
       symbol names.
     - *software expectation*
     - ``P:0xbc0c`` to ``P:0xbc3f``
   * - All four programs consume the update queue the same way, at the end of
       every click after the interrupt word test. A node is three words in Y
       memory (click time high and low, next-node address) followed by a
       subroutine that ends in a return. The DSP takes the head from
       ``Y:0xef`` and treats it as damaged (saving it at ``X:0xe1`` and
       emptying the queue) if it is below ``X:0xe0``, at or above ``Y:0xe0``
       or equal to its own next pointer. It stops at the first node whose
       time is later than the click counter (``X:0x02`` and ``Y:0x02``), and
       otherwise makes the next pointer the head and calls the node. The
       third and fourth DSPs keep the bounds at ``X:0x50``.
     - *software expectation*
     - First DSP ``P:0xb8d0`` to ``P:0xb8f1``, ``P:0xbc0c``; second DSP
       ``P:0xb838``, ``P:0xba6f``; third DSP ``P:0x9ca8``, ``P:0x9eb0``;
       fourth DSP ``P:0x9c29``, ``P:0x9e00``
   * - The host builds a node and sends it as a block write of the node into Y
       memory, then the node address through the transmit data register,
       command ``0x9d`` and a wait for acceptance. The node code is assembled
       in host memory from DSP instruction words (a move of a constant into a
       register, then a move of the register to the target address). The
       senders are the instant-play start, the scrub rate and mode routines,
       the desk delay, the dynamics set-up, the envelope clock handler and
       the resynchronise routine. The host's instruction table was read only
       for its shape.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5dc3ba0`,
       :src:`sonic-usp-library-9.2.5 0x5dc6580`,
       :src:`sonic-usp-library-9.2.5 0x5dc6dc0`,
       :src:`sonic-usp-library-9.2.5 0x5de4a70`
   * - Play and record use sixteen disk slots that run on every click of the
       first DSP. At the start of a click the DSP writes the row word at
       ``X:0xe6`` to the dynamic RAM's row port, then each slot does one
       parallel move through ``Y:(r4)+``, where ``r4`` is the column word at
       ``X:0xe7`` with modulus ``X:0xe8`` (the page size minus one, set by the
       library). The column word is stored back, the click ends with a write
       to ``Y:0xd000`` and the row word advances. A slot reads dynamic RAM
       (play) or writes it (record) according to one read/write bit of its
       move instruction, which the library sets or clears in the program. The
       slot for a channel is the channel itself on a board with two overlays,
       otherwise ``((ch >> 1) & ~1) | (ch & 1)`` for channels with bit 1 clear
       (those with it set have no record slot), or ``ch - 8`` from 16 up on a
       board that supports DSSD. That the sixteen words of a click are one
       frame is *inferred*.
     - *software expectation*
     - ``P:0x43`` to ``P:0x9f``, ``P:0xb821`` to ``P:0xb823``, ``P:0xb91b``;
       :src:`sonic-usp-library-9.2.5 0x5db8040`,
       :src:`sonic-usp-library-9.2.5 0x5dfd7b0`
   * - An instant-play start (program-set code 11) queues an update at the
       play's start time that stores each channel's row cursor (``X:0x38`` up,
       as ``0xd000 | row``) and column cursor (``X:0x25`` up, as ``0xe000 |
       column``), derived from the start sample and the page size. A normal
       play sets no go word; it changes the channel's envelope with a block
       write and a queued switch-over.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5dd1220`,
       :src:`sonic-usp-library-9.2.5 0x5dfe190`,
       :src:`sonic-usp-library-9.2.5 0x5dd4cf0`,
       :src:`sonic-usp-library-9.2.5 0x5c1a460`
   * - How a start sample becomes cursor values for a normal play, the
       envelope table layout and the values a stop writes (a scrub rate and
       mode update, an envelope fade, the release of the play and its timers).
     - *unknown*
     - A capture of the update nodes and the host's writes across one start
       and stop.
   * - There is no per-buffer interrupt. The pacing interrupt is bit
       ``0x400`` of the interrupt word, the click timer: at the end of a
       click, when ``X:0x03`` bit 10 is set and the click counter plus the
       increment has reached the target at ``X:0x04`` and ``Y:0x04``, the DSP
       sets the bit. The host's timer queue then writes the next callback's
       time as the new target (or clears bit 10 when no callback remains) and
       clears the DSP's port C pin. Player and recorder buffer work runs from
       those callbacks. The other bits that matter are ``0x800`` (a SCSI or
       dynamic RAM count reached zero, one per finished transfer) and
       ``0x4000`` (the serial communication interface's transmit queue has
       emptied).
     - *software expectation*
     - ``P:0xb8b4`` to ``P:0xb8c8``;
       :src:`sonic-usp-library-9.2.5 0x5e09b50`,
       :src:`sonic-usp-library-9.2.5 0x5dd8640`
   * - At the end of each click the DSP tests ``Y:0x03`` against the mask at
       ``X:0x05`` and, if any bit matches, sets port C pin 2 (``X:0xffe5`` bit
       2), which the host sees as the board interrupt. The host reads each
       DSP's pin and then the word, and routes by bit: ``0x800`` a SCSI or
       dynamic RAM count reached zero, ``0x10000`` the scrub tick (every 256
       clicks, only while ``X:0x03`` bit 19 is set), ``0x4`` MPEG, ``0x400``
       the timer queue, ``0x200`` a message from the serial port. The host
       acknowledges by clearing the bit with the read-and-clear dispatch and
       then clearing port C pin 2 with the monitor's dispatch index 6.
       Further bits (``0x20000``, ``0x200000``, ``0xf0000``) are tested and
       their handlers were not pinned.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5de5cb0`, ``P:0x165``
   * - The record path beyond the direction bit, and the encoding of the
       stop's queued updates.
     - *unknown*
     - A capture of the update nodes across one start and stop.

Bring-up
========

The software that drives the board decides whether it is present, alive
and working in a fixed order. A model that passes it has to answer only
what is below. The library finds the board without a register read and
needs neither the serial EEPROM nor the EPROM. It then tests each DSP's
host port after a reset pulse, bootstraps a program into the four DSPs,
runs three diagnostic programs and the SCSI register self-test, and loads
the final programs. Every row is a *software expectation* unless marked:
no board was observed.

.. list-table::
   :header-rows: 1
   :widths: 40 14 46

   * - Fact
     - Rating
     - Source
   * - A board is found from the driver's device node and a nonzero
       mapping of the window. No register is read. A node that fails to
       open is retried through the system's driver loader, then a generic
       expansion node; if none opens there is no board and the library
       stops. A failed mapping is reported and ignored.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5e2d7a4`,
       :src:`sonic-usp-library-9.2.5 0x5e2d9b4-0x5e2da4c`,
       :src:`sonic-usp-library-9.2.5 0x5e21f54`,
       :src:`sonic-usp-library-9.2.5 0x5df8e34`,
       :src:`sonic-usp-library-9.2.5 0x5dfb10c`
   * - The board type the builder is given sets the board record's model
       byte: 3 for the older SSP-3 and 4 for this board.
       The byte decides the host-port bootstrap's ICR value, the
       diagnostics' expected operating-mode word and which DSP images
       the library picks. That the byte is a model number is *inferred*
       from its use.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5df7fa0-0x5df8208`,
       :src:`sonic-usp-library-9.2.5 0x5df815c-0x5df8164`
   * - When the library builds the board object it writes reset control
       7, SCSI glue 0, miscellaneous control 0 and clock mux 2, waits two
       ticks and writes reset control 0. It reads nothing.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5df79a0`,
       :src:`sonic-usp-library-9.2.5 0x5df7b8c`
   * - The serial EEPROM is never required. A failed read, or a serial
       number outside 1010 to 99999, prints a warning and gives the board
       an assumed serial number and revision. The library goes on. A
       model may leave the EEPROM word at zero.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5df9250`,
       :src:`sonic-usp-library-9.2.5 0x5de0d50`,
       :src:`sonic-usp-library-9.2.5 0x5df93b8-0x5df93c8`
   * - The EPROM window is never read. The board record stores its
       address, and the only routine that would read it has no caller:
       it has no entry in either global offset table, no direct call and
       no address in any data table. The kernel driver reaches only
       the miscellaneous control register, a DSP block and the interrupt
       word. So no signature, identification byte or checksum is tested.
       That the window is a leftover of the older boards' design is
       *inferred*. A different library release could differ.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5df7e8c`,
       :src:`sonic-usp-library-9.2.5 0x5df7ea4`,
       :src:`sonic-usp-library-9.2.5 0x5de3da0`
   * - Before any DSP is touched the library sets configuration 1 bit 6
       of the SCSI controller, reads its interrupt status, and reads it
       again after 10 ms. It checks neither value.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5d408c0`,
       :src:`sonic-usp-library-9.2.5 0x5d40860`,
       :src:`sonic-usp-library-9.2.5 0x5df97ec`
   * - The library resets the board before every DSP image load, which
       includes the start of each diagnostic phase, then tests each DSP's
       host-port reset state
       (:ref:`the registers and values <sgi-sonic-usp-host-reset>`). A
       DSP that fails twice is not an error at that step. The library
       clears a per-DSP flag halfword and a board-wide flag word, and
       returns success. Every
       later step skips a DSP whose halfword is zero, and nothing prints
       that the board as a whole is dead. The visible effect is a board
       whose programs never start. That the halfword means "alive" and
       the word "usable" is *inferred* from the stores and tests.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5df2f40`,
       :src:`sonic-usp-library-9.2.5 0x5df3004`,
       :src:`sonic-usp-library-9.2.5 0x5df3008`,
       :src:`sonic-usp-library-9.2.5 0x5dff528`,
       :src:`sonic-usp-library-9.2.5 0x5df7bdc`
   * - The DSP's halfword is 2 for the USP and 1 for the older board when
       the record is created, and the first diagnostic phase stores the
       same two values again once the board's static RAM passes. That the
       value is a RAM size class, 2 for 32 K words and 1 for 8 K, is
       *inferred*.
     - *inferred*
     - :src:`sonic-usp-library-9.2.5 0x5df7da8`,
       :src:`sonic-usp-library-9.2.5 0x5df7d44`
   * - After the diagnostics the library loads the final program set,
       starts it, and requires each program to answer a read of one of
       its own variables, then probes the SCSI bus.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5dfa380`,
       :src:`sonic-usp-library-9.2.5 0x5e02ca0`,
       :src:`sonic-usp-library-9.2.5 0x5d5f8c0`
   * - Whether any shipped release of the Discreet programs skips a
       diagnostic phase. The library sets only the skip flags for the
       fourth phase and, for the older board, the second, and no other
       writer was found.
     - *unknown*
     - A run of each release, or its configuration.

Diagnostic phases
-----------------

The library runs five phases in order and stops at the first that
fails. Phases 1 to 3 each reset the board, test the host ports and
bootstrap a program into all four DSPs of every board: a 482-word
program for phase 1, 501 words for phase 2 and 495 for phase 3, each
padded with zeros to 512 words. The SCSI register self-test runs after
phase 3 (:ref:`its rows <sgi-sonic-usp-scsi>`). Phase 4 is skipped. Phase
5 loads a monitor, which is the first-stage program of the host-port
description above, and checks nothing of its own. A phase that finds an
error reports it and the library returns the code of the last one.

.. list-table::
   :header-rows: 1
   :widths: 40 14 46

   * - Fact
     - Rating
     - Source
   * - By default every phase except the fourth runs, in the order 1, 2,
       3, SCSI self-test, 4, 5. The library sets the skip flag of the
       fourth phase unconditionally and of the second phase only for the
       older board. The result of the first failing phase ends the
       bring-up. A SCSI failure without status bit 7 is the exception
       described with the self-test.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5df9cd0`,
       :src:`sonic-usp-library-9.2.5 0x5df97a0-0x5df97b4`,
       :src:`sonic-usp-library-9.2.5 0x5df9e10-0x5df9e38`,
       :src:`sonic-usp-library-9.2.5 0x5df9e54-0x5df9e78`,
       :src:`sonic-usp-library-9.2.5 0x5df9e90-0x5df9eb8`,
       :src:`sonic-usp-library-9.2.5 0x5df9ed0-0x5df9f50`,
       :src:`sonic-usp-library-9.2.5 0x5df9d4c-0x5df9d74`
   * - The library waits on the host port by polling with a 10
       microsecond sleep, up to a limit in ticks: 30 ticks for the
       command-pending, receive-full and transmit-empty waits and 3000
       for the transmit-ready wait of the diagnostics. A tick is 1/60 s
       if the library's tick count is the Macintosh-style one, which is
       *inferred*. The monitor-command routines have the same code shape
       with the same instruction for their limit, so the same limit
       applies by inference.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5dbff00`,
       :src:`sonic-usp-library-9.2.5 0x5dc0800`,
       :src:`sonic-usp-library-9.2.5 0x5dc09d0`,
       :src:`sonic-usp-library-9.2.5 0x5dc0ac0`,
       :src:`sonic-usp-library-9.2.5 0x5df7b74`
   * - Phase 1 is a handshake driven by the DSP. The program raises HF2,
       ISR bit 3, with a word in the three receive bytes. The host polls
       ISR up to 1,000,000 times for bit 3 or bit 4 and does not look at
       RXDF. It reads the word high byte first, writes ICR ``0x08`` and
       polls up to 9,999 times for HF2 to fall, then writes ICR 0. The
       DSP program drops HF2 when it sees the host's HF0. HF3 in place of
       HF2 means an error report: the host acknowledges the same way and
       reads further words to describe the error.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5db19a0`,
       :src:`sonic-usp-library-9.2.5 0x5db1c20`
   * - The words phase 1 expects from each DSP in turn, every one
       acknowledged as above: first an empty handshake whose word is not
       looked at; ``0x00a5a5a5``; ``0x005a5a5a``; the operating-mode word
       of the DSP, 0 for this board and 2 for the older board when a
       second option word in its record is zero; eight words, each any
       non-negative value; two alias counts, both 0; the word 2; and a
       last non-negative word. The library then stores 2 in the DSP's
       halfword. The DSP never raises HF3 on a passing run. A missing
       handshake, a wrong fixed word or a nonzero count fails the phase,
       and the library goes on to the next DSP.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5db1db0`,
       :src:`sonic-usp-library-9.2.5 0x5db1e34`,
       :src:`sonic-usp-library-9.2.5 0x5db1e58-0x5db1e74`,
       :src:`sonic-usp-library-9.2.5 0x5db1f64-0x5db1f7c`,
       :src:`sonic-usp-library-9.2.5 0x5db1fec-0x5db2020`,
       :src:`sonic-usp-library-9.2.5 0x5db2074-0x5db22e8`,
       :src:`sonic-usp-library-9.2.5 0x5db2358`,
       :src:`sonic-usp-library-9.2.5 0x5db24d0`,
       :src:`sonic-usp-library-9.2.5 0x5db2538`,
       :src:`sonic-usp-library-9.2.5 0x5db2708`
   * - The words come from the program's tests: four patterns over 256
       words of X and Y memory at address 0, and over 4096 words at
       ``0x3000``, then the counts of aliases in ``0x3000`` to
       ``0x3fff``, then a random-pattern test of 32768 words of external
       memory. Word 2 means the program found 32 K words. A model that
       runs the real programs has to supply that memory; one that scripts
       the DSP only has to send the words. The values of the eight words
       were not decoded to the exact numbers, and the library accepts
       any.
     - *inferred*
     - The first diagnostic program as the library embeds it,
       :src:`sonic-usp-library-9.2.5 0x530248`. The program was decoded,
       not run.
   * - The operating-mode word is the DSP's operating-mode bits. Mode 2 is
       the manual's normal expanded mode, and the older board's program
       writes its bus control register differently from the USP's. Which
       processor reports mode 0 on this board is not known.
     - *inferred*
     - :src:`motorola-dsp56000-dsp56001-users-manual-1990 printed p. 6-13`
   * - Phase 2 uses no flags. Its program is a monitor with the host
       receive and command interrupts enabled and the DSP's own request
       word at ``Y:0x0014``, which the program polls: the library writes a
       routine's address to it and the program calls the routine and
       clears it. The library writes ``0x1111`` to the bus control
       register at ``X:0xfffe`` of all four DSPs, then for each of four
       writer DSPs fills 2048 words with an ascending pattern at
       ``Y:0xf000``, waits up to 100 reads of the request word for it to
       return to zero, and for each of the four DSPs runs the compare
       routine the same way. The patterns are ``0x89abcd``, ``0x765432``,
       ``0xdcba98`` and ``0x234567``. A word the compare finds wrong is
       reported through ``Y:0x001b``, which must read zero. A timeout, or
       any reported word, fails the phase. The test only passes if all
       four DSPs see one memory at ``Y:0xf000``.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5db4ea0`,
       :src:`sonic-usp-library-9.2.5 0x5db47b0`,
       :src:`sonic-usp-library-9.2.5 0x5db49f4-0x5db4a24`,
       :src:`sonic-usp-library-9.2.5 0x5db4a78`,
       :src:`sonic-usp-library-9.2.5 0x5db4aa0-0x5db4b14`,
       :src:`sonic-usp-library-9.2.5 0x5db4b1c`,
       :src:`sonic-usp-library-9.2.5 0x5db4b44-0x5db4b70`,
       :src:`sonic-usp-library-9.2.5 0x5db4bec`,
       :src:`sonic-usp-library-9.2.5 0x5db4c64-0x5db4dd4`,
       :src:`sonic-usp-library-9.2.5 0x5db4e6c`
   * - Phase 3 exercises the dynamic RAM through DSP 0 only, one byte lane of
       the 24-bit word at a time. The host sets a lane mask at ``X:0x23``,
       then sends five words: ``0xd000`` plus the first row, the row
       count, ``0xe000`` plus the first column, the column count and a
       data word, and writes CVR ``0x94`` to fill, ``0x95`` to check,
       ``0x96`` to fill with a sequence derived from the data word and
       ``0x97`` to check that sequence. A passing check replies with one
       word, 0. A failing check replies with ``0xd000`` plus the row,
       ``0xe000`` plus the column and the word found, and the sequence
       check adds the word expected. The library waits for CVR bit 7 and
       RXDF as above, and then for up to 1200 more ticks.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5db5b50`,
       :src:`sonic-usp-library-9.2.5 0x5db4f30`,
       :src:`sonic-usp-library-9.2.5 0x5db5040`,
       :src:`sonic-usp-library-9.2.5 0x5db5150`,
       :src:`sonic-usp-library-9.2.5 0x5db53f0`
   * - The memory the third program tests is two windows on DSP 0's bus:
       a write at ``X:0xd000`` plus a row address, and accesses at
       ``Y:0xe000`` plus a column address, with a write to the address
       held at ``Y:0x0021`` ending a row. That is a reading of the
       program's code and no more.
     - *inferred*
     - The third diagnostic program,
       :src:`sonic-usp-library-9.2.5 0x530248`.
   * - The monitor loaded by phase 5 is the first-stage monitor
       described above. Its result is the result of the load.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5df9d4c-0x5df9d74`
   * - Whether the shared memory of phase 2 is as large as 2048 words,
       and whether the same memory shows in X and in Y.
     - *unknown*
     - The board's schematic, or a hardware read.
   * - What each phase-1 word the library accepts without a value is on
       the real program, and the exact DSP timing.
     - *unknown*
     - A trace on a board. No library code uses the values.

Diagnostic step by step
-----------------------

The steps below are what a test of the host port can assert. A register
value is the byte at the first address of its window word (bits 7:0 of the little-endian word). The DSP column is what
the library requires, not how a DSP produces it.

.. list-table::
   :header-rows: 1
   :widths: 40 14 46

   * - Fact
     - Rating
     - Source
   * - In phase 1 the host never writes CVR, which stays at ``0x12``, and
       never reads IVR. ICR is ``0x00`` except for the ``0x08`` pulse
       inside each handshake. The host does not test RXDF: the word must
       already be in the three receive bytes when HF2 or HF3 reads high.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5db19a0`,
       :src:`sonic-usp-library-9.2.5 0x5db19e8-0x5db1a00`
   * - The ISR poll for HF2 or HF3 has no sleep and gives up after
       1,000,000 reads, which fails the phase. The poll for the flag to
       fall after the ``0x08`` pulse gives up after 9,999 reads, and
       ICR has been returned to 0 by then. The DSP program raises its flag,
       waits for HF0 to read high, lowers the flag, then waits for HF0 to
       read low, so the host's ICR write of 0 is what lets it go on.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5db19ac`,
       :src:`sonic-usp-library-9.2.5 0x5db19b8`,
       :src:`sonic-usp-library-9.2.5 0x5db19c0`,
       :src:`sonic-usp-library-9.2.5 0x5db19d8`,
       :src:`sonic-usp-library-9.2.5 0x5db1b14`,
       :src:`sonic-usp-library-9.2.5 0x5db1b3c-0x5db1b5c`,
       :src:`sonic-usp-library-9.2.5 0x5db1b64-0x5db1b6c`,
       :src:`sonic-usp-library-9.2.5 0x5db1a24`,
       :src:`sonic-usp-library-9.2.5 0x5db1a60-0x5db1a7c`,
       :src:`sonic-usp-library-9.2.5 0x5db1a84-0x5db1a8c`
   * - On the HF3 path the library returns the word negated when it is 1
       or more. A negative result starts an error report of further
       handshakes. More than 32 reported memory errors end phase 1 for
       the board. A passing run needs none of this.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5db1a2c-0x5db1a38`,
       :src:`sonic-usp-library-9.2.5 0x5db2074-0x5db22e8`
   * - The first diagnostic program's start-up sets its status register to
       mask interrupts, enables the host interface, clears the stack
       pointer, sets port C control to 3, 4 and 0, and never enables the
       host interrupts. Its reset vector jumps to ``P:0x40``. Its host
       command at ``P:0x24`` resets the DSP and jumps to ``P:0``, and at
       ``P:0x26`` and on a stack error it restarts at ``P:0x40``. Its
       other vectors return. The handshake and its words are produced by
       the routine at ``P:0x1d3``.
     - *software expectation*
     - The first diagnostic program in the library's embedded resource
       fork, :src:`sonic-usp-library-9.2.5 0x530248`.
   * - Phase 2 sends no flags. Every access is a monitor memory move, sent
       as three bytes per word after ISR bit 1 reads 1. A write of
       ``X:0xfffe`` to each of the four DSPs sends ``0x000001``,
       ``0x10fffe`` and ``0x001111``, waits for ISR bit 2, writes CVR
       ``0x93`` and waits for CVR bit 7 to clear. The limit is 30 ticks
       for each wait, which for the transmit-ready wait is *inferred*
       from the code shape of the monitor-command routines.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5db49f4-0x5db4a24`
   * - For each writer DSP w from 0 to 3 the library writes ``X:0x1a`` to
       the pattern (``0x89abcd``, ``0x765432``, ``0xdcba98``,
       ``0x234567``), ``X:0x18`` to ``0xf000`` and ``X:0x19`` to 2048 on
       all four DSPs, each as ``0x000001``, the address word and the data.
       It writes ``Y:0x14`` on DSP w to ``0x000095``, the fill routine's
       address, and polls ``Y:0x14`` on DSP w, at most 100 reads, until it
       returns 0. Each poll read first requires RXDF to read 0, and sends
       ``0x000001`` and ``0x400014``. The DSP fills 2048 words from
       ``Y:0xf000`` with the pattern, increasing by one per word, then
       writes 0 to ``Y:0x14``.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5db4a78`,
       :src:`sonic-usp-library-9.2.5 0x5db4a64`,
       :src:`sonic-usp-library-9.2.5 0x5db4aa0-0x5db4b14`,
       :src:`sonic-usp-library-9.2.5 0x5db4b1c`,
       :src:`sonic-usp-library-9.2.5 0x5db4b44-0x5db4b70`,
       :src:`sonic-usp-library-9.2.5 0x5db4bc4`,
       :src:`sonic-usp-library-9.2.5 0x5db4be0`
   * - For each reader DSP r and each block address ``0xf000`` then
       ``0xf800``, the library writes ``X:0x18`` to the block address (that
       write goes to DSP 3 only), writes ``Y:0x14`` on DSP r to
       ``0x0000a0``, the compare routine's address, and polls ``Y:0x14``
       up to 100 reads for 0. While it polls it also reads ``Y:0x1b``,
       the address of a wrong word, which must read 0. A nonzero value is
       reported and the library writes 0 back. After 10 reports it writes
       ``0xffffff`` to ``Y:0x1c``. The compare routine reads 2048 words
       from ``Y:`` the block address and checks them against the pattern
       plus the word index.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5db4b94`,
       :src:`sonic-usp-library-9.2.5 0x5db4abc`,
       :src:`sonic-usp-library-9.2.5 0x5db4bec`,
       :src:`sonic-usp-library-9.2.5 0x5db4c64-0x5db4dd4`
   * - A routine that does not return to 0 within 100 reads fails phase 2
       at once. Wrong words the compare reports are counted and fail the
       phase after every board has run.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5db4c1c`,
       :src:`sonic-usp-library-9.2.5 0x5db4de4`,
       :src:`sonic-usp-library-9.2.5 0x5db4e6c`,
       :src:`sonic-usp-library-9.2.5 0x5db4e90`
   * - Phase 3's host sequence for each byte of the 24-bit word, in the
       order low, middle, high: write the byte's mask to ``X:0x23``; for
       the data words ``0xadadad`` (twice), ``0xdadada``, ``0xffffff`` and
       ``0x000000`` fill one cell at row 0 and column 0 and check it,
       which must reply 0; size the memory, then run a long pass that
       fills and checks two rows with ``0xa5a5a5`` and ``0x5a5a5a``, each
       reply 0. The fill and check commands are the five-word commands
       above, and each cell is compared under the mask.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5db5c60-0x5db6370`,
       :src:`sonic-usp-library-9.2.5 0x5db61cc-0x5db62e0`
   * - After the three bytes the library writes ``X:0x23`` to
       ``0xffffff``, then runs walking ones and walking zeros on rows 0 to
       3 (24 patterns each, over N columns) and the random fill and check
       on every row 0 to N-1 with the seed ``0xabcdef`` plus the row. All
       replies must be 0. N comes from the middle byte's size, as
       described under the memory.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5db6894-0x5db69fc`,
       :src:`sonic-usp-library-9.2.5 0x5db6a04-0x5db6b78`,
       :src:`sonic-usp-library-9.2.5 0x5db6b80-0x5db6cb4`

Memory the DSPs see
-------------------

Which memories belong to one DSP and which are shared, as the library and
the DSP programs require them. DSP addresses are written P:, X: and Y:.

.. list-table::
   :header-rows: 1
   :widths: 40 14 46

   * - Fact
     - Rating
     - Source
   * - External program memory (``P:0x4000`` up) belongs to one DSP
       each. The four final programs put different code at the same
       addresses (180 words at ``P:0xb800`` in the first, 28 in the
       second, 140 at ``P:0x9c00`` in the third, 13 in the fourth) and the
       library loads each through its own DSP's host port. Shared program
       memory would let each load overwrite another DSP's code. The
       physical arrangement is *inferred*.
     - *software expectation*
     - The final programs in the embedded resource fork,
       :src:`sonic-usp-library-9.2.5 0x530248`; the second-stage loader,
       :src:`sonic-usp-library-9.2.5 0x5e002a0`
   * - External X and Y data memory the programs use, and the static RAM
       the first diagnostic phase tests, belong to one DSP each. The
       phase tests and records the memory size for each DSP in turn and
       nothing makes one DSP read another's. How X and Y share it is
       the next subsection's account, and whether it is one RAM or two is
       *unknown*.
     - *inferred*
     - :src:`sonic-usp-library-9.2.5 0x5db1db0`
   * - Memory at ``0xf000`` to ``0xf7ff``, 2048 words, is seen by all four
       DSPs. Phase 2 has each DSP in turn write it and every DSP read it
       back and compare. The final programs use it as a four-processor
       buffer: the third sets a pointer to ``0xf000`` and writes through
       it, the fourth reads it back, and the first carries a 128-word data
       segment there. The writer uses Y and the reader X for the same
       locations, so the memory answers in both spaces.
     - *software expectation* for the requirement; the physical memory
       and the both-spaces reading are *inferred*
     - :src:`sonic-usp-library-9.2.5 0x5db47b0`,
       :src:`sonic-usp-library-9.2.5 0x5db4a78`
   * - DSP 3 in phase 2 also reads ``Y:0xf800`` to ``0xffff`` against the
       values written only at ``0xf000`` to ``0xf7ff``. The phase's host
       code writes the block address to DSP 3 only, so the test passes
       only if ``0xf800`` to ``0xffff`` read back as ``0xf000`` to
       ``0xf7ff``. That fits a 2048-word memory that repeats at +0x800 for
       DSP 3's address lines, or one decoded for the whole of ``0xf000``
       to ``0xffff``. The diagnostic's other DSPs never read it; the
       final programs' use is in the subsection on the range below.
     - *inferred*
     - :src:`sonic-usp-library-9.2.5 0x5db4b94`,
       :src:`sonic-usp-library-9.2.5 0x5db4abc`,
       :src:`sonic-usp-library-9.2.5 0x5db4e10`
   * - A static RAM window at ``0xc000`` to ``0xcfff`` (4096 words) and the
       SCSI controller's data port at ``X:0xc000`` are used by the first
       DSP's final program only. The other final programs have no operand
       at ``0xc000``, ``0xd000`` or ``0xe000``. The third diagnostic
       program, which phase 3 loads into all four DSPs, loads ``0xc000``
       and ``0xd000`` at start-up and reaches the dynamic RAM through its
       host commands ``0x26`` to ``0x2e``, and a program of the older
       generation writes ``Y:0xc000`` and ``Y:0xd000``. So all four DSPs
       need a path to the dynamic RAM, which is *inferred*. That the
       static RAM window is reached from DSPs other than the first rests
       on the older generation's program alone, since the third
       diagnostic program selects ``0xc000`` only in the older board's
       mode.
     - *software expectation* for what the programs address
     - The third diagnostic program, :src:`sonic-usp-library-9.2.5 0x530248`
   * - Dynamic RAM, a row word at ``X:0xd000`` plus the row and column
       accesses at ``0xe000`` plus the column, is driven only through DSP
       0 by the library. The diagnostic program on the other three DSPs has
       the same dynamic RAM code and runs its refresh routine four times at
       start-up, so each of the four executes dynamic RAM cycles in that
       phase. That all four have a path to it, or that the idle DSPs'
       cycles reach nothing, is *inferred*. The board wiring is *unknown*.
     - *inferred*
     - :src:`sonic-usp-library-9.2.5 0x5db5b50`

DSP external program memory the second-stage monitor needs
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

In phase 5 the library loads a minimal monitor into the DSPs' on-chip
program RAM, then writes the second-stage monitor to every DSP with the
minimal monitor's memory-move command and soft-resets them. The rows below
come from the shipped Smoke 4.0.3 libraries and DSP resources, not from a
board.

.. list-table::
   :header-rows: 1
   :widths: 56 14 30

   * - Fact
     - Rating
     - Source
   * - The five segments of the second-stage monitor, 818 words, are
       written to ``P:0x3040`` to ``0x3371`` and run there. After the soft
       reset the reset vector jumps to ``P:0x32db``; the monitor copies
       ``P:0x3332`` to ``0x3371`` over the vector table at ``P:0``, sets
       the host control register to 5 and waits at ``P:0x3040``. So
       ``P:0x3040`` to ``0x3371`` must hold what is written. Nothing
       compares or checksums the words after they are written.
     - *software expectation*
     - The library's DSP build routine and the routine it calls to write
       the monitor to every DSP and reset them:
       :src:`sonic-usp-ssp-library-smoke-4.0.3 0x5ffc1d88 0x5ffc6ed0`;
       the monitor's resource in
       :src:`sonic-usp-library-smoke-4.0.3 0x45f60`
   * - The final programs' highest program segment ends at ``P:0xbecb``
       (``P:0xbe60`` to ``0xbecb``), so ``P:0x4000`` to ``0xbecb`` must hold
       what is written.
     - *software expectation*
     - :src:`sonic-usp-library-smoke-4.0.3 0x45f60`
   * - Nothing sizes or tests P memory: the diagnostics test only X and Y,
       and no shipped image loads code at ``P:0x0200`` to ``0x303f``,
       ``0x3372`` to ``0x3fff`` or ``0xc000`` up. Whether RAM answers
       there is *unknown*.
     - *unknown*
     - The same libraries.
   * - ``P:0x4000`` to ``0xbfff`` is the same cells as X and Y there. The
       third DSP's final program reads program words at ``Y:0x56ec`` to
       ``0x56f3``, which the library loads only as ``P:0x56ec`` up, and
       writes them over its own code at ``P:0xac``, ``0xad`` and ``0xca`` to
       ``0xd9`` to choose how each channel is mixed (``P:0x5705``,
       ``P:0x5723``, ``P:0x5741``, ``P:0x575f``). All four programs also
       keep the two apart by hand: on each DSP the first data word the
       library loads follows the last program word (``0xbe88``, ``0xbc71``,
       ``0x5f00`` and ``0x9f9e``, and ``0x9eee``). That one RAM serves all
       three spaces is *inferred*.
     - *software expectation* for the reads
     - :src:`sonic-usp-library-smoke-4.0.3 0x45f60`
   * - Whether P aliases X or Y below ``0x4000``.
     - *unknown*
     - A program that depends on it, or a schematic.
   * - "Processor 0 dead entering getBBLinkage" comes after the board
       routine's first write (``X:0xffe4``) fails, and -550 is loaded in
       the memory-write routine's wait to send the third word. That fits a
       DSP that stopped reading its host port, and that a DSP fetching
       instructions from empty program memory causes it is *inferred*.
     - *inferred*
     - :src:`sonic-usp-ssp-library-smoke-4.0.3 0x5ffbd9e0 0x5ffbda80 0x5ff90cc0`
   * - The model gives each DSP one RAM at ``0x4000`` to ``0xbfff`` in P, X
       and Y, and separate program RAM at ``P:0x0200`` to ``0x3fff`` and
       ``P:0xc000`` up. Limitation: of the separate part only ``P:0x3040`` to
       ``0x3371`` is required, and the rest answers although nothing shows it
       does.
     - *approximation*
     - The rows above.
   * - The host queues update nodes for a DSP: it writes each node into Y
       memory and links it from the queue head at ``Y:0x5f``, and the DSP's
       update routine (``P:0x9ca8``, calling the node at ``P:0x9cbf`` on the
       third DSP) runs the node's code as program words, which the one RAM
       above allows.
     - *software expectation*
     - The library's update-node routines and the update routine in the
       third DSP's final program, the resource at
       :src:`sonic-usp-library-smoke-4.0.3 0x45f60`

DSP 2's serial port in the command path
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

After the final programs load, the library sends its first commands to the
external audio boxes through DSP 2's synchronous serial port (SSI). The
rows below come from the shipped Smoke 4.0.3 SSP library and DSP
programs, not from a board. The register names and bit positions are the
DSP56001's (:src:`motorola-dsp56000-dsp56001-users-manual-1990`, the
serial-port chapter).

.. list-table::
   :header-rows: 1
   :widths: 56 14 30

   * - Fact
     - Rating
     - Source
   * - DSP 2 sets its port to 16-bit words in network mode (CRA
       ``0x4001``, CRB ``0xb930``): the receive interrupt enabled, the
       receiver and transmitter enabled, and the DSP driving the transmit
       clock and frame sync while the receive lines are inputs. IPR is
       ``0x000400`` while it polls, which leaves the serial port's
       interrupts disabled, and ``0x007406`` afterwards, whose serial
       port field (bits 13:12) is 3, level 2.
     - *software expectation*
     - DSP 2's final program, the resource at
       :src:`sonic-usp-library-smoke-4.0.3 0x45f60`
   * - The library's command send (:src:`sonic-usp-ssp-library-smoke-4.0.3
       0x5ff777d0`) runs a routine in DSP 2's program (at ``P:0x57c8``)
       that writes a command word to the transmit register and polls the
       transmit-data-empty flag (SSISR bit 6, TDE) up to 300 times per
       word. A word whose flag never shows makes the send return -15715 (``0x5ff77904``); the command-group send
       (``0x5ff77910``) and the resynchronise routine (``0x5ff77598``,
       ``0x5ff777a4``) return it the same way. Nothing checks a reply.
       The box scan at ``0x5ff5c988`` is the first caller, with three
       commands, so a flag that never shows costs 900 reads.
     - *software expectation*
     - :src:`sonic-usp-ssp-library-smoke-4.0.3 0x5ff777d0`
   * - The same program's receive interrupt, at ``P:0x000c``, stores the
       receive register (``X:0xffef``) in a cell the library reads back,
       taking bits 23:8 as the 16-bit word. A separate sync routine in the
       program polls up to 600 times for TDE with the transmit frame sync
       flag (TFS, bit 2), or for the receive data flag (RDF, bit 7) with
       the receive frame sync flag (RFS, bit 3), with CRB ``0x3930`` or
       ``0x3900``.
     - *software expectation*
     - The same program and library routines
   * - Play in Smoke 4.0.3 uses DSP 2's serial communication interface to send
       time code. The host stores a routine's address at ``P:0x19``, the
       second word of the transmit interrupt's vector, a ten-byte frame at
       ``X:0x5460`` that ends in ``0xfc`` and ``0xbf``, the divider ``0x06b7``
       in ``X:0xfff2`` and then ``0x1200`` (transmitter and its interrupt on,
       8-bit synchronous words) in ``X:0xfff0``, and sets bit 1 of port C's
       control register, which gives the pin to the interface. It then reads
       the frame back every video frame. At 66 MHz that divider sends 4796
       bits a second, twice the 80 bits of a time code frame at
       29.97 frames a second. That the two last bytes are the sync word of
       longitudinal time code is *inferred*.
     - *software expectation*
     - Observed 2027-01-01: the host port while Smoke 4.0.3 plays a clip on
       the model, IRIX 6.5 on an Octane;
       :src:`motorola-dsp56000-dsp56001-users-manual-1990 printed pp. 11-11 to 11-24`
   * - The model has the interface's transmitter: a byte written to ``X:0xfff3``
       to ``0xfff6`` goes out at the rate the clock register gives, TDRE is set
       again in the middle of its second bit (two sixteenths into the first
       data bit in the asynchronous modes), and the interrupt at ``P:0x18`` is
       pending while TDRE and TIE are set and IPR bits 15:14 are not 0.
       Limitation: the bytes go nowhere, nothing is ever received, and the
       interface's timer interrupt and a clock from the pin are logged as
       unimplemented.
     - *approximation*
     - :src:`motorola-dsp56000-dsp56001-users-manual-1990 printed pp. 11-11 to 11-24`.
       A schematic would show what the pin drives.
   * - The model gives each DSP the DSP56001's serial port registers:
       CRA, CRB, the status register, the transmit register and the
       receive register, with the control registers read back as written.
       TDE is set by a reset. A write to the transmit register clears TDE,
       and sets it again one word later, by default 64 DSP cycles (1.92
       microseconds), which is an arbitrary choice; the exception is at the
       end of this row. TE and RE
       gate neither the flags nor the interrupts, which follow TDE and RDF
       alone, as the manual gives. A write with TE clear also clears TDE and sets it
       again; the manual leaves TDE clear then, so that is the model's own
       choice. RFS goes with the word in the receive register and stays until the
       next word replaces it, as the manual has it
       (:src:`motorola-dsp56002-users-manual-1993 section 6.4.2.3.4`): it is set
       for a word from a frame's first slot on DSP 2's frame clock, which comes
       when that slot is over, and for
       every word an audio box answers with; TFS is described in the next
       row. The receive register takes a word from a device on the port, when RE is set at the time;
       a word that arrives while RDF is set is dropped and sets ROE. A
       read of the receive register clears ROE, where the manual also
       wants the status register read first, and ROE does not select the
       exception vectors (``0x0e`` and ``0x12``), which are never used. The
       transmit interrupt
       (vector ``0x10``) is pending while TDE and CRB bit 14 are set, and
       the receive interrupt (``0x0c``) while RDF and CRB bit 15 are, each
       only when IPR's field for the port (bits 13:12) is not 0 and at the
       level that field gives; a word that was already waiting interrupts
       when IPR changes to allow it. Transmit underrun (bit 4) never sets,
       and the port's clocks are not modelled. A word takes 64 DSP
       cycles, except in normal mode with the clock from the pin, which is
       how DSPs 0 and 1 use it: there it takes a sixth of a 48 kHz frame,
       since the converter sets the pace and the six-word ring of the final
       programs holds one of its frames (*inferred*).
       Limitation: six words and 48 kHz are fixed, though the ring can have
       two or five words and the clock source can give another rate, and
       outside DSP 2's frame clock and the box replies no word sets RFS.
     - *approximation*
     - The rows above and the user's manual
   * - TFS is set in the first time slot of a frame and clear in the others
       (:src:`motorola-dsp56002-users-manual-1993 printed p. 6-94`), in
       network mode (CRB bit 11) with the frame rate divider (CRA bits
       12:8, DC) giving DC + 1 slots
       (:src:`motorola-dsp56002-users-manual-1993 printed pp. 6-87 and 6-92`);
       it does not depend on TDE or TE. In normal mode the manual has it
       read 1 while data is transmitted and clear after reset; the model
       reads 1 always, right after reset too. A DC of 0 is the manual's
       on-demand case, which the model treats as one slot. The model
       counts slots of 64 DSP cycles on the DSP's own time, so TFS is set
       while the slot number is a multiple of DC + 1, and a read in network
       mode wakes the DSP at the next slot if it has gone idle on a flag
       loop. While DSP 2's frame clock runs, TFS follows its slots instead.
       Limitation: the slot length is the model's choice, 64 cycles,
       not a rate derived from the clock registers, and slots keep counting
       whether or not TE or RE is set.
     - *approximation*
     - The manual pages cited
   * - DSP 2's final program writes a zero word to the transmit register,
       then polls SSISR bit 2 up to 600 times; the library returns -15715
       when the polls run out. The model shows TFS in network mode with
       CRA ``0x6900``, ten slots a frame, once in ten slots, which a
       600-poll loop covers many times over. That the polled flag is why
       the library failed is *inferred* from the routine's shape and
       not traced.
     - *software expectation* for the routine, *inferred* for the cause
     - :src:`sonic-usp-ssp-library-smoke-4.0.3 0x5ff77060`: its only load
       of -15715 is at ``0x5ff77598``, in the delay slot of the branch at
       ``0x5ff77594``, reached from the branch at ``0x5ff77160`` after the
       read of the DSP word at ``0x5ff7714c``

Pin 14 and IRQB in the final programs
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

The rows below come from the shipped Smoke 4.0.3 SSP library and DSP
programs, not from a board. Addresses are program-memory words of each
DSP's final program.

.. list-table::
   :header-rows: 1
   :widths: 56 14 30

   * - The first DSP's program, after the three other DSPs have set and
       cleared their flags in the shared memory at ``Y:0xfffc`` to
       ``0xfffe``, sets ``Y:0xffff`` and waits for them to clear again and
       for port B pin 14 (``P:0x11a``) before clearing it.
     - *software expectation*
     - DSP 0's final program, the resource at
       :src:`sonic-usp-library-smoke-4.0.3 0x45f60`
   * - Pin 14 and IRQB on DSPs 0 and 1 follow DSP 2's port B pin 14
       output; they are not a free sample clock. On the first board the
       host patches DSP 2's start-up so its pin 14 is an output (the
       immediate at ``P:0xa00c`` goes from 0 to ``0x4000``). Once per pass
       DSP 2 drives the pin low at ``P:0x48`` and high at ``P:0x4b``. On
       later boards the host replaces DSP 0's wait at ``P:0x118`` and
       DSP 1's at ``P:0x14c`` with NOPs. DSP 3 writes the same pulses but
       its pin stays an input.
     - *software expectation*
     - The programs above
   * - DSP 2's pin 14 is the line DSPs 0 and 1 read on pin 14 and take on
       IRQB, not inverted. Only DSPs 0 and 1 enable IRQB, on the negative
       edge.
     - *inferred*
     - The programs above
   * - The window between DSP 0's direction-register write at
       ``P:0x116`` and its pin read at ``P:0x118`` is safe on hardware
       because of the programs' barrier ordering: DSP 2 pulses at
       ``P:0x48`` before it sets its barrier flag at ``P:0x1be``; DSP 0
       reaches ``P:0x116`` only after it sees that flag; DSP 2 cannot
       start its next pass until ``Y:0xffff`` reads 0 (``P:0x1ed``) and
       DSP 0 writes that 0 at ``P:0x11a``, after the window. DSP 1's
       window at ``P:0x14b`` to ``P:0x14c`` is covered the same way.
       Whether the host's DSP start order protects DSP 1 on the first pass
       is *unknown*.
     - *inferred*, from instruction order
     - The programs above
   * - The model keeps one level per board, equal to DSP 2's pin 14
       output: high at reset, and high whenever DSP 2's direction bit 14
       is 0, otherwise DSP 2's data register bit 14. A fall of the level
       latches IRQB on DSPs 0 and 1, at the level IPR's IRQB field
       (bits 4:3) gives, and not at all when the field is 0; the field's
       trigger mode (bit 5) is ignored. A read of pin 14 through the data
       register returns the DSP's own latch where its direction bit 14 is
       1 and the level otherwise. An output on DSP 0 or 1 never changes
       what another DSP reads. The serial ports' frame syncs are not
       driven. Limitations: how a second board gets the edge, and how the
       board stops a low from DSP 0 or 1 fighting DSP 2's output, are
       *unknown* and not modelled; what paces DSP 2 at the sample rate on
       the board is not traced, and the model paces it by its serial port
       word timer and its waits alone.
     - *approximation*
     - The rows above; a schematic would settle the wiring

Shared memory at 0xf800 to 0xffff in the final programs
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

The rows below come from the shipped Smoke 4.0.3 SSP library and DSP
programs, not from a board. They extend the memory section above, which
had only DSP 3's diagnostic read of this range.

.. list-table::
   :header-rows: 1
   :widths: 56 14 30

   * - Fact
     - Rating
     - Source
   * - The first DSP's three final programs clear ``Y:0xf000`` to
       ``0xf7ff`` when they start (``P:0x4005`` to ``0x400b``). The
       programs of DSPs 2 and 3 read ``X:0xf7e0`` to ``0xf7e7`` (the
       eight-channel program for DSP 3 at ``P:0x00dc`` to ``0x00e8``, the
       other at ``P:0x01bb`` to ``0x01c5``). So the programs use the
       top of the shared RAM.
     - *software expectation*
     - The final programs, the resource at
       :src:`sonic-usp-library-smoke-4.0.3 0x45f60`
   * - The words DSPs 2 and 3 read at ``0xf7e0`` are the output DSP 1
       writes at ``Y:0xffe0``. That fits ``Y:0xffc0`` to ``0xffff`` being
       the same memory as ``0xf7c0`` to ``0xf7ff`` for DSP 1 as well. The
       four DSPs' flags at ``Y:0xfffc`` to ``0xffff`` are then cells of that
       memory, which is how the start-up barrier works. Nothing the
       programs do needs ``0xf800`` to ``0xffbf``.
     - *inferred* for ``0xffc0`` to ``0xffff``
     - The same programs
   * - The only test of the range is DSP 3's shared-memory test in the
       board diagnostic, which writes at ``0xf000`` and reads ``0xf800`` to
       ``0xffff`` with no exception for ``0xfff5``. The monitors do not test
       it and the host driver never maps DSP memory.
     - *software expectation*
     - :src:`sonic-usp-ssp-library-smoke-4.0.3 0x5ff81a00 0x5ff820ec`
   * - ``X:0xffc0`` to ``0xffff`` are the DSP's on-chip peripherals. The
       Y space has none, so ``Y:0xfff5``, which the second-stage monitor
       uses (``P:0x325c`` to ``0x3261``), is decoded by the board, and
       the diagnostic's read of it expects the shared RAM, so it is taken
       to be the cell at ``Y:0xf7f5``. How the board decodes ``0xf800`` to
       ``0xffbf`` for DSPs 0 to 2, what DSPs 0 to 2 read at ``0xfff5``,
       and whether a host command arms a path that touches it, are
       *unknown*.
     - *inferred*
     - The same programs and the DSP56001 manual
       (:src:`motorola-dsp56000-dsp56001-users-manual-1990 printed pp. 3-1 to 3-2`)
   * - The model shows the top 64 words of the shared RAM at ``Y:0xffc0``
       to ``0xffff`` to all four DSPs, reads and writes, ``Y:0xfff5``
       included. DSP 3 also reads ``Y:0xf800`` to ``0xffbf`` as ``0xf000``
       to ``0xf7bf``, as its diagnostic needs. Every other access above
       ``0xf7ff``, in X and in Y, is logged as unimplemented. Limitation:
       whether DSPs 0 to 2 see ``0xf800`` to ``0xffbf``, and whether DSP
       3's writes there reach the RAM, is not shown, so a program that
       used them would read zero or be ignored. A program that expects a
       device register at ``Y:0xfff5`` would differ.
     - *approximation*
     - The rows above.

The on-chip timer
~~~~~~~~~~~~~~~~~

DSP 1's final program starts the DSP56002's on-chip timer, whose
interrupt updates a counter the host reads to measure the sample rate.
The rows below come from the shipped Smoke 4.0.3 DSP programs and the
DSP56002 manual.

.. list-table::
   :header-rows: 1
   :widths: 56 14 30

   * - Fact
     - Rating
     - Source
   * - The timer's control and status register and count register are
       ``X:0xffde`` and ``X:0xffdf``, which the DSP56001 does not have
       (:src:`motorola-dsp56002-users-manual-1993 printed pp. 7-4 and
       7-5`). DSP 1's program writes the count ``0x02dc60`` and then
       ``0x000043``: timer enable, timer interrupt enable and general
       purpose I/O, mode 0.
     - *software expectation*
     - DSP 1's final program, resource 3200 of
       :src:`sonic-usp-library-smoke-4.0.3`: its program segment is 121
       words at ``P:0x8000``, and the writes are at ``P:0x8028`` and
       ``P:0x802a``
   * - The same program writes IPR ``0x027430`` at ``P:0x802c``. IPR's
       timer field is bits 17:16 (:src:`motorola-dsp56002-users-manual-1993
       printed pp. 3-12 and 3-13`), here 2; field value n is level n - 1:
       the timer is at level 1. The timer interrupt vector is ``P:0x003c``
       (printed p. 3-14). Its handler updates a counter the host reads to
       measure the sample rate; that is inferred from shipped-library
       behaviour.
     - *software expectation* for the write, *inferred* for the use
     - The same program
   * - In mode 0 the counter reloads from the count after (count + 1)
       events of the DSP clock divided by two, and TS is set and an
       interrupt requested each time. TS is set each time the counter
       reaches zero, whether or not the interrupt is enabled; the interrupt
       is requested only while it is enabled. A read of the control and
       status register clears TS, and so does taking the interrupt
       (:src:`motorola-dsp56002-users-manual-1993 printed pp. 7-5 to
       7-7`).
     - *established* from the manual
     - The manual pages cited
   * - The model stores both registers and, in mode 0 with the timer
       enabled, requests the interrupt at the level IPR's timer field
       gives, every (count + 1) * 2 clocks of a 66 MHz clock, a period the
       virtual clock keeps, not the DSP's cycles. TS follows the manual.
       The other modes are logged as unimplemented and never fire, the
       pin is not modelled, and the data input bit reads back what was
       written. IPR keeps bits 17:0 and bits 23:18 read zero. A period
       below 2.5 us is held at 2.5 us so a tiny count cannot starve the
       main loop. Limitation: the DSP clock rate is the library's 66 MHz,
       not a measured one, a program that counts the pin sees nothing, and
       a mode change while the timer runs is taken as a fresh write.
     - *approximation*
     - The rows above.

The audio boxes on DSP 2's serial port
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Once the commands are sent, the library scans the box addresses on DSP 2's
serial port. The rows below come from the shipped Smoke 4.0.3 SSP library
and DSP programs, not from a board.

.. list-table::
   :header-rows: 1
   :widths: 56 14 30

   * - Fact
     - Rating
     - Source
   * - The port carries 16-bit words: the box address in bits 15:11 (0 is
       every box), the command in bits 10:8 and data in bits 7:0. The
       scan sets miscellaneous control bit 3 (``0x80054``) and sends
       ``0x0000`` to enter command mode, ``0x0700`` to every box, then for
       each address 1 to 31 the identify command (1) twice and the version
       command (2) once. A reply to identify holds the box type in bits
       8:1, and the type of the second reply is the one kept; 0 means no
       box. The scan then selects a master, sets the clock source with
       command 4, sends ``0x0000`` to leave command mode, clears bit 3 and
       resynchronises, waiting up to 60 ticks for DSP 2's run flag (bit 5)
       or failing with -999.
     - *software expectation*
     - The library's box scan,
       :src:`sonic-usp-ssp-library-smoke-4.0.3 0x5ff5c988`, and DSP 2's
       final program
   * - The library names the types 1 (DAC8), 2 (DIO4), 3 (ADC8), 4 (DIO8),
       5 (DIO4 at 96 kHz), 6 (DSSD), 8 (HDIO3), 130 (AVA) and 144 (ADA8).
       Its box lookup accepts only 2, 4 and 144, so a type 1 or 3 counts
       as no box. The names are *inferred* from the library's own labels.
     - *software expectation* for the accepted types
     - :src:`sonic-usp-ssp-library-smoke-4.0.3 0x5ffcd810`
   * - Type 144 is the one that selects Smoke's eight-channel converter
       controls, which the library calls eight channels of D/A and A/D.
       That the converter fitted to the board is this one is *inferred*
       from the user's guide. The version a box returns to command 2, and
       whether the converter's constructor checks it, are *unknown*.
     - *inferred*
     - :src:`sonic-usp-ssp-library-smoke-4.0.3 0x5ff63c30`
   * - After the scan the library sends command 3 to a box as 130 words:
       129 command-6 words that carry serial bits, then the box address in
       bits 15:11 with ``0x300``, ``0x0b00`` for box 1. A box whose version
       is below 3 takes each word singly and sends nothing back, and the
       library repeats the whole set with bits 1:0 set in words 3, 35, 67
       and 99, waiting 2 ticks after each pass. That this loads the box's
       digital-audio transceivers is inferred from shipped-library
       behaviour.
     - *software expectation* for the words, *inferred* for their purpose
     - The library's box setup,
       :src:`sonic-usp-ssp-library-smoke-4.0.3 0x5ff64a80`: the count of
       130 words is loaded at ``0x5ff64dbc``, before the send at
       ``0x5ff64dc0``, and word 129 is stored at ``0x5ff64c28`` to
       ``0x5ff64c30``
   * - The model has one box, type 144, at address 1. It answers only while
       miscellaneous control bit 3 is set; a zero word does not change
       that, since DSP 2 sends zero words of its own and the port carries
       audio. In command mode identify returns the type shifted left once
       (``0x0120``) for address 1 and 0 for every other address, version
       returns 0, and every other command, 3 to 7 included, is taken
       silently. A reply is a word received one slot after the word that
       asked for it, in bits 23:8. Only DSP 2's port has a box.
       Limitation: the type, the address and the version are choices, not
       facts about the board, a different converter or more boxes would
       answer differently, and command 3's words are dropped, not
       decoded.
     - *approximation*
     - The rows above.

DSP external memory as the diagnostic requires it
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

The first diagnostic program tests each DSP's external data memory. Its
code at ``P:0x00ab`` to ``P:0x0183`` (:src:`sonic-usp-library-9.2.5
0x530248`) fixes what the memory must do, and the rows below follow it.
Nothing above ``0xbfff`` is used in phase 1. Most rows are a
*software expectation* for the requirement. The physical arrangement
behind it, one RAM seen in both spaces or two with folded decoding, is *unknown*.

.. list-table::
   :header-rows: 1
   :widths: 40 14 46

   * - Fact
     - Rating
     - Source
   * - Each DSP has its own external data memory: the diagnostic tests
       and records it for each DSP in turn and nothing lets one DSP read
       another's. External program memory is each DSP's own as well,
       which the table above gives as *software expectation*.
     - *inferred*
     - :src:`sonic-usp-library-9.2.5 0x5db1db0`
   * - X and Y are separate at ``0x3000`` to ``0x3fff``: a pattern test
       writes different patterns to each over 4096 words and reads them
       back.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x530248`, ``P:0x00ab`` to ``P:0x0183``
   * - X and Y are the same 32768 words at ``0x4000`` to ``0xbfff``: a
       random test writes X only, then requires Y at the same address to
       read the same word.
     - *software expectation*
     - The same program range
   * - Low addresses alias into that range. The test writes X at
       ``0x4800 + k * 0x1000`` for k from 0 to 7, the value ``k * 0x010101``.
       It then requires X at ``0x0800 + j * 0x1000`` for j from 0 to 3 to
       read ``(4 + j) * 0x010101``, the value written at X
       ``0x8800 + j * 0x1000``, and Y at the same four addresses to read
       ``j * 0x010101``, the value written at ``0x4800 + j * 0x1000``. X
       and Y at ``0x4800 + k * 0x1000`` must then both read
       ``k * 0x010101``. So X below ``0x4000`` folds up by ``0x8000`` and Y
       by ``0x4000``. The two folds put X and Y at ``0x3000`` in different
       cells, so this and the separate-at-``0x3000`` test agree.
     - *software expectation*; the folds are *inferred*
     - The same program range
   * - Any other result sends the program to an 8K test at ``0x2800``,
       ``0x6800`` and ``0xa800``. Its values were not decoded.
     - *unknown*
     - The same program range
   * - The host prints "High order alias error" when the DSP's size word
       (step 7) is neither 2 (32K) nor 1 (8K). The program then sends a
       26-word dump, X then Y at ``0x0800 + n * 0x1000`` for n from 0 to
       12. A DSP that passes sends ten steps. A model that gets the
       alias reads wrong therefore shows the error, and then the host
       times out waiting for HF2 or HF3 while the dump stalls.
     - *software expectation*
     - ``P:0x010c`` of the same program
   * - Internal memory and the peripherals from ``X:0xffc0`` up follow the
       DSP56001 layout. That this part, probably a DSP56002, matches it
       is *inferred*.
     - *inferred*
     - The peripheral addresses the programs use, and a DSP56002 manual.
   * - ``X:0xfffd`` is written once with ``0x050001``, and ``X:0xfffe``
       with ``0x001111``, in the start-up path of this board's monitor
       (``P:0x004b`` to ``P:0x005b``). Nothing reads it back, and the
       DSP56001 has no register there. It is the DSP56002's PLL control
       register, where the low 12 bits are the multiplication factor and 1
       means twice the input clock (the manual gives a factor of 0 as 1
       at reset, :src:`motorola-dsp56002-users-manual-1993 printed p.
       3-13`); the other bits of ``0x050001``, PLL on and the crystal
       oscillator off, are inferred from shipped-library behaviour. It is
       not a reset control.
     - *inferred*
     - ``P:0x004b`` to ``P:0x005b`` of the same program
   * - HF2 and HF3 are bits 3 and 4 of the DSP's host control register
       (``X:0xffe8``) and show as bits 3 and 4 of the host's status
       register. The monitor's handshake routine (``P:0x01d3``) sets HF2,
       waits for the host's HF0 (bit 3 of ``X:0xffe9``), clears HF2, then
       waits for HF0 to drop. The error routine does the same with HF3.
       The word goes to the transmit register (``X:0xffeb``) before each
       handshake.
     - *established* for the bit positions; the handshake order is a
       *software expectation*
     - :src:`motorola-dsp56000-dsp56001-users-manual-1990 printed p. 10-11`,
       ``P:0x01d3`` of the same program

DRAM organisation as the diagnostic probes it
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

The phase tests one byte of the 24-bit word at a time, so one byte is read
as one SIMM (*inferred*). It records a size per byte in what it calls
kilobytes. The table gives the row and column counts that the sizes mean
if the numbers are K words. That unit is *inferred*. The probe is
:src:`sonic-usp-library-9.2.5 0x5db5b50`.

.. list-table::
   :header-rows: 1
   :widths: 40 14 46

   * - Probe
     - Size recorded
     - Meaning (*inferred*)
   * - Row 512 is written and row 0 then reads back as the pattern
     - 256
     - Rows repeat modulo 512, so 512 rows by 512 columns
   * - Row 1024, when 512 did not alias
     - 1024
     - 1024 rows
   * - Row 2048, when 1024 did not alias
     - 4096
     - 2048 rows
   * - No alias by row 4096
     - 16384
     - 4096 rows

.. list-table::
   :header-rows: 1
   :widths: 40 14 46

   * - Fact
     - Rating
     - Source
   * - When all three bytes agree, the library keeps the size and sets the
       number of disk channels from it: none below 1024, 8 from 1024, and
       16 or more from 4096, by the board's mode. A play that finds no free
       disk channel fails with error -6342.
     - *software expectation*
     - :src:`sonic-usp-ssp-library-smoke-4.0.3 0x5ff836cc 0x5ff84b0c-0x5ff84c14 0x5ff85dbc`
   * - The size counter starts at 256 and is shifted left by 2 after each
       row that did not alias, giving 256, 1024 and 4096, while the row
       counter doubles from 512 to 2048. An alias at 512, 1024 or 2048
       stores 256, 1024 or 4096. When the counter passes 4096 with no
       alias the byte gets 16384. On the older board model, when the
       record's second option word is set, 1024 is stored in place of
       16384. A mismatch reply whose found word does not equal the
       pattern, or a negative reply of any other kind, marks the byte as
       not working.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5db651c`,
       :src:`sonic-usp-library-9.2.5 0x5db6620`,
       :src:`sonic-usp-library-9.2.5 0x5db6624`,
       :src:`sonic-usp-library-9.2.5 0x5db6628`,
       :src:`sonic-usp-library-9.2.5 0x5db6830`,
       :src:`sonic-usp-library-9.2.5 0x5db6590`,
       :src:`sonic-usp-library-9.2.5 0x5db6598`,
       :src:`sonic-usp-library-9.2.5 0x5db66a4`,
       :src:`sonic-usp-library-9.2.5 0x5db6818`,
       :src:`sonic-usp-library-9.2.5 0x5db6834-0x5db6890`,
       :src:`sonic-usp-library-9.2.5 0x5db65d4`
   * - The three byte sizes must each be above 0 and all equal. The phase
       fails when the sizes are unequal. It also fails when a byte size
       is 0 or less, which is a byte marked not working or never sized.
       It fails the same way after the walking and random tests if the
       middle byte's size has been set to -1. The accepted size goes to
       two halfwords of the board record, with 1024 in the second instead
       of 4096 when a library flag is set.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5db646c-0x5db6490`,
       :src:`sonic-usp-library-9.2.5 0x5db6648`,
       :src:`sonic-usp-library-9.2.5 0x5db6664`,
       :src:`sonic-usp-library-9.2.5 0x5db6668`,
       :src:`sonic-usp-library-9.2.5 0x5db67e0`,
       :src:`sonic-usp-library-9.2.5 0x5db67e4`,
       :src:`sonic-usp-library-9.2.5 0x5db6800`,
       :src:`sonic-usp-library-9.2.5 0x5db6804`,
       :src:`sonic-usp-library-9.2.5 0x5db6cb8-0x5db6cbc`,
       :src:`sonic-usp-library-9.2.5 0x5db6d7c`,
       :src:`sonic-usp-library-9.2.5 0x5db6d98`,
       :src:`sonic-usp-library-9.2.5 0x5db6d9c`,
       :src:`sonic-usp-library-9.2.5 0x5db649c`,
       :src:`sonic-usp-library-9.2.5 0x5db64a4`,
       :src:`sonic-usp-library-9.2.5 0x5db66a8-0x5db66c0`
   * - The row count N of the walking and random tests comes from the
       middle byte's size: 16384 gives 4096, 4096 gives 2048, 1024 gives
       1024, 256 gives 512, and any other value keeps the last row count
       of the sizing loop.
     - *software expectation*
     - :src:`sonic-usp-library-9.2.5 0x5db66dc-0x5db6750`,
       :src:`sonic-usp-library-9.2.5 0x5db66e4`,
       :src:`sonic-usp-library-9.2.5 0x5db5c2c`,
       :src:`sonic-usp-library-9.2.5 0x5db5c34`,
       :src:`sonic-usp-library-9.2.5 0x5db5c3c`
   * - The columns are assumed equal to the rows: the long pass writes
       twice the row count in columns, capped at 4096. The DSP56001's
       external address space limits what a DSP can reach, so whether a
       byte of 4096 rows by 4096 columns, 16 MB, is fully addressable is
       *unknown*.
     - *inferred*
     - :src:`sonic-usp-library-9.2.5 0x5db61cc-0x5db62e0`
   * - The DRAM size of a real board. The library accepts 256, 1024,
       4096 or 16384 for each byte, all equal.
     - *unknown*
     - A hardware inventory of the board, or a record of the sizes the
       library reports in a run.

.. _sgi-sonic-usp-model:

The model
=========

``sgi-sonic-usp`` is a PCI device with one function. It carries the
identity, the memory window, the control block, the four DSPs and a SCSI
controller above. The EPROM is not modelled. Every choice the model makes
where the page above leaves a fact
*unknown* is an *approximation*, listed here with what would settle it.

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
       asserts the line while the board interrupt enable (miscellaneous
       control bit 0) is set and any DSP drives port C pin 2 high as an
       output, or the SCSI controller's interrupt is pending, which is the
       inferred route above.
     - *approximation*
     - A configuration-space dump, and a schematic for the routes.
   * - The window accepts 32-bit accesses only, the width the driver and
       library use. A narrower access is refused, and the :term:`Bridge` logs it.
       The board's response to a narrower access is not known.
     - *approximation*
     - A board capture.
   * - A register is the byte in bits 7:0 of the 32-bit word the PCI
       model sees (PCI byte lane 0). Bits 31:8 of a read are zero and
       bits 31:8 of a write are dropped and logged. With the window's swap
       bit set, as the lane row says, the driver's whole-word store at
       ``0x80054`` therefore writes 0. Which lanes the board
       drives on a read is not known.
     - *inferred*
     - A board capture.
   * - The control block registers at ``+0x00``, ``+0x04``, ``+0x48``,
       ``+0x4c``, ``+0x54`` and ``+0x7c`` hold the byte last written and
       read it back. Only two bits of ``+0x54`` act: the interrupt enable
       gates the line above, and bit 3 puts the box link in command mode;
       clock source bits have no effect. Reset control bit 0 holds the four DSPs in reset while
       it is set and releases them into their bootstrap when it clears
       (:ref:`below <sgi-sonic-usp-model-dsp>`). Bit 1 is stored and has no
       effect, and is not logged, as nothing shows what it does. Bit 2
       empties the board's FIFO to DSP 0; the controller keeps its registers and its
       connection.
       The library and the driver write each register before reading it,
       so the model's read-back of a written byte follows their use, but a
       register that does not read back is not excluded.
     - *approximation*
     - Reads of the registers on a board.
   * - Every register in the block resets to zero, as does a system
       reset.
     - *approximation*
     - A board read after power-on, before any software.
   * - Interrupt status (``+0x08``) reads bit 4 as the SCSI controller's
       interrupt pin and every other bit as zero, and ignores writes, which
       are logged as a guest error. The bit follows the pin whether or not
       the board interrupt enable is set.
     - *approximation*
     - Reads of the register on a board.
   * - Every other control block offset, SCSI controller registers 0xa, 0xd
       and 0xf (which the page does not name), the EPROM window and the
       regions the page leaves unknown read zero, keep no write and are
       logged as unimplemented.
     - *approximation*
     - A capture of the window.
   * - The EEPROM word (``+0x40``) is a 512-byte serial part that follows the
       rows above: chip select is taken as active while bit 4 is set,
       commands ``0xc8`` (status, always ``0xa0``), ``0xc9`` (read) and
       ``0xc1`` (write, unprotected and lost at power-off) work, ``0x84``
       and ``0x86`` are taken with no effect, and any other command byte is
       logged as unimplemented. A read of the word returns the last byte
       written with bit 1 replaced by the part's output. The contents are
       ones except the header ``HDLA`` at ``0x1cc``, revision letter
       ``A`` and number 3 at ``0x1d0`` and ``0x1d1`` (the library's assumed
       revision) and the serial number at ``0x1fc``, which the
       ``eeprom-serial`` property sets, default 2000. The part number, its
       real size and protection, the polarity of chip select and the
       default contents are the model's choices.
     - *approximation*
     - The part's data sheet, and a read of a board's EEPROM.
   * - The SCSI glue status (``+0x50``) reads zero and a read is not
       logged; a write is. The library reads it after each SCSI controller
       register write and never tests the value, which is why the read is
       quiet, and what the bits hold is unknown. Limitation: a program that
       tests the status would see zero.
     - *approximation*
     - The library's use of the read, in the register table above.
   * - The SCSI controller is the tree's 53C9x model (``esp``), with the
       registers of the page's table at ``0xa0080 + 4 * n``, one byte in
       bits 7:0. It has a SCSI bus on which disks can be attached. Its third transfer
       count byte reads
       back what was last loaded by a DMA command, as the other count
       bytes do, and the byte is the count and not a chip identity. The
       library's initialisation, configuration 3 probe, register
       self-test (FIFO of 16 bytes, flags counting the fill, command
       ``0x45``) and bus reset pass against it and a selection of an ID
       with a disk on it completes, one without times out. The model has
       no other source than that code for the controller's behaviour
       beyond the page, so what the page leaves unknown (its clock, its
       exact part, a status of zero at power-up) is the code's.
     - *approximation*
     - The controller's marking and data sheet, and the register values
       after a power-on read.
   * - The first DSP's final program moves the controller's data with
       plain X moves at ``X:0xc000``, no mask or packing, and one move
       carries two bytes for normal disk data: bits 23:16 hold the first
       byte and bits 15:8 the second, and the host keeps those two bytes of
       the word and drops bits 7:0. The controller counts two bytes per
       move. A slice is 32 words, and the program waits on the level of
       IRQA between slices. Formats of three or four bytes per move are
       unknown.
     - *software expectation*
     - DSP 0's final program, the resource at
       :src:`sonic-usp-library-smoke-4.0.3 0x45f60`
   * - The model puts a 1024-byte FIFO between the controller's DMA port and
       DSP 0, which reaches it at ``X:0xc000`` and at ``X:0xcfff``, the two
       addresses the programs use; the static RAM answers in X between them.
       A read takes two bytes into bits 23:8 and a write sends bits 23:8, as
       above. IRQA of DSP 0 is asserted while a data-in phase has left the
       FIFO at least half full, and while a data-out phase finds it at most
       half full and the controller has more to take than the FIFO holds.
       The library starts DSP 0 on a write before the controller, so IRQA
       has to wait for the transfer count. The size is *inferred*: for reads
       of 512, 1024 and 4096 bytes the library, as observed on the model,
       gives DSP 0 1, 5 and 29 pairs of 128 bytes and has the host fetch the
       last 384, and that is every pair that starts with at least 512 bytes to come. A pair's end arms
       IRQA once more before the program sees that there is no other, so a
       line still up at 384 bytes leaves the slice-wanted flag set and the
       next transfer starts before its data. Limitation: any level above 384
       and up to 512 bytes fits, and no document gives the part. Nothing on the board gates the controller's DMA, so DMA is
       always enabled. An edge-triggered IRQA is treated as level.
       The controller's bus is named ``scsi.0`` in QEMU (``bus=scsi.0`` on a
       disk), and a board after the first gets the next number.
     - *approximation*
     - The rows above.
   * - For a transfer straight to dynamic RAM the program latches the row at
       ``0xd000``, then reads ``X:0xc000`` plus the column once for each
       word and discards what it reads; the controller never moves data
       alone. A channel's words are 32 columns apart and a row holds 64 of
       them, which is how the audio loop reads them back at ``Y:0xe000``.
       That miscellaneous control bit 1 makes those reads a transfer between
       the controller and the addressed cell is *inferred*. The model does
       that for a read by DSP 0 at ``X:0xc000`` to ``X:0xcfff`` while bit 1
       is set, and such a read then reaches neither the data port nor the
       static RAM: with data-in phase
       the cell takes the FIFO's next two bytes in bits 23:8, with data-out
       phase the FIFO takes the cell's bits 23:8. The read returns the cell as
       it stands afterwards. Limitation: no other column access moves data,
       the direction comes from the controller's phase, and the timing is
       not modelled.
     - *approximation*
     - DSP 0's final program, the resource at
       :src:`sonic-usp-library-smoke-4.0.3 0x45f60`
   * - DSP 0 has a 4096-word static RAM at ``0xc000`` to ``0xcfff``, one set
       of cells in X and in Y, except ``X:0xc000`` and ``X:0xcfff``, which are
       the data port.
       The other DSPs have none (the older generation's program writes
       ``Y:0xc000`` on all four, which is not modelled).
     - *approximation*
     - The rows above.

.. _sgi-sonic-usp-model-dsp:

.. list-table::
   :header-rows: 1
   :widths: 46 14 40

   * - Processor model choice
     - Rating
     - What would settle it
   * - Each DSP runs on the DSP56300 instruction interpreter that the
       :doc:`sonic-hdsp` model uses, which executes the DSP56000
       instruction subset the page's programs use. The model adds the
       DSP56001 host interface, bootstrap, peripheral registers and memory
       map to it. The interpreter has no DSP56001 bootstrap ROM, interrupt
       table or timing, so these are written from the user's manual, and a
       DSP56002 feature the programs use is not present. The interpreter
       differs from the DSP56001 in ways the model does not hide:
       a ``DO`` with a loop count of 0 skips the loop, where the manual runs
       it 65,536 times (:src:`motorola-dsp56000-dsp56001-users-manual-1990 printed p. A-63`); the illegal-instruction exception
       vectors to ``P:0x0004``, where the manual puts the trace exception
       and puts illegal instruction at ``P:0x003e``
       (:src:`motorola-dsp56000-dsp56001-users-manual-1990 printed p. 6-4`, Table 6-1); the status register resets to
       ``0xc00300``, where the manual's 16-bit register resets to
       ``0x0300`` (:src:`motorola-dsp56000-dsp56001-users-manual-1990 printed p. 8-31`, Figure 8-14); and the address, offset and
       modifier registers are 24 bits, where the manual's are 16
       (:src:`motorola-dsp56000-dsp56001-users-manual-1990 printed p. 5-20`), and the modifiers reset to ``0xffffff``, where the
       manual's reset to ``0xffff`` (:src:`motorola-dsp56000-dsp56001-users-manual-1990 printed p. 8-27`). The manual gives no
       reset value for the address and offset registers. A program that
       depends on one of these runs differently from the chip.
     - *approximation*; each difference is *established* from the manual
     - A DSP56001 or DSP56002 decoder checked against the shipped
       programs, and the part's marking.
   * - Both engines count an instruction's clocks by the DSP56000 family's own
       timing tables (A-6 to A-13), not the DSP56300's shorter ones.
       Limitation: an instruction those tables do not list keeps the
       DSP56300's time.
     - *approximation*
     - :src:`motorola-dsp56000-family-manual-1992 printed pp. A-301 to A-304`
   * - ``dsp-engine=jit`` runs the DSPs on compiled code instead, with the
       same peripherals; the interpreter is the default. A snapshot cannot
       be taken with it. ``dsp-thread`` gives each DSP a thread of its
       own, or all four one thread on a host with fewer than six processors.
       That is what the JIT does unless the clock counts instructions
       (``-icount``). With four threads, a read of the interrupt status,
       the command vector or the upper two receive bytes, and a write of the
       upper two transmit bytes, do not stop the DSP: the host gets what the
       DSP last showed, which can be behind the present by as much as the
       thread is. A read of the command vector that finds a command waiting,
       and every interrupt status read right after another, last until the value
       changes, until the DSP has come to the time of the read and a
       microsecond has passed, or 100 microseconds of the host's time. The
       library gives up a command that is not taken in time
       (:src:`sonic-usp-ssp-library-smoke-4.0.3 0x5ff8bb40`).
     - *approximation*
     - A run of the shipped programs on both engines from the same host
       traffic.
   * - The threads sleep for up to 200 microseconds when they have caught up
       with the virtual clock. For 500 microseconds after each host command
       they stay awake instead, which costs host CPU. The library stops the
       sample clock while it sends the converter some 550 words, a command or
       two each, and then checks the sample rate over the last 1.45 seconds;
       with a slow answer to each command it found the rate wrong, set the
       converter up again, and never ended.
     - *approximation*
     - Observed 2027-01-01: Smoke 4.0.3 on the model, IRIX 6.5 on an
       Octane. Nothing about the hardware depends on it.
   * - The model runs each DSP until it waits: a tight loop that changes
       nothing puts the DSP to sleep, and a fall of the pin 14 line, a host
       access, an interrupt or a write by another DSP to the shared RAM or
       the dynamic RAM cells wakes it. A write that leaves the cell's value
       unchanged wakes nothing. A read the sleeper made before the write
       cannot put it back to sleep afterwards. A DSP runs up to each fall of
       the pin 14 line before IRQB is raised, so an interrupt handler cannot overtake an instruction the DSP was owed.
       This is a scheduling choice of the model, not a claim about the
       chip, which keeps running.
     - *approximation*
     - Nothing about the hardware depends on it. A program that polls a
       cell no DSP writes, with no interrupt, stays asleep in the model.
   * - The host interface follows the user's manual for both sides: the
       eight host registers, the transfers between the byte registers and
       HRX and HTX, TRDY, HF0 to HF3, the host command and its vector,
       INIT, and the reset values of
       :ref:`the host port reset table <sgi-sonic-usp-host-reset>`. The DMA mode (ICR
       bits 6:5) is stored and logged as unimplemented. INIT executes what
       TREQ and RREQ select and clears itself, so it reads back 0. A host
       command whose vector is that of IRQA, IRQB, the serial port, the host
       port, the SCI transmitter or the timer (HV 4 to 9, 0x0c, 0x10, 0x11 and
       0x1e) stays pending and is
       logged as unimplemented, since the model keeps one request per vector.
     - *established* for the chip; *approximation* for the vector clash
     - :src:`motorola-dsp56000-dsp56001-users-manual-1990 printed pp. 10-10 to 10-27`;
       INIT at printed pp. 10-21 and 10-37
   * - Reset control bit 0 held, or a system reset, leaves each DSP in its
       host bootstrap: the three bytes written to the transmit registers
       become one word of program memory from P:0, TXDE and TRDY stay set,
       and after 512 words, or when the host sets ICR HF0, the DSP starts
       at P:0 with the host interface enabled and OMR at 0. The model takes
       a word at once, where the chip's boot ROM would take cycles.
       Whether the board selects the host bootstrap is *unknown*.
     - *approximation*
     - A schematic, or a power-on probe of a DSP.
   * - A DSP's cycle is 30 ns, two clocks of the 66 MHz the library holds.
       The bus control register, which resets to ``0xffff`` as the manual
       gives for a hardware reset (:src:`motorola-dsp56000-dsp56001-users-manual-1990 printed p. 8-27`), and the PLL control register at
       ``X:0xfffd`` keep what is written and change nothing, the second
       also logged as unimplemented once per DSP.
     - *approximation*
     - The clock source and a board capture.
   * - The DSPs' address bus is 16 bits, as the DSP56001's is. The
       interpreter the model uses keeps 24 bits in an address register,
       and the programs leave bits above 16 set in them: a Smoke 4.0.3
       run on the model showed X and Y accesses at ``0x10001a``,
       ``0x400014`` and ``0x500014`` from the programs at ``P:0x0154``,
       ``P:0x0170`` and ``P:0x0178`` (the library's request word at
       ``Y:0x0014`` among them). The model drops the bits above 16 at the
       bus, so those reach the on-chip RAM, and leaves the register
       contents alone. That the part has a 16-bit bus is *inferred* from
       the DSP56001 layout the programs follow; the accesses are
       *observed* on the model, and the programs were not decoded for
       them.
     - *inferred*
     - A DSP56001 manual and the model run; the programs' own code.
   * - The DSP's memory is on-chip program RAM at ``P:0x0000`` to
       ``0x01ff``, on-chip X and Y RAM at ``0x0000`` to ``0x00ff``, external
       program RAM from ``P:0x0200`` to ``0xffff`` (the subsection above
       gives what is required of it), and one 32768-word
       external data RAM per DSP. That RAM answers at ``0x4000`` to
       ``0xbfff`` in X, Y and P alike, so a program there is data too. X at ``0x0800`` to ``0x3fff`` reaches
       it ``0x8000`` higher and Y ``0x4000`` higher, as the diagnostic
       program's alias test requires, so X and Y stay apart at ``0x3000``.
       Every other address, and every on-chip peripheral address the
       programs do not touch, reads zero, keeps no write and is logged as
       unimplemented. The memory is built to what the program requires and
       the board's decoding is not known.
     - *approximation*
     - The program range ``P:0x00ab`` to ``P:0x0183`` of the first
       diagnostic program, and a board schematic.
   * - The diagnostic program reads ``X:0x0100``, one word past a 256-word
       pattern test, and ``X:0xc800``, the ninth read of a 32K alias check,
       and discards both. The model returns zero for them on every DSP and
       does not log them. Limitation: a program that used either value
       would see zero.
     - *approximation*, from *software expectation* for the discarded reads
     - The diagnostic programs, :src:`sonic-usp-library-9.2.5 0x530248`
   * - The 2048 words at ``0xf000`` to ``0xf7ff`` are one RAM that all four
       DSPs reach, in X and in Y alike. The subsection on the range above
       gives the repeat at ``0xf800`` and what stays unimplemented there. A
       reset does not clear the RAM.
     - *approximation*, from *software expectation* for the requirement
     - The page's memory section; a schematic.
   * - The dynamic RAM is one array for all four DSPs: a write at ``0xd000``
       plus a row, in X or in Y, latches that DSP's row (a latch per DSP,
       reset to 0 with the DSP) and an access at ``0xe000`` plus a column,
       in X or in Y, reads or writes a 24-bit cell at that row. The page's
       programs use X for the row in one and Y in another, and each space
       at the columns, so the model decodes by address alone. A square array: the row
       and the column are taken modulo the row count, 512, 1024, 2048 or
       4096, for 256, 1024, 4096 or 16384 K words, set by the
       ``dram-kwords`` property. The default is 4096, modules of 4 MB: the
       library gives a board with 256 no disk channels, so it plays
       nothing. What SGI or Discreet fitted is not known. The library's probe reads row 512,
       1024 or 2048 aliasing row 0 as the size. A read of the row window
       is logged as unimplemented. A reset does not clear the RAM, and
       the cells are not per byte lane, so a board that mixes sizes across
       lanes cannot be modelled.
     - *approximation*
     - The facts in the memory section above, and a record of the sizes a
       real board reports.
   * - The on-chip registers kept are port B and C control, direction and
       data (``X:0xffe0`` to ``0xffe5``), the host control and status and
       data registers (``0xffe8``, ``0xffe9``, ``0xffeb``), the bus control
       register and the interrupt priority register (``0xfffe``,
       ``0xffff``). The host interface interrupts use the priority level
       in IPR bits 11:10. Port C data bit 2, read back through the data
       register while port C direction bit 2 is set, is the DSP's request
       to the host.
     - *established* for the chip, *approximation* for the pin's use
     - :src:`motorola-dsp56000-dsp56001-users-manual-1990 printed pp. 10-10 to 10-27`;
       the page above for the pin.
   * - A modulo modifier register of ``0x1f`` with an offset of ``0x20``
       steps the pointer on to the same place in the next 32-word block,
       as the final programs need to move between two tables. The manual
       takes M as the modulus, calls ``|Nn| <= M`` proper modulo addressing
       and describes the hop only for larger offsets, so by its text an
       offset equal to the block size would wrap in place. The model hops
       there too. The programs' use is the only support.
     - *inferred*
     - The programs' use of the pair;
       :src:`motorola-dsp56000-dsp56001-users-manual-1990 printed p. 5-15`
   * - Port B control bits 1:0 select the host interface for any value but
       0: ``1`` is the host interface and ``2`` is the host interface with
       the host acknowledge pin as a general-purpose pin
       (:src:`motorola-dsp56002-users-manual-1993 printed p. 5-4`, Figure
       5-2). Clearing both bits is the host interface's individual reset,
       one of four sources with hardware reset, the RESET instruction and
       STOP (printed pp. 5-11, 5-17 and 5-18, Tables 5-1 and 5-5). The
       manual's text says "bits 0 and 1" on the DSP side and "bit 0" on
       the host side, and Table 5-6 (printed p. 5-32) prints the two bits
       in the opposite column order, but under any reading ``2`` keeps the
       host interface on. No other write to PBC is listed as a reset
       (*inferred* from that list). The final programs write ``2`` at
       start-up, so the host interface stays on and nothing is reset.
     - *established* for the chip
     - The manual pages cited
   * - Within one interrupt priority level the order is IRQA, IRQB, host
       command, host receive, host transmit, then the SSI and the timer.
       A host command and a received word pending together run the
       command first. As observed on the model, the library writes a command's
       words and then the command, whose handler takes the words from a ring the receive
       interrupt fills, so the last word must be stored by then. The model
       delays a command by 1 us when a word is still to be taken, about a bus
       write (*approximation*). A DSP that keeps the receive interrupt
       masked for longer than that runs the command first.
     - *established* for the chip
     - :src:`motorola-dsp56000-dsp56001-users-manual-1990 printed p. 8-17`,
       Table 8-6; :src:`motorola-dsp56002-users-manual-1993 printed p. 3-15`,
       Table 3-5.
   * - DSP 3's final program ends the outer loop of its start-up pass with a
       two-word subroutine call as the loop's last instruction, and
       needs the loop to run again when the subroutine returns: run once, it
       leaves the loop's two stack entries behind and overflows the stack
       within a few passes. The model ends a loop pass when RTS lands on the
       word after the loop address, as it does when the last instruction is
       not a call. The manual ends a pass when the word at the loop address
       has been fetched. Its general rule bars instructions that change
       program flow at the loop address and the two words before it (LA-2 to
       LA), which would include DSP 3's call. Its list of barred
       instructions names a call at LA but not one that starts at LA-1,
       where DSP 3's call starts, and the program runs on the board.
       Nothing says what a return to the word after the loop address does,
       so that the chip ends the pass as the model does is *inferred* from
       the program.
     - *inferred*
     - DSP 3's final program, the resource at
       :src:`sonic-usp-library-smoke-4.0.3 0x45f60`;
       :src:`motorola-dsp56000-dsp56001-users-manual-1990 printed p. A-64`
       and :src:`motorola-dsp56000-dsp56001-users-manual-1990 printed p. A-65`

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
   * - What the DSPs reach at ``0xc000`` to ``0xcfff``, how the board
       decodes ``0xf800`` to ``0xffbf`` for DSPs 0 to 2, what DSPs 0 to 2
       read at ``Y:0xfff5``, whether the row window reads back, and the real
       dynamic RAM size. The model logs the rest as
       unimplemented.
     - *unknown*
     - The facts in the memory section above, a schematic, and the
       programs run against a model.
   * - The SCSI controller's part, clock and power-up state, and the DMA
       lines that join it to the DSPs. The 53C9x model the board embeds
       is not independent evidence for a part not yet identified.
     - *unknown*
     - The controller facts above.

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
       control bits, the frame registers and the EEPROM commands ``0x84``
       and ``0x86``, and every register's reset value.
     - *unknown*
     - Reads of the registers on a board. A program's use shows only the
       bits it touches, and a read may have a side effect.
   * - Which processor the board carries, whether its clock is the value
       the library holds in MHz, and whether an EPROM load can stand in
       for the host bootstrap.
     - *unknown*
     - The chip marking, a DSP56002 manual, and a schematic or a power-on
       probe for the bootstrap choice.
   * - Which SCSI controller is fitted, its clock, and how the DSP bus
       reaches its FIFO. A 53C94 or 53C96-class part is inferred.
     - *unknown*
     - The chip marking or data sheet, and a schematic.
   * - What a model has to answer for the software to pass bring-up: the
       host-port reset state, the bootstrap's ISR before each word, the
       monitor's memory-move and dispatch commands, the three diagnostic
       programs' handshakes and replies, the SCSI register self-test, and
       the final programs' variable reads. Of these the page lists what
       the software requires, not a measurement of any of them.
     - *software expectation*
     - Running the software against the model, then a board.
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
- each stored control block register keeps its own byte in bits 7:0 and
  does not alias another, bits 31:8 of a read are zero, and a write to
  them is dropped and logged;
- interrupt status, the SCSI glue status and the other control block
  offsets read zero and keep nothing, a read of the SCSI
  glue status is not logged, and a write to interrupt status is a logged
  guest error;
- the EEPROM answers a status poll, takes ``0x84`` and ``0x86``, returns
  the header, revision and the serial number from the property on reads,
  keeps a write across a deselect and logs an unknown command, without
  an unmodelled-register line;
- a reset-control write with bit 1 set reads back and is not logged;
- the EPROM window, the SCSI registers the page does not name and the
  unknown regions read zero, keep nothing and are logged;
- a byte or halfword access is refused and leaves the register alone;
- a system reset clears the control block and the subsystem IDs stay
  zero, and the control block and the device ID survive a migration;
- the shared RAM at ``0xf000`` is one memory for all four DSPs in X and
  Y, its top 64 words show at ``Y:0xffc0`` for all of them with
  ``Y:0xfff5`` the cell at ``Y:0xf7f5``, DSP 3 reads the rest of
  ``Y:0xf800`` up as the RAM, and every other access above ``0xf7ff`` and
  ``X:0xffc0`` up are logged;
- a DSP that spins on a shared RAM cell wakes when another DSP writes a
  different value to it, including on DSPs that get no pin 14 edge, and
  one that read the cell just before the write does not sleep on it;
- pin 14 reads high on DSPs 0 and 1 until DSP 2 drives it low, reads the
  DSP's own latch where its direction bit 14 is 1, and a write by DSP 0
  or 1 does not change what another DSP reads;
- a fall of DSP 2's pin 14 raises IRQB on DSPs 0 and 1 only, and a DSP's
  pending instructions run before the handler: the handler sees what the
  main loop did before the edge;
- ``X:0x0100`` and ``X:0xc800`` read zero without a log line on a DSP,
  where ``Y:0x0100`` is still logged;
- the dynamic RAM answers at the row and column windows in both spaces,
  its row latch is each DSP's own, a DSP reset returns the latch to row 0,
  and the row that aliases row 0 is 512, 1024, 2048 or none for 256, 1024, 4096 and 16384 K
  words, and a size other than these is refused;
- the shared RAM, a dynamic RAM cell, a row latch and an EEPROM cell survive
  a migration;
- the SCSI controller's initialisation and configuration 3 probe, its
  three transfer count bytes, none of which reset control bit 2 touches;
- a command ended with plain transfers of the status and message bytes;
- the register self-test, with 15 bytes counted in and out in order;
- a bus reset raises interrupt status bit 4 and the board line unless
  configuration 1 bit 6 disables the report, and reading the controller's
  interrupt register releases both;
- a selection finds a disk on a bus ID and times out on an empty one;
- a controller register and a FIFO byte survive a migration;
- each DSP's host registers read the reset values the page gives, a
  bootstrap image written through the host port runs and answers, an early
  end of the bootstrap by ICR HF0 starts at P:0, a monitor program
  answers host commands, the HF2 and HF3 handshake of the first
  diagnostic phase completes, and an access outside the modelled DSP
  memory is logged;
- TRDY stays clear while a written word is unread, INIT executes what
  TREQ and RREQ select and reads back 0, the DMA mode bits show in ISR and
  are logged, HRIE and HTIE take the host receive and transmit interrupts
  at ``P:0x20`` and ``P:0x22`` and only when set, the RESET instruction
  returns the host registers to their reset values, a host command on the
  receive or transmit vector is logged and not taken, a host command
  pending with a received word runs first, and the bus control register
  resets to ``0xffff``;
- a DSP's port C pin 2 drives the board interrupt line while the board
  interrupt enable is set;
- a DSP that writes port B control 2 after the host has set HF0 keeps the
  host interface and HF0, and one that clears both bits resets it;
- the on-chip timer takes its interrupt at the level IPR's field gives and
  none when the field is 0, sets TS when polled, clears TS on a read and
  on the interrupt, and stops in mode 1 and restarts in mode 0, and a DSP
  waiting for TFS in network mode wakes at the next slot;
- a command sent after a word runs after the word is stored, a cell that
  one DSP sets and clears at once is seen by a DSP that waits on it, and
  the serial port and the SCI transmitter take their words at the page's
  rates;
- the SCSI FIFO holds what the page gives, drives IRQA and takes a write
  ahead of the controller.

``sgi-sonic-usp-test-jit`` runs these on the JIT, but for migration, and
checks there too that:

- a disk read ends before DSP 0 has it all;
- with a thread for each DSP, words, commands and the set-and-clear cell
  give the same results, across a stop and a continue of the machine.

The ``sonic-usp`` cases of ``octane-pci-boards-test`` place the board in
the first slot of the Octane PCI module and of the PCI-XTALK adapter, on
an Octane and an Octane2. They check the identity, class code, header
type and interrupt pin through the Bridge's configuration window, the
sizing of the two base address registers, a stored control block register
and a zero DSP register read through the Bridge's device window, no
second function, and no interrupt pending at the Bridge. The USP case of
``sn0-pci-shoehorn-test`` repeats the identity and window checks behind
the adapter in an Origin 2000.
