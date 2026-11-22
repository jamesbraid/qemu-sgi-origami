.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-visws-cobalt:

===================
Cobalt: system chip
===================

Used in :ref:`sgi-visws-board`: the SGI Visual Workstation 320 and 540.

.. seealso::

   Platform page: :ref:`sgi-visws-board`. I/O side: :ref:`sgi-visws-lithium`.

Cobalt is the system chip of the Visual Workstation 320 and 540. It sits
between the Pentium II or III front-side bus, main memory and the Lithium
I/O chip, and it holds the machine's interrupt controller and system timer.
The 3D rendering engine is part of the same chip, and the Arsenic display
back end is a separate chip beside it. Both belong to a later page. This
page covers the processor block, the interrupt controller, the memory
controller and the address-space fact that graphics memory is ordinary RAM.

SGI never released a Cobalt specification. Every register below comes from
software that drives it, so the ratings are mostly *software expectation*.
Statements about "the model" set what the device model implements. Where
the model differs from a source, both values are given and the model's is an
*approximation*.

Sources
=======

- The chips repository (``github.com/jamesbraid/chips``) at commit
  ``be15d5ab7d82``: ``devices/cobalt/README.md``,
  ``devices/cobalt/registers.md``, ``software/visws/firmware.md``,
  ``software/visws/boot-path.md``, ``software/visws/nt-hal.md``,
  ``software/visws/emulator-requirements.md``,
  ``platforms/visws/README.md`` and ``platforms/visws/interrupts.md``. They
  record what SGI's Linux platform code for the
  machine (kernels 2.2 to 3.14, called "Linux" below), SGI's Windows NT 4.0
  hardware abstraction layer revision 1.3 (the "HAL") and the system
  firmware (the "PROM") do to this chip. The HAL page and the interrupt page
  have not had independent review, so every fact that rests only on them is
  marked "HAL, unreviewed". The reading of PROM 1.1005
  from reset to the loader hand-off has not had review either, and a fact
  that rests only on it is marked "PROM 1.1005, unreviewed".
- The cobalt repository (``github.com/jamesbraid/cobalt``) at commit
  ``0a5383c99fa8``, ``devices/cobalt-graphics/README.md`` and
  ``devices/cobalt-graphics/board-data.md``: the graphics windows, the memory reservation, and the
  hardware export of one running 320 (the "registry export", below).
- *Silicon Graphics 320 Visual Workstation Owner's Guide*, 007-3701-001,
  and *540 Owner's Guide*, 007-3882-001: configurations.

PROM 1.1005 is the reference firmware release for the model. Its flash image
has SHA-256
``9367dc0b496b78283acee7201405c7871f2ec24e957917f6affbbc927a1b2ec3``. PROM
1.0006, whose flash image has SHA-256
``e33af79a9111568e1e4b8f31d4810c46cd38408fa04f54426d2c34eff288d69d``, was
read first and compared with it. Where this page says "the PROM" the two agree
at the hardware interface, and a difference is named. The registry export is
from a 320 that ran PROM 1.1005. The unreviewed reading is why every
PROM-derived row below carries a mark.

Identity
========

The Linux kernel's own platform notes say Cobalt interfaces one to four
IA-32 processors, the memory system and the I/O system in Lithium, and
contains the 3D engine, which renders into main memory (*software
expectation*). The published 320 datasheet states a 100 MHz SDRAM array 256
bits wide with ECC (*established*, as recorded in the cobalt repository).

The registry export of one 320 reports "Cobalt: a4" in the revision text
the firmware hands to Windows (*observed*). The processor block's revision
register at ``+0x08`` is read by Linux, which prints it, by the HAL, which
tests it against ``0xa0`` and ``0xa8``, and by the PROM, which reads its bank
registers at a different offset for those two values (*software
expectation*, PROM 1.1005, unreviewed). That the register reads
``0xa4`` on that machine is *inferred* from the firmware's text and the
graphics driver's use of the high nibble. The two reduced revisions
``0xa0`` and ``0xa8`` have no ECC, no memory error reporting and no cache
operation invalidate, and move the clock and NMI interrupts (*software
expectation*, HAL, unreviewed). Which products carried them is *unknown*.
The model reads revision ``0xa4`` and implements no reduced revision
(*approximation*).

