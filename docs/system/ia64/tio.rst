.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-tio:

TIO: the NUMAlink I/O node
==========================

The TIO is the I/O chip of the SGI Prism's graphics module: a node on the
NUMAlink network with an odd NASID of its own, two NUMAlink ports and room for
up to three corelet chips behind it. The ``sgi-tio`` device
(``hw/ia64/sgi-tio.c``) models its identity word, the node number a PROM writes
into it, its registers, the two network ports, and the windows
that reach a linked corelet. The ``altix4700`` machine builds one on its base
I/O blade (:ref:`altix4700`). The device is tested on the
``x-tio-test`` fixture, which cables a SHub 1 at NASID 0 to its port 0 and, on
request, a second SHub to its port 1, a second processor and a TIOCA on
corelet 2, with memory for nodes 0 and 2. It is not
user-creatable.

Facts are rated *established*, *observed*, *software expectation*,
*inferred*, *approximation* or *unknown*, as in the SGI pages of the manual.
Linux's headers and the PROM's accesses are *software expectation* here, even
where the chips repository grades a definition *established*: they say what
software computes, not what the chip does. No TIO specification is held and no
hardware has been read, so no register has a known reset value. Where the page
says the PROM, it means the SHub 1 PROM, SAL 5.04, as read in the chips
repository (``devices/tio/prom-access-shub1.md``, below).

Sources
-------

- chips ``devices/tio/prom-access-shub1.md`` at ``66230170`` (SAL 5.04 only,
  not independently reviewed): every register the PROM reads or writes on a TIO,
  its widths, and the order it does them in. Each row taken from it is a
  *software expectation* of that image, not a fact about the chip.
- chips ``devices/tio/README.md`` and ``devices/tio/registers.md`` at
  ``8a3a3fd``: Linux's names, offsets and fields for the chip. Reviewed for
  names, offsets and fields; not for access directions or reset values.
- chips ``devices/tio/prom-access.md`` at ``dca9a3a5``: the same reading for
  the SHub 2 PROM, used for the extent of the table pair at ``0xd002_0000``,
  the port numbering below and the ``0x901d_0180`` and ``0x901d_0188`` pair,
  which it calls a lock and release (*inferred*).
- chips ``devices/shub/prom-reset.md`` at ``66230170``: the SHub 1 PROM has one
  lock routine, which takes a status and a release address, so it serves the
  TIO's pair as it does the SHub's.
- chips ``devices/tio/README.md`` and ``devices/tioca/pio-windows.md`` at
  ``8d041838``: the translation entries, which entry serves which window, how
  the PROM programs the TIOCA's windows, and the path of a processor load to
  PCI space. Read from the same PROM image, with the Linux 2.6 SN2 kernel's
  headers for the field layout; the PROM routines are listed there.
- A user-posted boot console of a Prism running Linux 2.4.21 on SAL 4.33
  with X3 graphics cards, in its section that lists the six graphics-pipe
  I/O addresses. Its provenance is unverified, and it is not the
  configuration modelled, which is SAL 5.04, X2-class cards and TIO revision
  2.

Identity
--------

