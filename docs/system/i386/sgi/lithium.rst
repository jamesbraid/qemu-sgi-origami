.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-visws-lithium:

===========================================
Lithium: I/O chip with two PCI bridges
===========================================

Used in :ref:`sgi-visws-board`: the SGI Visual Workstation 320 and 540.

.. seealso::

   Platform page: :ref:`sgi-visws-board`. System side: :ref:`sgi-visws-cobalt`.

Lithium is the I/O chip of the Visual Workstation 320 and 540. It holds two
PCI host bridges, A and B, each with a window of its own in physical
address space, and an audio engine that talks to an AD1843 codec
(:ref:`sgi-ad1843`). The video input and output windows are on
:ref:`sgi-visws-video-io`. The Arsenic link also passes through the chip and
is not covered here.

SGI never released a Lithium specification. Every register below comes from
software that drives it, so most ratings are *software expectation*. The
rating words, the sources with their commits, the firmware images and the
meaning of "the model" are on the board page (:ref:`sgi-visws-sources`).

Sources
=======

In the chips repository this page draws on ``devices/lithium/README.md``,
``devices/lithium/audio.md``, ``devices/lithium/registers.md``,
``software/firmware/visws/firmware.md``, ``software/firmware/visws/boot-path.md``,
``software/visws/nt-hal.md``, ``software/visws/emulator-requirements.md``,
``platforms/visws/README.md``, ``platforms/visws/interrupts.md`` and the audio
questions in ``questions/visws-audio-open.md`` (cited below as "question"
and its number, at chips ``75fdecc2``). These
record what Linux, SGI's Linux and Windows audio drivers, SGI's Windows
layer (the "HAL") and the system firmware (the "PROM") do to this chip. In
the cobalt repository it draws on ``devices/cobalt-graphics/board-data.md``:
the hardware export of one running 320 (the "registry export"), which lists
its PCI resource windows and its Ethernet controller. The owner's guides
give the slots.

Identity
========

Each bridge answers 16-bit reads of ``0x10a9`` (SGI) at its window offset
``0x00`` and ``0x1002`` at ``0x02``. Linux reads both words and prints a
warning when they differ. The PROM's bridge set-up reads the 32-bit word at
``0x00`` of bridge A's window and compares it with ``0x100210a9``
(*software expectation*, PROM 1.0006; PROM 1.1005 drops the message; :re:`chips
devices/lithium/README.md#what-the-chip-is @a0754035dc21; software
expectation; software`). No Windows binary read
uses either identifier. The registry
export reports "Cobalt I/O: 005" and "PCI Bridge: 01" in the firmware's
revision text (*observed*). Which register holds either number is *unknown*.
The HAL reads the byte at ``+0x08`` and takes its value above zero to mean
the bus-number layout below (*software expectation*, HAL). The
model reads 1 there (*approximation*).

Bridge windows
==============

Bridge A is at ``0xfc000000`` and bridge B at ``0xfd000000``. Bridge A
carries the Ethernet controller and bridge B carries the PIIX4
(*software expectation*). Linux maps one page of each, the HAL and the PROM
4 KiB, and a Windows USB driver ``0x70`` bytes. The window must extend at least to the
configuration data register at ``+0xfc``. The extent is *unknown*. The
model decodes 4 KiB from each base (*approximation*).

Offsets below are from the bridge window. No reset value of any register is
established, so each is *unknown*: no source reads them before software has written them, and a
read after firmware start-up is not a reset value.