Address windows
===============

.. list-table::
   :header-rows: 1
   :widths: 18 14 40 28

   * - Physical address
     - Size
     - What
     - Rating
   * - ``0xc2000000``
     - not known
     - Processor block: revision, control, status, timer
     - *software expectation*
   * - ``0xc4000000``
     - 4 KiB at least
     - Interrupt controller
     - *software expectation*
   * - ``0xc6000000``
     - not known
     - Memory controller
     - *software expectation*, HAL, unreviewed
   * - ``0xc8000000``
     - ``0x19000``
     - Rendering engine window (later page)
     - *inferred*
   * - ``0xca000000``
     - 4 bytes
     - Display retrace register (later page)
     - *inferred*
   * - ``0xd0000000``
     - 16 MiB
     - Display back end (later page)
     - *software expectation*

Linux maps each of the first two with one fixed page. The extent of each
block is *unknown*; the interrupt controller's identification register at
``+0xffc`` puts its end above 4 KiB. All
registers are 32 bits wide, and no software read uses a narrower access
(*software expectation*). The model decodes each block as 4 KiB and answers
32-bit accesses only (*approximation*): the other access widths are
*unknown*, and the model logs them as unimplemented and returns zero.

Processor block
===============

Offsets are from ``0xc2000000``. Reset values of every register are
*unknown*: no source reads them before software has written them, and a
read after firmware start-up is not a reset value.

.. list-table::
   :header-rows: 1
   :widths: 10 8 8 46 28

   * - Offset
     - Width
     - Access
     - Meaning
     - Rating
   * - ``0x08``
     - 32
     - read
     - Revision. Linux prints it. The Linux 2.4 interrupt path also reads
       it after a driver acknowledges a device, to flush posted writes. No
       Windows driver reads it after a handler.
     - *software expectation*
   * - ``0x10``
     - 32
     - read, write
     - Control. Bit 0 enables ECC checking, together with bit 0 of the
       first memory controller register. Bit 1 is a page policy the HAL
       sets for its ``CLOSE`` option. Bit 2 runs the timer. Bit 3 masks the
       timer interrupt (0 lets it through). The HAL clears bit 0 and sets
       bit 3 at start-up.
     - *software expectation*; bit 1 and bit 0 HAL, unreviewed
   * - ``0x18``
     - 32
     - write
     - Bit 0 resets the machine on early boards: the 320 below board
       revision 12 and the 540 revision 0 (see :ref:`sgi-visws-reset`). The
       PROM also sets bit 0 when the marker in its CMOS is absent, and
       the machine does not reset on the board it was read on. What that
       write does there is not known.
     - *software expectation*, HAL, unreviewed; PROM 1.1005, unreviewed
   * - ``0x20``
     - 32
     - read, write
     - Status. Bit 1 is the timer interrupt pending bit: a read of 1 means
       pending, and writing 0 to it clears it (the HAL writes
       ``0xfffffffd`` in every tick). Bit 0 is a cache operation interrupt
       that the HAL treats as unexpected.
     - *software expectation*; bit 0 HAL, unreviewed
   * - ``0x30``
     - 32
     - read, write
     - Timer reload value. Linux writes 100,000,000 divided by the tick
       rate. The HAL writes ``0xffffffff`` to measure the clock.
     - *software expectation*
   * - ``0x38``
     - 32
     - read
     - Timer current value, counting down.
     - *software expectation*, HAL, unreviewed

The model stores the value written to ``0x18`` and does not reset on bit 0
(*approximation*), because it provides only the newest board generation,
which the HAL resets through port ``0xcf9``.

Timer
-----

