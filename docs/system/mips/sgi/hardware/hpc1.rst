.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-hpc1:

===============================
HPC1: peripheral controller
===============================

Used in :ref:`sgi-ip20`, on the R4000 Indigo system board.

.. seealso::

   Platform pages: :ref:`sgi-ip20`.

The HPC1 is the Indigo's first-generation peripheral controller, and its
HPC1.5 revision. It moves data between memory and the Ethernet, SCSI and
parallel-port channels and the DSP audio block, decodes the peripheral
windows behind it (the Ethernet and SCSI chips, the serial controllers, the
real-time clock, the interrupt controller, the boot :term:`PROM` and the DSP
memory) and holds the byte that bit-bangs the serial EEPROM. QEMU models the
part of it that the stock PROM's first power-on tests need as ``sgi-hpc1``, a
Rust sysbus device in ``rust/hw/misc/sgi-hpc1``: the endian and revision
byte, the parallel channel's buffer pointer, the SCSI DMA channel, the
auxiliary byte with the console LED and the EEPROM, and the board revision
word. Everything else in its window is a logged placeholder. The
``indigo-r4000`` machine maps the device
at physical ``0x1fb80000`` and two empty copies at the other controller
slots.

The R3000 Indigo board (IP12) carries an HPC1 at the same address
(*software expectation*). A published NetBSD boot log of an R3000 Indigo
prints "SGI HPC1", without the ".5" (*observed*). Its 4.0.1 Rev C PROM
stores zero to the endian byte once at start-up and its other PROM image
never touches it (*software expectation*); reading that as a difference
between the parts is *inferred*. The model builds no R3000 board, and the
R3000 board's other differences are outside this page.

.. _sgi-hpc1-sources:

Sources
=======

The SCSI channel and the chip's two ports are from the reviewed pages of the
chips repository, ``devices/hpc1`` at commits ``344122be`` (registers) and
``7cb33444`` (page and questions) and ``devices/wd33c93`` at ``4dfe381e``;
the rest of this page still follows the draft below.

Reverse-engineering notes, read for this page at commit
``7cb33444f50b31a035524f484dbcd6f13eeedf4a`` of the chips repository:
``devices/hpc1`` (the page with its review section, the register file and
its generated headers) and ``questions/hpc1.md``. The register file and
headers are those of commit ``344122bea5e766dbb89b8e932e82d2b82480e2c8``.
The notes cite the IRIX 6.5 IP20 kernel, drivers and developer headers, a
disassembly of the stock IP20 PROM, part 070-8116-004
(:src:`ip20-prom-4.0.5`), and of the later 4.0.5G image, whose EEPROM code
they find identical, two R3000 Indigo PROMs, and the public NetBSD
``sgimips`` drivers. The notes' grade *established* from a shipped binary or
header is a *software expectation* here, as it is on :doc:`int2`: neither
measures the hardware. Their *inferred* and *unknown* grades keep the same
words. The register offsets and field masks of the model are the notes'
generated definitions, imported unmodified
(``rust/hw/misc/sgi-hpc1/src/regs.rs`` and
``tests/qtest/sgi-hpc1-regs.h``). The notes name every reset value
*unknown*, so the model's reset values are its own choice.

The part is an FM93CS56 or a compatible 2 Kbit serial EEPROM wired as 128
words of 16 bits (*software expectation*). The protocol below is what the
PROM drives, and where it names the part's datasheet,
:src:`fairchild-fm93cs56-rev-c1`, that is the source.

.. _sgi-hpc1-identity:

Identity and placement
======================

One HPC1 window is ``0x80000`` bytes. The board's controller sits at
physical ``0x1fb80000`` (*software expectation*). Up to two more may sit in
GIO slots at ``0x1fb00000`` and ``0x1f980000``, and the header says they
may be absent (*software expectation*); whether a stock board has either is
*unknown*. The model has a controller at ``0x1fb80000`` and an empty slot at
each of the others (:ref:`sgi-hpc1-empty-slots`).