.. list-table::
   :header-rows: 1
   :widths: 10 8 46 36

   * - Offset
     - Width
     - Meaning
     - Rating
   * - ``0x00``, ``0x02``
     - 16
     - Vendor and device identification.
     - *software expectation*
   * - ``0x04``
     - 16
     - Command. The HAL writes ``0xffff`` while it sets up a bridge.
     - *software expectation*, HAL
   * - ``0x06``
     - 16
     - Status. The HAL writes ``0xf800`` when it sets up a bridge and
       ``0x2000`` after every configuration cycle. A standard header makes
       these bits write-one-to-clear and bit 13 the received master abort.
     - *software expectation*, HAL; the clear semantics
       *inferred*
   * - ``0x08``
     - 8
     - Revision. The HAL tests it above zero.
     - *software expectation*, HAL
   * - ``0x40``
     - 32
     - When the revision is 0 the HAL puts the bus number in the top byte.
       The model stores it as a plain word that resets to 0.
     - *software expectation*, HAL
   * - ``0x44``
     - 16
     - Bus numbers: the low byte is the bus the bridge owns, the high byte
       the highest bus behind it. Linux reads the low byte. The HAL writes
       the word.
     - low byte *software expectation*; high byte *inferred*
   * - ``0x46``
     - 16
     - Interrupt enable. See below. The PROM's self-test needs bits 13:8
       settable as well.
     - *software expectation*; bits 13:8 PROM 1.1005
   * - ``0x48``
     - 32
     - Error status. Software writes all ones to clear it.
     - *inferred*
   * - ``0x58``
     - 32
     - Written by the PROM: the boot block ORs in the low five bits, the
       self-test needs bits 1:0 to toggle, and the main module then stores
       ``0x81f``, which is the final value after a normal boot. The meaning
       is unknown.
     - *software expectation*, PROM 1.1005
   * - ``0x60`` to ``0xdc``
     - 32
     - Thirty-two words, one per PCI device number on the bridge's bus
       (*inferred*, from the loop's shape). The PROM sets up the first five,
       and its device scan changes the word of a QLogic ISP2100 adapter. The
       meaning is unknown.
     - *software expectation*, PROM 1.1005
   * - ``0xf8``
     - 32
     - Configuration address.
     - *software expectation*, HAL
   * - ``0xfc``
     - 8, 16, 32
     - Configuration data.
     - *software expectation*, HAL

Whether registers exist at ``0x4a`` to ``0x54``, at ``0x5c`` and at ``0xe0`` to
``0xf4``, and what they do, is *unknown*: that is the range chips shows no
program accessing. The model's stored span is not the same: it stores every
written bit of the command word
(``0x04``), ``0x44`` to ``0x4b``, ``0x58`` to ``0x5b`` and ``0x60`` to
``0xdf`` and ``0x40`` to ``0x43`` and reads it back, except that ``+0x48``
clears the bits written as ones (*inferred*, from the PROM's all-ones stores)
and no error ever sets it.
It makes the status word (``0x06``) write one to clear, and
reads 1 at ``0x08``. It logs a write to the identification words, and logs
every access to ``0x4c`` to ``0x57``, ``0x5c`` to ``0x5f``, ``0xe0``
onward and every other offset as unimplemented, with reads giving 0
(*approximation*). Access widths other than those in the table are
*unknown*; the model accepts 8, 16 and 32 bits at every offset of the 4 KiB
window.

Two words sit outside a standard header: the bus number and interrupt enable
(a Linux comment calls them "not a standard PCI?", *software expectation*). Linux disables its
standard host bridge check on this machine with the comment that the Lithium
bridges are non-standard (*software expectation*).

Firmware set-up
---------------

For both bridges the boot block ORs ``0x1f`` into ``+0x58``, the self-test
checks that bits 1:0 can be set and cleared, and the main module's set-up
writes ``0xffffffff`` to ``+0x48`` and ``0x81f`` to ``+0x58``, so the final
value of ``+0x58`` is ``0x81f`` (*software expectation*, PROM 1.1005; PROM
1.0006 does the same). For each of the first five words ``+0x60``,
``+0x64``, ``+0x68``, ``+0x6c`` and ``+0x70``, which are PCI devices 0 to 4, it
writes ``(old & 0xfffffbc1) | 0x400 | 0x20c2``,
where ``0x400`` is applied unless a firmware setting turns coherent DMA off
and ``0x20c2`` only on Lithium generation 5 or later and unless a firmware
setting turns stream buffering off. When its device scan finds a QLogic
ISP2100 Fibre Channel adapter (vendor ``0x1077``, device ``0x2100``) at
function 0 of any device number, it clears bits 7:6 and sets bits 9:8 of the
word at ``0x60 + 4 * device`` in the window of that bus, bridge B for bus 0
and bridge A for the others (*software expectation*, PROM 1.1005). The
meaning of bits 9:8 is *unknown*. The writes are the same in both
releases. PROM 1.0002 and 1.0004 also read-modify-write ``+0x40`` of each
window, which neither PROM 1.0005, 1.0006 nor 1.1005 does: bit 5 on both
bridges and ``0x01`` in the top byte of bridge A. The model stores ``+0x40`` as
a plain word that resets to 0, so the HAL's read of the top byte finds 0
(*approximation*). The meanings of the bits are named only by the two settings:
``0x400`` is coherent DMA and ``0x20c2`` stream buffering (*inferred*), and
the thirty-two words are likely per-device DMA controls (*inferred*, with no
register source). The model stores every written bit and reads it back, as the PROM
does when it writes and then reads the dwords (*approximation*). Software
also treats ``+0x44`` and ``+0x45`` as write-then-read-back bytes (*software
expectation*, PROM 1.1005).

The generation comes from the byte at ``+0x08`` of bridge B and a 32-bit word
in a Lithium-side block at ``0xff01c004``. The generation is 1 when the byte
is zero and otherwise 2, 3, 4 or 5 when the word is ``0x35c0194c``,
``0x35f7357f``, ``0x363e4470`` or ``0x366c3dfb``. Those four are Unix times
of 30 July, 10 September, 2 November and 7 December 1998, so the word is a
build stamp (*inferred*). A word above ``0x366c3dfb`` gives generation 6 and
one below ``0x35c0194c`` that is none of the four gives ``-2``
(``0xfffffffe``). The callers compare the result unsigned, so both count as
generation 5 or later for the DMA bits (*software expectation*, PROM 1.1005,
unreviewed ARC read). The registry export reports "Serial I/O: 366c3dfb" in
its revision text (*observed*), and that the revision text prints the word at
``0xff01c004`` is *software expectation* (PROM 1.1005, same pointer and offset). The model reads ``0x366c3dfb`` at ``0xff01c004``, a
non-zero byte at ``+0x08`` and so generation 5 (*approximation*, the one value
the export shows). What the word is and what the other bits do are *unknown*.
The Lithium specification, or a capture of the bridges' registers before and
after the writes, would settle them.

Before it hands over to the operating system, the PROM also disables the
PIIX4's four PCI interrupt routing registers and writes 0 and 6 to its two
edge and level control registers (*software expectation*, PROM 1.1005; see
:ref:`sgi-visws-board`).

Bus numbering
=============

The PROM numbers the buses itself, with a counter that starts at -1. It
gives bridge A the primary number ``0xff`` first, then bridge B bus 0, with
subordinate ``0xfe`` while it scans below it and then the highest bus it
allocated, and then bridge A the next number, 1 when nothing sits behind B,
with subordinate ``0xff``. It writes the primary number to the byte at
``+0x44`` and the subordinate number to the byte at ``+0x45`` (*software
expectation*, PROM 1.1005; PROM 1.0006 read the same). The
HAL does the same in its own order, and writes the word (*software
expectation*, HAL). Linux 2.6 reads both bridges and treats B's
number as the PIIX4's bus. Linux 2.4 reads B's number only, and scans the
same bus twice if it is 0 (*software expectation*). The PROM addresses the
PIIX4 as bus 0 through bridge B's window (*software expectation*). Bridge B
is bus 0 and bridge A bus 1 (*software expectation*, PROM 1.1005), and the registry export agrees: it lists the I/O range
``0x10`` to ``0x7fff`` and memory translated to ``0xf4000000`` for its
first PCI bus and ``0x8000`` to ``0xffff`` and ``0xf0000000`` for its
second (*observed*). What a bridge holds in ``+0x44`` at reset is *unknown*.

The model resets the word to ``0xff00`` in bridge B and ``0xff01`` in
bridge A, and accepts writes to both bytes (*approximation*). A guest or
firmware that numbers the buses itself overwrites them.

Configuration cycles
====================

Two paths reach a device's configuration space.

**Through the window.** The HAL and the PROM write a 32-bit address to
``+0xf8`` and read or write the data at ``+0xfc``. The address has bit 31
set, the bus number in bits 23:16, the device number in bits 15:11, the
function in bits 10:8 and the dword-aligned register number in bits 7:2.
The bridge performs a type 1 cycle for its own bus. A byte or halfword
access at ``+0xfc`` to ``+0xff`` picks the lane by its low address bits.
All of this is *software expectation* (HAL; PROM 1.1005), but the lane rule is *inferred*. The PROM also writes bytes at
``+0xfc`` to ``+0xff``. The HAL reads a slot it has judged absent as all
ones without touching the bus. The PROM uses this path for the PIIX4 in its
boot block and self-test (see :ref:`sgi-visws-board`), and its main module
sends the stop-grant special cycle through it too: address ``0x8000ff00``
(bus 0, device 31, function 7, register 0) at ``+0xf8`` and ``0x120002`` at
``+0xfc`` (*software expectation*, PROM 1.0006).

**Through ports.** Linux uses the PC mechanism, ports ``0xcf8`` and
``0xcfc``, with the bus numbers above and no other mechanism, and writes the
PIIX4's stop-grant special cycle through ``0xcfc`` at power-off. The PROM
uses ports ``0xcf8`` and ``0xcfc`` against the PIIX4 as well, with a
32-bit address and an 8-bit data access at ``0xcff``, and its generic
routines use them for other devices. The ports reach the same PIIX4 registers
as the window, and a model that gets them wrong costs the PROM its CMOS marker
handling and the PIIX4's register ``0xcb`` bit 0, without a halt (*software
expectation*, PROM 1.1005). The HAL uses the window and never
the ports. Whether
the ports decode the bus number to choose a bridge, or reach one bridge
only, is *unknown*. Whether the window of one bridge accepts a cycle for the
other bridge's bus is *unknown*.

Bus 0 is bridge B for the PROM, and a different assignment misplaces devices
(*software expectation*, PROM 1.1005). The model routes both paths
to one PCI configuration space per bus by the bus number in the address: a port cycle for bus 0 reaches bridge B and for bus 1
bridge A, and a window cycle reaches the bridge's own bus and any bus behind a
PCI-to-PCI bridge on it, found through the secondary bus registers, as the
PROM's scan needs. A window cycle for the other bridge's bus ends in a master
abort (*approximation*). A read or a write of a device that does not
answer sets bit 13 of ``+0x06`` and a read returns all ones (*inferred*,
from the standard header). A configuration address with bit 31 clear reads
all ones without an abort and ignores writes, and a port cycle for a bus no
bridge owns reads all ones and sets no status (*approximation*). A write of
``0x120002`` to the data register after address ``0x8000ff00`` is the
stop-grant special cycle: the model accepts it and logs it as unimplemented,
and does not deliver it to the PIIX4 (*approximation*). The model keeps no
other error state.

Memory and I/O windows
======================

Each bridge maps a PCI memory range of 64 MiB, ``0x80000000`` to
``0x83ffffff`` on the PCI side, into the processors' physical address
space. The HAL holds the same range for both buses (*software expectation*,
HAL; the layout of its records is *inferred* from their use).
The PROM maps the two ranges at ``0xf0000000`` for bridge A and
``0xf4000000`` for bridge B, 64 MiB each, and gives its root bridge objects
the I/O bases ``0x9000`` for A and ``0x1000`` for B (*software expectation*,
PROM 1.1005; PROM 1.0006 read the same). The registry export of one 320
shows where each range appears in physical address space (*observed*). No
export of a 540 is held, so the 540's windows are the model's choice
(*approximation*):

.. list-table::
   :header-rows: 1
   :widths: 20 28 28 24

   * - Bridge
     - PCI memory
     - Physical address
     - I/O ports
   * - B, bus 0
     - ``0x80000000`` to ``0x83ffffff``
     - ``0xf4000000`` to ``0xf7ffffff``
     - ``0x10`` to ``0x7fff``
   * - A, bus 1
     - ``0x80000000`` to ``0x83ffffff``
     - ``0xf0000000`` to ``0xf3ffffff``
     - ``0x8000`` to ``0xffff``

The HAL's records carry the offsets ``0x74000000`` for bridge B and
``0x70000000`` for bridge A (*software expectation*, HAL). Added to the PCI
address they give the same physical addresses (*inferred*). The PROM, the HAL's records and the export agree, so the
windows are consistent between a real 320 and both firmware images. The
model uses them (*approximation*, because the model's PCI memory range is
the one the HAL and the PROM use and nothing says the hardware decodes more
or less). The I/O ranges are the HAL's records, ``0x0000`` to ``0x7fff`` for B
and ``0x8000`` to ``0xffff`` for A, and the export's first range starts at
``0x10`` (*observed*). Whether a bridge decodes any memory or I/O range beyond
these, and what it does with an access it does not claim, are *unknown*.

The PROM maps further windows (*software expectation*, PROM 1.1005). Their roles are *unknown*:

.. list-table::
   :header-rows: 1
   :widths: 30 18 52

   * - Physical address
     - Size
     - Known use
   * - ``0xfc800000``, ``0xfd800000``
     - 8 MiB each
     - One window per bridge, A then B. Role not traced.
   * - ``0xf8000000``, ``0xf9000000``, ``0xfa000000``, ``0xfb000000``
     - ``0x80`` bytes mapped each, with a second 8-byte mapping each
     - Four video port windows. SGI's video input and output driver maps
       them, shares one 8-byte block at ``0xff001200`` between them, locks
       user pages and passes physical addresses, so the ports DMA by
       physical address. The decode extent is *unknown*. The block at
       ``0xff001200`` is the audio engine's time counter, and the four
       second mappings are the video time stamp pairs at ``0xff001340``
       (*software expectation*, chips ``809466e7``). The model keeps the
       registers and the pairs and moves test pixels (:ref:`sgi-visws-video-io`).
   * - ``0xff004000``
     - 3 pages
     - Lithium-side block. Not described.
   * - ``0xff018000``
     - 4 pages
     - On generation 5 the PROM copies 117 dwords into this window, only
       when the word at ``0xff01c004`` is at most ``0x36ffd62f``. What they
       are is not known (*software expectation*, PROM 1.1005).
   * - ``0xff01c000``
     - 1 page
     - Lithium-side block. The word at ``+0x04`` selects the generation.
   * - ``0xfe000000``
     - 1 page
     - The IEEE 1394 link's window. Which chip decodes it is *unknown*
       (:ref:`sgi-visws-ieee1394`).

The model decodes none of them except the word at ``0xff01c004``, the audio
pages, the four pages at ``0xff018000``, which accept and keep writes
(*approximation*), the video windows and the IEEE 1394 window, and logs the rest as unimplemented.

How the processors reach a bridge's I/O range, and whether the split of the
ports at ``0x8000`` is a decode or only a resource assignment, are *unknown*.
The model sends a processor's I/O access below ``0x8000`` to bridge B's
bus and one from ``0x8000`` up to bridge A's (*approximation*).

The HAL programs no inbound translation for a bridge (*software
expectation*, HAL). Whether a bus master's address reaches RAM
unchanged, and what translation, limit or snooping the bridges or Cobalt
apply, are *unknown*. The model maps a bus
master's address to the same physical address for any address below
``0x80000000`` and does not forward bus master accesses above that
(*approximation*). Peer access between the two buses is *unknown* and the
model refuses it. A read of PCI memory that nothing claims returns all ones,
the value a PCI master abort gives on a read (*approximation*: the standard
behaviour is assumed, and no source describes what the bridges return).

PCI-to-PCI bridges and resources are assigned by software. The PROM assigns
every base address register and bridge window itself through ports ``0xcf8``
and ``0xcfc`` before the operating system runs, bus 0 (bridge B) before bus 1
(bridge A). A memory base address register gets the window-relative offset
minus ``0x80000000`` (the 32-bit result), so the first one is ``0x80100000``,
and the CPU address is the offset plus ``0xf0000000`` for bridge A or
``0xf4000000`` for bridge B; I/O
starts at ``0x1000`` on bridge B and ``0x9000`` on bridge A. The board page lists
the order (*software expectation*, PROM 1.1005, prom-console-path page, not yet
re-reviewed; the address arithmetic, chips ``3bed10c1d586``). The HAL assigns the base address registers itself too. The model
assigns none (*approximation*), so it relies on the PROM or the guest.

Interrupt enables
=================

The PROM's self-test requires bits 13:8 of ``+0x46`` to be settable and
cleared as well, by testing the 32-bit word at ``+0x44`` with mask bits 29:24
and restoring it, so six more bits exist above the eight below. What drives
them is *unknown*, and nothing shows bits 15:14 (*software expectation*, PROM
1.1005). The HAL sets bits only. The model's plain 16-bit storage satisfies
the test.

The 16-bit register at ``+0x46`` holds eight enable bits: bit 0 to bit 4
for INTA of PCI device 0 to 4, and bits 5, 6 and 7 for the shared INTB, INTC
and INTD of the bridge (*software expectation*, the layout of the bits
*inferred*). Linux writes all of them on both bridges once at start-up and
never reads the register. The HAL sets one bit when it first enables a
line, for line numbers below 16: lines 0 to 7 in bridge A and lines 8 to 15
in bridge B, bit ``n & 7`` (*software expectation*, HAL). The
bit therefore gates the Cobalt line by its number, including lines carrying
the IDE channels, the USB function and the 8259 pair, whichever bus the
source is on (*inferred*). The HAL only sets bits and never clears one, so
the Cobalt entry's mask is the only way it disables a line (*software
expectation*, HAL). Lines 16 and up have no bridge bit.

