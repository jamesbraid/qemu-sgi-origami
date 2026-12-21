.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-visws-piix4:

===========================================================
PIIX4: PCI to ISA bridge with power management and a clock
===========================================================

Used in the SGI Visual Workstation 320 and 540.

The Intel 82371AB PIIX4 is a PCI multifunction southbridge. Function 0 is the
PCI to ISA bridge, with the two 8259 interrupt controllers, the 8254 timer,
two DMA controllers, the real-time clock and 256 bytes of battery-backed RAM,
port ``0x92`` and the reset control register. Function 1 is an IDE
controller, function 2 a USB host controller and function 3 the power
management and SMBus block. On the Visual Workstation it is device 4 of bus 0, behind the
Lithium host bridge B (*software expectation*, system firmware 1.1005). The board
wires the chip differently from a PC: the interrupt controller output, the
IDE interrupts and the power-management interrupt go to the board's own
interrupt controller, the board supplies the general-purpose input pins, and
the flash that holds the system firmware sits behind the chip's BIOS chip
select. This page covers the registers the board's software touches, how the
model differs from QEMU's stock PIIX4, and the model's limits.

The rating words are on :ref:`sgi-ratings`. Statements about "the model"
describe the device model, not the hardware. Where the model differs from a
source, both values are given and the model's is an *approximation*.

Sources
=======

The datasheet is Intel, *82371AB (PIIX4) PCI-to-ISA / IDE Xcelerator*, order
number 290562-001, April 1997, marked preliminary, 284 pages. Its page
numbers below are the printed ones, which equal the page numbers of the file.
The specification update is Intel, *82371AB PIIX4, 82371EB PIIX4E, 82371MB
PIIX4M Specification Update*, document 297738-017, January 2002, which
corrects the datasheet, and wins where the two differ. Both give
*established* facts for the chip. The page cites the update as "update".

How the Visual Workstation uses the chip comes from the board page and from
the chips repository (``github.com/jamesbraid/chips``):
``software/firmware/visws/boot-path.md``, ``software/visws/nt-hal.md`` and
``software/visws/emulator-requirements.md``. They record what the system
firmware (release 1.1005), Linux (kernels 2.2 to 3.14) and SGI's Windows NT
4.0 hardware abstraction layer (the "HAL") do to the chip. Those facts are
*software expectation*. The board's strap and pin choices come from no
source and are *unknown* unless a row says otherwise.

Where this machine uses it
==========================

The system firmware's boot block writes nine bytes to function 0 and then two
to function 3, through the host bridge's configuration window (*software
expectation*): registers ``0x04`` = ``0x0f``, ``0x4e`` = ``0xf4``, ``0x60`` =
``0x09``, ``0x69`` = ``0xf2``, ``0x76`` = ``0x0c``, ``0x77`` = ``0x0c``,
``0xb0`` = ``0x4d``, ``0xb3`` = ``0x60`` and ``0xcb`` = ``0x25`` in function
0, then ``0x40`` = ``0x0f80`` and ``0x80`` = ``0x01`` in function 3. The main
module's function 3 attach then writes the SMBus base ``0x0fd0``, the host
configuration ``0x09``, power management enable ``0x0100`` and control
``0x1401`` and general-purpose enable 0, and makes one six-byte SMBus block
write to slave ``0x69`` through the block at ``0xfd0`` (*software
expectation*, read in full: :re:`chips devices/piix4/README.md#what-the-firmware-the-hal-and-linux-do-to-it
@e11ddacbf4b8; software expectation; software`). The self-test later clears and sets bit 0 of ``0xcb``, writes the dword
``0x25000000`` to ``0xc8`` and reads the general-purpose input byte at port
``0xfb2`` for the board type. Linux reads the same byte, powers off through
the control word at ``0xf84`` and reboots through port ``0xcf9``. The HAL
reads the status, enable and control words at ``0xf80`` to ``0xf84``, reaches
the extended clock RAM at ports ``0x72`` and ``0x73`` and writes a latch at
``0xfb5`` (*software expectation*, system firmware 1.1005, Linux and the
HAL). The board page gives the details of each.

