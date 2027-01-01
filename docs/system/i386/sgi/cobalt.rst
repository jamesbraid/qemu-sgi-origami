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
back end is a separate chip beside it. The engine has its own page
(:ref:`sgi-visws-rendering-engine`), and so has the display back end
(:ref:`sgi-visws-arsenic`). This
page covers the processor block, the interrupt controller, the memory
controller and the address-space fact that graphics memory is ordinary RAM.

SGI never released a Cobalt specification. Every register below comes from
software that drives it, so most ratings are *software expectation*. The
rating words, the sources with their commits, the firmware images and the
meaning of "the model" are on the board page (:ref:`sgi-visws-sources`).

Sources
=======

In the chips repository this page draws on ``devices/cobalt/README.md``,
``devices/cobalt/registers.md``, ``software/firmware/visws/firmware.md``,
``software/firmware/visws/boot-path.md``, ``software/visws/nt-hal.md``,
``software/visws/emulator-requirements.md``,
``platforms/visws/README.md``, ``platforms/visws/interrupts.md`` and
``platforms/visws/boards-320-540.md``. In the cobalt repository it draws on
``devices/cobalt-graphics/README.md`` and
``devices/cobalt-graphics/board-data.md``: the graphics windows, the memory
reservation, and the hardware export of one running 320 (the "registry
export"). The owner's guides give the memory configurations.

Identity
========

The Linux kernel's own platform notes say Cobalt interfaces one to four
IA-32 processors, the memory system and the I/O system in Lithium, and
contains the 3D engine, which renders into main memory (*software
expectation*). Trade press gives a 100 MHz SDRAM array (*inferred*). SGI's
white paper on the 320 and 540 graphics subsystem (form J10043, 1999, as
recorded in the cobalt repository) states a 288-bit main memory bus with 32 ECC
bits (*established*, for the 320 and 540 alike). That the array holds 256 data
bits is the repository's subtraction, 288 less 32 (*inferred*).

The registry export of one 320 reports ``Cobalt:a4`` in the revision text
the firmware hands to Windows (*observed*). The processor block's revision
register at ``+0x08`` is read by Linux, which prints it, by the HAL, which
tests it against ``0xa0`` and ``0xa8``, and by the PROM, which reads its bank
registers at a different offset for those two values (*software
expectation*, PROM 1.1005). The PROM's self-test also accepts only a word
whose bits 31:8 are zero and whose bits 7:4 are ``0xa``, and no reader
constrains the low nibble, so ``0xa4`` is not excluded (*inferred*, from the
self-test's comparison). That the register reads ``0xa4`` on that machine is
*inferred* from the firmware's text and the graphics driver's use of the high
nibble. The two reduced revisions
``0xa0`` and ``0xa8`` have no ECC, no memory error reporting and no cache
operation invalidate, and move the clock and NMI interrupts (*software
expectation*, HAL). Which products carried them is *unknown*.
The PROM's "Cobalt-I/O Bus" self-test row also returns the revision word with
its low nibble cleared, XOR ``0xa0``, so a revision outside ``0xa0`` to
``0xaf`` is a soft failure: the main module prints "FAILED" and waits for Esc
(*software expectation*, PROM 1.1005, prom-console-path page, not yet
re-reviewed). The PROM also reads the register as a byte. The model reads
revision ``0xa4``, also as a byte or a half-word, and implements no reduced
revision (*approximation*).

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
     - *software expectation*, HAL
   * - ``0xc8000000``
     - ``0x19000``
     - Rendering engine window (:ref:`sgi-visws-rendering-engine`)
     - *inferred*
   * - ``0xca000000``
     - 4 bytes
     - Display retrace register (:ref:`sgi-visws-arsenic`)
     - *inferred*
   * - ``0xd0000000``
     - 16 MiB
     - Display back end (:ref:`sgi-visws-arsenic`)
     - *software expectation*

Linux maps each of the first two with one fixed page. The HAL and the PROM map
each of the three blocks as one page, and the highest offset any of them
uses is the interrupt controller's identification word at ``+0xffc``, so each
block decodes at least one 4 KiB page (*software expectation*, HAL and PROM
1.1005). Its upper extent is *unknown*. Every access the disassembly of the
HAL and the PROM shows is 32 bits wide. The earlier HAL reading also reports
one narrower access, a byte read of the high word of an interrupt controller
entry as a write-then-read ordering test, which the disassembly pass did not
re-check (*software expectation*, HAL). The model decodes each block as
4 KiB (*approximation*). It answers 32-bit accesses, and that one byte read,
which returns the matching byte of the high word. Byte reads of an entry's
low word, 16-bit and 64-bit accesses and byte writes are *unknown*, and the
model logs them as unimplemented and reads 0 (*approximation*).

Processor block
===============

Offsets are from ``0xc2000000``. No reset value of any register of the three
blocks is established: no shipped code tests a read against a power-on value,
and a read after firmware start-up is not a reset value. The model's reset
values are *approximation* choices, listed under "Model limits" with what
would settle each.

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
       sets for its page-close policy option. Bit 2 runs the timer. Bit 3 masks the
       timer interrupt (0 lets it through). The HAL clears bit 0 and sets
       bit 3 at start-up.
     - *software expectation*; bit 1 and bit 0 HAL
   * - ``0x18``
     - 32
     - read, write
     - Bit 0 resets the machine on early boards: the 320 below board
       revision 12 and the 540 revision 0 (see :ref:`sgi-visws-reset`). The
       PROM also sets bit 0 whenever CMOS bytes ``0x2e`` and ``0x2f`` lack
       ``0xa5``, which on its cold boot it then rewrites. Chips also says it
       zeroes both bytes afterwards on every boot, so whether the bit is set on
       a warm boot is unclear (*software expectation*, PROM 1.1005). The
       self-test also stores 3 here right after it stores ``0xbb`` in
       extended CMOS byte ``0x8c``, and stores 1 on a second path whose caller
       was not traced. What bit 1 does is unknown.
       The 320 whose export shows board revision ``0x11`` ran PROM 1.1005
       normally, so the write does not reset that board (*inferred*).
     - *software expectation*, HAL; PROM 1.1005
   * - ``0x20``
     - 32
     - read, write
     - Status. Bit 1 is the timer interrupt pending bit: a read of 1 means
       pending, and writing 0 to it clears it (the HAL reads the register,
       writes ``0xfffffffd`` and reads it again in every tick). Bit 0 is a
       cache operation interrupt that the HAL treats as unexpected.
     - *software expectation*; bit 0 HAL
   * - ``0x30``
     - 32
     - read, write
     - Timer count and reload value. Linux writes 100,000,000 divided by the
       tick rate before it starts the timer. The HAL writes ``0xffffffff``
       with the run bit already set, and reads ``0x38`` about one second
       later. For that to measure a second, a write while the timer runs must
       restart the count from the value written (*inferred*, the HAL's need
       is a *software expectation*).
     - *software expectation*
   * - ``0x38``
     - 32
     - read
     - Timer current value, counting down.
     - *software expectation*, HAL
   * - ``0x40``
     - 32
     - read, write
     - Cache operation request. The HAL waits for bit 16 to clear, writes the
       start address to ``0x48``, then writes the line count (32-byte lines,
       at most ``0xffff``) with ``0x10000`` set, and ``0x40000`` too to
       invalidate. Bit 16 reads clear when idle.
     - *software expectation*, HAL
   * - ``0x48``
     - 32
     - read, write
     - Cache operation start address.
     - *software expectation*, HAL
   * - ``0x50``
     - 32
     - read
     - Cache operation busy: after the last request the HAL polls bit 16 until
       it clears. It reads clear when idle.
     - *software expectation*, HAL

The model stores the written value of ``0x40`` and ``0x48``, reads
bit 16 of ``0x40`` and ``0x50`` as clear, and does nothing for a cache
operation (*approximation*). What an operation does is *unknown*. The HAL skips
these registers on revisions ``0xa0`` and ``0xa8``. The model stores the value
written to ``0x18``, reads it back and does not reset on any bit
(*approximation*), because it provides only the newest board
generation, which the HAL resets through port ``0xcf9``. The self-test also
has a "reset for BIST" path selected by extended CMOS byte ``0x8c``, which is
the byte it sets to ``0xbb`` just before it stores 3 here. Whether that store
resets the machine is *unknown*, and a model that does not reset takes that
path differently.

Timer
-----

- Linux loads the reload value, sets the run bit, then clears the mask
  bit, and takes the core clock to be 100 MHz (*software expectation*). The
  real rate is *unknown*.
- The HAL assumes no rate. In two passes it waits for the real-time
  clock's update-in-progress flag to fall and rise, writes ``0xffffffff`` to
  the count (in the second pass with the run bit already set), waits for the
  same transition one second later and reads how far the counter fell
  (*software expectation*, HAL). The timer must
  therefore count at its true rate against the emulated clock.
- That the counter reloads on reaching zero is *inferred*: Linux writes
  the reload value once and takes periodic ticks.
- The timer interrupt is line 28 (``0x1c``), which the header also names
  the cache interrupt (*software expectation*). A second source that shares
  line 28 is *unknown*.
- Linux 2.2, 2.4 and the HAL write 0 to the pending bit in every tick.
  Linux 2.5 to 3.14 never touches it (*software expectation*). Whether the
  pending bit clears by itself is *unknown*, and a real 2.6 boot that reads
  the status register in the tick handler would settle it.

The model, each an *approximation*:

- resets every register of the block to 0;
- loads the reload value into the count on a rising edge of the run bit,
  and holds the count when the run bit falls;
- counts down at exactly 100 MHz of guest time while the run bit is set, so
  a reload value R gives a period of R ticks and the count reads R down to 1,
  0 is never seen. A write to ``0x30`` sets the reload value and, while the
  run bit is set, restarts the count from the value written;
- sets the pending bit on each expiry. When the host runs an expiry late,
  the periods it missed are owed to the guest, but only while the timer
  interrupt can reach a processor (the timer mask bit clear, the controller
  enabled and entry 28 unmasked). A write of 0 to the pending bit clears it
  and, if a period is owed, sets it again at once and raises the line, so
  the guest takes one interrupt per acknowledgement until it has caught up
  with its clock. At most 10000 periods are owed; further missed periods
  are not counted, which bounds the burst after a host stall. Starting the
  timer, stopping it, writing the reload value while it runs and reset
  clear the owed count, and an acknowledgement that finds the interrupt
  unable to reach a processor discards it. The real pending bit is a
  single bit, so a real guest that is late loses ticks (*inferred*, from
  the register having one status bit); the owed count is what lets a
  tick-counting guest clock keep wall time when the host delays the expiry.
  An expiry that finds the pending bit still set owes nothing for its own
  period, so a guest slow to acknowledge still loses those ticks. A guest
  that never writes the bit keeps what late expiries owed, up to the cap,
  and takes it as a burst if it later writes 0. The model puts the timer
  on line 28 on every revision, while on revisions ``0xa0`` and ``0xa8``
  the HAL expects the clock on line 27 (*software expectation*, HAL);
- gives the NT 4.0 HAL a status bit that may read set again after its
  acknowledgement while a period is owed. The HAL reads the status back
  after writing ``0xfffffffd`` and discards the value, so it does not
  depend on the bit reading clear (*software expectation*, NT 4.0 HAL,
  halborg 1.3). Whether a real timer sets the bit again after a clear,
  and how the Linux 2.6 tick handler treats a bit that reads set again,
  are *unknown*;
- clears the pending bit on a write of 0 to bit 1, and also when the
  controller delivers the timer's vector to a processor, so that kernels
  that never write the register do not take an endless stream of ticks;
- under KVM, lets the kernel queue a write to the status register at
  ``0x20`` and to the cache operation registers at ``0x40`` and ``0x48``,
  and applies them ahead of the next access to any register of the
  processor block, ahead of the timer's next expiry, before the memory map
  changes and before the state is saved. Under TCG a write applies at once. A period owed at the write is
  therefore replayed when the queue is applied, not at the write. A read of
  the status register applies a queued write first, so no read sees the bit
  before the write, and the HAL's read after each acknowledgement (table
  above) finds it applied. A read of ``0x40`` or ``0x48`` sees the last
  request whole. No other register is queued. Whether the
  hardware applies a write at once is *unknown*;
- holds the line low while the timer mask bit is set;
- holds only bit 1 in the status register, never sets bit 0 because the
  source of the cache operation interrupt is *unknown*, and treats a write of
  1 to bit 1 as no change, which also accepts the all-ones store the HAL
  makes once at timer set-up. The HAL reads the status, writes ``0xfffffffd``
  and reads it again, and the model returns the current status each time, so
  the second read has bit 1 clear unless a period is owed. That a written 0 clears the bit is
  *inferred* from the HAL's use.
- gives line 28 the OR of the timer and an input line that the machine
  leaves undriven, so the second source on line 28 that is *unknown* has a
  place to connect.

Interrupt controller
====================

Linux calls it the Cobalt APIC and installs it in place of an I/O APIC; it
skips I/O APIC detection altogether (*software expectation*). The
controller has 30 entries, line 0 to line 29 (*software expectation*).
Offsets are from ``0xc4000000``.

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
     - *inferred*, HAL
   * - 11
     - Destination mode, logical when set. The HAL writes ``0x8ff`` to its
       NMI entry: vector ``0xff`` and logical mode.
     - *inferred*, HAL
   * - 14
     - Remote interrupt request bit. The HAL reads it and clears it in its
       NMI path.
     - *software expectation*, HAL
   * - 15
     - Level triggered when 1. Linux and the HAL set it on every line they
       enable.
     - *software expectation*
   * - 16
     - Mask: 1 masks the line, 0 enables it.
     - *software expectation*
   * - 17
     - Not known. The HAL reads the entry back after writing it and gives
       up on the NMI entry, with an error, if this bit reads set.
     - *software expectation*, HAL

The high word is written zero beside every low word by Linux and never
read. By the I/O APIC layout it holds the destination in bits 31:24. The
HAL starts by masking all 30 entries, writing ``0x10000`` to each low
word (*software expectation*, HAL). It writes every device entry and the
clock with destination 0, physical, so it never steers a line to another
processor, and only its NMI entry is logical, with one bit per processor in
the high word. Its local APICs use the flat model with logical identifier
``1 << processor number`` (*software expectation*, HAL). The PROM sets the boot
processor's local APIC identifier to its sequence number, 0, and gives each
other processor the next number from a counter at ``0x504`` (*software
expectation*, PROM 1.1005). So the boot processor is the one with local APIC
identifier 0. The model sends the message to the local APIC whose identifier
matches bits 31:24, or, when bit 11 is set and the destination is not 0, to
every processor whose logical identifier has one of those bits. A
destination of 0 means physical mode, to identifier 0, even when bit 11 is
set (*approximation*). The device has no processor index of its own. Which
processor receives a line when software writes another non-zero destination
is *unknown*. The HAL's timer interrupt arrives on one processor, which
re-sends the tick to the others itself (*software expectation*, HAL), and it
writes destination 0 for every device line, so one processor receives each.

The HAL's read of an entry reads the low word and then the high word, both
32 bits. Its mask is a read-modify-write of the low word that sets bit 16.
When it sets up the NMI entry it leaves bits 23:0 of the high word as
uninitialised stack contents, so the model must not depend on them
(*software expectation*, HAL).

The model keeps only bits 7:0, 10:8, 11, 15 and 16 of an entry's low word, as
written. It reads bits 14 and 17 and every other bit as 0, and treats every
line as level triggered whatever bit 15 says. It stores all 32 bits of the
high word and uses bits 31:24 (*approximation*). It delivers an NMI-mode
entry as a fixed interrupt with that entry's vector. The message to the local
APIC is level triggered. Reset values of the entries are *unknown*. The model
resets every entry masked with vector 0 and destination 0 (*approximation*).

Identification register
-----------------------

The register at ``+0xffc`` holds the controller's identification and an
enable. Bit 8 enables the whole controller. Linux and the HAL set it with a
read-modify-write and Linux comments that the identification must not
change (*software expectation*). The HAL, when it reads bits 27:24 as
zero, writes 4 into them before it sets bit 8 (*software expectation*, HAL), and the PROM writes 4 into the same field in its processor
start-up (*software expectation*, PROM 1.1005); what the field
means is *unknown*. The PROM reads and writes the register back as a whole
and holds what it wrote (*software expectation*, PROM 1.1005).
What value the field holds and whether the controller
starts enabled or disabled are *unknown*. The boot log line that Linux prints
for it on a real machine would settle the value. The model resets the register to 0, keeps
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
expectation*, HAL). A masked line whose source is still asserted
delivers again when unmasked. Whether Cobalt keeps an in-service state per
line, as an I/O APIC does with its remote interrupt request bit, is
*unknown*, because the mask-then-unmask order hides it. The model has no
in-service state: delivery follows the line level and the mask
(*approximation*). The model decides to deliver after each write of an
entry's low word and of its high word, and sends one message each time an
enabled, unmasked line rises, with one exception: it sends no message for a
line within 50 microseconds of the line's previous message. A rise inside
that time waits for its end. Rises that wait collapse into one message with
the vector the entry then holds, and a rise that ends before the wait does
sends none. The timer's entry is exempt (*approximation*). The time is not a
measurement: without it the messages came about 6 microseconds apart
on the model, and the time is several times that. A polled 8259 that still
has a level input asserted after its end of interrupt raises the line again
before the HAL has written the local APIC's end-of-interrupt register. Sent
at once, the repeat message reaches the local APIC ahead of the second-stage
vector the HAL queued for itself in the same priority class, and the HAL
never runs the second stage (model runs of NT 4.0 and Windows 2000 at the
power button). What a real controller does with a line still asserted after the end
of interrupt is *unknown*; a bus capture of the messages after that end would
settle it. The HAL appears to rely on Cobalt delivering again after the local
APIC's end of interrupt while the 8259's output is still high (*inferred*,
chips hal-hot-path record), which the wait keeps: the repeat leaves after it.