The identity word is the Crosstalk widget layout: revision in bits 31:28, part
number in 27:12 and manufacturer in 11:1. The part is ``0x4422`` (*software
expectation*, the PROM's widget walk). The revision is the ``revision``
property and reads back in bits 31:28 of both the identity word and ``node_id``
(*unknown*: no source says where the chip keeps it; revision 2 is the
configuration's *approximation*). The manufacturer and bit 0 read 0
(*unknown*). The property is required and has no default: a device without it,
or with a value above 15, does not realize.

Connections
-----------

The device has no MMIO region. ``revision`` is above. ``shub2`` says its hosts
are SHub 2s, which changes the triggers and the memory form below, with
``address-mode`` the SHub 2's. ``scratch2-reset`` is the reset value of
``0x901d_0100``, where the SHub 2 PROM reads the blade's rack and slot
(*software expectation*).
``port0-cable`` and ``port1-cable`` are the two NUMAlink ports, each linking an
``sgi-net-cable``. ``corelet-0``, ``corelet-1`` and ``corelet-2`` optionally
link the sysbus device each small window holds, an ``sgi-tioca`` or an
``sgi-tiocp`` (:ref:`sgi-tiocp`); the
model uses its MMIO region 0 as the corelet's 4 GiB widget space, so the
corelet must be realized first. ``chardev`` is the optional controller word link (see Registers).
``dma-memory`` is the machine's shared memory
space, a required link: the memory behind coretalk addresses (see Coretalk
space). The device also makes one memory region, ``sgi-tio.coretalk`` (QOM
child ``sgi-tio.coretalk[0]``), which a machine links as a corelet's own
``dma-memory``.

The ports are called port 0 and port 1. The SHub 2 PROM page above lists
register-error names for the TIO under two numbered prefixes and infers, from
the pattern of its error clears, that they are the two ports (*inferred*). It
describes a different PROM and chip, so the model does not take the numbering
over (*unknown* for this TIO).

The TIO is a NASID target: a SHub reaches it by the NASID in bits 48:38 of an
address. It holds the NASID in bits 45:32 of ``node_id`` and tells the SHubs
when it changes, on reset and on a state load. A SHub forwards an access to a
TIO only for an odd NASID (*software expectation*, the PROM's numbering). That
NASIDs of TIOs are odd and those of SHubs even is *observed* for the SHubs
and *inferred* for the TIOs, on the SAL 4.33 capture: its four processors sit
at NASIDs 0, 2, 4 and 6, and its six TIOCA I/O addresses, decoded by hand,
give NASIDs 7, 1, 3, 5, 9 and 11. Before the PROM writes
``node_id`` the TIO holds NASID 0, which is even, so no access by NASID
reaches it (*software expectation*: the PROM numbers it over the network).

A request by NASID arrives with the node offset: bit 35 set is the TIO's
register window, called the global window here (*software expectation*), and
clear is widget space, described under Corelet windows below.

A vector request from a SHub arrives at a port with the remaining route
nibbles. A non-zero route leaves by port 0 on nibble 1 and by port 1 on nibble
2, as a SHub's route does; any other nibble gets no reply. The numbering is
*inferred* for the TIO. A zero route ends at the TIO: the request's address is
a global window offset, and a read or write there reaches the rows below (that
the vector form reaches the same registers as the global window is *inferred*;
no source decodes the accessor). An exchange or an unknown request type is
refused. The TIO's answer carries its NASID as the source.

Registers
---------

Every access is 8 bytes and 8-byte aligned. Every reset value is *unknown*, so
every word that no PROM write fixes resets to 0 (*approximation*; no test can
tell). Offsets are into the global window. The names ``node_id`` and ``itte``
are those of the chips README.

.. list-table::
   :header-rows: 1

   * - Offset
     - Name or role
     - Model
     - Rating
   * - ``0x1_0000_0000``
     - identity
     - read-only, see Identity; a write is refused with a bus error
     - part *software expectation*; the rest as under Identity
   * - ``0x9006_0e80``
     - ``node_id``
     - storage with reset ``revision << 28``. The PROM's one read-modify-write
       puts the NASID in bits 45:32 and a power of two in 53:48 and leaves
       bits 47:46 and 31:0 alone; the model keeps all 64 bits. A change of
       bits 45:32 moves every SHub's NASID map
     - *software expectation*
   * - ``0x901d_0188``
     - lock status of the second lock pair
     - an 8-byte read returns 0 when the lock is free and takes it, so the next
       read returns 1 until it is released; a write is refused with a bus
       error. Reset frees the lock and a save keeps it
     - the access *software expectation*: a model run of the PROM polls it.
       That it takes the lock, copied from the SHub's own pair, is an
       *approximation*, and that the TIO's pair behaves as the SHub's is
       *inferred*; a read of a real TIO or a PROM trace of a real machine
       would settle both. The log notes the approximation once a device, so a
       poll loop does not fill it; refusals are logged every time
   * - ``0x901d_0180``
     - lock release of the same pair
     - a write of 0 frees the lock; any other value and any read are refused
       with a bus error
     - as the status word
   * - ``0xd000_0000`` and ``0xd000_2000``
     - link status of port 0 and port 1
     - read-only: 9 when the port has a neighbour over an up cable, else 3; a
       write is refused. The PROM tests the low nibble of port 0
     - low nibble of port 0 *software expectation*; the rest of the word and
       port 1 *approximation* (a real SHub 1's own link word reads 9 when
       linked, and most often 3 when not)
   * - ``0xd000_1040`` + 0x10 k and ``0xd000_3040`` + 0x10 k, k < 4
     - link credit words of port 0 and port 1
     - read-only: ``0x1817_1800`` when the port has a neighbour over an up
       cable, else ``0x1800``, with one log line marked as an approximation; a write is
       refused. A model run of the PROM made eight refused reads of the first
       word of port 0; the SHub's port probe reads all four, so the other
       words are the same layout, unseen
     - the access *software expectation*; that a TIO's port block has the
       SHub's layout is *inferred* (the low offsets are equal); the value is
       *approximation*, what a real SHub 1 reads; what a TIO returns is *unknown*
   * - ``0x9003_8000``
     - controller word link, transmit word
     - an 8-byte write sends its eight bytes, first byte from bits 7:0, to the
       ``chardev``; with none the word is dropped and logged once as
       ``sgi-tio: L1 transmit word dropped, no L1 is attached``. A read is
       refused with a bus error
     - the write *software expectation*: a model run of the PROM wrote it, 16
       times, before a bus error. The layout of the four words is *inferred*
       from the SHub 2's word link (:ref:`sgi-shub2`), not seen on a TIO. What
       the two values written are is *unknown*: reading them as bytes of
       ``0x7e``-delimited frames is a reading, not verified; a PROM trace or
       the controller's own frames would settle it
   * - ``0x9003_8080``
     - system controller status, read by the PROM's status helper
     - reads 0 with one log line marked as an approximation; a write is
       refused
     - the access *software expectation*; the value *approximation* (never
       busy; what a TIO returns is *unknown*); the word's role as the
       transmit status of the link is *inferred*
   * - ``0x9003_8100``
     - controller word link, receive word
     - the next eight reply bytes from the ``chardev``, first byte in bits
       7:0, a short last word padded with ``0x7e``. The word stays until it is
       released; a read with none waiting is refused, and so is a write. Up to
       512 bytes wait behind it
     - the helper reads ``0x9003_8180`` as *software expectation*; this word,
       the padding and the queue follow the SHub 2 and are *inferred*
   * - ``0x9003_8180``
     - controller word link, receive status
     - reads 1 while a word is held, else 0. A write of 0 releases the word and
       takes the next; any other value is refused. It was storage before the
       link existed
     - the access *software expectation*; the bit and the release *inferred*
       from the SHub 2
   * - ``0xd000_0048`` and ``0xd000_2048``
     - port status
     - storage, reset 0. The PROM clears bit 35 with a write when it reads it
       set and writes 0 here in its set-up tables
     - *software expectation* for the accesses, *approximation* for the
       storage; what would settle it is a hardware read after that clear
   * - ``0xd000_0010`` and ``0xd000_2010``
     - NI0 and NI1 LLP reset enable of port 0 and port 1
     - storage, no side effect; reads 1 until written. The PROM stores each
       once in its partition-fence step (0 for a port with nothing or another
       partition behind it, else 1) and never reads it back;
       ``0xd000_0008`` and ``0xd000_2008`` stay refused
     - the accesses *software expectation*; the one field, OK in bit 0, is
       a *software expectation* (chips ``b8079876``); that it allows a warm reset is
       *inferred* from the SHub's twin. The reset value is *unknown*: the
       model reads 1, the twin's, an *approximation*
   * - ``0x9000_1080`` + ``0x100`` i, i < 8
     - interrupt slot target
     - storage; a trigger store reads the target NASID from bits 63:50 and the
       processor id from 19:4
     - *software expectation* for the storage, *inferred* for the fields
   * - ``0x9000_1800`` + ``0x80`` i, i < 8
     - interrupt slot in use
     - storage; the model does not act on it
     - *software expectation*
   * - ``0x9000_1000`` + ``0x100`` i, i < 8
     - interrupt slot trigger
     - refused with a bus error: the PROM hands the address to a bridge, so it
       is a coretalk address and not a global window register, see Coretalk
       space
     - *inferred* (that a write there raises the interrupt)
   * - ``0x9001_0000``, ``0x9001_0080``
     - status words
     - read 0; a write is refused with a bus error
     - *inferred*
   * - ``0xb000_8800`` + 8 i, i < 8
     - ``itte``
     - storage of all 64 bits, reset 0; entry i = 0 to 6 translates big window
       i + 1, see Corelet windows
     - *software expectation* for the accesses, the count of eight and the
       entry numbering; *approximation* for the storage, the reset value and
       the translation
   * - ``0xb000_be18``
     - FPGA port credit
     - reads 0 and logs one line marked as an approximation; a write is refused
       with a bus error
     - read *approximation*. The PROMs test the whole word against ``0xf``
       (corelet set-up) or its low nibble (widget scan), so 0 skips the CX
       port (*software expectation*); that ``0xf`` means a port exists is
       *inferred*

The remaining rows are storage that accepts an 8-byte read or write and keeps
the value (*approximation*: they are *software expectation* for the access, and
no test can tell the storage from hardware).

- Node bit vectors: ``0x9006_0000``, ``0x9006_0280``, ``0x9006_0800`` and
  ``0x9006_0a00``, each plus ``0x80`` i, i < 4; ``0xb000_8880`` and
  ``0xb000_88a0``, each plus 8 i, i < 4.
- Single words: ``0x9006_0700``, ``0x9006_0f00``, ``0x901c_0000``,
  ``0x901d_0000``, ``0x901d_0080``, ``0x901d_0100``,
  ``0x9007_1a00``, ``0xb000_6100``, ``0xb000_8100``, ``0x9000_0300``,
  ``0x9000_0480``, ``0x9000_0500``, ``0x9000_0980`` and ``0x9000_0a00``.
  The PROM writes 0 to ``0x901d_0000`` after the lock pair (*software
  expectation*, a model run); what it holds is *unknown*.
- Routing words, per port n = 0, 1: ``0xd002_4000`` + ``0x2000`` n up to and
  including ``0xd002_5008`` + ``0x2000`` n (two tables of 256 entries and the
  word after them), ``0xd000_0020`` + ``0x2000`` n, and ``0xd003_0490``,
  ``0xd003_04b0``, ``0xd003_04c0``, ``0xd003_0500`` and ``0xd003_0520``, each
  plus ``0x200`` n. Once: ``0xd002_0000`` up to and including
  ``0xd002_1008``. The extent of the last, 256 entries per table, comes from
  the SHub 2 PROM page; a refusal inside it in a run is the cue to extend it
  with evidence.
- Every other register SGI's diagnostic register description names
  (``hw/ia64/sgi-tio-regs.c.inc``). What they do is not modelled.
- The PROM's two early set-up tables: 88 more words, listed in the device's
  sorted table, ``0x9001_0008`` to ``0xd004_0690``. The two port status words in
  those tables follow the port status row.

The model keeps ``0x901c_0000`` as plain storage. The PROM only writes 0 there
and no reader is known, so a counter would be invented (*approximation*; what
would settle it is a reader of the word in firmware or Linux, or a hardware
read that shows it advance, and then the period). The port status word at
``+0x48`` is storage rather than the all-zero error word the SHub has at that
offset, because the PROM's clear of bit 35 has to be visible (*approximation*;
what would settle it is a hardware read of the word after that clear).

The PROM's route words are not used to route anything: the SHubs' NASID map
is the model's own.

Corelet windows
---------------

Widget space is reached by NASID with bit 35 of the node offset clear. Below
1 GiB it holds the small windows: corelet n, bits 29:28, owns 256 MiB at
``n << 28`` (*software expectation*, the PROM's and Linux's use). An access
reaches a linked corelet's MMIO region 0 at the offset within the window, at
any width of 1 to 8 bytes, and the corelet's own answer is returned unchanged
(a TIOCA refuses the widths it does not take, but reads its ID word at 4 or 8
bytes). The big windows pass widths through the same way.

A corelet that is not linked, which includes corelet 3, the FPGA position,
answers a 4- or 8-byte read at any offset in its window with 0 and one log line
marked as an approximation. The PROM reads the ID word at the start of each
corelet's window with a 4-byte load and looks for three part numbers there; 0
matches none (*software expectation* for the load and the compare,
*approximation* for the value; what hardware returns is *unknown*). Only offset
0 is *software expectation*: the answer at any other offset is *approximation*,
not read from the PROM; the model answers 0 so the PROM can continue. A write,
or a read of another width, fails with a decode error and the refusal line.

From 1 GiB to 8 GiB the big windows are 1 GiB each, w = offset bits 32:30,
w = 1 to 7 (*software expectation*, Linux's address macros and the PROM's
window records). Window 0 is the small windows and the register block above and
has no entry. Window w is served by ``itte`` entry w - 1, so windows 1 to 7
use entries 0 to 6 (*software expectation*: the PROM writes record i, whose
base is window i + 1, into register i, and its flush set-up reads register
w - 1 for window w; the hardware's own decode is *inferred* from that). Entry 7
belongs to the high window, 8 GiB and up: the PROM writes it with a corelet and
no offset, and what the chip does with it is *unknown*.

An entry is valid when bit 16 is set; bits 13:12 name the corelet and bits 7:0
are bits 37:30 of the target address, so the access goes to corelet space at
``entry bits 7:0 << 30`` plus the offset within the window (*inferred*: the
layout is Linux's ``tio.h``, which Linux never programs; the formula is read
from the PROM's use of it). The PROM zeroes all eight in its constructor, so a
reset of 0, every entry invalid, is a *software expectation* of the PROM and
*unknown* for the chip. It stores each entry as ``0x1_0000 | corelet << 12 |
target >> 30`` at ``0x8000_0008_0000_0000 | NASID << 38 | 0xb000_8800 + 8 i``;
the model takes bit 35 as the global window and ignores bit 63, and what the
two mean to the chip is *unknown*.

The PROM hands out free windows from the top, 7 down to 1, so a card with
memory BARs in its first 3 GiB gets windows 7, 6 and 5, entries 6, 5 and 4. For
the Prism's TIOCA on corelet 2 the entries are ``0x1_2001``, ``0x1_2002`` and
``0x1_2003``: window 7 serves PCI memory from 0 (the PROM asks for
``0x10_0000``), window 6 from ``0x4000_0000`` and window 5 from
``0x8000_0000``, at node offsets 7 GiB, 6 GiB and 5 GiB (*software
expectation*: the five windows Linux's firmware tables list for NASID 1 follow
from it). Which arm of the PROM's address conversion each of its requests takes
is *inferred*, and the field it adds in one arm was not read; the five windows
come out the same either way. Which corelet a real Prism's TIOCA occupies is
*unknown*; the model's fixtures use 2.

A processor load of a TIOCA's PCI memory therefore needs the entry the PROM
wrote and goes through the corelet's own decode (see :doc:`tioca`): the model
passes any width of 1 to 8 bytes straight through and returns the corelet's
answer, as the small windows do. Whether hardware splits, widens or
byte-enables a 1, 2 or 8-byte cycle is *unknown*, as is what a load returns
when the PCI cycle aborts. An invalid entry, an entry 7, an entry naming an
unlinked corelet and an offset from 8 GiB up are the conservative cases: an
unlinked corelet reads 0 as that corelet's own window does (*approximation*:
not read from the PROM; the model answers 0 so the PROM can continue); an
invalid entry or a target beyond the corelet's 4 GiB fails with a decode error
and the refusal line (*approximation*; what hardware does for an invalid entry
is *unknown*); and the high window is refused with the same line until a
guest uses it. The 4 GiB limit is the size of the TIOCA's window (*inferred*).
A TIOCA memory BAR sits 1 GiB up in its widget space, so it needs one valid
entry before it is reachable.

Coretalk space
--------------

A corelet's DMA and interrupt stores reach the TIO as coretalk addresses: the
NASID in bits 53:40, a chiplet number in 39:38 and the node offset in 37:0
(*software expectation* for the form, from Linux's DMA view of a SHub 1 node
and the chips README's address views; what the chip does is *unknown*). The
``sgi-tio.coretalk`` region is 2^54 bytes and an IOMMU region: it translates an
address to the memory or the trigger behind it. A machine links it as the
corelet's ``dma-memory``.

An address whose NASID is not the TIO's own is a memory address. It needs an
even NASID below 2^11, chiplet 0 and bits 37:36 clear, and goes to the TIO's
``dma-memory`` at ``NASID << 38`` plus ``0x30_0000_0000`` plus the offset,
the node's cacheable memory range, laid out as the SHub's block transfer
addresses are (*approximation*: nothing says a multi-node machine's DMA
reaches memory this way). Each access is its own transaction with no cache.
Any other address fails with a decode error and the refusal line.

An address with the TIO's own NASID is an interrupt trigger. A store of 8
bytes with chiplet 1 and node offset ``0x9000_1000`` + ``0x100`` i, i < 8,
takes the vector from bits 63:56 of the data and the NASID and processor id
from slot i's target word. The TIO finds the one SHub over its up cables that
holds that NASID and raises the vector on the processor with that id, as an
interrupt message to that SHub does. That a trigger store raises the interrupt
is *inferred*, since what a TIOCA stores there when its pin rises is itself
*unknown* (see ``tioca.rst``). Chiplet 1 is *inferred* from the PROM's marker
bit on local registers, and the chiplet the PROM's own bridge address carries
is open. Another chiplet or offset fails with a decode error. A read or a
width other than 8 fails with a bus error. A target NASID that no SHub, or
several, hold fails with a bus error and a refusal line; a processor id no
processor has, or a reserved vector, fails with a bus error and the SHub's
own line. All of these are *approximation*. A TIO has no memory, so a
memory-looking offset with its own NASID is a trigger miss, not memory. Until
the PROM numbers the TIO it holds NASID 0, so coretalk NASID 0 is its own and
not node 0's memory.

The TIO's own error interrupt, vector ``0x36``, and the TIOCA's error
interrupt are not raised.

Absent parts and refusals
-------------------------

An access the model does not take fails and is logged once under ``-d unimp``
as ``sgi-tio: unsupported`` with the direction, the node offset, the width and
the value. An offset no row decodes, in the global window or in widget space,
fails with a decode error. A row that exists but gets a width other than 8, a
misaligned offset or a direction it does not take fails with a bus error
(*approximation*: an unknown access stays visible; what hardware answers is
*unknown*). The two answers that are not refusals are listed here.

.. list-table::
   :header-rows: 1

   * - Access
     - Result
     - Rating
   * - read of ``0xb000_be18`` or ``0x9003_8080``
     - 0, one log line
     - *approximation*; hardware *unknown*
   * - read of port 1's link status with no cable
     - 3
     - *approximation*
   * - read of ``0x9001_0000`` or ``0x9001_0080``
     - 0
     - *inferred*
   * - 4- or 8-byte read in an unlinked corelet's window
     - 0, one log line
     - *approximation*; hardware *unknown*
   * - coretalk address with no memory path, or not a trigger
     - decode error, refusal line
     - *approximation*

Reset and migration
-------------------

Reset clears every row, drops the word held and the reply bytes behind it, and
sets ``node_id`` to ``revision << 28``, then moves the SHubs' NASID maps. A
state load keeps ``node_id``, every storage word, ``itte``, the slot words
and the reply queue, and moves the maps too. The cable links and the
revision are properties and do not migrate.

Model limits
------------

The NASID and chiplet limits above are an *approximation*. The slot in-use
words are storage and act on nothing. The high window, offsets from 8 GiB up, is
refused, and ``itte`` has no unmap behaviour beyond storage. The TIO's own
error interrupt and the TIOCA's are not raised. The TIOCE and the
FPGA port have no model. The route words are storage and no routing comes from
them. The revision-1 and revision-2 bit brackets the PROM writes around
``0xb000_8100`` are stored without effect. The packet source is set but
nothing reads it yet, and the refusals of a read of the transmit word, of a
receive word read with none waiting and of a non-zero write to the receive
status, the refusal of an exchange or invalid packet at a
zero route, the guard that stops a change notice looping round a ring of
cables, the forwarding of a nibble other than 1 and 2, the refusal of a
trigger whose target NASID several SHubs hold, and coretalk NASID 0 reaching
the triggers of a TIO not yet numbered have no test. The fixture
attaches no L1 unless a test gives it one, and there is no slot letter and
no catalogue entry.

Only the start of a memory access is checked against the
36-bit offset edge, so an unaligned access starting in the last 7 bytes below
it runs into the next NASID's range; it needs 64 GiB of RAM at both places
(*inferred*: from the code, no hardware evidence). A ninth trigger slot would
change nothing, since the in-use run decodes ``0x9000_1800`` first, so no test
can tell it apart.

Which corelet holds a Prism's TIOCA is open (*unknown* for SAL 5.04). The SAL
4.33 capture's six TIOCA I/O addresses all decode to the same offset,
``0x2300_0000``: corelet 2 and the I/O window at ``+0x300_0000`` (*observed*
addresses, decoded by hand, SAL 4.33 and X3 cards only). Whether a graphics
module carries one TIOCA or two is open as well (*unknown*: the capture's six
TIOCA buses over three graphics modules suggest two, *inferred*, from X3
hardware). How the PROM finds a TIO and its host node, and how its brick
answers the L1, decide whether a boot reaches a TIO at all and are *unknown*.
Any choice a fixture makes on these is a test input, not a statement about
hardware.

Tests
-----

``tests/qtest/sgi-tio-test.c`` runs on the ``x-tio-test`` fixture. It covers
the identity word for three revisions and its refusal to be written, the
``node_id`` read-modify-write, a NASID installed and moved by vector request
and reached by address, the two route nibbles and a third that gets no reply,
the link status and link credit words of both ports with the cable up, down
and absent, the controller status word, the controller word link over a unix socket and
without one, the clear of bit 35 in the port status
word, the corelet ID word and widths of a linked and of absent corelets, the
big windows through ``itte`` (entry w - 1 for window w, window 7, widths, each
way they refuse), coretalk stores and
loads to the memory of two nodes and each kind of address it refuses,
interrupt triggers that reach the processor their slot and id name and each
way they refuse, a card's INTA stored by a TIOCA and delivered to a processor,
a round trip through every storage row and the decode errors one word outside
each run, every refusal with its log line, the lock pair, reset, a save and
load that keeps the rows and moves the NASID maps, and the validation of the
properties.
``tests/qtest/sgi-prism-test.c`` programs the three entries the PROM allocates
for the Prism's TIOCA and reaches the pipe's registers and framebuffer through
big windows 7, 6 and 5, and the legacy windows, at the five addresses Linux's
firmware tables list (:ref:`prism-graphics`).