Writing ``0xb3`` = ``0x60`` sets GENCFG bits 30 and 29, which turn the
RTCALE and RTCCS# pins into general-purpose outputs (*established*, datasheet
p. 65). That fits the internal clock being the board's clock
(*inferred*; the Super I/O also holds a clock, so which one the board uses is
*unknown*).

What the stock model does and lacks
===================================

The model is a subclass of QEMU's stock ``piix4-isa`` function 0, which
creates the other three functions, the 8259 pair, the 8254, the DMA
controllers and the clock. The table lists each register this machine needs,
what the stock part does with it and what the subclass adds. "Plain storage"
means the stock part keeps the written byte and nothing reacts to it.

.. list-table::
   :header-rows: 1
   :widths: 22 34 44

   * - Register
     - Stock part
     - Subclass
   * - Function 3 base ``0x40`` (PMBA)
     - Plain storage, so ``0x0f80`` reads back ``0x0f80``. A reset sets only
       the low byte, to 1, and leaves the rest. It moves the block at the
       written base, masked to bits 15 to 6.
     - Bit 0 reads 1, bits 5 to 1 and 31 to 16 read 0. A reset returns the
       whole register to 1.
   * - Function 3 ``0x80`` (PMREGMISC), SMBus ``0x90`` and ``0xd2``
     - ``0x80`` bit 0 enables the block. A reset leaves the SMBus window
       enabled at the ``smb_io_base`` property.
     - A reset returns the SMBus base to 1 and the SMBus enable to 0.
   * - Power management block ``+0x30`` to ``+0x37``
     - Absent. The block holds the PM1 event, enable, control and timer
       registers and a few more, and reads elsewhere return the bus's
       unclaimed value.
     - GPIREG and GPOREG.
   * - Function 0 ``0xb0`` (GENCFG)
     - Plain storage, never reset.
     - Reset to 0, read-only bits, and bit 8 and the other pin-select bits
       choose which input pins read as general-purpose inputs.
   * - Function 0 ``0xcb`` (RTCCFG)
     - Plain storage, never reset, so it reads 0.
     - Reset to ``0x21``. Bit 2 maps the upper clock RAM bank, and bit 0
       connects the lower bank to ports ``0x70`` and ``0x71``.
   * - Function 0 ``0x4e`` (XBCS)
     - Reset to ``0x0003``. Plain storage.
     - Reserved bits read 0, and bits 9, 7, 6 and 2 drive the BIOS decode
       state.
   * - Ports ``0x70`` and ``0x71``
     - The MC146818 clock with its 128 bytes, always enabled.
     - The same clock, answering only while RTCCFG bit 0 is set.
   * - Ports ``0x72`` and ``0x73``
     - Unclaimed.
     - The upper 128-byte bank, behind RTCCFG bit 2.
   * - 8259 pair, 8254, DMA, ``0xcf9``
     - Standard parts. The pair's output is the named output ``intr``.
     - Unchanged.
   * - IDE function
     - Standard, but the variant raises its two channel interrupts on its own
       outputs.
     - The IDE function raises no PCI pin.
   * - USB function
     - Standard, with interrupt pin D.
     - Unchanged.
   * - Port ``0x92``
     - Not part of the stock southbridge. The PC machine creates it.
     - Not created. The board creates the stock port ``0x92`` device.

Power management
================

Base address and enable
-----------------------