Registers are 32-bit slots. A one-byte or two-byte register uses a lane of
its slot, and the header gives two addresses for one lane, one per byte
order: the auxiliary byte is at ``+0x1bf`` for a big-endian processor and at
``+0x1bc`` for a little-endian one (*software expectation*). The model is
big-endian: it takes a byte, halfword or word access at its natural
alignment and reads a narrow register from the lane of its word that a
big-endian processor addresses. An access of eight bytes is refused by the
memory core with a bus error (*approximation*: no source says what the part
does).

INT2's 64 bytes at ``+0x1c0`` lie inside the window and belong to INT2, not
to the HPC1 (*software expectation*, :doc:`int2`). The model maps its own
INT2 device over the HPC1's window there, and the two Z85C30 controllers
at ``+0xd00`` and ``+0xd10`` the same way (:doc:`z85c30`), and the
real-time clock's 128 bytes at ``+0xe00`` (:doc:`dp8573a`).

.. _sgi-hpc1-registers:

Register map
============

Offsets are from the start of the window, for a big-endian processor. Every
register is a 32-bit slot. "Placeholder" means the model keeps no register:
a read returns zero and a write is dropped, and each is logged
(:ref:`sgi-hpc1-placeholders`).

.. list-table::
   :header-rows: 1

   * - Offset
     - Block
     - Model
     - Rating
   * - ``0x00``
     - word probed for a controller's presence
     - placeholder
     - *software expectation* for the probe, *unknown* for what it holds
   * - ``0x08``-``0x5c``
     - Ethernet transmit and receive channel
     - placeholder
     - *software expectation* for the offsets; *unknown* for what ten of
       the registers do
   * - ``0x88``-``0x94``
     - SCSI channel byte count, current buffer pointer, next descriptor
       pointer and control
     - see :ref:`sgi-hpc1-scsi`
     - *software expectation*
   * - ``0x98``, ``0x9c``
     - SCSI channel FIFO pointer and FIFO data port
     - placeholder (:ref:`sgi-hpc1-scsi`)
     - *software expectation*
   * - ``0xa8``, ``0xb0``, ``0xb4``, ``0xb8``, ``0xbc``
     - parallel channel byte count, next descriptor, control, FIFO status
       and configuration
     - placeholder
     - *software expectation* for ``0xa8``, ``0xb0`` and ``0xb4``,
       *inferred* for ``0xb8``, *unknown* for ``0xbc``
   * - ``0xac``
     - parallel channel current buffer pointer
     - read, write: bits 27 to 0
     - *software expectation*
   * - ``0xc0``
     - endian and revision
     - read, write: bits 4 to 0; bits 7 and 6 read-only
     - *software expectation*
   * - ``0x100``-``0x11c``
     - the Ethernet chip's eight registers
     - placeholder
     - *software expectation*
   * - ``0x120``, ``0x124``
     - the SCSI chip's address and data ports
     - the :doc:`wd33c93` answers over the window
     - *software expectation*
   * - ``0x134``
     - parallel port status
     - placeholder
     - *software expectation*
   * - ``0x180``-``0x1b4``
     - DSP interface
     - placeholder
     - *inferred*
   * - ``0x1bc``
     - auxiliary byte: console LED and serial EEPROM
     - see :ref:`sgi-hpc1-aux`
     - *software expectation*
   * - ``0x1c0``-``0x1ff``
     - interrupt controller and timer
     - INT2's own device
     - *software expectation*
   * - ``0xd00``-``0xd3f``
     - four serial-controller blocks, the fourth also holding the
       headphone gain converters
     - the first two are the Z85C30 controllers' own devices
       (:doc:`z85c30`); the third and fourth are placeholders
     - *software expectation*
   * - ``0xe00``-``0xe7f``
     - real-time clock, one byte per slot
     - the clock's own device (:doc:`dp8573a`)
     - *software expectation*
   * - ``0x50000``
     - board revision word
     - read-only
     - *software expectation*
   * - ``0x60000``-``0x7ffff``
     - DSP memory, 24-bit words in 32-bit slots
     - placeholder
     - *software expectation*
   * - the rest of the window
     - no software access known
     - placeholder
     - *unknown*