Linux loads the reload value, sets the run bit, then clears the mask bit,
and uses the timer as its tick. It takes the core clock to be 100 MHz
(*software expectation*). The HAL assumes no rate: in two passes it
waits for the real-time clock's update-in-progress flag to fall and rise,
starts the timer with ``0xffffffff``, waits for the same transition one
second later and reads how far the counter fell (*software expectation*,
HAL, unreviewed). The timer must therefore count
at its true rate against the emulated real-time clock. The model counts
down at exactly 100 MHz of guest time while the run bit is set
(*approximation*). The core clock rate itself is *unknown*.

That the counter reloads on reaching zero is *inferred*: Linux writes the
reload value once and takes periodic ticks. The model reloads and sets the
pending bit on each expiry (*approximation*). The timer interrupt is
interrupt controller line 28 (``0x1c``) (*software expectation*), which
the header also names the cache interrupt. A second source that shares
line 28 is *unknown*, and the model has none.

Whether the pending bit clears by itself is *unknown*. Linux 2.2, 2.4 and
the HAL write 0 to it in every tick. Linux 2.5 to 3.14 never touches it
(*software expectation*). The model clears the pending bit on a write of 0
to bit 1, and also when the interrupt controller delivers the timer's
vector to a processor (*approximation*). The second rule only keeps the
kernels that never write the register from taking an endless stream of
ticks. A real 2.6 boot that reads the status register in the tick handler
would settle what the hardware does. The model also holds the line low
while the timer mask bit is set (*approximation*).

The model never sets bit 0 of the status register: the source of the cache
operation interrupt is *unknown* (*approximation*). The model treats a
write of 1 to bit 1 as no change.

Interrupt controller
====================

Linux calls it the Cobalt APIC and installs it in place of an I/O APIC; it
skips I/O APIC detection altogether (*software expectation*). The
controller has 30 entries, line 0 to line 29. Offsets are from
``0xc4000000``.

Entry n is two 32-bit words: the low word at ``0x10 * n`` and the high word
at ``0x10 * n + 4`` (*software expectation*).

.. list-table::
   :header-rows: 1
   :widths: 14 56 30

   * - Low-word bits
     - Meaning
     - Rating
   * - 7:0
     - Vector delivered to the processor. Linux writes its irq number plus
       ``0x20``. The width is the I/O APIC layout's.
     - *software expectation*; width *inferred*
   * - 10:8
     - Delivery mode. The HAL's NMI entry writes ``0x400`` here (mode 4,
       NMI).
     - *inferred*, HAL, unreviewed
   * - 11
     - Destination mode, logical when set. The HAL writes ``0x8ff`` to its
       NMI entry: vector ``0xff`` and logical mode.
     - *inferred*, HAL, unreviewed
   * - 17
     - Not known. The HAL reads the entry back after writing it and gives
       up on the NMI entry, with an error, if this bit reads set.
     - *software expectation*, HAL, unreviewed
   * - 14
     - Remote interrupt request bit. The HAL reads it and clears it in its
       NMI path.
     - *software expectation*, HAL, unreviewed
   * - 15
     - Level triggered when 1. Linux and the HAL set it on every line they
       enable.
     - *software expectation*
   * - 16
     - Mask: 1 masks the line, 0 enables it.
     - *software expectation*

The high word is written zero beside every low word by Linux and never
read. By the I/O APIC layout it holds the destination in bits 31:24. The
HAL's NMI entry puts one bit per processor there, for logical delivery
(*software expectation*, HAL, unreviewed). The HAL starts by masking all 30
entries, writing ``0x10000`` to each low word. It writes every device entry
and the clock with destination 0, physical, so it never steers a line to
another processor, and its local APICs use the flat model with logical
identifier ``1 << processor number`` (*software expectation*, HAL,
unreviewed). That processor 0 is the boot processor is *inferred* from that
and from the HAL working on a machine with several processors. The model
delivers a line to the boot processor when the destination is 0, and
otherwise to the processor whose local APIC identifier, or logical
identifier when bit 11 is set, matches bits 31:24 (*approximation*). Which
processor receives a line when software writes another non-zero destination
is *unknown*. The HAL's timer interrupt arrives on one processor, which
re-sends the tick to the others itself (*software expectation*, HAL,
unreviewed), so the model delivers a line to one processor only.