What each bit does to a pending interrupt, whether it masks at the source,
and the register's reset state are *unknown*. Linux's 2.2 kernel writes
``0xffff``, later kernels ``0x00ff``. The model keeps ``+0x46`` as plain
16-bit storage, reset to 0, and reads bits 15:8 back. Only bits 7:0 gate:
it drives Cobalt entries 0 to 7 only while bridge A's bit n is set and
entries 8 to 15 only while bridge B's bit n-8 is set, whichever bus the
source is on (*inferred*). Entry 7 is both bridge A's shared line on the
oldest generation and the USB function from bridge B, device 4, pin D, so the
page gates by line number. The IDE channels and the 8259 pair reach the chip
as 16 input wires numbered by entry, and are gated like a PCI source: the
primary channel on input 4, the secondary on input 2 on the 320, and the
8259 pair on input 12. How a bridge presents a pending interrupt to Cobalt,
as one wire per source or encoded, is *unknown*. The model has one wire
per source and 16 outputs, one for each entry below 16.

Audio engine
============

The audio engine has three register pages at ``0xff001000``, ``0xff00f000``
and ``0xff010000``, each ``0x1000`` bytes long as mapped. Linux and a
Windows audio driver map the same three (*software expectation*). Only
the first page holds registers in general. The other two are used for one
word at ``0xff00f000 + 0x500`` and two at ``0xff010000 + 0x98`` and ``+0x9c``. Cobalt line 22 is the
audio interrupt according to Linux (*software expectation*); the Windows
driver connects no interrupt and polls (*software expectation*). The engine
is a block of registers at fixed physical addresses and not a PCI function:
the Windows driver never looks it up through PCI (*software expectation*),
and no PCI configuration space lists it (*inferred*, from that absence).
The PROM maps the two pages at ``0xff000000`` and, when the Lithium generation
is exactly 5, writes ``0x4100`` as a 32-bit store to offset ``0x1000``, which
is the host control register at ``0xff001000`` (*software expectation*,
PROM 1.1005; PROM 1.0004 to 1.0006 read the same, and PROM 1.0002
makes no such write). It is the PROM's only access to that window, and it
comes late in the main module's start-up, after the device scan and just
after the copy into the window at ``0xff018000``. Bit 14 is
the link-enable bit the Windows driver sets last, and what bit 8 does is
*unknown*. The PROM writes no codec register and starts no DMA, so on a
generation 5 board it enables the codec link and nothing more. The Windows
driver fails to load unless bit 2 of host control, the link failure bit,
reads clear from reset (*software expectation*, chips audio page). Linux
takes a host control read-back of exactly ``0x4000``, or with bit 1 set, to
mean there is no codec (*software expectation*). What a real engine reads
back is *unknown*. The model accepts the store and reads host control back as
the value written with bit 0 set once bit 14 is set, with bits 1 and 2 always
clear (*approximation*). A 32-bit write to a channel control word loads both of
that channel's byte-wide pointers from the word (*software expectation*, chips
audio page); the Windows driver's shadow copy always stores zero there. The RAM
window at ``0xff018000`` is 16 KiB and its contents are not cleared at reset.