PMBA is the dword at function 3 register ``0x40``. Bits 15 to 6 hold the
index register base (I/O address bits 15 to 6), bits 5 to 1 read 0, bit 0 is
read-only and hardwired to 1, and bits 31 to 16 are hardwired to 0
(*established*, datasheet p. 120). Its reset value is ``0x00000001``
(*established*, p. 120). Writing ``0x0f80`` therefore reads back ``0x0f81``
(*established*, p. 120; *software expectation*, system firmware 1.1005, which
writes it). PMREGMISC at ``0x80`` has bit 0 as the I/O space enable, reset
to 0, and "when disabled, all I/O accesses associated with the Power
Management Base Address register" go unclaimed (*established*, p. 134).
The firmware sets it to 1 after the base (*software expectation*). A wrong
base leaves the block reading all ones (*software expectation*, system
firmware 1.1005).

The SMBus base ``0x90`` resets to ``0x00000001`` and the SMBus host
configuration ``0xd2`` to ``0x00``, with the host controller disabled
(*established*, p. 135). The firmware writes neither
(*software expectation*).

General-purpose input and output
--------------------------------

The two registers sit in the power management block, and the base moves them
(*established*, datasheet pp. 147 and 148).

.. list-table::
   :header-rows: 1
   :widths: 14 14 16 56

   * - Offset
     - Name
     - Reset
     - Behaviour
   * - ``+0x30`` to ``+0x32``
     - GPIREG
     - n/a
     - Read only, byte reads only. Bits 21 to 0 are the logical value on the
       pins GPI21 to GPI0. Bits 23 and 22 are reserved.
   * - ``+0x34`` to ``+0x37``
     - GPOREG
     - ``0x7fffbfff``
     - Read and write, byte accesses only. Bits 30 to 0 are the value
       driven onto the pins GPO30 to GPO0, and a read returns the last value
       written. Bit 31 is reserved.

Reads of GPIREG have no reset value ("XXh") because they follow the pins
(*established*, p. 147). The GPOREG reset value is ``0x7fffbfff``
(*established*, p. 148 and update erratum 3, p. 23: the update says the
register "incorrectly defaults" to it instead of zero, and that the datasheet
now states it). Port ``0xfb2`` is GPIREG byte 2, bits 5 to 2 of which are
GPI21 to GPI18 and bits 1 and 0 GPI17 and GPI16 (*established*, Table 1,
p. 36), and bits 7 and 6 of it are reserved (*established*, p. 147). The
firmware reads ``(inb(0xfb2) >> 2) & 0xf`` as the board type, which is 0 on a
320 and 1 on a 540 (*software expectation*, system firmware 1.1005). The
pins GPI21 to GPI13 and GPI1 are not multiplexed and always read as inputs
(*established*, Table 1, p. 36). Which pins the board ties to which level is
*unknown* except through that read. Port ``0xfb1`` bit 7 is GPI15, which the
boot block reads as a floppy-recovery request (*software expectation*).

GPOREG byte 1 at ``0xfb5`` resets to ``0xbf``, and its bit 0 is GPO8, a
non-multiplexed output (*established*, Table 2, p. 37). Byte 3 at ``0xfb7``
has bit 4 as GPO28, also non-multiplexed and always an output
(*established*, p. 38). The firmware clears GPO28, pulses it once during
the self-test and does a read-modify-write on the byte, and the HAL writes
``0xfb5`` (*software expectation*). What GPO28 drives on the board is
*unknown*.

A pin shared with another function reads as a general-purpose input only when
the pin-select bit chooses it. The datasheet says the bit of a pin not
configured as an input "is indeterminate and may change randomly"
(*established*, p. 147). The select bits are in GENCFG and XBCS.