Limits of the wait (*approximation*). A level device that re-asserts within
50 microseconds of the line's previous message gets its next interrupt up to
that much late, and a level source that falls inside the wait is never
signalled. The wait runs on the virtual clock, which keeps running while the
host does not schedule the processor's thread. If that thread stops for
longer than the wait between the first-stage message and the HAL's write of
the second-stage vector, the repeat can leave before that vector is queued,
and one more first-stage run goes ahead of it. That the next cycle recovers
is *inferred* from the model's code, not observed; a guest run with the
processor thread stopped for a few milliseconds during a power button press
would settle it.

The engine's entry (25) is the one entry whose line can also be set from
another thread. Its wire, delivered state, last message time and routing sit
under one lock, which the controller's own update and the engine's thread
(``sgi_cobalt_set_line_direct``, KVM with an in-kernel interrupt controller
only) both take, so a rise sends exactly one message whichever of them sees it,
and the mask, the controller enable and the 50 microsecond wait apply to both.
The thread leaves a rise the wait holds to the controller's timer. Without
KVM, with ``x-direct-irq=off`` or with the I/O trace on, the controller's own
update alone sends, and still takes that lock. The entry's
state is saved and loaded in the same fields as the others, so a restored
machine neither loses nor repeats the message of a rise that was in flight.