.. _sgi-hpc1-endian:

Endian and revision byte
========================

Bits 0 to 4 of the word at ``+0xc0`` give the byte order of the processor
and of the Ethernet, SCSI, parallel and DSP channels, one bit each, set for
little-endian, and bits 7 and 6 are the revision (*software expectation*,
the developer header). The PROM's first HPC1 access reads the word, before
it touches memory, and stores zero to the whole word if bit 0 is set, so
every channel is big-endian (*software expectation*, :src:`ip20-prom-4.0.5`
address ``0xbfc003fc``). It compares nothing it reads from ``+0xc0``, so no
read value is required. Its later guarded access to ``+0xc3`` is a byte store
of zero, then a read-modify-write, and a byte store there must not fault
(*software expectation*).

The model stores bits 4 to 0 and changes no behaviour with them. It reads
bits 7 and 6 as zero and accepts and drops a write to them
(*inferred*: the PROM's word-wide store of zero implies the revision does
not take the write). A write that sets any other bit is logged as a guest
error and the bit is dropped.

The header says a revision of 1 is the HPC1.5. A published OpenBSD boot log
of an R4000 Indigo prints "SGI HPC1" from a driver that prints ".5" only
when it reads 1 in these bits (*observed*), so the model reads zero and
identifies as an HPC1 (*approximation*: the value a real HPC1 reads, and
whether it has the register at all, are *unknown*). The register's reset
value is *unknown*; the model resets it to zero, every channel big-endian
(*approximation*).

.. _sgi-hpc1-parallel:

Parallel channel
================

