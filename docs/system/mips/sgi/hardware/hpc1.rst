.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-hpc1:

===============================
HPC1: peripheral controller
===============================

Used in :ref:`sgi-ip20`, on the R4000 Indigo system board, and in
:ref:`sgi-ip12`, on the R3000 Indigo system board.

.. seealso::

   Platform pages: :ref:`sgi-ip20`, :ref:`sgi-ip12`.

The HPC1 is the Indigo's first-generation peripheral controller, and its
HPC1.5 revision. It moves data between memory and the Ethernet, SCSI and
parallel-port channels and the DSP audio block, decodes the peripheral
windows behind it (the Ethernet and SCSI chips, the serial controllers, the
real-time clock, the interrupt controller, the boot :term:`PROM` and the DSP
memory) and holds the byte that bit-bangs the serial EEPROM. QEMU models the
part of it that the stock PROM's first power-on tests and its network boot need
as ``sgi-hpc1``, a Rust sysbus device in ``rust/hw/misc/sgi-hpc1``: the endian
and revision byte, the parallel channel's buffer pointer, the SCSI DMA
channel, the Ethernet channels, the DSP interface registers and the DSP
memory, the auxiliary byte with the console LED and the EEPROM, and the board
revision word. Everything else in its window is a logged placeholder. The ``indigo`` machine maps the device
at physical ``0x1fb80000`` and two empty copies at the other controller
slots.

The R3000 Indigo board (IP12) carries an HPC1 at the same address
(*software expectation*). A published NetBSD boot log of an R3000 Indigo
prints "SGI HPC1", without the ".5" (*observed*). Its 4.0.1 Rev C PROM
stores zero to the endian byte once at start-up and its other PROM image
never touches it (*software expectation*); reading that as a difference
between the parts is *inferred*. The ``indigo`` machine with ``-cpu R3000A`` uses the model
as a pre-1.5 part (:ref:`sgi-hpc1-endian`), and overlays the board id word
(:ref:`sgi-ip12-address-map`); the R3000 board's other differences are
*unknown* and not modelled.

.. _sgi-hpc1-sources:

Sources
=======

The SCSI channel and the chip's two ports are from the reviewed pages of the
chips repository, ``devices/hpc1`` at commits ``344122be`` (registers) and
``7cb33444`` (page and questions) and ``devices/wd33c93`` at ``4dfe381e``,
and the rest of this page follows the same reviewed notes, listed next.

Reverse-engineering notes, read for this page at commit
``7cb33444f50b31a035524f484dbcd6f13eeedf4a`` of the chips repository:
``devices/hpc1`` (the page with its review section, the register file and
its generated headers) and ``questions/hpc1.md``. The register file and
headers are those of commit ``344122bea5e766dbb89b8e932e82d2b82480e2c8``.
The DSP interface also follows the audio notes, ``platforms/ip20/audio.md`` and
``devices/hal1``, at commits ``b39b7aae``, ``d8ac1059``, ``5d33f908`` and
``3a43be34``, and the revision rule in ``platforms/ip20/vme.md`` at ``a085e2df``.
Those notes mark which facts they read in a shipped binary and which only in
published source; this page uses the first kind alone. Facts from the stock
PROM and the Diagnostics 5.2 image are cited by image address
(:src:`ip20-prom-4.0.5`, :src:`ip20-diagnostics-5.2`); facts from the IRIX
5.3, 6.2 and 6.5 kernel and driver objects, which have no registry entry, are
a *software expectation*, "per chips" the commit named where it is used.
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
``+0x1bc`` for a little-endian one (*software expectation*, :re:`chips
devices/hpc1/README.md#address-window @8a54a1a03168; software expectation;
software`). The model is
big-endian: it takes a byte, halfword or word access at its natural
alignment and reads a narrow register from the lane of its word that a
big-endian processor addresses. An access of eight bytes is refused by the
memory core with a bus error (*approximation*: no source says what the part
does).