A low word write that unmasks a line that is
still asserted uses the destination last written. Linux 2.6's acknowledge
rewrites only the low word, so waiting for the high word would lose a line
that is still asserted (*approximation*, because the HAL always writes
destination 0 for device lines).

The HAL does not use the local APIC's LINT0 input: it masks it
(*software expectation*, HAL), so no device interrupt reaches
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
   * - 5, 6
     - Lithium bridge A, the shared lines for INTB, INTC and INTD. Linux
       names 5 and 6, and the newest generation's HAL table uses only
       those. The oldest generation's table also puts INTD on 7,
       which the newest generation gives to the USB function.
     - *software expectation*, HAL for the older table
   * - 2
     - Second IDE channel, on the 320 only. It shares the number with
       bridge A device 2.
     - *software expectation*
   * - 4
     - First IDE channel. The HAL uses 5 on the middle 320 generation (raw
       board revision 6 to 11) and on the 540 revision 0, and 1 on the oldest
       generation. The model wires 4 only.
     - *software expectation*, HAL for the other values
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
     - *software expectation*, HAL
   * - 16, 17
     - Video output 0 and 1. The video driver asks the HAL for levels 16 and
       17 for them. That the HAL turns the level into the entry of the same
       number is *inferred*, and the model raises them from a field clock
       (:ref:`sgi-visws-video-io`).
     - *software expectation* for the levels
   * - 18, 19
     - Video input 0 and 1. Same, with levels 18 and 19. The HAL delivered
       entry 19 to the driver on the model; the others were not started in a run.
     - *software expectation* for the levels
   * - 22
     - Lithium audio engine. Linux requests it. The Windows audio driver
       connects no interrupt.
     - *software expectation*
   * - 24, 25
     - Display retrace (:ref:`sgi-visws-arsenic`) and rendering engine
       (:ref:`sgi-visws-rendering-engine`). Linux names them
       AS and RE and uses neither.
     - *software expectation*; the roles *inferred*
   * - 26, 27
     - Memory errors (two vectors). Which is which is *unknown*.
     - *software expectation*, HAL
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
     - *software expectation*, HAL; PROM 1.1005
   * - ``0x08``
     - 32
     - read
     - A period. The self-test takes half of it as a threshold.
     - *inferred*, PROM 1.1005
   * - ``0x10``
     - 32
     - read
     - A counter. The self-test waits between probe writes for it to fall to
       the threshold and rise through it again.
     - *inferred*, PROM 1.1005
   * - ``0x18``
     - 32
     - read, write
     - Error status. The HAL treats an error as non-fatal when bit 16 is
       set, or when bit 16 or 17 is set and the syndrome is zero, and as
       fatal otherwise. It clears the register by writing zero, and the
       self-test writes zero right after it sets the ECC bit. The self-test's
       "ECC RAM Bus" row then reads it, and a non-zero value marks the slot bad,
       so it must read 0 after the ECC test.
     - *software expectation*, HAL; PROM 1.1005
   * - ``0x28``
     - 32
     - read
     - Error address. After a failed read-back the self-test reads it as a
       failing address.
     - *software expectation*, HAL
   * - ``0x30``
     - 32
     - read
     - Syndrome. The self-test reads it as a byte-lane mask.
     - *software expectation*, HAL
   * - ``0x48``
     - 32
     - read
     - The PROM's "DIMM Speed Check" row reads this fixed address on every
       revision and passes only if bit 16 reads 1. On a revision other than
       ``0xa0`` and ``0xa8`` it is not a bank register, since those start at
       ``0x50``, so it is a separate register whose other bits are unknown.
       On ``0xa0`` and ``0xa8`` it is bank 0, whose value never has bit 16, so
       the row always fails there. The row applies no fold: with bit 16 clear
       it soft-fails, the main module prints "FAILED" and the PROM waits for
       Esc, and with bit 31 set as well it is fatal, ``0xee`` on port ``0x80``
       and then the serial manager (chips ``3bed10c1d586``).
     - *software expectation*, PROM 1.1005, prom-console-path page, not yet
       re-reviewed
   * - ``0x48 + 8 * i`` or ``0x50 + 8 * i``, i from 0 to 15
     - 32
     - read, write
     - Bank registers. See below.
     - *software expectation*, PROM 1.1005

