.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-mace-ethernet:

===================================
MACE Ethernet: MAC-110 Ethernet MAC
===================================

Used in :ref:`sgi-ip32` (O2).
The MAC-110 is the 10/100 Mb/s Ethernet MAC inside the MACE I/O ASIC of
the O2 (:doc:`mace`). It reaches an external PHY over a two-wire
management bus (:src:`sgi-mace-2.0-spec p. 76`) and moves frames by DMA
from a transmit ring and into receive buffers
(:src:`sgi-mace-2.0-spec p. 70`), *established*. QEMU
models it as ``sgi-mace-eth`` in ``hw/net/sgi-mace-eth.c``, a child of
``sgi-mace`` mapped at MACE offset ``0x280000``. The ``o2`` machine
(:ref:`sgi-ip32`) fits it, with an ICS1890 PHY at MII address 8. Facts are
rated as
described in :ref:`sgi-ratings`.

.. seealso::

   Platform pages: :ref:`sgi-ip32`.

.. _sgi-mace-ethernet-sources:

Sources
=======

- The *MACE I/O ASIC Specification*, chip revision 2.0,
  :src:`sgi-mace-2.0-spec`, chapter 4 (pages 70 to 81). Page numbers
  below are its PDF pages.
- Linux ``arch/mips/include/asm/ip32/mace.h`` (``struct mace_ethernet``),
  ``drivers/net/ethernet/sgi/meth.c`` and ``meth.h`` at ``db2ddb871435``;
  NetBSD ``sys/arch/sgimips/mace/if_mec.c`` and ``if_mecreg.h`` at
  ``07004b2a9dac``; OpenBSD ``sys/arch/sgi/dev/if_mec.c`` at
  ``2df91d80c104``; all as software expectations.
- Two published boot reports of real O2s, OpenBSD 5.2
  (:src:`dmesgd-2432`) and NetBSD 9.99.31 (:src:`dmesgd-5290`),
  *observed*.

Identity and placement
======================

MAC control bits 31:29 are a read-only implementation revision: 0 is the
initial implementation and 1 the first revision with improved transmit
concatenation :src:`sgi-mace-2.0-spec p. 71`, *established*. Both captures
report "MAC-110 rev 1" (:src:`dmesgd-2432 mec0`, :src:`dmesgd-5290 mec0`),
*observed*, at MACE offset ``0x280000`` with interrupt 3. The model reports
revision 1.

The block occupies 512 KiB of MACE address space and the registers repeat
through it :src:`sgi-mace-2.0-spec p. 181`. The model decodes the low
9 bits of the offset.

Register map
============

All registers are 64 bits wide and defined on 64-bit boundaries
:src:`sgi-mace-2.0-spec p. 70`, *established*. Linux ``struct
mace_ethernet`` and NetBSD ``if_mecreg.h`` use the same offsets, *software
expectation*. The specification lists offset ``0x98`` twice; the model
leaves both incoming-message-queue registers (``0x80`` to ``0x98``)
unmodelled.

.. sgi-registers: base=0x1f280000 width=64
   qemu="-m 64M -M o2,register-test-profile=on -nic none"

.. list-table::
   :header-rows: 1

   * - Offset
     - Name
     - Reset
     - Model
   * - ``0x00``
     - MAC control
     - ``0x20000001``
     - R/W, see below.
   * - ``0x08``
     - Interrupt status
     - 0
     - Write one to clear bits 7:0.
   * - ``0x10``
     - DMA control
     - 0
     - Low 16 bits.
   * - ``0x18``
     - Receive interrupt delay
     - 0
     - Low 6 bits.
   * - ``0x20``
     - Transmit interrupt alias
     - n/a
     - Write-only; writes DMA control bit 0.
   * - ``0x28``
     - Receive interrupt alias
     - n/a
     - Write-only; writes DMA control bits 9:4.
   * - ``0x30``, ``0x38``
     - Transmit ring read and write pointer
     - 0
     - Read: read pointer in 24:16, write pointer in 8:0. Write: write
       pointer.
   * - ``0x40``, ``0x48``, ``0x50``
     - Receive FIFO information, three copies
     - 0
     - Read only.
   * - ``0x58``
     - Interrupt request (write), last transmit vector (read)
     - 0
     - See below.
   * - ``0x60``
     - PHY data
     - 0
     - Bit 16 busy.
   * - ``0x68``
     - PHY address
     - 0
     - Low 10 bits.
   * - ``0x70``
     - PHY read start
     - n/a
     - Write-only.
   * - ``0x78``
     - Backoff seed
     - n/a
     - Write-only; logs ``LOG_UNIMP``.
   * - ``0xa0``
     - Station address
     - 0
     - 64 bits; the low 48 are the address.
   * - ``0xa8``
     - Secondary address
     - 0
     - 64 bits; the low 48 are the address.
   * - ``0xb0``
     - Multicast hash mask
     - 0
     - 64 bits.
   * - ``0xb8``
     - Transmit ring base
     - 0
     - 64 bits; the ring uses 31:13.
   * - ``0xc0`` to ``0xf8``
     - Transmit diagnostic words
     - 0
     - 64-bit storage.
   * - ``0x100`` to ``0x1f8``
     - Receive cluster FIFO data port, 32 copies
     - n/a
     - See below.