INT2's 64 bytes at ``+0x1c0`` lie inside the window and belong to INT2, not
to the HPC1 (*software expectation*, :doc:`int2`). The model maps its own
INT2 device over the HPC1's window there, the two Z85C30 controllers
at ``+0xd00`` and ``+0xd10`` the same way (:doc:`z85c30`), the real-time
clock's 128 bytes at ``+0xe00`` (:doc:`dp8573a`), and the Ethernet chip's
eight registers at ``+0x100`` (:doc:`seeq8003`).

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
   * - ``0x10``, ``0x20``, ``0x24``, ``0x2c``, ``0x34``, ``0x38``, ``0x3c``,
       ``0x50``, ``0x54``
     - Ethernet transmit and receive channels
     - see :ref:`sgi-hpc1-ethernet`
     - *software expectation*
   * - ``0x00``, ``0x08``, ``0x0c``, ``0x14``-``0x1c``, ``0x28``,
       ``0x40``-``0x4c``, ``0x58``, ``0x5c``
     - the rest of the Ethernet block
     - placeholder
     - *software expectation* for the offsets; *unknown* for what the
       registers do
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
     - the Seeq 8003's own device (:doc:`seeq8003`)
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
     - see :ref:`sgi-hpc1-dsp`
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
     - see :ref:`sgi-hpc1-dsp`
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

The kernel's byte-order setup stores zero to ``+0xc3`` and polls Cause bit
15 up to 100 times. If the bit rises the register is absent, which marks a
HPC1 older than 1.5 (*software expectation*); a little-endian kernel then
swaps its DMA data itself. Otherwise it sets bits 4 to 1 or clears them and
never touches bit 0 or bits 7 and 6. A pre-1.5 HPC1 has no register, so the
model's pre-1.5 variant, which only a machine can select, treats any store
to the word at ``+0xc0`` as an unanswered access: the store is dropped and
sysbus interrupt 9 is pulsed, which the ``indigo`` machine with ``-cpu R3000A`` connects to
PIC1's GIO timeout input, as for an empty slot (:ref:`sgi-ip12-gio`). That
this is how the part answers is *inferred*; a read gives zero and raises
nothing (*approximation*). The R4000 board's part is unchanged.

The header says a revision of 1 is the HPC1.5. A published OpenBSD boot log
of an R4000 Indigo prints "SGI HPC1" from a driver that prints ".5" only
when it reads 1 in these bits (*observed*), so the model reads zero and
identifies as an HPC1 (*approximation*: the value a real HPC1 reads, and
whether it has the register at all, are *unknown*). The register's reset
value is *unknown*; the model resets it to zero, every channel big-endian
(*approximation*).

.. _sgi-hpc1-counter:

Counter
=======

The kernel reads a 24-bit up-counter at ``+0x194`` as a cycle counter and
masks differences of it with ``0xffffff`` (*software expectation*). It follows
the GIO clock (*inferred*), whose period depends on the graphics board: 30030
ps (33.3 MHz) with none or one LG1, 40000 ps (25 MHz) with a GR2 or two or more
LG1, and 33333 ps (30.0 MHz) with a GR1 (*inferred*). Its reset value is
*unknown*.

The pre-1.5 variant counts virtual time at 30030 ps, or at 40000 ps once the
machine has two Entry boards (:ref:`sgi-ip12-gio`), and does not restart on
reset, so it reads zero until the machine has run (*approximation*). It is
read-only, and a store is logged and dropped. The other clocks are not
modelled, and the GR1 and GR2 are not fitted to the machine. The R4000 board's
part keeps the placeholder, since nothing shows that its kernel reads the
counter.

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

.. _sgi-hpc1-ethernet:

Ethernet channels
=================

The channels move frames between memory and the Seeq 8003
(:doc:`seeq8003`), which sits at ``+0x100``. Their register offsets are the
IRIX driver's register dump order (*software expectation*, chips commit
``344122be``), and what the model does with each is below. A descriptor is
three 32-bit words, which the endian word's Ethernet bit orders as big or
little endian (*software expectation*): word 0 holds the flags and a 13-bit
byte count (bit 31 end of packet, bit 30 posted by the driver, bit 15
interrupt), word 1
the buffer address in bits 27 to 0 with the end-of-chain flag in bit 31, and
word 2 the next descriptor's address. The fourth word of the 20-byte
descriptors the PROM and NetBSD use is software's.