.. list-table::
   :header-rows: 1
   :widths: 14 22 20 44

   * - Input
     - Shared with
     - Select
     - Reads as an input when
   * - GPI0
     - IOCHK#
     - GENCFG bit 0
     - clear (the EIO bus mode)
   * - GPI2 to GPI4
     - REQA# to REQC#
     - GENCFG bits 8 to 10
     - clear
   * - GPI5
     - APICREQ#
     - XBCS bit 8
     - clear
   * - GPI6
     - IRQ8#
     - GENCFG bit 14
     - clear
   * - GPI7
     - SERIRQ
     - GENCFG bit 16
     - clear
   * - GPI8, GPI9, GPI10
     - THRM#, BATLOW#, LID
     - GENCFG bits 23 to 25
     - set
   * - GPI11
     - SMBALERT#
     - GENCFG bit 15
     - set
   * - GPI12
     - RI#
     - GENCFG bit 27
     - set

All of those facts are *established* (datasheet Table 1, p. 36, and GENCFG,
pp. 65 to 67). The reset value of GENCFG is 0, so GPI2 reads as an input
after reset and the three shared pins that default to another function do
not (*established*, p. 65). The firmware's ``0xb0`` write sets bit 0, so GPI0
is not an input afterwards (*software expectation*).

The model returns a bit of GPIREG as the board's pin level when the pin is an
input by the rule above, and 0 when it is not (*approximation*: the
datasheet calls the value indeterminate). It returns 0 for bits 23 to 22 and
for the byte at ``+0x33``, which the datasheet does not list. It drives the
output line for each GPO bit when the bit changes, whatever the pin's other
function (*approximation*: the datasheet gives the multiplexed outputs the
other function until GENCFG or XBCS selects the output, and no register
bit of the model stands for the other function). A write to GPIREG and a read of ``+0x33`` are logged as
guest errors. The datasheet allows only byte accesses, and the model splits a
wider access into byte accesses (*approximation*).

Special cycle and stop grant
----------------------------

The PIIX4 recognizes the shutdown special cycle on the PCI bus when the
command register's special cycle enable bit is set, and answers it by
asserting INIT (*established*, pp. 26 and 54). The stop grant cycle is the
one the processor issues after the chip asserts STPCLK#, which the chip does
for a read of the level 2 register or a suspend (*established*, pp. 138 and
204). Linux powers off on this board by
writing the suspend type 0 and enable ``0x2000`` to the control word at
``0xf84`` and, up to kernel 2.6.20, a special cycle through ports ``0xcf8``
and ``0xcfc`` for device 31 function 7 with data ``0x00120002``; its comment
says the PIIX4 needs it before it powers down (*software expectation*). Suspend
type 0 is soft off (*established*, p. 138). The stock power management block
powers the machine off on that write whether or not the special cycle
follows, and the model keeps that (*approximation*, since a real chip may
wait for the stop grant cycle: *unknown*). Special cycles reach the
chip through the host bridge, which the Lithium page covers, and the model
neither generates nor decodes one.

Clock and its RAM
=================

The chip holds a clock and 256 bytes of battery-backed RAM in two 128-byte
banks. The lower bank at ports ``0x70`` and ``0x71`` has the time and date
registers and four control registers in its first 14 bytes. The upper
bank at ports ``0x72`` and ``0x73`` is RAM only, reached by an index written
to ``0x72`` (bits 6 to 0; bit 7 mirrors the NMI enable of port ``0x70``,
which the datasheet calls reserved) and a data port at ``0x73``
(*established*, datasheet pp. 85 and 183 to 184 and update p. 13).

RTCCFG, at function 0 register ``0xcb``, resets to ``0x21`` (*established*,
pp. 67 and 68). Its bits are in the next table.

.. list-table::
   :header-rows: 1
   :widths: 10 28 62

   * - Bit
     - Name
     - Behaviour
   * - 5
     - RTC positive decode
     - 1 decodes ports ``0x70`` to ``0x73`` positively, 0 subtractively.
       Reset 1.
   * - 4
     - Lock upper RAM
     - 1 locks bytes ``0x38`` to ``0x3f`` of the upper bank until a hardware
       reset. Reset 0.
   * - 3
     - Lock lower RAM
     - The same for the lower bank. Reset 0.
   * - 2
     - Upper RAM enable
     - 1 sends accesses to ports ``0x72`` and ``0x73`` to the upper bank, 0
       forwards them to the ISA bus as bit 5 decides. Reset 0.
   * - 0
     - RTC enable
     - 1 sends accesses to ports ``0x70`` and ``0x71`` to the lower bank, 0
       forwards them to the ISA bus. The upper bank stays reachable when it
       is 0. Reset 1.
   * - 7, 6, 1
     - Reserved
     - Read 0.