Software reads back all 64 bits of ``0xa0`` to ``0xf8`` as written with the
MAC core held in reset
(:re:`chips devices/mace_ethernet/driver-questions.md#registers-from-0xa0-to-0xf8
@68810977ff83; software expectation; software`).
The model keeps them as storage at any time, and masks only where it uses an
address. It never copies transmit headers or pointers into ``0xc0`` to
``0xf8``; their contents during DMA are *unknown*. The model accepts misaligned
accesses to registers only as listed under `Access widths`_.

MAC control
-----------

Bit 0 (reset 1) holds the MAC core in reset. Bit 1 is full duplex, 2 the
internal loopback, 3 the 100 Mb/s select, 4 the SIA select (or loopback
collision), 6:5 the destination filter mode, 7 link-failure enable,
and 14:8, 21:15 and 28:22 the three inter-packet gaps
:src:`sgi-mace-2.0-spec p. 71`, *established*. The model stores the low
29 bits and sets bit 29, so the three-bit revision field in bits 31:29
reads 1. Duplex, speed and the gaps read back as written and change nothing:
packets move without line timing, and what a part does when the MAC and PHY
disagree is *unknown*. Software sets both from the PHY, which reports the
negotiated or forced mode (:doc:`ics1890`). SIA select outside loopback logs
``LOG_UNIMP`` and the model
treats the link as down.

Internal loopback turns transmitted packets back on the internal MII bus and
ignores the speed and interface selects :src:`sgi-mace-2.0-spec p. 71`,
*established*. The model passes each transmitted frame to its own receive
filter, needs no PHY or link, and ignores the network. A looped frame that
finds no receive buffer is dropped with interrupt bit 6, on every machine
variant. With SIA select also set, loopback forces a collision
:src:`sgi-mace-2.0-spec p. 71`, so the transmit aborts (`Transmit`_).

The destination filter modes are: 0 physical address only, 1 physical,
broadcast and multicast hash matches, 2 physical, broadcast and all
multicast, 3 everything :src:`sgi-mace-2.0-spec p. 71`. The model accepts
either station address, the broadcast address in modes 1 to 3, a multicast
address whose hash bit is set in modes 1 and 2, all multicast in mode 2 and
everything in mode 3.

The filter has two physical station addresses, a 64-bit hashed multicast
mask and the broadcast address :src:`sgi-mace-2.0-spec p. 77`, *established*
(:re:`chips devices/mace_ethernet/mace-ethernet.md#address-filter
@2968f71f4f19; established; spec page`). A destination
is multicast when the least significant bit of its first byte is 1. The hash
index is the six most significant bits of a 32-bit CRC computed over the
48-bit destination address, and a set bit at that index in the mask passes the
packet. The CRC is the Ethernet generator over the address in wire order, each
byte least significant bit first, starting at all ones with no final
complement. The specification does not say which end of the mask is index 0;
IRIX sets bit ``1 << index``, and the model follows
(:re:`chips devices/mace_ethernet/mace-ethernet.md#address-filter
@2968f71f4f19; software expectation; software`). The mask does not filter exactly, so software must still reject
unwanted multicast addresses itself :src:`sgi-mace-2.0-spec p. 77`,
*established*. The
register list calls ``0xa8`` the secondary physical or multicast station
address and lists the incoming message queue registers at ``0x80`` to ``0x98``
as reserved read-only :src:`sgi-mace-2.0-spec p. 70`, *established*.