The first page holds the following. Offsets are from ``0xff001000``. The
Windows driver reads and writes the host control, codec command and codec
data words as 16 bits, and the other registers are 32 bits. The ratings are
*software expectation* where the Linux and Windows drivers agree.

.. list-table::
   :header-rows: 1
   :widths: 12 88

   * - Offset
     - Meaning
   * - ``0x00``
     - Host control. Software writes ``0x8000``, ``0`` and then ``0x4000``
       to bring the codec link up; bit 2 clear means the link is good
       (Windows driver only).
   * - ``0x10``, ``0x14``
     - Interrupt status and mask. Bit 15 link error, bit 3 output trigger,
       bit 2 output underflow, bit 1 input trigger, bit 0 input overflow.
       Linux only: status is cleared by writing ones (*inferred*), and the
       model clears it so. The model sets bit 2 and bit 0 (below); the
       trigger bits and bit 15 are never set. The mask is plain storage and
       resets to 0 (*approximation*).
   * - ``0x18``, ``0x1c``
     - Codec command and data, 16 bits used. The command holds the register
       number in bits 6:0 and a read flag at bit 7. Bit 15 is busy. The
       model sets it only for a command issued while the codec is in INIT,
       until INIT clears (*inferred*, below).
   * - ``0x100``, ``0x104``, ``0x108``
     - Input channel: ring base, control, configuration.
   * - ``0x10c``, ``0x110``, ``0x114``
     - Output channel: ring base, control, configuration.
   * - ``0x200``, ``0x204``
     - Low and high words of a 64-bit microsecond counter.
   * - ``0x300``, ``0x304``, ``0x308``, ``0x30c``
     - Time stamp and sample count of the input and the output channel.