The firmware writes ``0xcb`` = ``0x25``, which sets bits 5, 2 and 0, and
elsewhere clears and sets bit 0 (*software expectation*, system firmware
1.1005). The HAL sets bit 2 before it uses the extended bank (*software
expectation*, HAL). The datasheet describes an
access to ports ``0x72`` and ``0x73`` with bit 2 clear two ways. RTCCFG says
the access is forwarded to the ISA bus (*established*, p. 68). Table 5 (pp. 44
to 46, notes 3 and 4) lists ports ``0x72`` and ``0x76`` as aliases of the
index port and ``0x73`` and ``0x77`` as aliases of the data port, not
aliased if the extended RAM is enabled, and lists ports ``0x74`` and ``0x75``
as aliases with no such condition (*established*). The two cannot both hold,
and which is right is *unknown*. The model leaves ports ``0x72`` and ``0x73``
unclaimed with bit 2 clear and decodes none of ports ``0x74`` to ``0x77``
(*approximation*).

The model keeps the upper bank as 128 bytes of RAM that reads and writes
through ``0x72`` and ``0x73`` when RTCCFG bit 2 is set. A write to the index
port latches bits 6 to 0, and a read of the port returns ``0xff``, as the
stock clock does for its index port (*approximation*, because the datasheet
calls the index port write only and gives no read value). The bank keeps its
contents across a reset of the model and a change of RTCCFG bit 2, as
battery-backed RAM does (*established*, p. 183), and it is part of migration.
The index after a reset is *unknown*, and the model sets it to 0
(*approximation*). The lower bank, the time and date registers and the
clock's interrupt are the stock clock's.

RTCCFG bit 0 chooses which RAM answers at ports ``0x70`` and ``0x71``. With
it set, the PIIX4's lower bank answers. With it clear, the PIIX4 does not
decode the ports and the access goes on to the ISA bus (*established*,
p. 68), where the board's Super I/O answers with its own clock RAM
(:ref:`sgi-visws-pc87307`; *software expectation*: the firmware's
``dumpcmos`` command prints a "PiiX4 256 byte CMOS" and, given ``-3`` and
with bit 0 cleared around the reads, a "307 64 byte CMOS", and its self-test keeps a 16-byte tag
and a one-shot reset marker in the second RAM, system firmware 1.1005). The
firmware clears the bit only around those accesses and sets it again, and the
HAL never touches it. The model follows: with bit 0 clear the PIIX4's own
ports ``0x70`` and ``0x71``, including the NMI disable latch of port
``0x70``, do not answer, and an access reaches the Super I/O's RAM if its
clock device is active, or the bus's unclaimed value if not
(*approximation*). The PIIX4's clock keeps counting and keeps its RAM while
the ports are disconnected, and the upper bank stays reachable, as
RTCCFG describes it (*approximation*: the datasheet does not say whether the
internal clock keeps running with the bit clear). Which of the two clocks
the board uses for the time of day is *inferred* from the firmware and the
HAL using the PIIX4's. Bit 5 and the two lock bits are stored with no
effect, and setting a lock bit is logged (*approximation*).

An optional ``drive`` property backs the upper bank with a file of at least
128 bytes. The model reads the bank from it at start and writes each changed
byte back at once. That is the model's own addition, rated *approximation*;
the datasheet only says the RAM is battery-backed.

BIOS chip select
================