The model matches the secondary register like the station address, in every
mode, and reports it as a physical match, an *approximation*: whether a match
on it sets bit 26, bit 25 or neither is *unknown*
(:re:`chips devices/mace_ethernet/driver-questions.md#receive-status-flags
@14fa8fca23c4; unknown; spec page`).

Reset leaves both station registers 0 and the model compares them at once, so a
frame to ``00:00:00:00:00:00`` passes every filter mode until software writes
both. What the chip's registers hold after reset, and whether it accepts such a
frame, is *unknown*; this is an *approximation*. Sending one to a part straight
after reset would settle it.

Station address
---------------

The specification compares physical-address bits 7:0 with the first byte
on the wire :src:`sgi-mace-2.0-spec p. 77`. Linux ``meth.c`` and OpenBSD
pack the first byte in bits 47:40 instead, *software expectation*
(:re:`chips
devices/mace_ethernet/mace-ethernet.md#station-address-byte-order-what-software-writes
@2968f71f4f19; software expectation; software`). The
model follows the drivers: octet *i* of the destination address is
compared with bits ``8 * (5 - i)`` of the register, and of the secondary
address register. The specification's
prose and the drivers disagree, *unknown* for the chip. Reading the register
back would not settle it; receiving frames for an asymmetric address and for
its byte-reversed twin on hardware would.

The register is software-programmed: reset leaves it 0 and the model never
loads it. The adapter's ``mac`` (its QEMU address) reaches only ``info
network`` and packet captures, never a guest. In an O2 the machine sets
``mac`` to the address the identity chip holds and refuses a ``-nic mac=`` that
differs (:ref:`sgi-ip32-system-serial`); the firmware reads the chip and
programs the register. A guest read back the chip's address from the register
in each of the seven model boots where it was read, whatever the adapter's
``mac`` was.

Interrupt status
================

Bits 7:0 are event flags, cleared by writing one
:src:`sgi-mace-2.0-spec p. 72`, *established*:

.. list-table::
   :header-rows: 1

   * - Bit
     - Event
     - In the model
   * - 0
     - Transmit ring empty
     - Set when interrupt enable and DMA enable are on and the ring is
       empty, with the link up or in loopback.
   * - 1
     - Transmit packet with the interrupt request flag sent
     - Set for a flagged packet after its time on the wire (`Transmit`_).
   * - 2
     - PHY link failure
     - Set when the link drops with MAC control bit 7 set.
   * - 3
     - Transmit memory error
     - Set on a DMA fault.
   * - 4
     - Transmit abort
     - Set on an invalid descriptor and on a forced collision.
   * - 5
     - Receive threshold
     - See `Receive`_.
   * - 6
     - Receive cluster FIFO underflow
     - Set when a frame arrives with no buffer queued. The ``o2`` machine's
       variant keeps a network frame waiting until a buffer is posted and
       sets the bit when a wire would have delivered it (`Receive`_).
   * - 7
     - Receive DMA FIFO overflow
     - Never set: model DMA completes at once, so no internal FIFO fills.

Reads also return the receive FIFO read pointer in bits 12:8, the
transmit read pointer in 24:16 and in 29:25 the starting sequence number of
the cluster at the head of the receive FIFO
:src:`sgi-mace-2.0-spec p. 72`, which for an open gathered cluster is that of
its first packet.
With the MAC out of reset and receive DMA off, bit 30 reads the multicast
mask bit that DMA control bits 14:9 select
(:re:`chips devices/mace_ethernet/driver-questions.md#multicast-hash-test-bit
@68810977ff83; software expectation; software`);
otherwise the model reads 0. With receive DMA on the value is *unknown*: the
specification's wording suggests the bit holds its last value, and Linux's
``meth.h`` states the opposite enable condition
(:re:`chips devices/mace_ethernet/driver-questions.md#multicast-hash-test-bit
@14fa8fca23c4; unknown; spec page`).
Reading 0 there is an *approximation*. Bits 3, 4, 6 and 7
raise the interrupt output whenever set. Bit 0 raises it only with transmit
DMA and the transmit interrupt enable on, bits 1 and 2 only with transmit
DMA on, and bit 5 only with receive DMA and the receive interrupt enable on.
A disabled transmit channel masks the non-fatal transmit interrupts, a
disabled receive channel the receive interrupts
:src:`sgi-mace-2.0-spec p. 73`, *established*, and only the empty ring has
its own enable. Taking bits 0 to 2 as the non-fatal ones is *inferred*, so
the mask on the link-failure flag is too; that flag does not depend on
receive DMA
(:re:`chips
devices/mace_ethernet/driver-questions.md#what-gates-the-threshold-and-link-failure-flags
@5ef6abdf44d0; inferred; spec page`).