A ring base is the physical address shifted right by 8 with bit 29 set. A
ring is up to 8 KiB, 256-byte aligned, and read in 32-byte steps. The control
word carries a reset bit (31), a size code (30:28, the base-2 logarithm of
the ring size less 6), an enable bit (27), a trigger mask (26:24), a trigger
pointer (23:16), a read pointer (15:8) and a write pointer (7:0). The
configuration word carries the codec slot (6:4, which Linux sets to 2 and
the Windows driver leaves at 0), a direction bit (3, 1 for output), a stereo bit (2) and the format (1:0, 0 for 8-bit unsigned
and 1 for 16-bit two's complement). Software reads and writes each pointer
as one byte. All of this is *software expectation*. Four things are Linux
only: the interrupt status and mask, the trigger fields, the reset bit and
the slot and lock bits.

Two words outside this page are written by the drivers: the silence value at
``0xff00f000 + 0x500`` (``0x80808080`` for 8-bit samples, 0 for 16-bit) and
two zeroed words at ``0xff010000 + 0x98`` and ``+0x9c`` (*software
expectation*). Their function is *unknown*. The Windows driver's table
lists seven rows of channel registers, ``0x100`` to ``0x150``, and seven
rows of time stamp and count, ``0x300`` to ``0x334``, and uses two of each.
That the other five exist in the silicon is *inferred* from the table. The model's behaviour lives in ``rust/hw/i386/sgi-lithium-audio`` (the C
device owns the pages, guest memory and the host voice) and runs on the
virtual clock.