What the error status bits mean is *inferred* from the HAL's messages
(:re:`chips devices/cobalt_mc/README.md#error-behaviour @a0754035dc21;
inferred; software`): bit 16 a soft ECC error, bit 17 a hard ECC error,
bit 18 multiple errors, bits 21 to 23 an invalid address on a read, write
or read-modify-write, and bits 19 and 20 the access of an ECC error. A
non-fatal error with a non-zero syndrome sends the HAL to a routine that
logs it and does not rewrite the location, so the model must not depend on
a write-back (*software expectation*, HAL). The HAL enables the two memory
error interrupts on lines 26 and 27 unless the board is a reduced
revision. The model implements ``0x00`` and ``0x18`` as storage that software
can write and reads back, resetting both to 0, keeps ECC checking disabled in
effect and never reports an error (*approximation*): address and syndrome
read 0 and neither line asserts. Which accesses cause an error, what the syndrome encodes and
what ECC covers are *unknown*. The Cobalt specification, or a captured
error read against the HAL's memory error code, would settle them.

The model's ``0x48`` reads ``0x00010000``, which passes the PROM's DIMM
speed row, and ignores writes (*approximation*, its other bits are
*unknown*). The model's ``0x08`` reads ``0x00100000``. Its ``0x10`` starts at reset and
counts down from that period at 100 MHz of guest time, reading
``0x00100000`` down to 1 and reloading, with 0 never seen, the same
convention as the timer (*approximation*). The period, the counter's rate
and its direction are *unknown*, and only the self-test's use of them, a
delay, is read. The block answers 32-bit accesses only, like the others.