The model keeps the vector, delivery mode, destination mode and mask bits
as written, reads bits 14 and 17 as 0, and treats every line as level
triggered whatever bit 15 says (*approximation*). Reset values of the
entries are *unknown*. The model resets every entry masked with vector 0
(*approximation*).

Identification register
-----------------------

The register at ``+0xffc`` holds the controller's identification and an
enable. Bit 8 enables the whole controller. Linux and the HAL set it with a
read-modify-write and Linux comments that the identification must not
change (*software expectation*). The HAL, when it reads bits 27:24 as
zero, writes 4 into them before it sets bit 8 (*software expectation*, HAL,
unreviewed), and the PROM writes 4 into the same field in its processor
start-up (*software expectation*, PROM 1.1005, unreviewed); what the field
means is *unknown*. The PROM reads and writes the register back as a whole
and holds what it wrote (*software expectation*, PROM 1.1005, unreviewed).
Where the identification field sits, what value it holds and whether the
controller starts enabled or disabled are all *unknown*. The boot log line that Linux prints for it on a real machine
would settle the first two. The model resets the register to 0, keeps
bit 8 and bits 27:24 as written and reads every other bit as 0
(*approximation*). Entries deliver only while bit 8 is set
(*approximation*).

Sequence
--------

Cobalt delivers to the processors' local APICs, whose base is
``0xfee00000``, and software acknowledges at the local APIC, not at Cobalt
(*software expectation*). How the interrupt travels to the local APIC is
*unknown*. The model sends a fixed-delivery interrupt with the entry's
vector (*approximation*). The sequence Linux 2.6 uses (*software
expectation*) is: to start a line, write
the low word with the level bit and vector, then the high word with 0; to
acknowledge, write the low word with only the mask bit, read it back, then
write the local APIC's end-of-interrupt register; to end, rewrite the low
word with level and vector. The HAL writes nothing to the controller on
delivery or at the end of an interrupt: it only writes the local APIC's
end-of-interrupt register, and when its last user disables a line it reads
the low word and writes it back with the mask bit set (*software
expectation*, HAL, unreviewed). A masked line whose source is still asserted
delivers again when unmasked. Whether Cobalt keeps an in-service state per
line, as an I/O APIC does with its remote interrupt request bit, is
*unknown*, because the mask-then-unmask order hides it. The model has no
in-service state: delivery follows the line level and the mask
(*approximation*).

The HAL does not use the local APIC's LINT0 input: it masks it
(*software expectation*, HAL, unreviewed), so no device interrupt reaches
a processor except through this controller (*inferred*).

Lines
-----

Linux and the HAL program every line they enable as level triggered
(*software expectation*). A Linux 2.2 comment says that on one board
generation the legacy devices must be level triggered and active low, as
Lithium requires, and the polarity elsewhere is *unknown*. The model asserts a
line while its source is asserted and has no polarity (*approximation*).
The bridge enable bits are in :ref:`sgi-visws-lithium`. The table lists each
line's source; the board generation the model wires follows the table.