Whether a clear receive DMA enable also masks bit 6, receive underflow, is
*unknown*. The quoted sentence does not list the receive interrupts, and Linux
turning receive DMA off after an underflow does not tell a masked flag from one
that no new frame sets. The model leaves bit 6 unmasked, an *approximation*: a
guest that turns receive DMA off with the bit set keeps the line asserted. The
line state on a part in that condition would settle it.

Whether masking keeps a status bit clear or only holds off the line is
*unknown*. The model holds off the line and keeps bits 1 and 2, but bit 0
reads 0 while its enable is clear, and bit 5 is not newly set while receive
DMA is off, though one already set stays until the FIFO count equals the
threshold
(:re:`chips devices/mace_ethernet/driver-questions.md#bits-5-and-0-drop-without-an-acknowledge
@68810977ff83; software expectation; software`).
This is an *approximation*: software polling a masked flag may see a
different value on hardware, and a status read on a part with the channel
disabled would settle it. Bit 5 depends on neither transmit DMA enable nor
MAC core reset, *inferred*. The model clears DMA control and the flags when
the reset is asserted; whether hardware does is *unknown*. Whether the reset
stops link-failure scanning is *unknown*, and the model raises bit 2
regardless, an *approximation*. The
output drives CRIME slot 3 through
MACE :src:`sgi-mace-2.0-spec p. 72, 179`, *established*; both captures report
interrupt 3, *observed*.

DMA control
===========

Fields :src:`sgi-mace-2.0-spec p. 73`, *established*: 15 receive DMA
enable, 14:12 receive start offset in 64-bit words, 11 packet gathering,
10 receive runts, 9 receive interrupt enable, 8:4 receive threshold,
3:2 transmit ring size (8, 16, 32 or 64 KiB), 1 transmit DMA enable,
0 transmit interrupt enable. NetBSD ``if_mecreg.h`` has the same layout,
*software expectation*.

Changing the ring size while either DMA engine is on is ignored with
``LOG_GUEST_ERROR``; with the MAC held in reset the engines are not live and
the new size is taken. The transmit interrupt alias and the receive
interrupt alias write only their fields and read nothing.

Transmit
========

The transmit ring has 64, 128, 256 or 512 slots of 128 bytes
:src:`sgi-mace-2.0-spec p. 73, 78`. Software writes the 9-bit write
pointer; the read pointer belongs to the hardware and resets only through a
DMA engine reset. The ring is empty when the pointers are equal and full
when the write pointer is one behind the read pointer
:src:`sgi-mace-2.0-spec p. 74`.

Each slot starts with a command word :src:`sgi-mace-2.0-spec p. 79`:
15:0 length minus one, 22:16 offset of the first data byte in the slot
(8 or more; 0 means the data starts at the first concatenation pointer),
23 stop on abort, 24 interrupt when sent, 27:25 valid flags for three
concatenation pointers. Message headers always start on a 128-byte boundary.
The
inline data is back-filled so that its end is on an 8-byte boundary, even for a
packet with no pointers, and the pointer words are optional and may carry
packet
data when no pointer uses them. The pointers address data inside 4 KiB aligned
buffers :src:`sgi-mace-2.0-spec p. 78`, *established*. A pointer word holds
an address in bits 31:3 and
a length minus one in 47:32. After transmission the first word is
overwritten with a status vector: length in 15:0, success in bit 23 and
done in bit 63.

The model transmits only while DMA is enabled, the MAC is out of reset and
the link is up or the MAC is in loopback. It reads slots from the read
pointer up to the write
pointer, gathers the inline bytes and up to three pointers, sends the frame
to the network backend and writes back a status vector with the done bit,
the success bit and the length.

The status vector and read pointer update as soon as the frame goes to the
backend, but the interrupt that command bit 24 asks for, bit 1, is set only
after the frame's time on the wire at the negotiated speed, counted as for
receive underflow. The specification has it follow the packet being sent
:src:`sgi-mace-2.0-spec p. 72, 79`, *established*. The delay, on virtual time
from the pointer write and ignoring any frame ahead in the ring, is an
*approximation*, as is updating the vector and pointer first. While one
request is pending a later one keeps the earlier time and adds no second
interrupt, also an *approximation*: software that acknowledges between the two
sees only the first. With a request already pending, a later frame's interrupt
can come before that frame's own wire time has passed, because the earlier
deadline stands. Clearing transmit DMA enable leaves the timer armed: bit 1
still appears at the deadline, while the interrupt output stays masked.
Internal loopback sets bit 1 at once, since no source
gives it a wire time.