.. list-table::
   :header-rows: 1

   * - Offset
     - Register
     - Model
     - Rating
   * - ``0x10``
     - next transmit descriptor
     - stored; advances to each descriptor's next pointer as it is used
     - *software expectation*
   * - ``0x20``, ``0x24``
     - current and first transmit descriptor
     - stored; ``0x20`` follows the descriptor last used and ``0x24`` the
       first descriptor of the frame last started
     - *software expectation*; the following is *inferred*
   * - ``0x2c``
     - receive interrupt delay
     - stored, no delay
     - *software expectation* for the register, *approximation* for the
       delay
   * - ``0x34``
     - transmit status and start
     - bit 22 starts the channel and reads one while it runs; bits 21 to 16
       and 23 copy the chip's transmit status
     - *software expectation*; the copy is *inferred*
   * - ``0x38``
     - receive status and start
     - bit 14 starts the channel and reads one while it runs; bits 13 to 8
       and 15 copy the chip's receive status
     - *software expectation*; the copy is *inferred*
   * - ``0x3c``
     - control
     - bit 0 resets the chip and the channels, bit 1 reads one while an
       interrupt is pending and a write of one clears it, bit 2 is stored,
       bit 3 reads one after a receive overflow and a write of one clears it
     - *software expectation* for bits 0 and 1, *inferred* for bit 3,
       *unknown* for bit 2
   * - ``0x50``, ``0x54``
     - next and current receive descriptor
     - stored; ``0x54`` follows the descriptor last filled
     - *software expectation*; the following is an *approximation*

Writing bit 22 of ``+0x34`` starts the transmit channel at the descriptor
``+0x10`` holds (*software expectation*). The channel reads descriptors,
gathering their buffers into one frame, until it reaches one with end of
packet set, which ends the frame (*software expectation*: NetBSD sets the flag
on the last descriptor of each frame, :src:`netbsd
sys/arch/sgimips/hpc/if_sq.c`). It hands the frame to the chip, sets
``+0x20`` to the descriptor it is on, ``+0x24`` to the first descriptor of
each frame as the frame starts, and loads ``+0x10`` with each descriptor's next
pointer as it finishes. The channel stops after a descriptor that has the
end-of-chain flag, sampled when the descriptor finishes, so ``+0x10`` ends as
that descriptor's next pointer, and bit 22 reads zero (*inferred*). The model
runs the whole chain inside the write that starts it (*software expectation*:
the driver reads bit 22 once after posting and does nothing more if it is set,
and starts the channel itself if it is clear, so the channel never restarts on
its own).

The channel never writes a transmit descriptor. The driver sets bit 30 when it
posts a frame and clears it itself when it reclaims, and its reclaim walks from
the oldest descriptor: a head with bit 30 clear makes it write ``+0x34`` as zero
and free nothing. A model that cleared bit 30 or 31 of a descriptor it had
sent would leave the IRIX driver with no free descriptors after 253 frames and
no way to transmit again; the NetBSD driver likewise reclaims up to ``+0x10``
and does not expect sent descriptors to be marked (*software expectation*,
:src:`ip20-prom-4.0.5` ``0xbfc11044`` and ``0xbfc112e8`` and the IRIX 5.3, 6.2
and 6.5 Ethernet driver object, as read in chips commit ``0f1636bc``,
``platforms/ip20/ethernet.md``, and the corrected ``devices/hpc1``; the
hardware rules are *inferred*). A chain that ends inside a frame sends nothing
and stops the channel, and a frame longer than 4096 bytes does the same
(*approximation*). Nothing in the sources has the channel look at bit 30, so
a ring of end-of-chain-free descriptors would send for ever. The notes name
no limit, so the model stops the channel, with a guest error in the log, when
a frame takes more than 32 descriptors, and after 256 frames from one start;
writing bit 22 again starts a fresh count (*approximation*).
A descriptor that ends a frame of no bytes sends nothing and the channel goes
on to the next one (*approximation*: the notes do not say what the hardware
does with an empty frame). The model counts these frames against the limit
above.

A frame the receive channel drops, because the channel is stopped or the
descriptor's count is too small for the frame and its three extra bytes, sets
the overflow flag in the control register and leaves the ring where it is;
the first 16 drops of each of the two kinds are logged as guest errors. The notes name no rule
for a frame larger than the count of the descriptor it meets: the model
drops it and does not spill into the next descriptor (*approximation*).

Writing bit 14 of ``+0x38`` starts the receive channel at the descriptor
``+0x50`` holds (*software expectation*). A frame the chip passes goes into
the current descriptor's buffer as two zero bytes, the frame without its check
sequence and one byte of the chip's receive status
(*software expectation*: three readings of the drivers agree, and the PROM's
count of ``0x5ed`` is 2 + 1514 + 1; the value of the two leading bytes is
*unknown* and the model writes zero, an *approximation*). The channel leaves the unused
count in the low 13 bits of word 0 and clears bits 31 and 30, which IRIX, the
PROM and NetBSD each poll for completion (*software expectation* for the
polling, *approximation* for clearing both: the hardware's
rule is *unknown*). It moves ``+0x50`` to the descriptor's
next pointer and stops after a descriptor with the end-of-chain flag. A frame
that does not fit the count, or that arrives while the channel is stopped,
is dropped and sets the overflow bit in ``+0x3c`` (*inferred*: IRIX reads bit
3 in its interrupt path and writes ``0xc`` to clear it, *software
expectation*).

