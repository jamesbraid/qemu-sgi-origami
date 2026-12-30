.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-tio:

TIO: the NUMAlink I/O node
==========================

The TIO is the I/O chip of the SGI Prism's graphics module: a node on the
NUMAlink network with an odd NASID of its own, two NUMAlink ports and room for
up to three corelet chips behind it. The ``sgi-tio`` device
(``hw/ia64/sgi-tio.c``) models its identity word, the node number a PROM writes
into it, its registers, the two network ports, and the windows
that reach a linked corelet. The ``prism`` machine builds two for its graphics
module (:ref:`prism-graphics`) and ``altix4700`` one on its base I/O blade
(:ref:`altix4700`). The device is tested on the
``x-tio-test`` fixture, which cables a SHub 1 at NASID 0 to its port 0 and, on
request, a second SHub to its port 1, a second processor and a TIOCA on
corelet 2, with memory for nodes 0 and 2. It is not
user-creatable.

Facts are rated *established*, *observed*, *software expectation*,
*inferred*, *approximation* or *unknown*, as in the SGI pages of the manual.
Linux's headers and the PROM's accesses are *software expectation* here, even
where the chips repository grades a definition *established*: they say what
software computes, not what the chip does. SGI's register list gives every
register's name and fields (*established*) but no access types and no reset
values. Values read from register dumps of a real Prism's two TIOs are
*inferred*, because their owner has not published the dumps. One of them was
taken as the machine restarted, before the PROM had set the TIOs up, so it
shows a warm restart and not a reset. Where the page
says the PROM, it means the SHub 1 PROM, SAL 5.04, as read in the chips
repository (``devices/tio/prom-access-shub1.md``, below).

Sources
-------

- SGI's register list for the chip, as its ``sscope`` tool carries it
  (``tio_01_mmrs`` on :src:`cd-ist-3.24 tio_01_mmrs`, the file
  ``stand/sysco/lib/sscope/tio_01_mmrs.pm`` in the ``sscope`` RPM of the
  tarball): register names,
  one-line notes and every field.
- Four register dumps of a Prism (SAL 5.02, three SHub 1.2 nodes, two TIOs)
  taken with SGI's ``errdmp`` on 2026-11-01, which their owner has not
  published, and the ``sn_topology`` file in the
  Linux console capture of the same machine. Dump ``15_44`` holds the reset
  values: the machine had restarted after a machine check, and both TIOs still
  have the NASID of a reset.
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
number in 27:12, manufacturer in 11:1 and a fixed 1 in bit 0 (*established*).
The part is ``0x4422`` and the manufacturer ``0x24``. A Prism's two TIOs read
``0x2442_2049`` in the low half of ``node_id``, so theirs are revision 2
(*inferred*); the topology file calls the chip ``TIO_1.x``. The revision is the
``revision`` property and reads back in both the identity word and ``node_id``.
The property is required and has no default: a device without it, or with a
value above 15, does not realize.

A vector request that reads either word gets the port it arrived on in bit 56,
``NI_PORT`` (*established*, the field). The PROM needs it: it walks the network
by vector requests, takes the far end of each cable from this bit, and with two
TIOs in a ring and the bit always 0 it follows a table it never filled
(*software expectation*). A Prism's dumps read the bit as 1 in the TIO whose
port 1 joins the node they were taken from and as 0 in the other (*inferred*).
A read by NASID returns 0 there in the model (*approximation*).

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
give NASIDs 7, 1, 3, 5, 9 and 11. The dumped Prism has its nodes at 0, 2 and 4
and its TIOs at 1 and 3 (*inferred*). A TIO comes out of reset as NASID 1
(*inferred*), so one TIO answers by NASID before the PROM numbers it. Two hold
the same number, and the model then reaches neither (*approximation*); the PROM
numbers them over the network.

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