XBCS, at function 0 register ``0x4e``, resets to ``0x0003``
(*established*, datasheet p. 57). It enables the chip selects that this board
uses and does not use, and decodes the address ranges of the flash.

.. list-table::
   :header-rows: 1
   :widths: 8 40 52

   * - Bit
     - Name
     - Behaviour
   * - 9
     - 1-Meg extended BIOS enable
     - Forwards ``0xfff00000`` to ``0xfff7ffff`` to the ISA bus and
       generates BIOSCS# when 1.
   * - 7
     - Extended BIOS enable
     - Forwards ``0xfff80000`` to ``0xfffdffff`` when 1.
   * - 6
     - Lower BIOS enable
     - Forwards ``0xfffe0000`` to ``0xfffeffff`` (and ``0xe0000`` to
       ``0xeffff``) when 1.
   * - 2
     - BIOSCS# write protect
     - 1 generates BIOSCS# for writes as well as reads in the decoded
       region, 0 for reads only. Reset 0.
   * - 0, 1
     - RTCCS# and KBCCS# enable
     - Chip selects for ports ``0x70`` to ``0x77`` and ``0x60`` and
       ``0x64``. Reset 1 both.
   * - 8, 10, 5, 4, 3
     - APIC chip select, microcontroller location, coprocessor error,
       mouse and port ``0x61`` alias
     - Reset 0.
   * - 15 to 11
     - Reserved
     - Read 0.

Those facts are *established* (datasheet p. 58 and Section 8.1.3, pp. 155 and
156, Table 19). The top 64 KiB, ``0xffff0000`` to ``0xffffffff``, always
generates BIOSCS# and is always forwarded to the ISA bus, and the region
decodes positively or subtractively as the CONFIG2 strap says (*established*,
pp. 39 and 155). The firmware writes ``0xf4`` to XBCS, which sets bits 7, 6
and 2 along with the coprocessor error and mouse functions
(*software expectation*, system firmware 1.1005). That makes the whole
512 KiB at ``0xfff80000`` read from the flash and makes it writable by
the HAL's flash updates (*inferred*, from the bit meanings and the firmware's
write).

Which chip select decodes the flash at reset is not stated by any source. The
firmware writes XBCS only after code already runs from the flash, so the reset
decode is the datasheet's: the top 64 KiB through BIOSCS#, which holds the
reset vector at ``0xfffffff0`` (*inferred*). Whether the flash sits on
BIOSCS# is *inferred* from that and *unknown* otherwise.

The model exposes the decode state to the board as the read-only property
``bios-decode`` and as the four output lines ``bios-decode``, one per
region: the lower 64 KiB, the extended 384 KiB, the 1-Meg extended 512 KiB
and the write enable. It drives a line when a write to ``0x4e`` or ``0x4f``
changes the bit, and all four at reset. The top 64 KiB is always decoded, so
the model has no line for it. The other chip selects and functions are stored
with no effect, and the model logs a write that first sets bit 3, 4, 5, 8 or
10 (*approximation*). That the reset state is the top 64 KiB alone and
the full 512 KiB follows only the firmware's write is *inferred*.

Interrupts and the rest of function 0
======================================

The stock model's named output ``intr`` is the output of the master 8259,
and the board wires it (*software expectation*: the board takes the pair's
output as one level input to its own controller). The datasheet says the
primary and secondary channels use ISA IRQ 14 and 15 (*established*, p. 100),
and the board page says they go to the board rather than a PCI pin
(*software expectation*). The PIIX4 variant raises the two channel interrupts
on its own outputs instead of binding them to the 8259 inputs, and the board
connects them to Lithium inputs 4 (primary) and 2 (secondary; the 540 has
only the primary), the lines the HAL uses. The IDE function raises no PCI pin
(*approximation*). The USB function's interrupt pin is D, hardwired to ``0x04`` in its pin register
(*established*, p. 106), and the board wires it to its own entry
(*software expectation*). Function 3's interrupt pin register reads 0: the datasheet says pin A
(p. 120), the update says the register is not implemented and defaults to
0 (update p. 13), *established*.
The model's IDE function is the stock one. The USB function is the stock
controller in a small subclass, in which a global or host controller reset
written to the command register leaves the frame list base register alone
(*inferred*, an *approximation*: SGI's NT 4.0 USB driver writes the base once,
then resets the controller and starts the schedule without writing it again).
Whether the part keeps the register is *unknown*: the datasheet's reset value
is zero, and the driver's behaviour is the only evidence. A guest that expects
a reset to clear the base reads it back unchanged. A 32-bit write to the
command register restores it as well, because the controller takes the access
as two 16-bit ones, and a device reset still clears it; the qtest covers both.