.. list-table::
   :header-rows: 1
   :widths: 12 50 38

   * - Line
     - Source
     - Rating
   * - 0 to 4
     - Lithium bridge A, INTA of PCI device 0 to 4.
     - *software expectation*
   * - 5 to 7
     - Lithium bridge A, the shared lines for INTB, INTC and INTD. Linux
       names 5 and 6.
     - *software expectation*
   * - 2
     - Second IDE channel, on the 320 only. It shares the number with
       bridge A device 2.
     - *software expectation*
   * - 4
     - First IDE channel. 5 on the 320 board generation with raw board
       revision 6 to 11, and 1 on the oldest generation.
     - *software expectation*, HAL, unreviewed for the other values
   * - 7
     - PIIX4 USB function.
     - *software expectation*
   * - 8 to 12
     - Lithium bridge B, INTA of PCI device 0 to 4.
     - *software expectation*
   * - 12
     - The PIIX4's two cascaded 8259 interrupt controllers. Bridge B
       device 4 is the PIIX4, and its INTA is never wired, so the clash
       with INTA is harmless.
     - *software expectation*
   * - 13 to 15
     - Lithium bridge B, the shared lines. Linux uses none. The HAL routes
       them.
     - *software expectation*, HAL, unreviewed
   * - 16, 17
     - Video output 0 and 1.
     - *software expectation*
   * - 18, 19
     - Video input 0 and 1.
     - *software expectation*
   * - 22
     - Lithium audio engine. Linux requests it. The Windows audio driver
       connects no interrupt.
     - *software expectation*
   * - 24, 25
     - Display retrace and rendering engine (later page). Linux names them
       AS and RE and uses neither.
     - *software expectation*; the roles *inferred*
   * - 26, 27
     - Memory errors (two vectors). Which is which is *unknown*.
     - *software expectation*, HAL, unreviewed
   * - 28
     - Timer and the cache interrupt.
     - *software expectation*
   * - 29
     - NMI. No source asserts it in any code read.
     - *software expectation*

No source names lines 20, 21 and 23. Line numbers for the board
generation the model wires are the newest generation's: the 320 with raw
board revision 12 or more and every 540 except revision 0 (*approximation*).
The one 320 whose export was read reports board revision ``0x11``, the
newest generation (*observed*). The wiring of the older generations is not
modelled.

Linux 2.6 and the HAL disagree about the shared lines of bridge B.
Linux's table puts them on lines 4 to 9, the HAL's on lines 13 to 15. The
model follows the HAL (*approximation*). A boot of Linux 2.6 with a card in
a bridge B slot, or independent review of the HAL's interrupt tables, would
settle it.

Memory controller
=================

The memory controller block is at ``0xc6000000``. Linux touches nothing
in it, and the HAL and the PROM do (*software expectation*). Reset values
of every register are *unknown*: the PROM writes the bank registers before
anything reads them, and no source reads the others before writing them.

.. list-table::
   :header-rows: 1
   :widths: 10 8 8 46 28

   * - Offset
     - Width
     - Access
     - Meaning
     - Rating
   * - ``0x00``
     - 32
     - read, write
     - Bit 0 enables ECC checking, together with bit 0 of the processor
       block's control register. The PROM's self-test sets it before it
       fills a block of RAM with ones and flushes the caches, and clears it
       when its probe ends. The main module clears it before it sizes
       memory, and the HAL clears it at start-up.
     - *software expectation*, HAL, unreviewed; PROM 1.1005, unreviewed
   * - ``0x08``
     - 32
     - read
     - A period. The self-test takes half of it as a threshold.
     - *inferred*, PROM 1.1005, unreviewed
   * - ``0x10``
     - 32
     - read
     - A counter. The self-test waits between probe writes for it to fall to
       the threshold and rise through it again.
     - *inferred*, PROM 1.1005, unreviewed
   * - ``0x18``
     - 32
     - read, write
     - Error status. The HAL treats an error as non-fatal when bit 16 is
       set, or when bit 17 is set and the syndrome is zero, and as fatal
       otherwise. It clears the register by writing zero, and the
       self-test writes zero right after it sets the ECC bit.
     - *software expectation*, HAL, unreviewed; PROM 1.1005, unreviewed
   * - ``0x28``
     - 32
     - read
     - Error address. After a failed read-back the self-test reads it as a
       failing address.
     - *software expectation*, HAL, unreviewed
   * - ``0x30``
     - 32
     - read
     - Syndrome. The self-test reads it as a byte-lane mask.
     - *software expectation*, HAL, unreviewed
   * - ``0x48 + 8 * i`` or ``0x50 + 8 * i``, i from 0 to 15
     - 32
     - read, write
     - Bank registers. See below.
     - *software expectation*, PROM 1.1005, unreviewed