The only abort the model produces is the forced collision in loopback. Its
status vector has the done bit, the excess-collision bit (26) and the length
:src:`sgi-mace-2.0-spec p. 79`. Reporting excess collisions rather than a late
collision is *inferred*
(:re:`chips devices/mace_ethernet/driver-questions.md#forced-transmit-collision
@14fa8fca23c4; inferred; spec page`).
The retry count at the drop is *unknown* and the model leaves it 0, an
*approximation*. The model consumes the
slot and sets interrupt bit 4. With command bit 23 set it also clears transmit
enable, and setting the enable again resumes with the next slot, *inferred*.
With bit 23 clear the model keeps transmitting and logs ``LOG_UNIMP``, an
*approximation*. The specification also says an abort stops DMA
:src:`sgi-mace-2.0-spec p. 72`, so what a part does with the bit clear is
*unknown*
(:re:`chips devices/mace_ethernet/driver-questions.md#transmit-abort-and-command-bit-23
@68810977ff83; unknown; spec page`);
stopping only with the bit set is the one reading under which it does
anything. If a part stops regardless, the model sends later slots that
hardware would hold. A forced collision on hardware with the bit clear,
reading back transmit enable and the read pointer, would settle it.
Collision counts, deferral, late collision, underrun and excessive length are
never reported.

A descriptor the model finds invalid, with reserved
command bits set, a length over 2048 bytes, a bad start offset or flag
combination, or pointers that do not sum to the length, logs
``LOG_GUEST_ERROR``, sets bit 4, stops the engine and clears transmit enable.
A transmit DMA fault sets bit 3 and stops it the same way. A receive DMA
fault stops receive until the MAC is reset and sets no MACE flag
(:re:`chips devices/mace_ethernet/driver-questions.md#receive-dma-memory-errors
@68810977ff83; inferred; spec page`);
stopping is an *approximation*. A transfer to memory that no CRIME bank
matches is also recorded in CRIME's memory error registers, under the source
IDs listed there (:ref:`MACE source IDs <sgi-crime-mace-source-id>`), an *approximation*
(case ``unfitted-crime-bank`` in ``sgi-mace-eth-test.c``). A write to the
transmit pointer beyond the active ring is refused with ``LOG_UNIMP``.

The specification says the read pointer resets only through the DMA
engine reset :src:`sgi-mace-2.0-spec p. 74`; how software triggers that
reset is not stated. The model restarts a stopped transmit engine when it
sees the sequence "transmit disable, MAC reset pulse, new ring base,
transmit enable"; this is an *approximation* of an unknown reset.

Receive
=======

Receive buffers are 4 KiB clusters whose addresses software pushes into a
16-entry FIFO through the data port, 32 copies of one register
:src:`sgi-mace-2.0-spec p. 75`, *established*. The low 12 bits of a
pushed address are dropped. The FIFO contents do not reset; only the
read index, write index and count do. The information register holds the
count in 4:0, the read index in 11:8, a read generation bit in 12, the
write index in 19:16 and a write generation bit in 20. Software may read
the FIFO only while receive DMA is off; the model returns 0 and logs
``LOG_GUEST_ERROR`` otherwise. The specification says hardware does not
prevent overrun (:src:`sgi-mace-2.0-spec p. 75`); the model ignores a push
into a full FIFO and logs ``LOG_GUEST_ERROR``, an *approximation*.

A frame lands in a 256-byte bucket: the status vector in the first
64-bit word, then the data after the start offset set in DMA control
plus 2 bytes of padding :src:`sgi-mace-2.0-spec p. 80`. The vector holds
the true length of the packet in 15:0 (the model counts the 4-byte FCS
in it), the broadcast flag (20),
physical-match flag (26, either station address), multicast flag (19) and
multicast filter match flag (25), the sequence number in 31:27, a 16-bit
partial
Internet checksum in 47:32 and a one in bit 63 :src:`sgi-mace-2.0-spec
p. 81`.