*Codec link and registers.* A write of ``0x8000`` to host control holds the
codec in reset: its registers return to the AD1843 data sheet's reset values
(:ref:`sgi-ad1843`), and a codec command is refused and logged while the link
is down or in reset. With reset released and bit 14 set, codec register 0
reads ``0xc001`` and INIT clears 600 microseconds later, the middle of the
data sheet's 400 to 800 (the range *established*, the point *approximation*;
the driver reads at 0, 1 and 2 ms). Linux checks INIT once, about 2
microseconds after releasing reset, and waits on the busy bit for at most two
jiffies first. The data sheet has the host poll INIT, so the busy bit must
cover the wait: the model holds a command written during INIT busy until INIT
clears, then runs it as of that moment (*inferred*, from the driver, the data
sheet and the driver working on real boards). A command written while another
is busy replaces it (*approximation*). Clearing PDNI in register 28 clears
PDNO 474 ms later, the data sheet's 470 ms power-up and 4 ms autocalibration
(the driver waits 486 ms and reads once more after 100 ms); setting PDNI sets
it 5 ms later (*approximation*, the data sheet gives typical times). The
codec accepts no write while INIT is set, so a held write lands after it
clears. While PDNO is set only registers 16 to 24, 26 and 28 do
(*established*, data sheet). A read of register 1 clears it. A write keeps
only the bits the data sheet's field tables define, using the O2 codec page's
masks (*approximation*). The codec does not return its mixer registers to
their defaults at power-down (*approximation*), and registers 29 to 31 read
0.

*Rings.* Input is channel 0 and output channel 1 (*software expectation*, both
drivers). A ring is flat at ``(base & 0x1fffffff) << 8``, ``64 << size code``
bytes long, stepped in 32 bytes. A row runs at the sample rate of the clock
generator that codec register 15 gives its converter: output follows DAC1
(bits 9:8) and input the ADC (bits 1:0), a selector of 0 meaning the fixed
48 kHz, and the rate is the value in hertz in register 17, 20 or 23. NT puts
the ADC on generator 1 and DAC1 on generator 2, Linux the other way, and the
model honours either (*inferred*, from the data sheet and both drivers). A
generator that register 28 has not enabled gives no clock, and neither does a
link that is down (*inferred*). Rates are held to the data sheet's 4 to
54 kHz and the mode registers' video lock is not modelled (*approximation*).
An enabled output row advances its read pointer by whole steps at that rate
while the write pointer is ahead of it, and plays the bytes. When it catches
up it holds the pointer, sets status bit 2 and keeps no credit for the idle
time (*approximation*: what a real engine repeats or does with its pointers
at an underflow is *unknown*, question 3). An enabled input row fills the
ring with what the ADC converts (the host input, below; zeros for 16-bit
data and ``0x80`` for 8-bit when the host has delivered nothing) and
advances its write pointer, leaving one step free, and sets status bit 0 when
it would overflow (*approximation*). The
trigger pointer and mask are stored and raise nothing (*unknown*, question 2).
Format 0 is 8-bit unsigned and any other value is taken as 16-bit; the
converter always runs 16-bit stereo, so the engine widens 8-bit and mono data
(*software expectation*). Bit 31 of a control word clears the row. A row's
count word adds the frames moved and its time stamp takes the counter's low
word at the last step; software may load both (*inferred*). The three odd
words on the other two pages are plain storage.

*Time counter.* The words at ``0x200`` and ``0x204`` are one 64-bit count of
microseconds since the machine's reset. It advances from the virtual clock at
1 MHz, and a store to either word loads that half (*inferred*: chips audio
page; the time driver zeroes both at load). Reads do not tear across a carry
(question 9).

*Interrupt.* The sysbus line is high while status and mask share a bit, and
the Visual Workstation machines wire it to Cobalt entry 22 (*inferred*). The
mask resets to 0 and no shipped Windows driver changes it.