An interrupt is pending after a frame the chip raises its interrupt output
for, and after a descriptor with bit 15 set is used. The model raises
INT2's local source 3 while one is pending (*software expectation*, :doc:`int2`;
the two causes are an *approximation*, because the HPC1's rule is *unknown*).
Writing one to bit 1 of ``+0x3c`` clears it, and so does a reset (*software
expectation*).

A reset through ``+0x3c`` bit 0 stops both channels, clears the pending
interrupt, the overflow flag and the copied statuses, and keeps the pointer
registers (*inferred*). The model's channels run to the end of a chain in the
instant of the write or the frame's arrival (*approximation*).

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
ready status, one when the programming is done. A start bit clears it
(:src:`fairchild-fm93cs56-rev-c1 p. 8`, *established* for that part; that
the Indigo's part does the same is *inferred*). The sheet is silent on
whether chip select going low also clears it, so the model keeps it through
any number of chip select cycles until a start bit (*approximation*). The
PROM raises chip select, clocks one zero bit and polls the output up to 200
times, 100 microseconds apart, so a zero clock must not end the status
(*software expectation*). The model programs at once, so the
output is ready as soon as chip select rises, whatever the part's
programming time, which is *unknown* (*approximation*). With nothing
programmed, or after a start bit, it reads zero. With chip select low the
output reads zero (*approximation*: the part's output is high impedance).

With the protect pin high, a read (``0xc000``) returns the protect register:
a zero dummy bit, then eight bits, MSB first (:src:`fairchild-fm93cs56-rev-c1
p. 7`, *established* for that part). Only the low seven bits are valid on the
FM93CS56 (same page, *established*); what the top bit reads is *unknown*. The
PROM takes eight bits and writes the Ethernet address only if they are all
ones (*software expectation*), so the model's register holds ones in all
eight, the top bit included (*approximation*: the part's power-up value is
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
lost when QEMU exits, unless the machine binds a store that keeps them
(:ref:`sgi-ip20-nvram`) (*approximation*). A blank part fails the PROM's NVRAM
checksum, so the PROM reinitialises the NVRAM and writes it back
(*software expectation*); the stock PROM does so on the model. The PROM takes
a store as valid when byte 0 equals the checksum and byte 1 is 6. The
checksum starts at ``0xa5`` and takes the low byte of word 0, then the high
byte XOR the low byte of words 1 to 127, rotating the 8-bit value left by one
after each word; word 0 ``0xa306`` with every other word zero is valid
(*software expectation*). The notes leave open whether the byte-order flip at start-up, which XORs
``0x8400`` into word 0, is undone later, which the model cannot show
(*unknown*).

The R3000 board's PROM uses 64 of the words with another layout: byte 1 holds
the state the PROM stores, byte 49 the checksum (:ref:`sgi-ip12-eaddr`), and
the station address bytes 122 to 127 where the R4000 board has 250 to 255
(*software expectation*). The machine seeds the address through two accessors
for single words and does the board's checksum itself; the device knows no
layout.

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

.. _sgi-hpc1-lines:

Output lines
============

The device's sysbus outputs, in order, are the model's own numbering and not
the board's wiring: 0 holds the SCSI chip in reset, 1 is high while the SCSI
channel runs, 2 holds the Ethernet chip in reset, 3 is high while the Ethernet
transmit channel runs, 4 is the Ethernet channel's interrupt, which the
machine connects to INT2 local 0 bit 3 (*software expectation*), and 5 is the
DSP interrupt, connected to INT2 local 1 bit 4 (*software expectation*). The SCSI
chip's interrupt does not pass through the HPC1. Lines 6 to 8 serve the DSP
core, and 9 is pulsed by a store to a register the pre-1.5 variant lacks.

.. _sgi-hpc1-migration:

Reset and migration
===================

Reset clears the endian word, the buffer pointer, the Ethernet channels, the
auxiliary byte and the EEPROM's serial state and write enable, and keeps the
EEPROM words. Migration carries all of them, including a cycle in progress and
a pending Ethernet interrupt, in version 1 of the device's state. The
``present`` and ``board-rev`` properties are configuration and are not
migrated.

The machine can make the EEPROM persistent (:ref:`sgi-ip20-nvram`): it loads
the 256 bytes of its store into the part, byte ``2n`` being the high byte of
word ``n``, and gives the device a hook that is called for every word that
changes, whether the guest programmed it, write-all rewrote it or the machine
seeded the station address. The hook writes the two bytes to the file at
once; the device itself never touches a file. After a migration the device
calls the hook for every word so that the file agrees with the part.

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

.. _sgi-hpc1-dsp:

DSP interface and memory
========================

The Indigo's audio is a Motorola DSP56001 with 32 K words of static memory,
both behind the HPC1 (*software expectation*: the PROM loads a DSP program of
that family into the memory and starts it). The HPC1 holds the DSP's reset
and run control, a DMA engine, a pair of handshake words and an interrupt
block, and decodes the memory as a window of the CPU's address space. The
audio gate array behind the DSP has no address on this bus (:doc:`hal1`). The
model keeps the registers and the memory. It runs no DSP unless the audio
block's ``dsp-core`` property is on (:ref:`sgi-hal1-model`), and this section
describes it with the property off.

The memory is 32768 words of 24 bits, one to a 32-bit slot, word *n* at
``+0x60000 + 4n``, physical ``0x1fbe0000``. The PROM stores to it at
``0xbfbe0000`` and above, and the diagnostic's memory test writes and reads all
32768 words at four-byte spacing and compares 24 bits (*software expectation*,
:src:`ip20-prom-4.0.5` address ``0xbfc01f5c`` and :src:`ip20-diagnostics-5.2`
address ``0x8851e12c``). The model keeps the low 24 bits of each word. The top
byte of a slot reads zero and a write to it is dropped (*approximation*: no
reader uses the byte), and a narrower access reaches its lane of the slot.
Words 0 to 3 are the PROM's communication area, the program text starts at
word ``0x2000`` and the second halves of the PROM's 80 table pairs sit
``0x4000`` words above the first (*software expectation*,
:src:`ip20-prom-4.0.5` address ``0xbfc43360``). How the DSP's own address
spaces map onto the words is on the HAL1 page (:ref:`sgi-hal1-dsp`). With the
DSP core off the model gives no word a meaning beyond the probe below.
Reset empties the memory (*approximation*: the contents at power-on are
*unknown*).

The registers are 32-bit slots, listed with what the model keeps:

.. list-table::
   :header-rows: 1

   * - Offset
     - Name
     - Model
     - Rating
   * - ``0x180``
     - DMA word count
     - stored, 32 bits; the diagnostic writes ``0x30``
     - *inferred*
   * - ``0x184``, ``0x188``
     - DMA memory address, low and high 16 bits
     - stored, 16 bits each; the diagnostic writes ``(address >> 16) & 0xfff``
       to the second
     - *inferred*
   * - ``0x18c``
     - DMA address on the DSP side
     - stored, 16 bits; the diagnostic writes ``0xc030`` for a count of
       ``0x30``
     - *inferred*
   * - ``0x190``
     - DMA control: bit 0 go, bit 1 direction, bit 2 folded
     - bits 2 and 1 stored; a store with bit 0 set is logged and the bit
       reads zero
     - *inferred*
   * - ``0x194``
     - a free-running 24-bit counter
     - placeholder, reads zero; counts on the pre-1.5 variant
       (:ref:`sgi-hpc1-counter`)
     - *inferred*
   * - ``0x198``
     - handshake word the DSP writes for the host
     - reads zero until an IRIX release sets it to ``0xffff``; a store is
       refused and logged
     - *inferred*
   * - ``0x19c``
     - handshake word the host writes for the DSP
     - stored, 16 bits
     - *inferred*
   * - ``0x1a0``
     - interrupt status: bit 0 end of DMA, bit 1 handshake word written, bit
       2 handshake word read
     - reads zero until an IRIX release sets bit 1; a store clears the bits
       it stores as zero and keeps the others (*approximation*)
     - *inferred*
   * - ``0x1a4``
     - interrupt enables
     - stored, bits 2 to 0, and not consulted
     - *inferred*
   * - ``0x1b0``
     - miscellaneous control: bit 0 holds the DSP in reset, bit 3 selects the
       32 K memory
     - stored, bits 6 to 0; the store that clears bit 0 releases the DSP
     - *inferred*
   * - ``0x1b4``
     - DMA burst control
     - stored, 32 bits
     - *inferred*

The diagnostic runs the handshake and the DMA as the host sees them: it stores
a 16-bit value to ``+0x19c``, waits for status bit 2, and reads back the
complement of the value from ``+0x198`` after status bit 1, in two rounds of
16 values, then a zero that it expects to be answered with 33; it starts a
transfer of 48 words in each direction with ``+0x190`` at 1 and 3 and waits for
status bit 0 (*software expectation*, :src:`ip20-diagnostics-5.2` addresses
``0x8851f7e4``, ``0x8851f588`` and ``0x8851f684``). What answers on the DSP
side is a DSP program the model does not run. The model never sets a status
bit, never writes ``+0x198`` and never moves DMA data (*approximation*), apart
from the one reply to an IRIX release described below. The diagnostic's DSP
tests therefore time out and report failure where a real board passes;
nothing here pretends to succeed. The widths of the stored registers
come from the notes' register file, which grades them *inferred*; the stores
above are the model's choice where the notes give none (*approximation*). The
reset value of every register is *unknown* and the model resets each to zero
(*approximation*).

The PROM's audio probe runs the DSP program for 50 microseconds. It stores 9
to ``+0x1b0`` at start-up, then for each probe stores 1, loads the program
into the memory, sets word 0 to all ones, word 2 to the ``volume`` variable
and word 3 to the tune number, stores 8, waits 50 microseconds, and reports
audio present when word 0 reads 1 or 2 in its low 24 bits and bit 7 of word 1
is clear (*software expectation*, :src:`ip20-prom-4.0.5` addresses
``0xbfc0089c``, ``0xbfc01f5c`` and ``0xbfc01f78``). The DSP program does the
rest: it reads the audio gate array's revision, leaves it in word 1, sets word
0 to 1, and ends with word 0 at 2 at once when word 2 is zero or after
playing the tune otherwise (*software expectation*, the notes' reading of the
PROM's program table). The PROM adds an audio controller to its configuration
tree, with the revision byte as its key, only when the probe succeeds, and
the IRIX kernel then prints "Iris Audio Processor: revision N" and no "VME
bus" line, and without it the reverse (*software expectation*, the notes'
reading of the 5.3 and 6.5 IP20 kernels). Every published hinv of an R4000 or
R4400 Indigo that lists audio shows revision 10 (*observed*, per the audio notes cited above); an R3000
Indigo's shows 3 (*observed*, :src:`usenet-376577a2`).

On the ``indigo`` machine with ``-cpu R4000`` without the audio block's DSP
core, the model stands in for that program. When a store takes bit 0 of
``+0x1b0`` from set to clear it writes word 1 as 10 and word 0 as 1, or 2 when
word 2 is zero, before the store completes (*approximation*: the 50 microsecond
wait is therefore always met, a volume that is not zero never reaches 2 because
no tune plays, and a store that clears bit 0 when it was already clear does
nothing). The value 10 is the revision of the published R4000 boards
(*observed*), and nothing says it is the revision of the part the PROM's DSP
program would read. The ``indigo`` machine with ``-cpu R3000A`` always runs the
DSP core (:ref:`sgi-ip12-audio`), so it never uses this answer.

The IRIX 5.3 and 6.5 audio drivers, when the PROM found audio, release the DSP
in the same way but wait for it. A boot script runs a loader in the foreground
before the login prompt. The loader writes about 6400 words of DSP program into
the memory and asks the driver to run it. The driver stores 9 to ``+0x1b0``,
waits 50 microseconds, writes six words of ring addresses and sizes into the
memory's first words, stores 8, and sleeps with no timeout and no way for a
signal to wake it until the DSP interrupts with a value of 30 or more in
``+0x198``. The interrupt handler reads ``+0x198``, stores ``0xfffffffd`` to
``+0x1a0`` and wakes the sleeper. The driver stores zero to ``+0x1a0`` and
``+0x1a4`` once at start-up and nothing else in ``+0x180`` to ``+0x1b4``
(*software expectation*, the notes' reading of the 5.3 and 6.5 IP20 audio
driver objects). The DSP program's first act is to store ``0xffff`` to its
side of ``+0x198`` (*inferred*, the notes' decoding of the microcode). The
interrupt is the DSP line, INT2 local 1 bit 4 (:ref:`sgi-int2-lines`). The
``indigo`` machine with ``-cpu R3000A`` connects the line there too, by the same vector
(*software expectation* for that board, :ref:`sgi-ip12-audio`).

Without the DSP core the model gives that one reply and no other. When a store takes bit 0 of
``+0x1b0`` from set to clear and SRAM word 0 does not hold all ones, which is
what the PROM stores there and a ring address is not, ``+0x198`` becomes
``0xffff``, status bit 1 sets and the interrupt line follows the bit until
software clears it (*approximation*: a synthetic alive reply). The command
ring the driver builds is never read or answered, so an audio application
that sets a parameter blocks as the driver would without a DSP, and the model
plays no sound. The test on word 0 tells the two callers apart by what each
leaves there, not by anything the hardware does (*approximation*), so a
release with word 0 left at zero counts as IRIX's. The enable register's
polarity is *unknown* and the line ignores it. Without the reply the boot of
an installed IRIX 5.3 disk stalls at that wait from its second start, since
the loader runs only once the audio device nodes exist. What IRIX needs from
the DSP beyond that reply, including the microcode's later behaviour, is
*unknown*.

.. _sgi-hpc1-dsp-side:

The DSP's own view
------------------

With the audio block's ``dsp-core`` property on, the controller does none of
the stand-in work above: it writes no revision or state word and sets no
handshake word, status bit or interrupt at a release. It drives a line that is
high while bit 0 of ``+0x1b0`` is set, which holds the audio block's DSP in
reset, and the DSP core reads and writes the memory's words itself. The DSP
reaches the registers at its Y addresses ``0xffe0`` to ``0xffed``, register
*n* at ``0xffe0 + n``, so the host's ``+0x180 + 4n`` (*software expectation*,
the notes' reading of the microcode and both diagnostics, chips
``platforms/ip20/audio-microcode.md`` at ``0648a374``; the DSP's address is
an Y address of its external I/O). A store keeps the low 24 bits (the memory's
word width), and a register keeps only its own width as the table above says.

- **DMA.** A store of the control register (``0xffe4``) with bit 0 set moves
  the words at once and sets the end-of-DMA bit in both status registers.
  Direction 0 reads the guest's memory and 1 writes it. The memory address is
  a byte address of 28 bits: bits 15 to 0 from ``0xffe1`` (the DSP stores a
  24-bit value, and the bits above 15 are ignored) and bits 27 to 16 from
  ``0xffe2`` (bits above 11 ignored). The count in ``0xffe0`` is in DSP
  words, up to 16 bits, and the DSP side starts at the Y address in
  ``0xffe3``, which is word ``address - 0x8000`` of the memory, one word per
  step (*software expectation*, the same notes, for the registers and their
  units; the control values 1 and 3 for both directions are a *software
  expectation* too). Each word is one 32-bit word of the guest's memory in the
  byte order the endian register's DSP bit selects, and the top byte is
  dropped on the way in. On the way out it is zero, or the sign of bit 23
  when the miscellaneous register's bits 6 to 4 are ``4`` (the value
  ``0x48`` the microcode stores before its sample-ring moves; *software
  expectation*). Other values of those bits are stored and have no effect
  (*unknown*). A transfer whose memory cannot be reached moves nothing and is
  logged, and the end-of-DMA bits are set all the same (*approximation*: what
  the chip does after a failed transfer is *unknown*). A DSP address
  that runs past the 32768 words wraps to the start of the memory, logged once
  (*approximation*: what the chip does there is *unknown*). The folded mode, bit 2, is refused and logged, since no held
  program uses it and its packing is *unknown*. The transfer completes in
  zero time (*approximation*: the engine's speed and the burst register at
  ``0xffed`` are *unknown*), so the DSP finds the end-of-DMA bit set at its
  next read.
- **The DSP's status register** (``0xffe8``) has its own bit numbers: bit 0
  end of DMA, bit 5 the host read the handshake transmit word, bit 6 the host
  wrote the handshake receive word, bit 7 a software yield. A store keeps the
  bits it stores as ones and clears the rest (write-zero-to-clear; every
  program stores the complement of the bit it clears; *software
  expectation*). The mask register (``0xffe9``) enables bits, 1 enabling
  (*software expectation*, the diagnostic's and the microcode's stores). The DSP's
  interrupt request, its IRQA input, is any enabled bit. The model stores
  ``0xffea`` and ignores it (*unknown*: the microcode sets bits 0, 5 and 6
  and, later, 7 to 9, and clears bits 8 and 9, which nothing sets here). A
  store to ``0xffeb`` that changes its bit 7 sets bit 7 of the status
  register, the microcode's software yield (*inferred*, one program); the
  other bits are stored and have no effect (*unknown*).
- **The handshake words.** A store of ``0xffe6`` sets the host's status bit 1
  and a read of ``0xffe7`` sets its bit 2; a host read of ``+0x198`` sets the
  DSP's bit 5 and a host store to ``+0x19c`` its bit 6 (*software
  expectation*). The host's interrupt line is any of its three status bits
  enabled by ``+0x1a4``, with 1 enabling (*software expectation* for the sense,
  the drivers' store of 6; with the core off the line ignores the enables, as
  above).
- **The miscellaneous register** (``0xffec``) is the host's ``+0x1b0``: the
  DSP can change bits 6 to 1 and never bit 0, which holds it in reset.
  Bit 1 of that register, which forces IRQA, and bit 2, its polarity, are
  stored and have no effect (*unknown*: no held program sets bit 1, and the
  model asserts IRQA when it is asserted, whatever the polarity).
- **The counter** at ``0xffe5`` is not the controller's: the audio block
  reads it as a 24-bit count of virtual time at 25 MHz (*approximation*: the
  notes' basis is a comment calling it the GIO clock, and no rate is held).

The registers' reset values stay *unknown* and read zero.

.. _sgi-hpc1-model-limits:

Model limits
============

- The Ethernet and SCSI channels move data. The parallel channel is a
  placeholder. The DSP interface keeps its registers and the DSP memory its
  words. Without the audio block's DSP core, which only the R4000 board can
  run without, no DSP runs: no handshake or DMA completes, and the PROM's probe
  and IRIX's wait for the DSP are answered by the model alone
  (:ref:`sgi-hpc1-dsp`); with it, the DSP's handshake and DMA work
  (:ref:`sgi-hpc1-dsp-side`). The
  Ethernet registers that nothing writes (the count, buffer and FIFO
  registers) are placeholders too.
- The chips behind the window other than the SCSI chip, the serial
  controllers, the real-time clock and the Ethernet chip are placeholders: the
  headphone converters. On the ``indigo`` machine the stock PROM's
  first accesses to them are at ``+0xd33``, ``+0xd37``, ``+0x5f`` and
  ``+0x5b``.
- The stock PROM reads the EEPROM and writes it back on the model, but has
  not reached the board revision word, which the qtest alone checks.
- Everything the notes grade *unknown* stays a placeholder or a refusal: the
  reset values, the Ethernet registers nothing writes, the SCSI and parallel
  registers no code touches, the DSP interface's reset values and the
  counter's reset value, the width of the parallel pointer above bit 27, the protect register and the descriptor
  completion flags.
- The R3000 board's controller is modelled only as far as its absent endian
  register and its counter; an HPC1.5 is not modelled.

Tests
=====

``tests/qtest/sgi-hpc1-test.c`` starts the ``indigo`` machine on a stand-in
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
read instruction, and a store file bound as ``nvram0``: its contents read in,
programmed and write-all words persisted, a reset, the address rules and a
migration. ``tests/qtest/sgi-wd33c93-test.c`` drives the SCSI
channel's registers and descriptor chains. ``tests/qtest/seeq8003-test.c``
drives the Ethernet channels (:ref:`seeq8003-tests`).
``tests/qtest/sgi-hpc1-dsp-test.c`` checks, on the R4000 board, the DSP memory's
24-bit words, every word of it and its byte lanes, the probe's response to the
release for a zero and a non-zero volume and to the stores that are no
release, IRIX's alive reply with its status bit, handshake word and interrupt
line, their clearing, the stored registers and their widths, the logged
refusals, reset and a migration.
``tests/qtest/sgi-indigo-r4000-test.c`` checks the machine's other
placeholders. ``tests/qtest/sgi-indigo-r3000-test.c`` checks that a byte store
to ``+0xc3`` of the R3000 board's part raises INT5 and keeps nothing, and that
its counter follows stepped virtual time and wraps at 24 bits, and at 25 MHz
with two Entry boards.
``tests/qtest/sgi-hal1-test.c`` runs hand-written DSP programs
against the DSP's own view of the interface (:ref:`sgi-hpc1-dsp-side`): a DMA in
and out in both byte orders with the ignored address bits and the sign
extension, and the handshake words, the status bits each side sets and
clears, the interrupt line and the reset bit the DSP cannot set.