Bank registers
--------------

The bank registers start at ``0xc6000048`` for revisions ``0xa0`` and
``0xa8`` and at ``0xc6000050`` for every other revision, at an 8-byte
stride (*software expectation*, PROM 1.1005; PROM 1.0006 reads
the same). The PROM's self-test probes the RAM and writes the sixteen
registers, and the main module reads them to size memory. There is no DIMM
EEPROM access in either image (*inferred* from the absence of any such
access in the code read). For each slot i from 0 to 15, in order, with
``base = i * 128 MiB + 64 MiB``, the self-test (*software expectation*,
PROM 1.1005, prom-console-path page, not yet re-reviewed):

1. writes a 32-byte block (eight 32-bit words) of a pattern at each of four
   addresses 16 MiB apart: ``0x12345678`` at ``base``, ``0x5a5a5a5a`` at
   ``base + 16 MiB``, ``0xc3c3c3c3`` at ``base + 32 MiB`` and ``0x9abcdef0`` at
   ``base + 48 MiB``;
2. writes one zero word at each of ``0x00fffffc``, ``0x01fffffc`` and
   ``0x02fffffc``, in that order, and waits on the counter pair after each of the seven
   writes and after each of the four first-word read-backs in step 3 (chips
   ``3bed10c1d586``); a counter pair that never moves hangs it;