*Host audio.* The output row plays through the ``audiodev`` property of
``sgi-lithium-audio``, as 16-bit stereo at the row's rate, while DAC1 is
powered (register 27 bit 8) and the codec is out of INIT and PDNO; the voice
is reopened when the rate changes. The input row records from the same
backend as 16-bit stereo at the ADC's rate, while it is enabled. The ring
reads silence until the host has delivered 20 ms, and again if it runs dry;
when the ring is not emptied the model keeps the newest 40 ms of host audio and
drops the rest (*approximation*: a real converter has no such buffer). A restore leaves one silent
gap in a running recording, the head start plus the host's own start. A
backend with no input leaves the ring at silence. With no property the default
audio backend is used if there is one, and with none the engine runs silently.
For example ``-audiodev wav,id=a,path=out.wav,input-path=in.wav -global
sgi-lithium-audio.audiodev=a`` plays to ``out.wav`` and records ``in.wav``.

*Mixer and input.* The codec's levels act on the host streams as the table
below lists. The rating of each line is for the register's meaning; that the
model applies it to a host stream is the model's choice.

.. list-table::
   :header-rows: 1
   :widths: 30 20 50

   * - Fact
     - Rating
     - Source
   * - ADC source, left in register 2 bits 15:13 and right in 7:5: 0 line, 1
       microphone, 2 to 4 auxiliary 1 to 3, 5 mono input, 6 and 7 the DAC1
       and DAC2 outputs. ADC gain is 1.5 dB a step in 11:8 and 3:0, and bits
       12 and 4 add 20 dB for the microphone.
     - *established*
     - AD1843 data sheet, :ref:`sgi-ad1843`
   * - The drivers choose the source by storing register 2 whole: ``0x4040``
       for auxiliary 1, ``0x6060`` for auxiliary 2 and ``0x2020`` for the
       microphone, each with the gain nibbles from the record level, and
       toggle the boost with an exclusive-or of ``0x1010``. With no stored
       mixer settings register 2 is written 0 (line). The NT 4.0 guest used
       here replays stored settings at start-up and ends on the microphone
       with the 20 dB boost (register 2 ``0x3737``), which clips a normal
       host signal; that default holds only on a guest set up that way.
       Register 25 is stored ``0x00a0`` for the loopback control, which
       feeds the ADCs from DAC1.
     - *software expectation*
     - Windows 2000 5.2.2 driver (chips ``devices/lithium/audio.md``);
       the 1999 and 5.2.2 NT 4.0 builds issue the same writes
   * - The control panel's Line In is auxiliary 1, CD Audio is auxiliary 2
       and the microphone is the microphone input.
     - *inferred*
     - The driver pairs each mixer line with one source code, one mix
       register and one record gain; the labels come from its control names.
       Which codec pin each connector reaches is *unknown*.
   * - Output volume is register 9 (output gain, 12 dB less 1.5 dB a step,
       mute in bits 15 and 7). The driver stores 31 less the top five bits of
       the mean of the master and Wave Out volumes, so neither has a register
       of its own. Line in, CD audio and microphone volume are registers 4, 5
       and 7; master mute sets the mute bits of 9, 4, 5 and 7 together. The
       driver's first write of 9 is ``0x0808``, 0 dB and unmuted. The NT 4.0
       guest used here then replays stored settings and ends start-up at
       ``0x1010``, -12 dB, so the master slider now sets the host level and
       such a guest plays 12 dB quieter than before the model applied it.
     - *software expectation*
     - Windows 2000 5.2.2 driver
   * - Register 9 resets to ``0x8888``, muted. Register 11 attenuates DAC1
       digitally, 1.5 dB a step with a mute bit per side.
     - *established*
     - AD1843 data sheet
   * - The NT driver never writes register 11; Linux clears its mute bits at
       start-up.
     - *software expectation*
     - NT 4.0 access log of the guest used here; public 2.6.14.3 ``vwsnd.c``,
       read as a stand-in for 2.6.0-test2
   * - The one host input stands for line, microphone and auxiliary 1.
       Auxiliary 2 and 3, the mono input and the DAC outputs read silence,
       and so does a converter that register 27 has not enabled or that
       register 25 feeds from a DAC. The model logs once per recording
       when an enabled converter selects one of those sources.
     - *approximation*
     - No source says what the board's connectors carry
   * - A mono input row takes the mean of the two converted sides, and an
       8-bit row the top byte.
     - *approximation*
     - What the engine does with a mono row is *unknown*
   * - The output stream is scaled by registers 9 and 11 and the input by
       register 2, in 16.16 fixed point, and clips at the host's full scale
       where the codec's +12 dB gain would exceed it.
     - *approximation*
     - The data sheet's formulas; the codec's analog headroom is *unknown*

The model does not mix the analog inputs into the outputs (registers 4, 5 and
7 are stored but a line in does not reach the speakers), does not set the
peak flags of register 1, which no driver reads, and does not apply the
headphone, mono and all-mix mutes of register 8 or the DAC2 path.

*Migration.* The state is versioned and complete, and its times are moved to
the destination's clock. Samples still waiting for the host voice are not
carried.

*Guest check.* SGI's Windows NT 4.0 driver (the 1999 build, "Silicon Graphics
Sound 1.1") and its Windows 2000 driver (5.2.2) install from SGI's media on the
model, start at the next boot, list a playback and a recording device, play the
start-up sound and a wav file through ``-audiodev wav`` as 44.1 kHz stereo, and
let Sound Recorder record. Neither
logged an unmodelled access.

A test program that plays 1000, 440, 1500 and 2000 Hz tones at 44.1, 22.05,
11.025 (8-bit mono) and 48 kHz through ``waveOut`` reaches the wav file at the
requested frequency to 0.1 Hz and, in Windows 2000, at the requested length.
The NT 4.0 driver marks a buffer done when its last byte is in the ring, so a
program that closes the device at once loses up to a ring's worth at the
end (0.7 s at 11 kHz 8-bit); waiting before the close plays all of it
on the model.