Port ``0x61`` is the stock PC speaker device on the stock timer. Bit 4 toggles
on every read, where the PIIX4's refresh bit toggles with the refresh
request, and the NMI status bits and the speaker are not modelled
(*approximation*). The evidence is the firmware's embedded BIOS, which
polls bit 4 in a loop and never gets past it with the bit stuck
(*software expectation*, system firmware 1.1005), not the datasheet. A guest
that times anything with the bit sees reads, not time. The device is in the
machine's migration stream, so a snapshot saved before it was added does not
load.

Port ``0x92`` and A20 belong to the board: the boot processor never writes the port,
and the application processors set bit 1 (*software expectation*). The
datasheet's bit 1, FAST_A20, forces A20M# negated when 1, as the update's
documentation change 11 corrects (*established*, datasheet p. 87 and update
p. 54). The board creates the stock port ``0x92`` device and wires A20 itself,
so this model creates nothing there.

The reset control register at ``0xcf9`` is the stock model's. A write with
bit 2 set resets the machine, and Linux writes ``0x06`` (*software
expectation*). The datasheet's bit 1 selects a hard reset or a soft reset that
only asserts INIT (*established*, p. 88). The stock register keeps the bit and
resets the whole machine either way (*approximation*).

The stock power management function also maps a QEMU hot-plug interface at
fixed ports, one at ``0xafe0`` for the general-purpose events, ``0xaf00`` for
processors and, by default, ``0xae00`` for PCI devices. They are QEMU
conveniences, not PIIX4 registers, and no source says they are on the board
(*approximation*).

Model
=====

The model is the QEMU device ``sgi-piix4-isa`` in ``hw/i386/sgi/sgi-piix4.c``.
It is a PCI function 0 subclass of ``piix4-isa``, and the board creates it
the way a machine creates the stock one, with ``has-acpi`` on. It owns the
registers described above and leaves everything else to the stock model. The
properties are:

.. list-table::
   :header-rows: 1
   :widths: 24 12 64

   * - Property
     - Default
     - Meaning
   * - ``gpi-value``
     - ``0``
     - Level the board puts on the 22 general-purpose input pins, bit
       *n* for GPI*n*. It can change while the machine runs.
   * - ``bios-decode``
     - ``0``
     - Read only. Bit 0 is XBCS bit 6, bit 1 is bit 7, bit 2 is bit 9 and
       bit 3 is bit 2.
   * - ``drive``
     - none
     - A file for the upper clock RAM bank, of at least 128 bytes.

The output lines are two named lists. ``gpo`` has 31 lines, line *n* for
GPO*n*, and ``bios-decode`` has the four lines above. A line is 1 when
its bit is set.

All of the model's own state, which is the upper bank, its index, the
GPOREG value and the decode bits, is part of the device's migration
state. After a load the model drives every output line again. A reset
returns the registers above to the values in this page, keeps the upper bank,
and drives every line. It runs in the exit phase of the reset, after the stock
reset of function 0 and of the power management function.

Model limits
============

Each item below is an *approximation*, *inferred* or *unknown*, with what
would settle it.