A broadcast sets the multicast flag as well as the broadcast flag, *inferred*,
and a frame that only promiscuous mode admits sets none of bits 20, 25 and
26, *inferred*
(:re:`chips devices/mace_ethernet/driver-questions.md#receive-status-flags
@14fa8fca23c4; inferred; spec page`).
The model sets the filter match flag when a group address other than
broadcast hits the hash mask, whatever the filter mode. Whether all-multicast
mode sets bit 25 is *unknown*, so that is an *approximation*.

It adds
the FCS it computes, and sums the frame and FCS 16 bits at a time with
carry folded for the checksum. The carrier and error flags are never set.
Frames
under 60 bytes are dropped unless runts are enabled; frames over 1514
bytes are dropped with ``LOG_GUEST_ERROR``.

A frame that arrives with no buffer queued sets bit 6
:src:`sgi-mace-2.0-spec p. 72`, *established*. The frame is dropped, receive
DMA keeps running and no FIFO index moves, and each later such frame sets
the bit again, all *inferred*. Whether the bit returns after an acknowledge
with no new frame is *unknown*; the model sets it again only for a frame it is
keeping waiting, below
(:re:`chips
devices/mace_ethernet/driver-questions.md#receive-cluster-underflow
@5ef6abdf44d0; inferred; spec page`).
Linux ``meth.c`` depends on the bit: when all 16 clusters fill before it
runs, it leaves its receive loop only once a further frame sets it, *software
expectation*. IRIX takes the completed clusters and reposts, then lowers its
receive delay by one count if it is above zero, counts an input error and an
underflow, and acknowledges bits 6 and 7
(:re:`chips
devices/mace_ethernet/driver-questions.md#receive-cluster-underflow
@5ef6abdf44d0; software expectation; software`).

The ``o2`` machine's variant keeps the network frame in QEMU's queue until
software posts a buffer, so that a burst from the network backend arrives
whole. With the FIFO empty it sets bit 6 only when the waiting frame would have
arrived over the wire at the negotiated speed, behind the frames already
delivered, counting preamble, FCS and gap (123 us for 1514 bytes at 100 Mb/s),
and only if no buffer has been posted by then. It counts at most 16 full frames
of delivered wire time ahead of the clock. This is our *approximation* of link
pacing: the backend delivers a burst far faster than a wire, and IRIX counts an
input error for each underflow it sees. The chips repository gives no other
bound, since whether a short frame can wait in the chip's own receive buffers
is *unknown*.

This host flow control is also an *approximation* in losing no frame where
hardware would drop some. After an acknowledge with the FIFO still empty and a
frame waiting, the bit returns a frame time later, so a guest that acknowledges
without ever posting a buffer keeps taking the interrupt. A test on hardware
that counts frames lost to a burst would size the difference. A frame stays
queued while receive DMA is off, as Linux leaves it while handling an
underflow, or while the MAC is held in reset. Frames held while receive is off,
across an ``ifconfig`` down and up included, are delivered late where hardware
would drop them, part of the same *approximation*. A system reset, a VM stop or
a retry with the link down drops the queued frames, so ``stop`` and ``cont``,
``savevm`` and a restore all lose them. Looped frames never wait.

With gathering on, small back-to-back frames share a cluster when the
delay counter is running and at least four buffers are queued. The delay
is the 6-bit register at ``0x18`` in 30.69 µs steps
:src:`sgi-mace-2.0-spec p. 73, 80`; the model uses 30690 ns.

The receive threshold condition holds while the FIFO count differs from the
threshold, and bit 5 clears without an acknowledge once they are equal
(:re:`chips devices/mace_ethernet/driver-questions.md#receive-threshold-polarity
@68810977ff83; software expectation; software`).
IRIX's interrupt loop waits for that. The specification also prints the
Boolean ``!(Threshold != FIFO Count)`` :src:`sgi-mace-2.0-spec p. 73-74`,
taken as a misprint. The model sets bit 5 whenever receive DMA is on and the
two differ, so an acknowledge or a new threshold shows at once. The one
exception is a running delay count, which a packet starts and which holds
the event until it expires or fewer than four buffers remain
:src:`sgi-mace-2.0-spec p. 73, 80`. That a delay register alone, with no
packet pending, holds nothing back is *inferred*.

PHY management
==============