A test program that records through ``waveIn`` from a looped 44.1 kHz WAV of
1000 Hz on the left and 600 Hz on the right gets both tones at 1000.0 and
600.0 Hz, at 44.1 and 22.05 kHz, in NT 4.0 and Windows 2000. It writes the
recording to a file, reads it back and plays it to the output wav. Line In and
Microphone in the mixer's wave-in control record the tones at the level the
record gain gives; CD Audio and Loopback Monitor record zeros, and the model
logs that. Stepping the master volume through the mixer API gives output peaks
of 0, -6, -12, -18, -21 and -34.5 dB against the first step, the data sheet's
1.5 dB a step applied to the driver's mean of the master and Wave Out volumes,
and master mute silences the output on the model. Sound Recorder itself was not run for the new path.

SGI's Linux 2.6.0-test2 kernel, booted through the PROM with the INIT change
above, prints no ``AD1843 won't initialize``, takes interrupts on line 22,
opens ``/dev/dsp`` and plays 1 s of 1000 Hz to the wav file at full level, so
it unmutes DAC1 itself (on the model, with the output levels above applied). Its
driver writes past the end of its software buffer when one ``write`` straddles
the wrap, which a 4096-byte write size avoids (driver behaviour, not the
model).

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
   * - Reset values of the bridge words ``+0x04``, ``+0x06``, ``+0x40`` and
       ``+0x46`` (all 0), which the PROM never writes
     - *approximation*
     - A read-only sample from the PROM monitor (its ``dump``, ``get`` or
       ``ioread``) after power-on and before any operating system has run,
       or the Lithium specification
   * - Reset values of the registers the firmware writes before anything
       reads them (``+0x44``, ``+0x48``, ``+0x58``, ``+0x60`` to ``+0xdc``)
       and of the audio registers (all 0). No reset value of any Lithium
       register is established.
     - *approximation*
     - The Lithium specification only, since a sample would read what the
       firmware wrote
   * - Window extent and access widths. The model stores ``0x04``, ``0x44``
       to ``0x4b``, ``0x58`` to ``0x5b`` and ``0x60`` to ``0xdf`` and logs
       the gaps ``0x4c`` to ``0x57``, ``0x5c`` to ``0x5f`` and ``0xe0``
       onward. Chips shows ``0x4a`` to ``0x54``, ``0x5c`` and ``0xe0`` to
       ``0xf4`` unaccessed, so whether those registers exist is unknown.
     - *approximation*, *unknown*
     - The specification
   * - Meaning of ``+0x40``, ``+0x48``, ``+0x58`` and ``+0x60`` to ``+0xdc``
     - *unknown*
     - The specification, or a capture of the registers before and after
       the PROM's writes
   * - Bus numbers at reset
     - *approximation*
     - A capture of a real machine straight after reset
   * - Decode of port-based configuration cycles across two bridges, and of
       a cycle for another bridge's bus
     - *unknown*
     - The specification or a reviewed PROM reading
   * - Error reporting, parity, master abort, unclaimed PCI memory reading all ones
     - *approximation*
     - The specification
   * - PCI memory and I/O windows for a machine other than the 320 export
     - *approximation*
     - An export from a 540, or a capture of the bridges' registers
   * - Roles of the windows the PROM maps, the generation word beyond its
       one value
     - *unknown*
     - A reading of the PROM code that uses them, or the specification
   * - Inbound DMA translation, peer access
     - *approximation*
     - The specification
   * - Interrupt enable reset, what a bit masks, wire encoding
     - *approximation*
     - The specification or a HAL read of the bridge's pending state
   * - What an output ring does at underflow and an input ring at overflow;
       when the status bits set and whether they show the raw condition
       (questions 2 and 3)
     - *approximation*, *unknown*
     - The audio specification, or a log of a real engine's status word
   * - The trigger pointer and mask, the interrupt mask's reset value and
       whether line 22 is the audio line (questions 2 and 8)
     - *unknown*
     - The audio specification, or a Linux boot with a log of the status word
   * - The serial slot field (question 1), channel rows 2 to 6 and the three
       odd words (question 5), and DMA reach above 4 GiB (question 6)
     - *unknown*
     - The audio specification
   * - How long a codec transfer keeps the busy bit once INIT has cleared, and
       what happens with the codec absent (question 4). The model holds busy
       through INIT only.
     - *inferred*, *unknown*
     - The audio specification
   * - The counter's unit and base, and torn reads near a carry (question 9)
     - *inferred*, *unknown*
     - Two reads of a real machine's counter a known time apart
   * - Host control bit 8
     - *unknown*
     - The audio specification
   * - Which connectors reach which codec inputs
     - *unknown*
     - The board's schematic or a recording of a known signal on each
       connector
   * - What the engine does with a mono input row
     - *unknown*
     - A capture of a known stereo signal through a mono row on a real
       engine
   * - The analog headroom behind the +12 dB output step
     - *unknown*
     - Measuring the output of a real board at a high register 9 gain
   * - Analog pass-through of line in, CD audio and microphone to the
       outputs, DAC2, the headphone and mono mutes, the loopback control, the
       peak flags, and the data sheet's reset-to-default rule at power-down
     - *approximation*
     - The data sheet's tables applied to the converters