The PROM's power-on test writes a walking one from bit 27 down to bit 0 to
the register at ``+0xac`` and reads each value back, and a mismatch fails
the test (*software expectation*, :src:`ip20-prom-4.0.5` addresses
``0xbfc02908`` to ``0xbfc02930``). The register is the channel's current
buffer pointer (*software expectation*, the developer header). The model
stores bits 27 to 0 and reads them back, which is what the test needs. It
drops bits 31 to 28 and logs a write that sets one as a guest error
(*approximation*: the register's width above bit 27 is *unknown*). Its reset
value is *unknown*; the model resets it to zero (*approximation*).

The channel's byte count, next descriptor pointer, control and FIFO
registers and the status byte at ``+0x134`` are placeholders: the model
moves no data and starts no channel. The control register's start bit, which
the drivers wait on, therefore reads zero. The strobe timing fields of
``+0xa8`` are *inferred* from the header alone and ``+0xbc`` is named by the
public header only (*unknown*).

.. _sgi-hpc1-aux:

Auxiliary byte and serial EEPROM
================================

The byte at ``+0x1bf`` has five bits (*software expectation*, the header,
the kernel and the PROM): bit 0 is the console LED and the EEPROM's protect
pin, bit 1 its chip select, bit 2 its clock, bit 3 its data input and bit 4
its data output, which is read-only. The model stores bits 0 to 3 and
reads bit 4 from the EEPROM. It accepts and drops a write to bit 4 and logs
a write that sets bits 7 to 5 as a guest error. The model drives the LED to
nothing and traces each change (*approximation*: the LED has no visible
output). The register resets to zero (*approximation*).

The EEPROM cycle the PROM and the kernel drive is the same (*software
expectation*, :src:`ip20-prom-4.0.5` addresses ``0xbfc2aa78`` to
``0xbfc2ab18``), and the 4.0.5G image's EEPROM code is identical. Chip select
rises, then the clock, with the data input low: that first rising edge is not
the start bit. Then each bit is set up on the data input and clocked by
lowering and raising the clock. An instruction is 11
bits, shifted out MSB first: a start bit of one, two opcode bits and an
8-bit address, so the word ``opcode | address << 5`` is sent without its low
five bits. The model latches the data input on each rising clock edge while
chip select is high and ignores zeros before the start bit (*software
expectation*). The PROM keeps the protect pin low for the cycle except for
the protect-register operations (*software expectation*).

.. list-table::
   :header-rows: 1

   * - Instruction
     - Word
     - Model
     - Rating
   * - read
     - ``0xc000``
     - after the last bit the output reads zero, the dummy bit; each later
       rising edge shifts out the next bit of the word, MSB first, and the
       output reads zero after 16
     - *software expectation* for the sequence the PROM runs; *unknown* for
       a read that clocks on past one word
   * - write enable
     - ``0x9800``
     - allows writes
     - *software expectation*
   * - write disable
     - ``0x8000``
     - forbids writes
     - *software expectation*
   * - write
     - ``0xa000``
     - 16 data bits follow; the word is written when chip select falls, if
       writes are allowed, and is dropped otherwise
     - *software expectation*
   * - write all
     - ``0x8800``
     - as write, to every word
     - *inferred*: the header names it and no code issues it

After a write, once chip select next rises the output shows the part's
ready status, one when the programming is done, and keeps it until a start
bit is clocked in or chip select falls (:src:`fairchild-fm93cs56-rev-c1
p. 6, 8`, *established* for that part; that the Indigo's part does the same
is *inferred*). The PROM raises chip select, clocks one zero bit and polls
the output up to 200 times, 100 microseconds apart, so a zero clock must not
end the status (*software expectation*). The model programs at once, so the
output is ready as soon as chip select rises again, and a second rise with
nothing programmed reads zero (*approximation*: the part's programming time
is *unknown*). With chip select low the output reads zero
(*approximation*: the part's output is high impedance).

With the protect pin high, a read (``0xc000``) returns the protect register:
a zero dummy bit, then eight bits, MSB first (:src:`fairchild-fm93cs56-rev-c1
p. 7`, *established* for that part). The PROM takes eight bits and writes the
Ethernet address only if they are all ones (*software expectation*), so the
model's register holds ones (*approximation*: the part's power-up value is
*unknown*).

The model refuses every other instruction: an erase (``0xe000``), an
erase-all, the other instructions sent while the protect pin is high, and a
read or write of an address of 128 or more. They change nothing and are
logged. The PROM runs the protect-register enable, clear and write cycles
only when it migrates an old NVRAM layout (*software expectation*), and the
model has no protect register to change for them (*approximation*). Whether
the protect register survives power-off is *unknown*.

The 128 words are the 256-byte NVRAM: byte ``2n`` is the high byte of word
``n`` (*software expectation*). The words start as all ones and keep what is
written across a reset, as the real part would; they live in memory and are
lost when QEMU exits (*approximation*). A blank part fails the PROM's NVRAM
checksum, so the PROM reinitialises the NVRAM and writes it back
(*software expectation*); the stock PROM does so on the model. The PROM takes
a store as valid when byte 0 equals the checksum and byte 1 is 6. The
checksum starts at ``0xa5`` and takes the low byte of word 0, then the high
byte XOR the low byte of words 1 to 127, rotating the 8-bit value left by one
after each word; word 0 ``0xa306`` with every other word zero is valid
(*software expectation*). The notes leave open whether the byte-order flip at start-up, which XORs
``0x8400`` into word 0, is undone later, which the model cannot show
(*unknown*).

.. _sgi-hpc1-board-rev:

Board revision
==============

The word at ``+0x50000`` is read by the PROM and the kernel, which invert it
and take bits 14 to 12 as the board revision (*software expectation*,
:src:`ip20-prom-4.0.5` address ``0xbfc07c38``). Bit 15 is the header's marker
for the HP1 base board (*inferred*). That the HPC1 itself decodes this
address is *unknown*. The model reads the word as the inverted revision in
bits 14 to 12 and zero elsewhere, and logs a write as a guest error and drops
it. The revision comes from the ``board-rev`` property, 0 to 7, default 0
(*approximation*: no source gives the revision of any board, and the PROM
takes a different path from revision 2).

.. _sgi-hpc1-empty-slots:

Empty slots
===========

The kernel's Ethernet driver writes a guarded ``0xaaaa`` to ``+0x10`` of each
slot before it attaches, and its parallel driver does a guarded read of
``+0x00``; an absent controller must make both fail (*software expectation*).
The model's empty slots at ``0x1fb00000`` and ``0x1f980000`` answer every
access with a bus error and log nothing, traced as ``sgi_hpc1_empty_slot``
(*approximation*: what a board returns there is *unknown*). The slot at
``0x1f980000`` lies inside GIO slot 1's range and takes precedence over that
slot's logging placeholder.

.. _sgi-hpc1-placeholders:

Placeholders
============

A read of a placeholder returns zero and a write is dropped, as for the
board's other unmodelled ranges (*approximation*: the real registers answer
with their contents). Each is logged with ``LOG_UNIMP``, once for each word,
direction and cause, and the model stops logging after 256 such lines and
says so once, so a polling loop cannot fill the log. A write that sets bits
a register does not have, and a write to the board revision word, are logged
with ``LOG_GUEST_ERROR`` in the same way.