3. reads back the first word of each block and XORs them, and compares all eight
   words of the fourth block with ``0x9abcdef0``;
4. stores a code in the bank register: 3 when nothing mismatches and the XOR is
   ``0x11111111``, 2 for no mismatch and another XOR, 0 for eight mismatches, and
   2 for one to seven mismatches, except that slot 0 is never 0 (it gets 2 for
   eight mismatches and 3 for one to seven), and with no mismatch it gets 3
   whatever the XOR, so slot 0 gets 3 whenever it is not entirely absent (chips
   ``3bed10c1d586``);
5. stores each register at standard CMOS byte ``0x40 + i`` and a 16-bit mask of
   the slots whose value is 2 at extended CMOS ``0xb4`` to ``0xb7``. Any slot of
   2 makes the "RAM Sizing" row soft-fail.

Only a failure in the low 16 MiB, in the "Test Valid RAM Banks" row, is fatal:
the PROM writes ``0xee`` to port ``0x80`` and its serial test manager waits for
a byte on COM1. Every other failure is soft: the main module prints "FAILED"
and waits for Esc. A model that backs every populated 128 MiB slot completely,
including the three zero-word addresses and all four block addresses, gets 3
for it and 0 for the rest, with no soft failure. The main module decodes
each register as follows: bit 2 set
marks the bank absent or bad; otherwise bit 0 set marks it populated, and
bit 1 then gives its size, 128 MiB when set and 32 MiB when clear. The total
memory is the sum (*software expectation*, PROM 1.1005). PROM 1.1005 counts only
128 MiB banks, so a 32 MiB bank is not seen. A memory test then marks good and
bad pages.

