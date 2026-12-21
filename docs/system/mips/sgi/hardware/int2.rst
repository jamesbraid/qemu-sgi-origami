.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-int2:

====================================
INT2: interrupt controller and timer
====================================

Used in :ref:`sgi-ip20`, on the R4000 Indigo system board, and in
:ref:`sgi-ip12`, on the R3000 Indigo system board.

.. seealso::

   Platform pages: :ref:`sgi-ip20`, :ref:`sgi-ip12`.

INT2 gathers the Indigo's local interrupt sources into two processor interrupt
lines, keeps a five-bit control port and carries an 8254 timer block whose
first two counters drive two more processor lines. QEMU models it as
``sgi-int2``, a Rust sysbus device in ``rust/hw/misc/sgi-int2``. The ``indigo``
machine with ``-cpu R4000`` maps it at physical ``0x1fb801c0`` and wires its
four outputs to the memory controller, which forwards them to the processor's
IP2 to IP5 inputs (:doc:`mc`, :ref:`sgi-ip20-address-map`). The Indy and
Indigo2 carry parts of the same name with other bit layouts behind another
controller; this page covers the Indigo's only.

Facts are rated as described in :ref:`sgi-ratings`. No INT2 specification
and no 8254 data sheet is available, so no fact here is *established*: the
register behaviour is what the IRIX kernel and the stock :term:`PROM` do
and rely on, a *software expectation*, and nothing has been measured on a
board.

.. _sgi-int2-sources:

Sources
=======

Reverse-engineering notes, read for this page at commit
``05015b924a741539de09d5c940bfc309b2574e0b`` of the chips repository, in
``devices/int2`` (the register file and its generated headers) and ``platforms/ip20/interrupts.md`` (which device
drives which bit). They cite a disassembly of the stock IP20 PROM, part
070-8116-004 (:src:`ip20-prom-4.0.5`), the IRIX 6.5 IP20 kernel and
drivers, and the public NetBSD ``sgimips`` and Linux drivers for INT2 and
its relatives. The notes' grade *established* from a shipped binary or
header is a *software expectation* here: neither measures the hardware.
The register offsets and field masks of the model are the notes' generated
definitions, imported unmodified (``rust/hw/misc/sgi-int2/src/regs.rs``
and ``tests/qtest/sgi-int2-regs.h``).

The 8254's register layout and counting modes are the standard part's. The
Linux driver at ``db2ddb87143519e20a95aa36c60b36107b736a58``,
``drivers/counter/i8254.c``, states the control word and the modes, and
this page takes them from it.

.. _sgi-int2-identity:

Identity and placement
======================

INT2 occupies 64 bytes at physical ``0x1fb801c0``, inside the
``0x1fb80000`` block (*software expectation*, from the addresses the PROM
and the kernel use). That the first HPC1 decodes the block is *inferred*
from those addresses: no document states it. Every register is one byte on a
four-byte stride in the least significant byte lane, so a big-endian
processor addresses local 0 status at ``0x1fb801c3`` (*software
expectation*, :re:`chips
devices/int2/README.md#register-window-software-expectation
@8a54a1a03168; software expectation; software`; the kernel only ever uses
byte loads and stores). The
model keeps the same byte lane: a register slot's other three bytes are
not registers.

The model's device is a separate region mapped over the HPC1's window
(:doc:`hpc1`), so INT2's 64 bytes answer as INT2 and the rest of the window
as the HPC1.

.. _sgi-int2-registers:

Register map
============

Offsets are from the base, for a big-endian processor. Every register is
one byte wide; each rating covers the offset, the width and the role in
its row.

.. list-table::
   :header-rows: 1

   * - Offset
     - Name
     - Access
     - Model
     - Rating
   * - ``0x03``
     - local 0 status
     - read
     - raw level of eight sources
     - *software expectation*
   * - ``0x07``
     - local 0 mask
     - read, write
     - eight-bit latch, zero after reset
     - *software expectation*
   * - ``0x0b``
     - local 1 status
     - read
     - raw level of seven sources and the retrace latch
     - *software expectation*
   * - ``0x0f``
     - local 1 mask
     - read, write
     - eight-bit latch, zero after reset
     - *software expectation*
   * - ``0x13``
     - VME status
     - read
     - eight lines, ``0x01`` while none is driven
     - *software expectation* for the register, *approximation* for the value
   * - ``0x17``
     - VME 0 mask
     - read, write
     - eight-bit latch, gates nothing
     - *software expectation*
   * - ``0x1b``
     - VME 1 mask
     - read, write
     - eight-bit latch, gates nothing
     - *software expectation*
   * - ``0x1f``
     - control port
     - read, write
     - five bits, zero after reset
     - *software expectation*
   * - ``0x23``
     - timer acknowledge
     - write
     - write-one strobe per timer interrupt
     - *software expectation*
   * - ``0x27``
     - error status
     - none
     - refused
     - *unknown*
   * - ``0x33``, ``0x37``, ``0x3b``
     - 8254 counters 0, 1 and 2
     - read, write
     - counter data, one byte at a time
     - *software expectation*
   * - ``0x3f``
     - 8254 control word
     - write
     - standard control word and latch command
     - *software expectation*