.. _sgi-hpc1-migration:

Reset and migration
===================

Reset clears the endian word, the buffer pointer, the auxiliary byte and the
EEPROM's serial state and write enable, and keeps the EEPROM words.
Migration carries all of them, including a cycle in progress, in version 1
of the device's state. The ``present`` and ``board-rev`` properties are
configuration and are not migrated.

.. _sgi-hpc1-scsi:

SCSI channel
============

The channel moves the WD33C93's data between memory and the chip. Software
writes the physical address of the first descriptor to ``+0x90`` and then the
control register ``+0x94``: ``0x90`` for a transfer to memory and ``0x80`` for
a transfer to the device; the channel follows the chain by itself
(*software expectation*). The stock :term:`PROM` clears the control register at
:src:`ip20-prom-4.0.5 0xbfc00974` (*software expectation*). Control
bit 0 resets the channel and the chip, bit 1 flushes, bit 4 is the direction
and bit 7 reads one while the channel runs (*software expectation*).

A descriptor is three 32-bit words in a slot of 16 bytes: word 0 holds the
byte count in bits 12 to 0, word 1 the buffer address in bits 27 to 0 and the
end-of-chain flag in bit 31, and word 2 the next descriptor's address in bits
27 to 0 (*software expectation*). The words are in the byte order the endian
register's SCSI bit selects. The 4.0.5D PROM spaces its descriptors 12 bytes
apart and the 4.0.5G PROM and the IRIX kernel 16 (*software expectation*); the
model follows each descriptor's own next pointer and so takes both
(*inferred*: that the hardware reads the next pointer is the notes' reading of
the drivers).

The model implements the channel as follows (*approximation* for each, since
the notes grade the rest *unknown*):

- A write of the control register with bit 7 set while it is clear loads the
  descriptor at the next descriptor pointer; the byte count and current
  buffer pointer registers then show the descriptor being moved. A write with
  the flush or reset bit set clears bit 7 and the bits do not stick.
- The chip asks for bytes and the channel moves them, in the control register's
  direction, one descriptor after another. When the last descriptor's count
  is used up bit 7 clears. The chip waits when the channel is not running.
- A direction that differs from the chip's, an unreadable descriptor or buffer,
  or a chain that ends before the chip has what it wants stops the channel and
  is logged. So does a chain of more than 16 descriptors in a row with no
  bytes, such as one that points at itself: the notes name no limit
  (*approximation*). The chip then waits, as for any stopped channel, until
  software starts the channel again.