What the error status bits mean is *inferred* from the HAL's messages: an
invalid address on a read or write, a hard ECC error, a soft ECC error
with a syndrome, and multiple errors. A non-fatal error with a non-zero
syndrome sends the HAL to a routine that logs it and does not rewrite the
location, so the model must not depend on a write-back (*software
expectation*, HAL, unreviewed). The HAL enables the two
memory error interrupts on lines 26 and 27 unless the board is a reduced
revision. The model implements ``0x00`` and ``0x18`` as storage that software
can write, keeps ECC checking disabled in effect and never reports an
error (*approximation*): status, address and syndrome read 0 and neither
line asserts. Which accesses cause an error, what the syndrome encodes and
what ECC covers are *unknown*. The Cobalt specification, or a captured
error read against the HAL's memory error code, would settle them.

The model's ``0x08`` reads ``0x00100000`` and ``0x10`` counts down from it
at 100 MHz of guest time, reloading when it passes 0 (*approximation*). The
period, the counter's rate and its direction are *unknown*, and only the
self-test's use of them, a delay, is read.

Bank registers
--------------

The bank registers start at ``0xc6000048`` for revisions ``0xa0`` and
``0xa8`` and at ``0xc6000050`` for every other revision, at an 8-byte
stride (*software expectation*, PROM 1.1005, unreviewed; PROM 1.0006 reads
the same). The PROM's self-test probes the RAM and writes the sixteen
registers, and the main module reads them to size memory. There is no DIMM
EEPROM access in either image (*inferred* from the absence of any such
access in the code read). For each slot i from 0 to 15, with a slot spaced
128 MiB apart, the self-test writes four 32-byte patterns at
``i * 128 MiB + 64 MiB`` in 16 MiB steps and zero words to
``0x00fffffc``, waits on the counter between writes, and reads back
(*inferred*, from a listing, not a run). It stores 3, 2 or 0 in the bank
register, never 0 for slot 0; which probe outcome stores which value is
*unknown*. The main module decodes each register as follows: bit 2 set
marks the bank absent or bad; otherwise bit 0 set marks it populated, and
bit 1 then gives its size, 128 MiB when set and 32 MiB when clear. The total
memory is the sum (*software expectation*, PROM 1.1005, unreviewed).
PROM 1.1005 counts only 128 MiB banks, so a 32 MiB bank is not seen. A
memory test then marks good and bad pages.

The model presets register i to 3 when RAM covers ``i * 128 MiB`` and to 0
otherwise, and stores what software writes (*approximation*, because the
reset values are unknown and the PROM overwrites them). Its RAM is a
multiple of 128 MiB, from 128 MiB to 2 GiB. The guides give the 320 128 MiB to
1 GiB and the 540 128 MiB to 2 GiB (*established*). The model answers a
write and read-back at the probe addresses of every slot RAM covers, and an
address no RAM covers reads as all ones so that the probe finds the slot
empty (*approximation*). The model has no 32 MiB banks. The PROM's graphics memory allocation
fails below 64 MiB, and what follows that failure is *unknown* (*software
expectation*, PROM 1.1005, unreviewed). The PROM also needs
plain RAM at ``0`` to ``0xf60000``, ``0x110000`` to ``0x11ffff``,
``0x50000`` and ``0xc0080``, present before the probe runs (*software
expectation*, PROM 1.1005, unreviewed). What each other bit of a bank
register does, whether banks interleave and what an empty bank's register
reads are *unknown*. The Cobalt specification, or reading the probe's
outcome handling, would settle them.

Memory layout
-------------

Linux assumes RAM is contiguous from 0 to the size its loader passes, less
the graphics reservation (*software expectation*). The registry export of
the 320 with 512 MiB shows RAM at ``0x00000000`` to ``0x0fffffff`` and
``0x20000000`` to ``0x2fffffff`` with nothing between (*observed*). With the
probe's slot spacing that is slots 0 and 1 and slots 4 and 5. The guides give
the 320 two memory groups and the 540 four, each holding up to 512 MiB, which
is four slots. That group n starts at ``n * 512 MiB`` is *inferred* from
the one observation, the slot spacing and the group sizes. The model places
all RAM contiguously from 0 (*approximation*). That matches the inferred
hardware layout when the RAM is at most 512 MiB or a multiple of 512 MiB, and
differs from it for other sizes above 512 MiB. Which layout the PROM
expects, and the layout for any other memory configuration, are *unknown*.