.. list-table::
   :header-rows: 1
   :widths: 34 16 50

   * - Behaviour
     - Rating
     - What would settle it
   * - GENCFG's other functions: pin selects for outputs and clock lines, IDE
       pin tri-state and configuration, the Plug and Play decode and the
       alternate access mode, stored with no effect and logged when first set
     - *approximation*
     - A PROM trace of the firmware's later accesses, or a real machine
   * - Pins that are inputs only by the select bits read 0 instead of an
       indeterminate level, and the outputs follow GPOREG whatever the
       pin's other function
     - *approximation*
     - A read of GPIREG with the pin unselected on a real chip, or the
       board schematic
   * - Board strap levels: the GPI18 to GPI21 values on each product, the
       CONFIG1 and CONFIG2 strap levels (GENCFG bits 2 and 3 read 0)
     - *inferred*, *unknown*
     - The board schematic or a read of the registers on a real machine
   * - What GPO28, GPO8 and the other outputs drive
     - *unknown*
     - The board schematic
   * - Ports ``0x72`` to ``0x77`` with RTCCFG bit 2 clear
     - *approximation*, *unknown*
     - A read of ports ``0x72`` and ``0x74`` on a real chip, to settle the
       forward-or-alias conflict
   * - RTCCFG bit 5 and the two lock bits
     - *approximation*
     - A real machine, with and without the Super I/O clock
   * - Whether the internal clock keeps counting and keeps its RAM while
       RTCCFG bit 0 is clear
     - *approximation*, *unknown*
     - A read of the time registers on a real chip after a stretch with the
       bit clear
   * - Which clock the board uses
     - *inferred*
     - The board schematic, or a PROM trace of the clock's first accesses
   * - Flash on BIOSCS#; reset decode of the top 64 KiB only; that the
       region at ``0xfff80000`` follows the firmware's XBCS write
     - *inferred*
     - A bus capture of the first cycles after reset, or the board schematic
   * - Power off on the control write alone, with no stop grant cycle
     - *approximation*, *unknown*
     - A real machine
   * - Stock hot-plug ports and the reset control register's bit 1
     - *approximation*
     - Removing the ports from the stock part, and a bus capture of a
       processor-only reset
   * - Upper bank drive property
     - *approximation*
     - Not needed on hardware
   * - Wide accesses to the GPIO block split into byte accesses
     - *approximation*
     - A wide access on a real chip

Datasheet inconsistencies the model had to choose between
==========================================================

- Tables 1 and 2 (pp. 36 and 37) label GENCFG and XBCS as "PCI Function 1"
  registers. Both are function 0 registers (pp. 57 and 65). The model uses
  function 0.
- GENCFG bit 29 (p. 65) names the pin "GPO2" where Table 2 gives GPO24.
- The text of GPOREG's pin description (p. 36) says the outputs are
  controlled through "the GPIREG register ... at address PMBase+34h"; that
  is GPOREG.
- RTCCFG bit 2 forwards the ports to ISA, and Table 5 aliases them.
- The update's erratum 3 says GPOREG bit 31 has no output, where the
  datasheet gives the register a 32-bit width with bit 31 reserved. The model
  keeps bit 31 reading 0.

Tests
=====

``tests/qtest/sgi-piix4-test.c`` runs against a test-only machine,
``x-sgi-piix4-test``, that holds the device on a PCI bus with a configuration
mechanism 1 host. It checks the reset values of the registers above, the
base-address read-back and enable, the input and output ports through
the board's input property and the output lines, the select bits of the shared
inputs, the clock RAM bank behind RTCCFG bit 2 and its contents across a bank
switch, the lower bank's ports going silent while RTCCFG bit 0 is clear and
coming back with their contents, the XBCS decode lines and their reset, the
file-backed bank, and a migration round trip. ``tests/qtest/visws-test.c``
checks the two RAMs together on the full machine: a pattern written through
bit 0 set does not appear with it clear, and the reverse.