A slot with no register in the table (offsets ``0x2b`` and ``0x2f``), and
a byte on any lane but the last of a slot, is not described by any source:
what the part returns or does is *unknown*.

.. _sgi-int2-status:

Status and masks
================

A status register reads the raw level of its sources and is not gated by
the mask (*inferred*; chips ``f140699c``): the PROM zeroes both masks and then reads status,
tolerating some set bits, and the kernel ANDs status with the mask in
software. A part that masked its own status would fit the same code. The
one exception is the board's FIFO-full condition on local 0 bit 0: the
part latches it inside, masking it clears it, and status does not show it,
so the line can be asserted while status bit 0 reads 0 (*inferred*, from the
kernel's local 0 handler, which takes an interrupt whose status ANDed with
the mask is zero to be FIFO full). The model hides bit 0
from local 0 status and asserts the line while that source is high and its
mask bit is set; whether the part's latch needs a fresh edge after the
mask is cleared and set again is *unknown*. A
write to a status register has no known effect: the only shipped code that
makes one is the 5.3 kernel's graphics probe, which reads local 0 status
and writes it back with bit 4 cleared (*software expectation*, newport ``5330c10``). The model takes that write without logging an error and
leaves the level with its source (*approximation*). Whether a status read
has side effects is *unknown*, and the model's has none. The mask registers hold all eight
bits written (*software expectation*: the PROM writes a run of patterns
and reads each back, :src:`ip20-prom-4.0.5` address ``0xbfc03780``). Their power-on value is *inferred* zero, since the
kernel and the PROM zero them before enabling a source
(:src:`ip20-prom-4.0.5` address ``0xbfc008f8``). The model resets them to
zero.

Source lines reach the model as 24 unnamed GPIO inputs: lines 0 to 7 are
local 0 bit 0 to 7, 8 to 15 are local 1, and 16 to 23 are the VME status
byte. Which device drives which bit is in :ref:`sgi-int2-lines`. The levels
belong to the devices that drive them, so a reset of INT2 leaves them
alone.

Local 1 bit 7 is not a plain level; see :ref:`sgi-int2-port`.