Every access is 8 bytes and 8-byte aligned. A word that both of a Prism's TIOs
held in the dump taken at a warm restart, and that holds configuration or
credits, resets to that value. A warm restart's value is not a reset value, so
the choice is *inferred* (the owner's unpublished read; ``tio_resets`` in the
source lists the words). Among them are the
processor permission words ``0x9006_0000`` to ``0x9006_0180`` and
``0xb000_8880`` to ``0xb000_88b8``, all ones, the ICE's credit and time-out
words and the ports' channel words. The other storage words read 0 in those
dumps, or hold counts and leftovers of the run before, and reset to 0
(*approximation*). Offsets are into the global window. The names ``node_id``
and ``itte`` are those of the chips README.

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
     - ``TIO_NODE_ID``: the identity above in bits 31:0, which a write does not
       change, the NASID in 45:32 and ``NODES_PER_BIT`` in 53:48. It resets to
       ``0x0020_0001_0000_0000`` over the identity: NASID 1 and ``0x20`` nodes
       a bit. The PROM's one read-modify-write sets those two fields; the model
       keeps bits 63:32 as written but for the arrival port in 56. A change of
       bits 45:32 moves every SHub's NASID map
     - *inferred* (the reset value, and ``0x0001_0001_2442_2049`` with Linux
       up); *software expectation* (the PROM's use); *inferred* (that the low
       half is fixed)
   * - ``0x901d_0188``
     - ``TIO_SCRATCH3_ALIAS``, one bit: the lock status of the second lock pair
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
     - ``TIO_SCRATCH3``: the lock release of the same pair
     - a write of 0 frees the lock; any other value and any read are refused
       with a bus error
     - as the status word
   * - ``0xd000_0000`` and ``0xd000_2000``
     - link status of port 0 and port 1
     - ``TIO_NI0_LLP_STAT`` and ``TIO_NI1_LLP_STAT``, read-only: 9 when the port
       has a neighbour over an up cable, else 3; a write is refused. The PROM
       tests the low nibble of port 0
     - *inferred* (9 on both linked ports of both TIOs); *approximation* (3,
       which is what an unlinked SHub 1 port reads most often)
   * - ``0xd000_1040`` + 0x10 k and ``0xd000_3040`` + 0x10 k, k < 4
     - link credit words of port 0 and port 1
     - read-only: ``0x18_1800`` when the port has a neighbour over an up
       cable, else ``0x1800``; a write is refused. A model run of the PROM made eight refused reads of the first
       word of port 0; the SHub's port probe reads all four, so the other
       words are the same layout, unseen
     - *inferred* (the linked value, of port 1; port 0 also has ``0x18`` in
       bits 31:24, a captured credit count that depends on traffic);
       *approximation* (the unlinked value, a SHub 1's)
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
     - ``TIO_NI0_LLP_ERR`` and ``TIO_NI1_LLP_ERR``
     - storage, reset 0. The fields are the SHub's, wider: ``POWER_NOT_OK`` 35,
       ``SQUASH`` 34, ``RCV_LINK_RESET`` 33, ``RETRY_TIMEOUT`` 32,
       ``RETRY_COUNT`` 31:24, ``RX_CB_ERR_COUNT`` 23:8 and ``RX_SN_ERR_COUNT``
       7:0. The PROM clears bit 35 with a write when it reads it set and writes
       0 here in its set-up tables
     - *established* (the fields); *software expectation* (the accesses);
       *approximation* (the storage: a real link counts here, and a Prism's
       read ``0x2_000a_f500`` and ``0x2_ff0a_d900``)
   * - ``0xd000_0010`` and ``0xd000_2010``
     - NI0 and NI1 LLP reset enable of port 0 and port 1
     - storage, no side effect; reads 1 until written. The PROM stores each
       once in its partition-fence step (0 for a port with nothing or another
       partition behind it, else 1) and never reads it back;
       ``0xd000_0008`` and ``0xd000_2008`` stay refused
     - the accesses *software expectation*; the one field, OK in bit 0, is
       a *software expectation* (chips ``b8079876``); that it allows a warm reset is
       *inferred* from the SHub's twin. The reset value, 1, is the twin's, an
       *approximation*
   * - ``0x9000_1080`` + ``0x100`` i, i < 8
     - interrupt slot target
     - storage; a trigger store reads the target NASID from bits 63:50 and the
       processor id from 19:4, and, for a SHub 2, the type from 2:0
     - *software expectation* for the storage, *inferred* for the fields
   * - ``0x9000_1800`` + ``0x80`` i, i < 8
     - interrupt slot in use (``TIO_INTn_ENABLE``, bit 0)
     - storage; for a SHub 2 a trigger store needs bit 0 set
     - *software expectation* for the storage; that a disabled slot sends
       nothing is *inferred*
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
   * - ``0x9006_0700``
     - ``TIO_GC_SRC_CTRL``, the global clock control
     - storage. ``SOURCE_SEL`` is in bits 33:32 (0 external, 1 internal, 2 the
       network's clock) and ``MAX_COUNT`` in 13:4; the clock below reads both
     - *established* (the fields); *software expectation* (the PROM leaves
       ``0x2_0000_0040`` in a Prism's first TIO and ``0x40`` in its second)
   * - ``0x901c_0000``
     - ``TIO_RTC``, a 55-bit counter
     - reads the count of the system's clock, as a SHub's ``SH_RTC`` does, once
       ``MAX_COUNT`` is not 0 and the source is not the internal one; before
       that it is storage
     - *established* (a counter); *inferred* (in each dump both of a Prism's
       TIOs are a few seconds past the SHub read before them, though the PROM
       gives them different sources; in the dump after the reset they hold one
       value); *inferred* (that ``MAX_COUNT`` starts it); the internal source
       is not modelled
   * - ``0xb000_8800`` + 8 i, i < 8
     - ``itte``, ``TIO_ICE_FRZ_PIO_BIG_WINDOW_1`` to ``_7`` and one more
     - storage of all 64 bits, reset 0; entry i = 0 to 6 translates big window
       i + 1, see Corelet windows
     - *established* (the fields and which window an entry serves); *inferred*
       (the reset value, and ``0x1_2003``, ``0x1_2002`` and ``0x1_2001`` in
       entries 4 to 6 of a Prism with Linux up); *approximation* (the storage of
       the other bits)
   * - ``0xb000_be18``
     - ``TIO_ICE_PMI_TX_DYN_CREDIT_STAT_CB3``: conveyor belt 3's state in bits
       33:32 and the credits from its corelet, the FPGA port, in 3:0
     - reads 3; a write is refused with a bus error
     - *inferred* (3 in both of a Prism's TIOs). The PROMs test the whole word against ``0xf``
       (corelet set-up) or its low nibble (widget scan), so 3 skips the CX
       port (*software expectation*); that ``0xf`` means a port exists is
       *inferred*

The remaining rows are storage that accepts an 8-byte read or write and keeps
the value (*approximation*: they are *software expectation* for the access, and
no test can tell the storage from hardware).

- Node bit vectors: ``0x9006_0000``, ``0x9006_0280``, ``0x9006_0800`` and
  ``0x9006_0a00``, each plus ``0x80`` i, i < 4; ``0xb000_8880`` and
  ``0xb000_88a0``, each plus 8 i, i < 4.
- Single words: ``0x9006_0f00``, ``0x901d_0000``, ``0x901d_0080`` and
  ``0x901d_0100`` (``TIO_SCRATCH0`` to ``TIO_SCRATCH2``),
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
no offset, and what the chip does with it is *unknown*; SGI's list names only the seven.

An entry is valid when bit 16 is set; bits 13:12 name the corelet and bits 7:0
are bits 37:30 of the target address (*established*, SGI's list), so the access
goes to corelet space at ``entry bits 7:0 << 30`` plus the offset within the
window (*inferred* from the PROM's use of it). All eight read 0, every entry
invalid, after a reset (*inferred*). It stores each entry as ``0x1_0000 | corelet << 12 |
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
come out the same either way. A Prism with Linux up holds these three entries in
both its TIOs (*inferred*).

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
takes the NASID and processor id from slot i's target word and the vector from
the data. For a SHub 2 the vector is bits 7:0 of the data: SGI's register
table puts it in the trigger's ``idx`` field, bits 7:0, beside a ``send`` bit
8 (:re:`chips devices/tio/bridge-interrupts-prom.md#the-address-one-slot-of-the-tios-own-interrupt-block-established
@2f9dc46508b2; software expectation; software`, which rates it *established*),
and the bridge driving the vector there is *inferred* on the same page. Whether
a store with bit 8 clear raises the interrupt is *unknown*, so the model does
not look at bit 8. For a SHub 1 the model still reads bits 63:56, the form the
TIOCA stores (*approximation*: the register field is the same whatever the
SHub, so the two probably do not agree with the chip). The TIO finds the one
SHub over its up cables that holds that NASID and raises the vector on the
processor with that id, as an interrupt message to that SHub does. That a
trigger store raises the interrupt is *inferred*, since what a TIOCA stores
there when its pin rises is itself *unknown* (see ``tioca.rst``). Chiplet 1 is
*inferred* from the PROM's marker bit on local registers, and the chiplet the
PROM's own bridge address carries is open. Another chiplet or offset fails with
a decode error. A read or a width other than 8 fails with a bus error. A
target NASID that no SHub, or several, hold fails with a bus error and a
refusal line; a processor id no processor has, or a reserved vector, fails with
a bus error and the SHub's own line. These error answers are *approximation*.

For a SHub 2 two more checks apply. The slot's enable word (``0x9000_1800`` +
``0x80`` i) must have bit 0 set: SGI's register table describes it as the
enable of that interrupt and the PROM sets it after it has written the slot's
configuration (*established*), so that a disabled slot sends nothing is
*inferred*. Whether a trigger to a disabled slot is dropped or held until the
slot is enabled is *unknown*; the model drops it, failing with a bus error and
a refusal line.
The target's type bits 2:0 must be 0. They are read as the IA-64 delivery mode
the SHub uses in the same position, 0 interrupt, 2 PMI, 4 NMI and 5 INIT
(*inferred*), and the PROM writes only 0, so the model refuses any other type
the same way (*approximation*: PMI, NMI and INIT are not delivered). Whether
``SH2_IPI_INT``'s enable also gates the delivery is *unknown* and not modelled
(chips ``devices/tio/bridge-interrupts-prom.md``, "The address" and "Delivery
to a SHub 2 processor"). All of these checks are *approximation*.

A TIO has no memory, so a memory-looking offset with its own NASID is a
trigger miss, not memory. Until the PROM numbers the TIO it holds NASID 1, so
coretalk NASID 1 is its own.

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
   * - read of ``0x9003_8080``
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

Reset gives every row its reset value, drops the word held and the reply bytes
behind it, and sets ``node_id`` back to NASID 1, then moves the SHubs' NASID
maps. A real reset keeps the count in ``TIO_RTC`` (*inferred*); the model's
clears it. A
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
trigger whose target NASID several SHubs hold, and coretalk NASID 1 reaching
the triggers of a TIO not yet numbered have no test. The fixture
attaches no L1 unless a test gives it one, and there is no slot letter and
no catalogue entry.

Only the start of a memory access is checked against the
36-bit offset edge, so an unaligned access starting in the last 7 bytes below
it runs into the next NASID's range; it needs 64 GiB of RAM at both places
(*inferred*: from the code, no hardware evidence). A ninth trigger slot would
change nothing, since the in-use run decodes ``0x9000_1800`` first, so no test
can tell it apart.

A Prism's TIOCAs are both on corelet 2, one a TIO and two TIOs a graphics module
(*inferred*: the topology file's widget number and the corelet number in the
bridges' own status words). The SAL 4.33 capture's six TIOCA I/O addresses over
three graphics modules agree: all decode to the same offset, ``0x2300_0000``,
corelet 2 and the I/O window at ``+0x300_0000``. How the PROM finds a TIO and
its host node, and how its brick answers the L1, is a *software expectation*
from runs of the PROM on the model.

Tests
-----

``tests/qtest/sgi-tio-test.c`` runs on the ``x-tio-test`` fixture. It covers
the identity word for three revisions and its refusal to be written, the
``node_id`` read-modify-write, the arrival port in a vector read of either word,
the reset value of every storage row, the clock that holds and then runs in step
with the SHub's, a NASID installed and moved by vector request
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