- The channel raises no interrupt; the chip's interrupt reaches the
  interrupt controller itself (*software expectation*, the notes). The
  channel drives two lines to the chip: the control register's reset bit, and
  a line that is high while the channel runs.
- ``+0x98`` is the channel's FIFO pointer and ``+0x9c`` its FIFO data port
  (*software expectation*). The IRIX 5.3 IP12 kernel's SCSI DMA flush routine,
  at ``0x800062e0`` in that kernel image, reads the halfword at ``+0x98`` and
  masks it with ``0x7f`` for the byte count left in the channel FIFO (``lhu``
  at ``0x80006324``, ``andi`` at ``0x8000632c``). When the count is 1 to 3 it
  reads one word at ``+0x9c`` to drain the leftover bytes (``lw`` at
  ``0x8000634c``). The channel record holds ``0xbfb80098`` and ``0xbfb8009c``.
  A big-endian halfword read at ``+0x98`` returns bits 31:16 of the slot, so
  the count is bits 22:16 of the word, as the chips notes give it. No store to
  either register was found in the DMA-control routines read; a whole-kernel
  search was not done. NetBSD's ``hpcreg.h`` defines ``HPC1_SCSI0_DMACFG`` at
  ``+0x98`` and ``HPC1_SCSI0_DEV`` at ``+0x9c`` but no NetBSD code uses either,
  so they say nothing about what the registers do. The model keeps both as
  placeholders: a read returns zero, so the flush routine finds no bytes left,
  which is what the model's DMA, which holds no FIFO, always leaves
  (*approximation*: a real channel can hold up to 127 bytes, and the model
  returns no count or data). The kernel's three channel bases are
  ``0xbfb80000``, ``0xbfb00000`` and ``0xbf980000``; which physical window each
  sits on is *unknown*.
- The descriptors are not written back: what moved shows in the count and
  pointer registers only.

.. _sgi-hpc1-model-limits:

Model limits
============

- Only the SCSI channel moves data. The Ethernet and parallel channels, the
  DSP interface and the DSP memory are placeholders, so the PROM's DSP and
  Ethernet paths see zeros.
- The chips behind the window other than the SCSI chip, the serial
  controllers and the real-time clock are placeholders: the Ethernet chip and
  the headphone converters. On the ``indigo-r4000`` machine the stock PROM's
  first accesses to them are at ``+0x1b0``, ``+0xd33``, ``+0xd37``, ``+0x5f``
  and ``+0x5b``, and it then reaches the DSP memory at ``+0x60000``.
- The stock PROM reads the EEPROM and writes it back on the model, but has
  not reached the board revision word, which the qtest alone checks.
- Everything the notes grade *unknown* stays a placeholder or a refusal: the
  reset values, the Ethernet registers nothing writes, the SCSI and parallel
  registers no code touches, the DSP interface's fields, the width of the
  parallel pointer above bit 27, the protect register and the descriptor
  completion flags.
- Neither the R3000 board's controller nor an HPC1.5 is modelled.

Tests
=====

``tests/qtest/sgi-hpc1-test.c`` starts the ``indigo-r4000`` machine on a stand-in
PROM and drives the device through memory accesses. It checks the endian
word and its revision bits, the walking one the PROM writes to the buffer
pointer and the logged refusals around it, a blank EEPROM read word by word,
and writes with and without write enable, write disable and write all,
driven pin by pin as the PROM drives them, the ready status it polls and the
protect register read. It also checks the refused
instructions and their log lines, a scripted run of 60 operations against a
reference model of the part kept in the test, the LED and the pins of the
auxiliary byte, the board revision word and its property, the bus error of
a guarded access to an empty slot and not to the first controller, the
once-only and capped placeholder log, and a migration in the middle of a
read instruction. ``tests/qtest/sgi-wd33c93-test.c`` drives the SCSI
channel's registers and descriptor chains. ``tests/qtest/sgi-indigo-r4000-test.c``
checks the machine's other placeholders.