The device takes a ``ram-size`` property, which must be a multiple of
128 MiB from 128 MiB to 2 GiB, and refuses to realize otherwise. It presets
bank register i to 3 when ``i * 128 MiB`` is below that size and to 0
otherwise, and stores what software writes (*approximation*, because the
reset values are unknown and the PROM overwrites them). The model has no
32 MiB banks. The PROM's graphics memory allocation fails below 64 MiB, and
what follows that failure is *unknown* (*software expectation*, PROM
1.1005). That never binds here, because the PROM counts only 128 MiB banks
and the model's floor is 128 MiB. The guides give the 320 128 MiB to 1 GiB
and the 540 128 MiB to 2 GiB (*established*), and the device accepts the
wider range, so the machine enforces the product's limit. What each other bit
of a bank register does, whether banks interleave and what an empty bank's
register reads are *unknown*. The Cobalt specification, or reading the probe's
outcome handling, would settle them. The RAM the probe needs, the probe's
addresses and the layout of RAM are the machine's: see :ref:`sgi-visws-ram`.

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
  each a multiple of 4 MiB and 4 MiB aligned (*software expectation*, HAL).

The PROM chooses the reservation. It reads a setting that lists a total and
up to twelve sizes in 4 KiB pages, and without a usable setting it takes two
entries of 4 MiB and 8 MiB. It rounds every entry up to 4 MiB. It then carves
each entry in order out of RAM at or above 16 MiB, on a 4 MiB boundary, and
starts the search for the next piece at the next 32 MiB boundary, so the
reservation is scattered through low memory and is not at the top of RAM
(*software expectation*, PROM 1.1005; PROM 1.0006 read the same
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
   * - Reset values of the processor block ``+0x10``, ``+0x20``, ``+0x30``,
       ``+0x38`` (all 0) and of the 30 interrupt entries (masked, vector 0,
       destination 0)
     - *approximation*
     - A read-only sample from the PROM monitor (its ``dump``, ``get`` or
       ``ioread``) after power-on and before any operating system has run,
       or the Cobalt specification
   * - Reset values of the registers the firmware writes before anything
       reads them: ``+0x18``, the identification word (0), the memory
       controller (all 0, bank registers preset) and the counter period
     - *approximation*
     - The Cobalt specification only, since a sample would read what the
       firmware wrote
   * - Block extents and access widths, and the one byte read the model
       answers
     - *approximation*
     - The specification, or a PROM decode table
   * - Timer rate, reload, pending bit and clearing rules
     - *approximation*
     - A real 2.6 boot reading the status register in the tick handler,
       or the specification
   * - Owed timer periods: delivering missed periods one per
       acknowledgement, the cap of 10000, the bit setting again after a
       clear
     - *approximation*, *unknown*
     - Whether a real timer queues missed periods or sets the bit again:
       the specification, or a capture from a real machine whose guest
       delays its interrupt. How a real 2.6 boot treats the bit setting
       again: a boot reading the status register in the tick handler
   * - When a write to the status register at ``0x20`` takes effect under KVM:
       at the next access to the processor block or the timer's next expiry
     - *approximation*
     - A guest that acknowledges a tick while a period is owed and makes no
       access to the block before its next tick. No test or guest run isolates
       it
   * - What the PROM's set of bit 0 of ``0x18`` does on the newest board
     - *unknown*
     - The specification, or a capture
   * - Cache operation interrupt, second source on line 28
     - *unknown*
     - The specification
   * - Interrupt controller destination, when an entry is evaluated, reset
       state, identification field, in-service state, polarity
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
   * - Graphics memory split with no PROM
     - *approximation*
     - A Linux or NT boot that shows what the reservation must be