Graphics memory
===============

Graphics memory is a part of main memory. There is no separate graphics
RAM, and the 3D engine and the display read and write main memory
(*software expectation*, Linux platform notes). It reaches software in two
ways:

- Linux reserves the top 8 MiB of RAM by default as the frame buffer. A boot
  parameter changes the size, which is trimmed to whole megabytes. The
  memory map Linux builds marks it reserved (*software expectation*).
- The Windows HAL takes the graphics memory from the firmware's memory
  descriptor list as one or more descriptors of a special type, up to 32,
  each a multiple of 4 MiB and 4 MiB aligned (*software expectation*, HAL,
  unreviewed).

The PROM chooses the reservation. It reads a setting that lists a total and
up to twelve sizes in 4 KiB pages, and without a usable setting it takes two
entries of 4 MiB and 8 MiB. It rounds every entry up to 4 MiB. It then carves
each entry in order out of RAM at or above 16 MiB, on a 4 MiB boundary, and
starts the search for the next piece at the next 32 MiB boundary, so the
reservation is scattered through low memory and is not at the top of RAM
(*software expectation*, PROM 1.1005, unreviewed; PROM 1.0006 read the same
way). The registry export lists nine reserved ranges of 4, 12, 12, 8, 4, 4,
4, 4 and 4 MiB, starting at multiples of 32 MiB (*observed*), which fits that
algorithm. That they are the graphics memory is *inferred* from their sizes
and their absence from anything else in the export. The setting's factory
default and what the control panel's profiles write are *unknown*.

The model backs the carve-out with the same RAM as the rest, decodes no
separate range and chooses no split (*approximation*). Whatever loads the
guest sets the reservation; with the PROM running, the PROM does.

Model limits
============

Each item below is an *approximation* or *unknown*, with what would settle
it.

.. list-table::
   :header-rows: 1
   :widths: 30 16 54

   * - Behaviour
     - Rating
     - What would settle it
   * - Reset values of every register
     - *unknown*
     - The Cobalt specification, or a capture of a real machine's registers
       straight after reset
   * - Block extents and access widths
     - *approximation*
     - The specification, or a PROM decode table
   * - Timer rate, reload, pending bit and clearing rules
     - *approximation*
     - A real 2.6 boot reading the status register in the tick handler,
       or the specification
   * - What the PROM's set of bit 0 of ``0x18`` does on the newest board
     - *unknown*
     - The specification, or a capture
   * - Cache operation interrupt, second source on line 28
     - *unknown*
     - The specification
   * - Interrupt controller destination, reset state, identification
       field, in-service state, polarity
     - *approximation*, *unknown*
     - The boot log line Linux prints on a real machine, a reviewed PROM
       reading
   * - What the 4 that the HAL and the PROM write to bits 27:24 of the
       identification register means
     - *unknown*
     - The specification, or a boot log from a real machine
   * - Bridge B shared line routing
     - *approximation*
     - A 2.6 boot on real hardware, or review of the HAL's tables
   * - Older board generation wiring, reduced revisions
     - *unknown*
     - Photographs or a capture from such a board
   * - ECC, error registers, memory error lines
     - *approximation*
     - The specification
   * - Bank register reset values, probe outcome values, banks of 32 MiB
     - *approximation*, *unknown*
     - Reading the probe's outcome handling, or the specification
   * - Counter pair at ``0x08`` and ``0x10``
     - *approximation*
     - The specification
   * - Contiguous RAM against the inferred groups at 512 MiB multiples
     - *approximation*
     - An export from another memory configuration
   * - Graphics memory split with no PROM
     - *approximation*
     - A Linux or NT boot that shows what the reservation must be