The VME status register shows VME request levels in bits 1 to 7 and, in
bit 0, the graphics slot's vertical status. Bit 0 reads 1 during vertical
blanking and 0 while lines are scanned out (*software expectation*, chips
``f140699c`` ``devices/int2``): the 5.3 retrace handler polls it up to ten
times, a microsecond apart, for a 1, the 4.0.5D PROM bounds its wait for it at
20000 polls, and the 4.0.5G PROM's Express test spins on it with no bound. The
bit stays high for the blanking interval, under 1 ms at 60 Hz (*inferred*: the
frame's line count is an assumed total). The VME 0 and VME 1 masks are named as
the gates of local 0 bit 7 and local 1 bit 3 (*software expectation*), but how
the gate works is *unknown*. The model keeps the two masks as latches that gate
nothing, lets bit 7 of local 0 and bit 3 of local 1 follow their GPIO inputs,
and reads bit 0 of VME status as 1 until its line is driven low. The Express
board drives that line from its retrace tick (:ref:`sgi-gr2-retrace-status`).
The Entry board does not, so the bit stays at 1 with it, and nothing reads it
there (*approximation*: whether the board drives the line is *unknown*).

.. _sgi-int2-lines:

Sources and processor lines
===========================

Local 0 asserts its processor line while any bit of its source levels and
mask is set (bit 0 counts although status hides it), and local 1 likewise;
the line falls when the source drops its request (*inferred*: no shipped code clears a local status bit in INT2,
since each driver acknowledges in its own device). The four outputs and
the sources the PROM's and kernel's drivers register on them
(*software expectation*):

.. list-table::
   :header-rows: 1

   * - Output
     - Processor input
     - Cause bit
     - Meaning
   * - local 0
     - IP2
     - 10
     - bit 0 GIO line 0, bit 1 parallel port, bit 2 SCSI, bit 3 Ethernet,
       bit 4 graphics DMA done, bit 5 serial controllers, bit 6 GIO line 1,
       bit 7 VME group 0
   * - local 1
     - IP3
     - 11
     - bit 1 GR1 mode input, bit 3 VME group 1, bit 4 DSP, bit 5 AC
       failure, bit 6 video option, bit 7 GIO line 2 (retrace)
   * - 8254 counter 0
     - IP4
     - 12
     - the scheduler clock
   * - 8254 counter 1
     - IP5
     - 13
     - the fast clock

Local 1 bits 0 and 2 are unused (*software expectation*: the PROM expects
them to read zero). The processor's count and compare interrupt, IP7,
is internal to it and the bus error input, IP6, is the memory
controller's (*inferred*): INT2 drives neither, and the ``indigo``
machine connects only IP2 to IP5, through the memory controller. The
``indigo`` machine with ``-cpu R3000A`` connects the four outputs to IP3 to
IP6 directly
(:ref:`sgi-ip12-interrupt-wiring`), and the PIC1 drives IP7.

.. _sgi-int2-port:

Control port
============

The control port keeps five bits (*software expectation*). The model
reads back what was written to bits 4 to 0, drops the other three and
logs a write that sets them. The PROM writes ``0x16`` at start-up
(:src:`ip20-prom-4.0.5` address ``0xbfc00930``). Its fields:

- Bit 3 controls the vertical-retrace interrupt latch (*software
  expectation*). The graphics retrace handlers clear the bit, flush the
  bus and set it again, which acknowledges the retrace interrupt on local 1
  bit 7, and leave it set between retraces. The model latches a rising edge
  of its local 1 bit 7 GPIO line while the bit is set, shows the latch as
  status bit 7, and clears the latch whenever the bit is written clear
  (*approximation*: the pulse is the use the software makes, and whether the part
  clears on the falling edge or holds the latch clear while the bit is low
  is *unknown*).
- Bits 1 and 2 select the two serial ports' RS-232 or RS-422 mode (*software
  expectation*). The model stores them and connects nothing to them.
- Bit 4 is named power by the header and the PROM sets it at start-up. No
  shipped code clears it, so its polarity and any power-off request are
  *unknown*; the model stores it and does nothing.
- Bit 0 is a cache-parity flag on the R4000 board and an external serial
  clock on the R3000 board in the header's names; no shipped code touches
  it. Its function is *unknown*. The model stores it.

The control port's reset value is *unknown*, and the model resets it to
zero (*approximation*).

.. _sgi-int2-timer:

Timer block
===========

The timer is a standard Intel 8254 with its counter 0 and counter 1
outputs wired to two processor lines and counter 2 acting as a divider
(*software expectation*: the kernel and the PROM both use it so). Counter
2 clocks counters 0 and 1 (*inferred*: the kernel divides counter 2 by
200 and treats ``5000`` as a rate, and NetBSD's interrupt driver says so),
and the 8254's clock input is 1 MHz (*inferred*: NetBSD and Linux state
1 MHz, and no shipped header states the crystal). The kernel's counter 0
divisor of 50 then ticks at 100 Hz.

The values the PROM and the kernel write to the control word (*software
expectation*) are ``0x34``, ``0x74`` and ``0xb4`` (counter 0, 1 or 2,
least then most significant byte, mode 2), ``0x32``, ``0x72`` and ``0xb2``
(mode 1, which the kernel uses to stop a clock), ``0xb8`` (counter 2,
mode 4) and ``0x80`` (latch counter 2). The PROM's delay routine loads
counter 2 with ``10000`` and reads it back after a latch command
(:src:`ip20-prom-4.0.5` address ``0xbfc2ca70``).