Registers ``0x60``, ``0x68`` and ``0x70`` form the two-wire interface
:src:`sgi-mace-2.0-spec p. 76`, *established*. Software writes the PHY
(bits 9:5) and register (4:0) numbers, writes any value to the read-start
register, then polls busy (bit 16 of the data register) before reading
the 16-bit result. A write puts the value in the data register with the
address already set. Linux ``meth.c`` and NetBSD ``if_mec.c`` use this
sequence, *software expectation*. Each operation takes 1 µs of virtual
time in the model, a choice the specification leaves open, and a second
request while busy logs ``LOG_GUEST_ERROR``.

The captures show a National DP83840 transceiver at MII address 8, revision
1 (:src:`dmesgd-2432 nsphy0`, :src:`dmesgd-5290 nsphy0`), *observed*.
OpenBSD ``if_mec.c`` says the PHY may answer at addresses 10 or 11 and
settle at 8 shortly after, so its driver scans after a delay
(near line 697), *software expectation*. Linux probes all 32 addresses
and knows the QS6612X, ICS1889, ICS1890 and DP83840 (``meth.c``).

The model has no PHY by default. MDIO reads return ``0xffff``, writes are
dropped, the link never comes up and transmit and receive are held off, so
the default machine passes no traffic. The ``phy-ics1890=on`` property with
``phy-address=N`` attaches the ICS1890 model (:doc:`ics1890`) at address N
instead. That is a different PHY from the one in the captures, an
*approximation*. QEMU has a DP83840 model (``hw/net/dp83840.c``,
:doc:`dp8384x`) but MACE does not use it. Published value and model
default side by side:

.. list-table::
   :header-rows: 1

   * - Item
     - Published O2s
     - Model default
   * - PHY
     - DP83840 revision 1, MII address 8
     - none; ICS1890 at a chosen address by option
   * - MAC revision
     - 1
     - 1

Access widths
=============

The specification defines 64-bit access only. The model also accepts the
following, an *approximation*:

- 32-bit accesses to the low 32 bits of MAC control, DMA control, the PHY
  data register and, for writes, interrupt status, the delay, the transmit
  interrupt alias, the PHY address, the PHY read start and the backoff seed,
  which is the word at offset + 4 because the device is big-endian;
- 32-bit writes to the receive FIFO data port at offset + 4;
- 16-bit reads of the transmit read and write pointers at ``0x34`` and
  ``0x36`` and a 16-bit write of the write pointer at ``0x36``;
- an 8-bit read at ``0x46``, the receive FIFO read-pointer byte.

Any other misaligned access logs ``LOG_UNIMP``.

Interrupt request register
==========================

A write to ``0x58`` of a value under 2^32 calls MACE's interrupt-request
hook, which updates CRIME's MACE inputs directly (the specification calls
the register a diagnostic that "generates an interrupt update packet"
:src:`sgi-mace-2.0-spec p. 70`). A read returns the last transmit status
vector. Upper bits set log ``LOG_UNIMP``.

Reset
=====

Reset sets MAC control to ``0x20000001`` and clears the other state,
cancels the delay and MDIO timers and drops the interrupt line. A 0-to-1
transition of MAC control bit 0 clears DMA control, interrupt status, the
delay, the transmit pointers and the FIFO indices.

Measurements
============

No register of this part has been read on a physical machine for this
project. Published captures are listed under `Identity and placement`_.

Model limits
============

- No default PHY, so no link and no traffic without ``phy-ics1890``.
- The SIA interface and line timing (duplex, speed, inter-packet gaps,
  collision backoff) are absent.
- The transmit engine does not load the diagnostic words.
- Receive carrier and error flags, the receive FIFO overflow event and every
  transmit abort cause except excess collisions are never raised.
- A loopback set in the PHY rather than the MAC takes the link down.
- Whether the transmit pointers wrap or are masked when the ring shrinks is
  *unknown*. The model leaves them: a write pointer outside the smaller ring
  is never reached, and transmit runs until it aborts on a sent slot.
- The transmit restart sequence and the ``o2`` variant's host flow control
  are approximations (`Transmit`_, `Receive`_).
- Migration works only between identical builds (``sgi-mace-eth`` version
  1).

Tests
=====

``tests/qtest/sgi-mace-eth-test.c`` covers receive admission, gathering and
threshold handling, the delay interval, transmit pointers, all four ring
sizes and reserved descriptors, DMA faults, the checksum vectors, register
reset and aliases, the MDIO registers, interrupt requests, the multicast hash
and secondary address, internal loopback, the collision abort and migration.