The model implements the 8254's six modes, loads of the least then the most
significant byte, and the latch command. It treats a counter as loaded when the second byte of a
sixteen-bit divisor, or the one byte of an eight-bit one, is written
(*approximation*): the part loads on the next clock, so the model's edges
differ by at most one clock of the counter's own input. Counter 2
counts the 1 MHz input and counters 0 and 1 count the falling edges of
counter 2's output, so a counter 0 divisor of 50 over a counter 2 divisor
of 200 raises an edge every 10 ms. In mode 2 an output falls when the
count reaches the divisor and rises one input clock later, so with the
kernel's divisors counter 0's first rising edge comes 51 counter 2 edges,
10.2 ms, after the registers are written, and the next every 10 ms
(*approximation*, from the part's standard waveform).

The model holds the three gates high (*approximation*: no source says how
they are wired; the kernel's use of mode 1 to stop a counter is
consistent with a gate that never triggers). A count of 1 in mode 2 or 3
produces no edge (*approximation*: NetBSD notes that the part does not
accept it). Binary-coded decimal counting and the read-back command are
not modelled: a control word that asks for either is logged as
unimplemented and ignored.

Each of counters 0 and 1 has an interrupt that the model latches on the
rising edge of the counter's output and that stays until the timer
acknowledge register clears it (*inferred*). Whether the part latches the
edge or the level, and what a read of the acknowledge register returns,
are *unknown*; the model refuses the read.

The acknowledge register is a write-one strobe (*software expectation*):
writing ``1`` clears the counter 0 interrupt, ``2`` the counter 1
interrupt, and writing zero bits changes nothing. Other bits are logged and
ignored.

The PROM writes ``0x02``, ``0x42`` and ``0x42`` to the first byte lane of
counter 0, before any control word (*software expectation*,
:src:`ip20-prom-4.0.5` address ``0xbfc00940``). Whether the
part ignores the low address bits is *unknown*. The model logs the write as
unimplemented and drops it.

A read of a counter before its control word is *unknown*; the model refuses
it. After reset no counter is programmed, no output rises and no timer
interrupt is pending.

QEMU's own 8254 model, ``hw/timer/i8254.c``, cannot serve here: it counts a
fixed 1193182 Hz input, raises an interrupt only for its first channel and
has no way to clock one counter from another's output, which the cascade
needs. The ``sgi-int2`` device carries its own counters.

.. _sgi-int2-refusals:

Refused accesses
================

What the part does on an access no source describes is *unknown*. The model
makes none up. A read of the error status register, of an empty slot, of a
byte on another lane, of the write-only registers or of an unprogrammed
counter returns a bus error, and every such access is logged
(``LOG_GUEST_ERROR`` for a read of a write-only register, ``LOG_UNIMP`` for
the rest). A write to a place no source describes is logged and dropped,
as is a write to a status register (``LOG_UNIMP`` for local 0, whose
write-back the kernel makes, ``LOG_GUEST_ERROR`` for the others); a write
with a reserved bit set takes effect and is logged. The processor carries on. Any access wider than a byte is a bus error: no shipped code
makes one, and the part's answer is *unknown*.

.. _sgi-int2-migration:

Reset and migration
===================

Reset clears the masks, the control port, the retrace latch and the timer
block, which then holds nothing programmed and nothing pending. Source
levels are kept. Migration carries the registers, the source levels and the
timer block; the destination re-arms the timer from them. The timer counts
the virtual clock, so a stream that moves between machines must keep the
virtual clock continuous, as migration does.

.. _sgi-int2-model-limits:

Model limits
============

- Only the memory controller's graphics-DMA output drives an INT2 source
  line (local 0 bit 4) on the ``indigo`` machine with ``-cpu R4000``; the
  tests drive the rest.
- Where an access is refused or a behaviour is *unknown* above, the model
  keeps to the refusal and does not guess.
- Every register's reset value other than the masks' is the model's choice.
- The 8254's gate inputs, its read-back command and decimal counting are not
  modelled.
- The case interlock the R3000 Indigo uses in place of local 1 bit 1, and its
  polarity, are not covered.

Tests
=====

``tests/qtest/sgi-int2-test.c`` starts the ``indigo`` machine on a
stand-in PROM and drives INT2 through memory accesses and its GPIO inputs.
It checks the mask latches, the status registers, the FIFO-full source
that asserts local 0 but is absent from its status, and the write-back of
local 0 status, the control port's five bits and reset; the processor lines
for local 0, local 1 and both timers, asserted, masked and dropped; the retrace latch and its clear by the
control bit; the cascade at the kernel's divisors under the qtest virtual
clock, with the first edges at 5.2 ms and 10.2 ms, the 10 ms repeat, the
acknowledge strobe, the latch and read-back of counter 2, mode 4 counting
past zero, mode 0 firing once and mode 1 holding an output; every refusal
in the log; the bus error of a processor load from an undescribed
register, a wider access, and the survival of an off-lane write; and a
migration in the middle of a count.
