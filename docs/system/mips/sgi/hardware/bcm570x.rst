.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-bcm570x:

=============================================
Broadcom BCM5701: Gigabit Ethernet controller
=============================================

Used in :ref:`sgi-ip53`: the IO9 board of the Origin 350, Onyx 350,
Tezro and Onyx 4 host machines carries one at PCI device 4 behind the
:term:`PIC`.

.. seealso::

   Platform pages: :ref:`sgi-ip53`.

The BCM5701 is a single-port, 10/100/1000 Mb/s PCI Ethernet MAC with an
integrated copper PHY. QEMU models the MAC as ``hw/net/bcm570x.c`` (QOM type
``bcm570x``, selected by ``model=bcm5701``) and the PHY as
``hw/net/bcm570x_phy.c``, a child device of the MAC that reports a settled
link on its ``link-changed`` GPIO output. The same type with
``model=bcm5704`` is a dual-port BCM5704, described in
:ref:`its own section <sgi-bcm570x-5704>`. :ref:`sgi-ip53-bcm570x` is the short entry in the IP53 platform
page (:doc:`/system/mips/sgi/ip53`); this page is the reference behind it. Facts are rated as described
in :ref:`sgi-ratings`.

.. _sgi-bcm570x-sources:

Sources
=======

- Broadcom, *BCM57XX Host Programmer's Interface Specification*, document
  57XX-PG105-R, 2008-01-29 (:src:`broadcom-57xx-pg105-r`). It covers the
  BCM5701 among other revisions. Cited by printed page or table number.
  It is the only register-level specification used. No BCM5701 data sheet
  is cited.
- The ``lspci`` listing of a real Altix 4700, rated *inferred*, is its owner's
  unpublished read; chips holds none of the output (``platforms/sn2/altix-4700.md``
  at ``87bcf9ec7``).
- The Origin 350 System User's Guide (:src:`007-4566-001 p. 69`), for the
  IO9 board and its place in the module.
- Published IRIX hardware inventories of IP53 machines, summarised on
  :ref:`sgi-sn-family-origin350`, for the PCI identity at device 4.
- Public driver source, as software expectations: OpenBSD
  ``sys/dev/pci/if_bge.c`` and ``if_bgereg.h`` at ``2df91d80c104``
  (the ``sgi-is-alive-at-7.9`` branch), and ``sys/dev/mii/brgphy.c``;
  Linux ``drivers/net/ethernet/broadcom/tg3.c`` and ``tg3.h`` at
  ``db2ddb871435``.
- The IRIX 6.5.30 kernel ``tg`` driver, as a guest whose observable
  behaviour the model must satisfy. It is a software expectation only.

Where a driver names a register differently from the specification, this
page uses the specification's name and says so.

.. _sgi-bcm570x-identity:

Identity and placement
======================

PCI identity
------------

The model's defaults, all QOM properties:

.. list-table::
   :header-rows: 1

   * - Field
     - Property
     - Default
     - Note
   * - Vendor
     - ``vendor-id``
     - ``0x14e4``
     - Broadcom.
   * - Device
     - ``device-id``
     - ``0x1645``
     - BCM5701.
   * - Subsystem vendor
     - ``subsystem-vendor-id``
     - ``0x10a9``
     - SGI.
   * - Subsystem device
     - ``subsystem-id``
     - ``0x8010``
     - Model choice.
   * - Revision
     - none
     - ``0x00``
     - Model choice.
   * - Class
     - none
     - ``0x0200``
     - Ethernet controller.
   * - Interrupt pin
     - none
     - INTA
     - One pin.

Published IRIX inventories of IP53 machines report ``14e4:1645`` at
configuration device 4, *observed* (:ref:`sgi-sn-family-origin350`), with
revision ``0x15`` according to that page. The model matches the vendor,
device and slot. Its PCI revision of ``0x00`` differs from the inventories,
and its subsystem identity is unconfirmed. Both are model choices,
*approximation*; the subsystem
identity is chosen so that the IRIX 6.5.30 ``tg`` driver binds. The
revision and subsystem identity the IO9 part really carries are
*unknown*. A read of its configuration space on an IP53 machine would
settle both.

BAR0 is one 64 KiB memory BAR. The model programs no other BAR. By default
there is no capability list. Two optional properties add one each, for the
Altix 350's drivers: ``pm-cap`` adds the power-management capability that
Linux's ``tg3`` insists on before it probes (*software expectation*), and
``pci-x`` adds the PCI-X capability with a 64-bit, 133 MHz status word and
clears the PCISTATE conventional-PCI bit. No source gives the slot's PCI-X
status or bus mode, so those values are an *approximation* bounded by ``tg3``
only checking that the capability exists and that bit.

Chip identification
-------------------

The upper half of the miscellaneous host control register (configuration
offset ``0x68``) holds the chip identification. The drivers take their
whole chip identity from it. The model reads ``0x0105`` there, the
BCM5701 B5 step in the public driver tables (OpenBSD ``if_bgereg.h``,
Linux ``tg3.h``), *inferred*. Whether the IO9 part is that step is
*unknown*. The field stays fixed across both resets and across a
configuration write of any width, so a driver that writes the whole dword
leaves it intact. That matters because ``tg3`` reads its identity from
those bits and takes a part whose id was cleared for a BCM5701 A0
(*software expectation*); the :term:`PROM`'s driver cleared it in a
model run before the fix (*observed*). With
``model=bcm5704`` the field reads ``0x2003``, the BCM5704 A3 step in
Linux ``tg3.h``, on both functions, *inferred*; the step of any real
part is *unknown*. The low 16 bits are writable storage, apart from the
two interrupt bits described under :ref:`sgi-bcm570x-interrupts`.

Placement on the IO9
--------------------

The IO9 sits in the module's lowermost slot, and its :term:`IOC4`, SCSI controller
and Ethernet controller appear at PIC configuration devices 1, 3 and 4
(:src:`007-4566-001 p. 69`, *established* for the board;
:ref:`sgi-sn-family-origin350` for the device numbers, *observed*). The
machine profiles place the BCM5701 at device 4, function 0, with INTA
wired to PIC input 3. The input number follows the public Linux
convention of device number minus one, *inferred*. The physical IO9
interrupt wiring has not been measured, *unknown*.

The profile creates the device with ``model=bcm5701`` and gives it the
machine's default NIC configuration, so ``-nic`` or ``-netdev`` selects
its network backend, and ``-nic none`` leaves it without one. Netboots
through it are recorded on ``onyx350`` and ``tezro`` only
(:ref:`sgi-sn-launch-metadata`).

.. _sgi-bcm570x-access:

Access paths
============

Software reaches the chip three ways. *software expectation*, from the
public drivers.

BAR0
  Offsets ``0x0000``-``0x00ff`` alias PCI configuration space. Offsets
  ``0x0100``-``0x7fff`` are the register file. Offsets ``0x8000``-``0xffff``
  are a window onto on-chip SRAM. Drivers reach ``MISC_CTL`` and
  ``PCISTATE`` through whichever path suits them, and the model keeps
  both views on one state.

Indirect register window
  Writing a register offset to configuration ``0x78`` and then reading or
  writing configuration ``0x80`` reaches that register-file offset. Every
  side effect of the BAR path fires through it too. The BCM5700 and
  BCM5701 drivers issue the global reset this way.

Indirect memory window
  Configuration ``0x7c`` selects an SRAM offset and ``0x84`` accesses
  that word. The window base also positions the BAR window in the real
  part. In the model the SRAM is 32 KiB and every SRAM offset is taken
  modulo 32 KiB, so the base has no effect on which word the BAR window
  shows.

The indirect windows respond only to 32-bit configuration accesses. Any
other width falls through to ordinary configuration storage.

BAR0 accepts 32-bit aligned reads and writes. It accepts two other
accesses: a byte or aligned halfword read inside ``0x0410``-``0x0417``, the
first station-address register pair, which returns the addressed bytes of the
stored little-endian register. The driver copies the pair with whatever width
its block copy uses (*software expectation*, :re:`chips
devices/bcm5701/README.md#descriptors-frame-data-and-the-station-address-in-irix
@a0754035dc21; software expectation; software`). A doubleword read is not
accepted by the device; whether the :term:`Bridge` splits one into two
32-bit reads is *unknown*. All other widths and misaligned accesses fail the memory transaction.
*approximation*: the widths the real part accepts are *unknown*.

.. _sgi-bcm570x-registers:

Register map
============

The table lists registers with modelled behaviour. "Stored" means the
write is kept and read back with no other effect. Offsets are in the
register file, widths are 32 bits, and every register reads zero after
reset unless noted. Names follow :src:`broadcom-57xx-pg105-r`. The access
column shows the model's behaviour.

.. sgi-registers: base=0x90000000 width=32
   skip=0x410:station-address,0x414:station-address,0x450:derived
   map=/machine/peripheral/bridge:0:0x40000000
   setup=0x40024010:0x10000000,0x40024004:6
   qemu="-nodefaults -M none -cpu R10000 -device sgi-xio-test-target,id=transfer-ram,size=16M -device sgi-bridge,id=bridge,board-part=030-1244-001,fabric=/machine/unattached/system[0] -netdev user,id=n0 -device bcm570x,addr=4.0,netdev=n0"

.. list-table::
   :header-rows: 1

   * - Offset
     - Name
     - Reset
     - Access
     - Notes
   * - ``0x0204``
     - Interrupt mailbox 0 (low)
     - ``0``
     - RW
     - Mask and acknowledge (:ref:`sgi-bcm570x-interrupts`).
   * - ``0x026c``
     - Standard receive producer mailbox
     - ``0``
     - RW
     - Refused with ``LOG_GUEST_ERROR`` if the ring control block length
       is zero or the value is 512 or more.
   * - ``0x0274``
     - Jumbo receive producer mailbox
     - ``0``
     - RW
     - Values from 256 up are refused with ``LOG_GUEST_ERROR``.
   * - ``0x0284``
     - Receive return consumer mailbox
     - ``0``
     - RW
     - Refused when the value reaches the return ring length.
   * - ``0x0304``
     - Send producer mailbox
     - ``0``
     - RW
     - Doorbell: transmits up to this index.
   * - ``0x0400``
     - MAC mode
     - ``0``
     - RW
     - Bit 0 reads back zero. The rest is stored.
   * - ``0x0404``
     - MAC status
     - ``0``
     - W1C
     - A write clears the bits written. The model never sets any.
   * - ``0x0410``-``0x0414``
     - MAC address 0, high and low
     - station address
     - RW
     - Transmit source address slot 0 and the receive filter.
   * - ``0x0418``-``0x042c``
     - MAC addresses 1 to 3
     - ``0``
     - RW
     - Receive filter slots; slot 0 only is used as the transmit source.
   * - ``0x044c``
     - MII communication
     - ``0``
     - RW
     - PHY access (:ref:`sgi-bcm570x-mii`).
   * - ``0x0450``
     - MII status
     - derived
     - RW
     - Bit 0 reads the PHY link or the written bit 0; bit 1 reads back as
       written. The other bits read zero. See the note below the table.
   * - ``0x0454``
     - MII mode
     - ``0``
     - RW
     - Stored. Auto-poll has no effect.
   * - ``0x0468``
     - Receive MAC mode
     - ``0``
     - RW
     - Bit 1 enables receive and bit 8 is promiscuous mode. Bit 0 reads
       back zero.
   * - ``0x0470``-``0x047c``
     - Multicast hash table
     - ``0``
     - RW
     - 128-bit multicast filter, register 0 first.
   * - ``0x2440``-``0x2448``
     - Jumbo receive ring control block
     - ``0``
     - RW
     - Host address and flags. Bits 0 and 1 matter.
   * - ``0x2450``-``0x2458``
     - Standard receive ring control block
     - ``0``
     - RW
     - Host address, then maximum length (31:16).
   * - ``0x3c00``
     - Host coalescing mode
     - ``0``
     - RW
     - Bit 1 enables. Bit 0 reads back zero.
   * - ``0x3c08``-``0x3c14``
     - Coalescing ticks and frame counts
     - ``0``
     - RW
     - Receive ticks, send ticks, receive count, send count.
   * - ``0x3c38``-``0x3c3c``
     - Status block host address
     - ``0``
     - RW
     - High, then low word.
   * - ``0x4400``
     - Buffer manager mode
     - ``0``
     - RW
     - Timed enable (:ref:`sgi-bcm570x-bufmgr`).
   * - ``0x4404``
     - Buffer manager status
     - ``0``
     - RO
     - A write logs ``LOG_GUEST_ERROR`` and is ignored.
   * - ``0x5034``
     - Firmware progress
     - ``0xffffffff``
     - RO
     - Always reads all ones. A write logs ``LOG_UNIMP`` and is
       ignored.
   * - ``0x6800``
     - General mode control
     - ``0``
     - RW
     - DMA swap bits, checksum bits.
   * - ``0x6804``
     - Miscellaneous configuration
     - ``0``
     - RW
     - Bit 0 starts the global reset.
   * - ``0x6838``-``0x6848``
     - Serial EEPROM controller
     - ``0``
     - RW
     - See :ref:`sgi-bcm570x-eeprom`.

The register file is 32 KiB. Every offset is backing storage. A write to
an offset with no special handling logs ``LOG_UNIMP`` and is stored, and a
read returns the stored word without a log. Registers the model reads for
their stored value, such as the coalescing counts, the ring control block
addresses and ``0x6800``, fall in that class, so a ``LOG_UNIMP`` line for
one does not mean the write was ignored.

Several registers need a specification detail not obvious from the
drivers.

- Receive MAC mode bit 1 resets to zero, so nothing is received until
  software sets it :src:`broadcom-57xx-pg105-r p. 391, Table 268`,
  *established*. The model drops frames, without holding them, while it is
  clear.
- The jumbo ring control block's length half is unused. Only bit 1
  (disable ring) and bit 0 (extended 64-byte descriptors) matter
  :src:`broadcom-57xx-pg105-r p. 438, Table 341`, *established*. The
  standard ring's length half is the largest frame it carries
  :src:`broadcom-57xx-pg105-r p. 91`.
- Bits 0 of the mode registers at ``0x0400``, ``0x0468``, ``0x3c00`` and
  ``0x4400`` are self-clearing resets. The model clears them without
  resetting anything else, except in the buffer manager, where the write
  zeroes the register first.
- MAC mode bits other than reset are stored. The model has no MAC state
  machine behind the port-mode, DMA-enable or statistics bits.

.. _sgi-bcm570x-reset:

Reset and the firmware handshake
================================

The chip's on-board bootcode is not modelled. Software only sees it
through one SRAM word and one register.

The word is SRAM ``0x0b50``. Drivers write the magic value ``0x4b657654``
there and poll for its one's complement ``0xb49a89ab`` when the bootcode
has finished :src:`broadcom-57xx-pg105-r p. 152`, *established* for the
handshake. The drivers' order of writing and polling is a *software
expectation*. The model complements every value written
to this word. The magic therefore reads back as ``0xb49a89ab`` whether the
driver writes it before the global reset, as OpenBSD and Linux do, or
after, as the IRIX 6.5.30 ``tg`` driver does. A second write flips the
word again. The model has no bootcode delay. *software expectation*,
*approximation*.

The register is ``0x5034``, the firmware progress word. It reads
``0xffffffff`` in every state. The IRIX 6.5.30 ``tg`` driver stops
attaching when it reads zero, so the model never returns zero.
*software expectation*. Which real progress values the bootcode
reports is *unknown*.

Two resets exist.

Global reset
  A write with bit 0 set to ``0x6804``, by BAR or indirect window.
  It clears the register file but keeps the SRAM, as the guide says internal
  memory "remains unchanged after reset" (:src:`broadcom-57xx-pg105-r p. 161`,
  *established*; :re:`chips devices/bcm5701/README.md#reset-values
  @a0754035dc21; established; spec page`). It returns the ring indices,
  status tag and coalescing state to zero. It masks the interrupt, drops
  frames held for the receive path, cancels pending timers, rewrites the
  firmware word with the magic's complement, and reloads the station
  address. It leaves PCI configuration, the indirect window bases,
  the PHY and a transmit already in progress alone. Bit 0 of ``0x6804``
  reads zero afterwards.

Cold reset
  The QEMU reset. It clears the same state and the SRAM (power-up contents
  are *unknown*, so zero is an *approximation*), plus the window bases and the
  transmit state, resets the PHY, and reloads the station address. It does
  *not* write the firmware word: SRAM ``0x0b50`` reads zero until the
  driver writes the magic.

The station address comes from the device's ``mac=`` setting and is loaded
on every reset into two places: SRAM ``0x0c14``/``0x0c18`` as the mailbox
the public drivers read (the high word carries the tag ``0x484b``), and
MAC address 0 at ``0x0410``/``0x0414``. The first holds address bytes 0-1
in the low half of the high word, and bytes 2-5 in the low word. Slots 1
to 3 are zero. On the BCM5701 the :ref:`default EEPROM image
<sgi-bcm570x-eeprom-default>` carries the same address. Loading the two
places at reset rather than reading that image is an *approximation* of
the bootcode, whose own behaviour is *unknown*.

.. _sgi-bcm570x-mii:

MII management and the PHY
==========================

``MI_COMM`` at ``0x044c`` is the only path to the PHY. Layout
:src:`broadcom-57xx-pg105-r p. 388, Table 261`, *established*:

- bit 29: start/busy,
- bit 28: read failed,
- bits 27:26: command, ``10`` read and ``01`` write,
- bits 25:21: PHY address,
- bits 20:16: register number,
- bits 15:0: data.

The model behaves as follows.

- A write with bit 29 clear is stored. It does nothing else.
- A write with bit 29 set runs at once and returns with bit 29 clear. The
  model has no transaction delay, *approximation*; the delay is *unknown*.
- A read keeps bits 27:16 of the request, takes the PHY register as bits
  15:0, and clears everything above bit 27. Request ``0x2822ffff``
  therefore reads back as ``0x08220020``, and so does ``0xf822ffff``. This
  follows the specification's rule that command and address fields are
  ordinary read/write fields, *inferred*.
- A write keeps the whole request apart from bit 29, so bits 31:30 and
  bit 28 stay as the caller wrote them. The specification fixes bits 31:30
  at zero. The model does not enforce that on writes, *approximation*.
- The command ``00`` or ``11`` logs ``LOG_UNIMP``, clears bit 29 and
  touches nothing. The specification calls both undefined.
- The PHY address field is not decoded. Every address reaches the one PHY,
  and read-failed is never set. The real part answers only its own
  address, *unknown*.
- ``MI_STS`` (``0x0450``) bits 1:0 are read/write and the other bits read
  zero (:src:`broadcom-57xx-pg105-r p. 389`, *established*). With
  auto-polling off a written bit 0 forces the link up, so the read-back of
  what the driver wrote is *inferred* from the access type (:re:`chips
  devices/bcm5701/README.md#what-irixs-driver-programs @a0754035dc21;
  inferred; spec page`). The model reads bit 0 as set when the PHY link is up
  or software wrote one, and bit 1 (10 Mb/s mode) as written, without acting
  on it (*approximation*).

The PHY identity registers decode to the Broadcom OUI ``0x000818`` and
model ``0x11``, the pair the OpenBSD ``brgphy`` driver matches for a
BCM5701: register 2 reads ``0x0020`` and register 3 reads ``0x6110``.
The revision nibble is zero. This is a choice that makes the public driver
bind, *approximation*. The IO9's actual PHY identity is *unknown*; a read
of PHY registers 2 and 3 on an IP53 machine would settle it.

With ``model=bcm5704`` register 3 reads ``0x6190``, model ``0x19``, which the
Linux ``tg3`` driver recognises as the BCM5704's copper PHY: its id
``0x60008190`` is what the driver forms from registers 2 and 3
(:re:`chips devices/bcm5704/README.md#phy-identification-order
@a0754035dc21; software expectation; software`). The revision nibble is
zero, *approximation*.

.. list-table::
   :header-rows: 1

   * - Reg
     - Name
     - Reset
     - Behaviour
   * - ``0x00``
     - Control
     - ``0x1140``
     - Stored, apart from reset (bit 15, which restores the defaults and
       ignores the rest of the write) and restart (bit 9), which clear
       themselves.
   * - ``0x01``
     - Status
     - ``0x7909``
     - Read only. Bits 2 and 5 (link, negotiation complete) join when the
       link is up, giving ``0x792d``. The link bit does not latch low.
   * - ``0x02``, ``0x03``
     - Identity
     - ``0x0020``, ``0x6110``
     - Read only.
   * - ``0x04``
     - Advertisement
     - ``0x01e1``
     - Stored, all 16 bits.
   * - ``0x05``
     - Partner ability
     - ``0``
     - Link up: the advertisement with bit 14 (acknowledge) set. Link
       down: zero. Read only.
   * - ``0x09``
     - 1000BASE-T control
     - ``0x0200``
     - Stored.
   * - ``0x0a``
     - 1000BASE-T status
     - ``0``
     - Link up: ``0x7800``. Link down: zero. Read only.
   * - ``0x0f``
     - Extended status
     - ``0x3000``
     - Constant. Read only.
   * - ``0x19``
     - Auxiliary status
     - ``0``
     - Link up: ``0x8700`` (negotiation complete, 1000BASE-T full
       duplex). Link down: zero.

Register layout is the IEEE 802.3 clause 22 MII set, plus the Broadcom
auxiliary status summary the BSD ``brgphy`` driver reads for the settled
speed and duplex, *software expectation*. The reset and constant values
are the model's, not measured, *approximation*.

Reads and writes of any other register log ``LOG_UNIMP`` and read zero. A
write to a read-only register logs ``LOG_GUEST_ERROR`` and is ignored.
Zero rather than all ones is deliberate: all ones is what an absent PHY
reads as.

Link and negotiation
--------------------

The PHY has no cable. Its link is up when negotiation has completed and
the network backend's link is up. Negotiation starts out of reset, on a control register write that
restarts it or leaves it enabled and not isolated, and on a status or
auxiliary status read that finds it neither running nor complete with
negotiation enabled. It completes
100 ms of virtual time later. The partner always agrees to 1000BASE-T full
duplex. There is no forced-speed mode: the speed and duplex bits, loopback
(bit 14), power-down (bit 11) and the master/slave controls are stored and
do nothing. Writing isolate (bit 10) clears completion and cancels a running
negotiation, but a later status read starts a new one, because the model
does not hold negotiation off while isolated.
If negotiation is disabled the model does not start it, and a link that
had already come up stays up. A backend link drop takes the link down at
once and a recovery brings it back at once, without renegotiating.
All of this is an *approximation* of a real PHY; negotiation time and
partner behaviour on the IO9 are *unknown*.

.. _sgi-bcm570x-bufmgr:

Buffer manager startup
======================

``BUFMGR_MODE`` (``0x4400``) bit 1 enables the block. After the host sets
it, the specification says the bit stays clear until the block has started,
then reads set; the host polls it for up to 10 ms
:src:`broadcom-57xx-pg105-r p. 152, steps 38-39`, *established*. Once
started the bit persists, and clearing it requests a halt
:src:`broadcom-57xx-pg105-r p. 467, Table 383`, *established*. The
startup time is not specified, *unknown*.

The model completes startup 8 ms of virtual time after the enable
request, inside the host's 10 ms budget, *approximation*. The enable bit
reads clear meanwhile. A repeat request keeps the first deadline. Clearing
the bit halts at once, since there is no buffer pool to drain. A write
with bit 0 set first zeroes the register and cancels a pending start, and
a global reset cancels it too. The pending state and its deadline migrate.
The model has no internal buffer pool, so the status register
(``0x4404``) never reports an error or a low-buffer condition.

.. _sgi-bcm570x-rings:

Rings and DMA
=============

Ring setup
----------

Software describes each ring with a control block holding a 64-bit host
address, a length/flags word and an on-chip address. The model reads:

- the send ring block from SRAM ``0x0100``: host address, then ring length
  in bits 31:16 of the third word,
- the receive return ring block from SRAM ``0x0200``, same layout,
- the standard receive ring block from registers ``0x2450``-``0x2458``,
- the jumbo receive ring block from registers ``0x2440``-``0x2448``.

The send ring and the return ring take their lengths from the control
block. The standard receive ring is fixed at 512 descriptors and the jumbo
ring at 256, whatever the control blocks say, because the standard ring's
length half is a buffer size, not a count. The mini ring and the on-chip
send ring are not modelled. A host address written as two 32-bit
halves is composed with the more significant half at the lower offset. The
model gives ``MISC_CTL`` bit 3 (word swap) no further effect on that
pair: with the bit set, a 32-bit access at the lower offset of an on-chip
eight-byte field reaches its more significant word, which is what the
drivers rely on when they write the high half first. That is *established*
for 32-bit phases. The pair is not exchanged, and the swap-clear case (low
half at the lower offset) is not modelled. A 64-bit target phase with the
word swap set is *unknown*: the BAR refuses every 64-bit access and logs
the case as unimplemented.

The send ring and both receive rings live in host memory. The model reads
and writes them through the device's own PCI bus-master address space, so
the host bridge translates every address.

DMA byte order
--------------

The chip is big-endian internally with a 64-bit memory. The model builds
descriptors and the status block as the chip's internal image, then
permutes bytes inside each aligned doubleword according to ``MODE_CTL``:
bits 5 and 4 (word swap and byte swap) for frame data, bits 2 and 1 for
everything else. With both clear, an aligned doubleword goes out
reversed. The byte at image lane *l* (lane 0 most significant) lands at
lane ``l ^ 7 ^ (3 if byte swap) ^ (4 if word swap)`` of the same
doubleword, so both swaps set gives an unchanged order.

For frame data every combination is *established* at both bus widths
:src:`broadcom-57xx-pg105-r Tables 102-109`. For descriptors and the status
block, the no-swap and all-swap cases are established
and the single-swap cases are *inferred*. The model uses the transfer's
PCI address modulo 8 as the lane, an *approximation*: the chip's internal
buffer alignment is not modelled. How the resulting bytes reach guest
memory is the host bridge's business. Whether a 64-bit data phase or two
32-bit phases carries them on a given slot is *unknown*.

Transmit
--------

The host fills 16-byte descriptors in the send ring and writes the new
producer index to the mailbox at ``0x0304``. The model then walks from its
consumer to that index. A descriptor holds a 64-bit buffer address, a
16-bit length, 16-bit flags and, in the last word, the maximum segment
size in its upper half. The register manual reserves that half and defines
no segment-size field (:re:`chips
devices/bcm5701/README.md#send-descriptor-flags
@a0754035dc21; established; spec page`), so the model's reading is an
*approximation* that the segmentation offload below uses. Descriptors
accumulate until one with the END flag (``0x0004``)
completes a frame.

The model reports completion through the status block, not a register
(:ref:`sgi-bcm570x-status`). Details:

- A producer index at or past the ring length, or a zero ring length,
  logs ``LOG_GUEST_ERROR`` and sends nothing.
- A frame over 9600 bytes is dropped whole with ``LOG_GUEST_ERROR`` and
  the walk resumes at the next END. The limit is a model choice shared
  with the other SGI adapters, not the hardware's, *approximation*.
- A failed descriptor or buffer read stops the walk. The consumer rolls
  back to the start of the unfinished frame, so a later doorbell retries
  it. Frames already complete are reported.
- IP checksum (flag ``0x0002``) and TCP/UDP checksum (flag ``0x0001``)
  offload run on IPv4 frames before sending. A frame that is not IPv4 or
  whose lengths do not fit is sent unchanged.
- Source address replacement is a per-frame request :src:`broadcom-57xx-pg105-r pp. 92-95, 167`,
  *established*. Flag bit 12 (``0x1000``) asks for it and bits 14:13 pick
  one of the four station address slots. The model reads the flags from
  any descriptor of the frame and applies the replacement only to frames
  whose maximum segment size is zero. Without the flag the host's source address goes
  out unchanged.
- A non-zero maximum segment size asks for TCP segmentation. A plain IPv4
  TCP frame with more payload than one segment is cut into segments of
  that size. Each gets its own copy of the headers, a fresh IP
  identification and sequence number, and recomputed checksums, and only
  the last keeps FIN and PSH. With a vnet-header backend the model hands
  the frame to the backend for segmentation instead. Any frame that is not
  plain IPv4 TCP, or whose lengths do not fit, goes out whole. This
  offload is an *approximation* of the chip's firmware-assisted
  segmentation, whose exact output is *unknown*.

Receive
-------

The host posts 32-byte buffer descriptors on the standard or jumbo ring
and writes the producer index to its mailbox. The model accepts a frame
from the backend when all of these hold, and otherwise leaves the frame
queued in the backend:

- receive MAC mode bit 1 is set (a frame arriving while it is clear is
  discarded, not queued),
- host coalescing is enabled,
- the return ring is configured and has a free slot,
- a buffer is posted on the standard ring, or on the enabled jumbo ring.

The address filter follows the guide's packet filtering chapter
(:src:`broadcom-57xx-pg105-r p. 168-169`, *established*; :re:`chips
devices/bcm5701/README.md#multicast-hash @a0754035dc21; established; spec
page`). With the promiscuous bit (``0x0468`` bit 8) set, every frame is
accepted. Otherwise a unicast frame must match one of the four station
address slots at ``0x0410``-``0x042c``, and a multicast frame needs its bit
in the 128-bit hash table at ``0x0470``-``0x047c``: the low seven bits of
the CRC-32 of the six address bytes pick the bit. Bits 6:5 choose the
register (0 is ``0x0470``) and bits 4:0 the bit within it. A broadcast
frame is always accepted; the guide's wording puts broadcast behind the
hash, so this is an *approximation* the drivers rely on. The model
implements no VLAN stripping or receive rules. Frames shorter than 60
bytes are padded to 60. Frames over 9600 bytes are dropped with
``LOG_GUEST_ERROR``.

A frame no longer than the standard ring's maximum length takes a standard
buffer. A longer frame takes a jumbo buffer, which must be large enough
for it. A longer frame with no usable jumbo ring is dropped with
``LOG_GUEST_ERROR``. The jumbo ring is usable when its host address is
non-zero and neither bit 0 nor bit 1 of its flags is set. The model
does not parse the extended 64-byte jumbo descriptor, and bit 0 logs
``LOG_UNIMP`` when written.

The model copies the frame into the buffer, then writes a 32-byte
completion descriptor to the return ring. It holds the buffer address, the
ring index in bits 31:16 and frame length in bits 15:0 of the next word
(the length includes four bytes for the frame check sequence the model
does not append), a flags word, the checksum word and the opaque word
copied from the buffer descriptor. The flags set are END (``0x0004``),
jumbo ring (``0x0020``), ``0x1000`` for any IPv4 frame whose header sum
verifies, ``0x4000`` for any TCP frame (fragments included), and ``0x2000``
when the TCP or UDP sum verifies over an unfragmented datagram. The checksum word holds
the IP header sum in bits 31:16 and the transport sum in bits 15:0.
The model sums the frame itself. The error flag is never set because the
model never receives a bad frame. ``MODE_CTL`` bit 23 leaves the pseudo-header
out of the transport sum, so the transport-valid flag is not set. Bit 9
(raw receive checksum mode) logs ``LOG_UNIMP`` and reports no sums.

When a frame belongs to a ring that has nothing posted while the other
ring has a buffer, the model discards it, counts it, and logs
``LOG_GUEST_ERROR`` once per shortage. The count is the 32-bit word at SRAM ``0x0898``
(``nicNoMoreRXBDs``, :src:`broadcom-57xx-pg105-r p. 110, Table 49` and
:src:`broadcom-57xx-pg105-r p. 114, Table 54`). The specification names no
ring for the counter, so the model counts both. What the chip does with a
frame whose ring is empty is *unknown*; discarding avoids stalling the
frames behind it.

A write to a receive producer mailbox, to the return consumer, to the
receive MAC mode with the enable bit set, to the coalescing mode with
enable set, or an interrupt unmask retries a frame the backend is holding.

.. _sgi-bcm570x-arrival:

Arrival latency
---------------

The model has no wire or peer time. It therefore publishes a receive
completion a fixed floor after the backend hands over the frame: the
descriptor and data are written at once, but the status block's receive
producer and the interrupt follow 200 microseconds of virtual time later.
The floor is the ``rx-arrival-latency-us`` property. The mechanism and the
200 microsecond default are shared code with the other SGI Ethernet
adapters, and each device has its own property and line. Zero turns it off. The line holds at most 256
completions. This is an *approximation*; the hardware's real delay is
*unknown*.

.. _sgi-bcm570x-status:

Status block and host coalescing
================================

The chip reports progress through a status block that it writes to host
memory, not through registers. The model writes the block only while host
coalescing mode bit 1 is set, at the address in ``0x3c38``/``0x3c3c``.
It is 80 bytes. The fields the model fills use the public drivers'
structure, *software expectation*: a status word with bit 0 (updated) set,
a tag that increments on every update, the jumbo and standard receive
consumers at bytes 8 and 10, the receive producer at byte 16 and the send
consumer at byte 18. Offsets are those of the drivers' little-endian
structure. The chip builds the block as a big-endian image, which puts
each 16-bit field in the other half of its 32-bit word, and the
non-frame swap controls then apply. Everything else is zero. A failed block write
logs ``LOG_GUEST_ERROR``, posts no interrupt, and is usually retried by the
coalescing timers. A send doorbell that completes no descriptor is not
retried.

An update occurs only on four criteria :src:`broadcom-57xx-pg105-r p. 63`,
*established*:

- the receive descriptors consumed since the last update reach the count
  in ``0x3c10``,
- the send descriptors consumed since the last update reach ``0x3c14``,
- the receive tick budget in ``0x3c08`` expires with a frame received since
  the last update,
- the send tick budget in ``0x3c0c`` expires with a send consumer moved
  since the last update.

A zero count or tick value turns its criterion off, and with all of them
off the chip reports nothing :src:`broadcom-57xx-pg105-r pp. 453-454`,
*established*. Each budget reloads on every update, whatever caused it, and
once expired stays expired until the next update, so an idle ring reports
the next event at once. The model counts ticks of one microsecond on the
virtual clock. A failed status write is retried within 250 ms.

Deviations, each an *approximation*:

- A send doorbell that completes no descriptor still posts an update. No
  criterion covers it.
- Coalescing mode bit 3 (coalesce now) and the during-interrupt registers
  ``0x3c18``-``0x3c24`` are stored and do nothing.
- The statistics block is not DMA'd. ``0x3c28``-``0x3c34`` and
  ``0x3c40``-``0x3c44`` are stored with nothing behind them. The one
  exception is the receive shortage counter above.

.. _sgi-bcm570x-interrupts:

Interrupts
==========

The device drives INTA as a level. The line is high while an update is
pending and neither mask is set:

- the pending latch is set by a status block update the driver has not yet
  acknowledged,
- the interrupt mailbox mask is any non-zero value written to ``0x0204``,
- the global mask is ``MISC_CTL`` bit 1.

Any write to ``0x0204`` clears the pending latch. A non-zero value also
sets the mask, and zero clears it and retries a held frame
:src:`broadcom-57xx-pg105-r p. 372`, *established*. ``MISC_CTL`` bit 0
acknowledges the interrupt: a write with the bit set clears the latch,
and the bit reads back zero. The two ``MISC_CTL`` bits act through
configuration space or the BAR alias. After any reset the mailbox mask is
set.

``PCISTATE`` (configuration ``0x70``) is read-only to the guest. Bit 1
(interrupt not active) is the inverse of the line, so a driver's shared
interrupt check reads true exactly when the line is low. Bit 2 (PCI bus
mode) is set because the chip runs as a conventional PCI function. Bit 4
(32-bit bus) is set when the device is created and follows the host
bridge's REQ64# sample. With ``pci-x`` set, bit 2 is clear (*approximation*,
see above). Which of these the IO9 slot would show is *unknown*; the PIC's
own PCI-X mode is not modelled by this device.

An update that lands while the mailbox is masked sets the pending latch,
but the next write to the mailbox, the unmask included, clears it, so no
interrupt follows. The specification says every write to the mailbox
clears interrupt state, *established*; software has to re-read the status
block after unmasking.

With tagged status (``MISC_CTL`` bit 9) the byte in bits 31:24 of the value
written to the interrupt mailbox is the last status tag the driver saw. It is
not a mask: the low 24 bits mask as before, and the line stays pending while
the tag written differs from the tag of the block the chip last posted. This
is the semantics ``tg3`` relies on (*software expectation*); the chip's own
rule is not documented to the register level here.

The Set Interrupt bit (bit 2) of the miscellaneous local control register at
``0x6808`` is write-only. While the mailbox is zero it sets the pending latch,
so the line rises unless a mask holds it; while the mailbox is non-zero it does
nothing. A driver uses it after unmasking to recover an update that landed
while masked :src:`broadcom-57xx-pg105-r p. 507`, *established*; the use is a
*software expectation* (:re:`chips devices/bcm5701/README.md#what-irixs-driver-programs
@a0754035dc21; software expectation; software`). The bit reads back zero and a
later mailbox write clears the latch as above. The model does not implement
the MSI-mode exception.

Altix 350 additions
-------------------

These are rated by what they rest on. The first two rows are properties that
default off; the rest apply to every ``bcm570x`` device.

.. list-table::
   :header-rows: 1

   * - Behaviour
     - Rating
     - Basis and limit
   * - ``pm-cap``, ``pci-x`` capabilities
     - *software expectation*
     - ``tg3`` checks the capabilities and the PCISTATE bit.
   * - The PCI-X status word and the PCISTATE bus mode
     - *approximation*
     - The status word has no source for the slot.
   * - ``link-change-status``: when autonegotiation settles, the next status
       block carries the link-changed flag (``0x2`` in the status word) and
       MAC status bit 12 (link state changed) is set
     - *software expectation*
     - A 5701 has neither a link-change register nor an MI interrupt, so
       ``tg3`` learns of a link change from this flag. The settle is a
       100 ms timer, as above; real timing is *unknown*.
   * - The mailboxes also appear at ``0x5800`` to ``0x59ff`` of the register
       file
     - *software expectation*
     - ``tg3_write_indirect_mbox`` in ``drivers/net/ethernet/broadcom/tg3.c``
       in Linux writes a mailbox through the indirect register window at the
       mailbox offset plus ``0x5600``, for chips with a mailbox write bug. That
       the 2.6.9 and 2.6.18 drivers of the CentOS and RHEL guests do so on a
       PCI-X 5701 is what those boots needed; their source was not
       available to check.
   * - Register-window offsets at or past the 32 KiB register file are
       ignored on a write (logged as unimplemented) and read as zero
     - *approximation*
     - ``tg3`` clears and loads the on-chip CPU scratch at ``0x30000`` and up
       through the window. The scratch is not modelled, so a 5701 that needs
       its firmware fix gets none.
   * - The DMA engines run a descriptor written through the queue-test
       registers (``0x5c28``, ``0x5c78``): a host buffer is copied to or from
       the chip's memory and the completion queue is posted
     - *software expectation*
     - ``tg3``'s DMA self-test. Writes to those two registers are no longer
       stored. Only the 32-byte test ``tg3`` runs is modelled.
   * - Tagged status
     - *software expectation*
     - See the interrupt mailbox above.

.. _sgi-bcm570x-eeprom:

Serial EEPROM controller
========================

Registers ``0x6838`` (command), ``0x683c`` (data), ``0x6840`` (direct pin
control) and ``0x6848`` (delay) follow Tables 441-443 and the delay
register description of :src:`broadcom-57xx-pg105-r pp. 514-516`,
*established*. The command word holds read direction (bit 31), complete
(bit 30, write one to clear), controller reset (bit 29), device id
(bits 28:26), start (bit 25, self-clearing) and a word address in bits 15:2.

On the BCM5701 without an ``eeprom`` drive, the model serves the
:ref:`default image <sgi-bcm570x-eeprom-default>` below. On the BCM5704
a command with start set logs ``LOG_GUEST_ERROR``, never sets complete and
leaves the data word alone. A backing exists only when the ``eeprom``
block-device property and the ``eeprom-device-id`` property (0 to 7) are
both given, and it replaces the default image. The backing must be 4 to
65,536 bytes long, a multiple of four bytes, and the property is accepted
only on the BCM5701 identity.

With a backing, a start command reads or writes the four bytes at
``4 * word address`` through the block layer, at once. The data
register carries the bytes least significant first. Other device ids, an
address past the backing's end, a write to a read-only image and block
errors log ``LOG_GUEST_ERROR`` and leave complete clear. While complete is
set another start does nothing, and software acknowledges it with a write
that sets the bit, which may also carry the next start. A write with the
reset bit set clears the data word and reads back as that bit alone. The
model does not enforce the serial timing or the 10 ms write spacing the
specification quotes. Direct pin access at ``0x6840`` logs ``LOG_UNIMP``.
Migration refuses a stream whose backing size, id or read-only setting
differ. Contents are the caller's responsibility and are not checked.

The fitted EEPROM part, its capacity and its contents on the IO9 are
*unknown*. A dump of one would settle it.

.. _sgi-bcm570x-eeprom-default:

Default EEPROM image
--------------------

A card with no ``eeprom`` drive would otherwise leave OpenBSD ``bge``
without a media type (``failed to read media type``) and ``tg3``'s
self-test without its signature, so the model builds a 256-byte image
when it is realized. It is read-only: a write command logs
``LOG_GUEST_ERROR`` and does not complete, a word at or beyond 0x100 does
the same, and the image is not part of the migration stream because the
``mac=`` property determines it. It is a *software expectation* built from
what the drivers parse, not a dump of any board, and the IO9's own contents
remain *unknown*. Every multi-byte field below is stored in the order the
bytes appear in the EEPROM; the data register carries them least
significant first (*software expectation*, ``bge_eeprom_getbyte`` and
``tg3``'s ``swab32`` of the data word).

.. list-table::
   :header-rows: 1
   :widths: 14 30 56

   * - Bytes
     - Content
     - Basis
   * - ``0x00``-``0x03``
     - ``66 99 55 aa``
     - ``tg3`` ``TG3_EEPROM_MAGIC`` ``0x669955aa`` at offset 0 reads as
       the data word ``0xaa559966`` (*software expectation*, Linux
       ``tg3.h`` at ``db2ddb871435``).
   * - ``0x04``-``0x0f``
     - zero
     - ``tg3_test_nvram`` checksums them and neither driver parses them.
       The real bootstrap fields are *unknown*, so zero is an
       *approximation*.
   * - ``0x10``-``0x13``
     - CRC-32 of ``0x00``-``0x0f``, least significant byte first
     - ``tg3_test_nvram`` compares ``~crc32(~0, ...)``, the standard
       CRC-32, with this little-endian word (*software expectation*,
       Linux ``tg3.c`` at ``db2ddb871435``).
   * - ``0x7c``-``0x7d``
     - ``48 4b``
     - The tag the SRAM address mailbox carries in the top half of its
       high word (*software expectation*, both drivers). That the
       EEPROM holds the same tag in front of the address is *inferred*:
       the drivers read the address at ``0x7c`` plus 2 and never the tag.
   * - ``0x7e``-``0x83``
     - the ``mac=`` address, first byte first
     - ``bge_attach`` reads six bytes at ``BGE_EE_MAC_OFFSET + 2``
       (``0x7c`` + 2) and ``tg3_get_device_address`` takes bytes 2-3 of
       the big-endian word at ``0x7c`` and the word at ``0x80``
       (*software expectation*, OpenBSD ``if_bge.c`` and ``if_bgereg.h``
       at ``2df91d80c104``, Linux ``tg3.c``).
   * - ``0xc8``-``0xcb``
     - ``00 00 00 10``
     - ``bge`` reads four bytes at ``BGE_EE_HWCFG_OFFSET`` and takes the
       media from mask ``0x30``, where ``0x10`` is copper
       (*software expectation*). Voltage is zero, which ``bge`` names
       1.3 V, and PHY LED mode is zero, which it names "unspecified".
       The board's real values are *unknown* (*approximation*).
   * - ``0xfc``-``0xff``
     - CRC-32 of ``0x74``-``0xfb``, least significant byte first
     - The manufacturing checksum ``tg3_test_nvram`` checks, taken over
       the 0x88 bytes from ``0x74`` (*software expectation*).
   * - everything else
     - zero
     - Nothing the drivers parse; the contents are *unknown* and zero is
       an *approximation*.

A guest that reads the image therefore finds a valid signature, address
and checksums on every BCM5701 without a drive. Supply ``eeprom`` to model a
particular board.

.. _sgi-bcm570x-5704:

The BCM5704 variant
===================

``model=bcm5704`` makes function 0 of a multifunction device and spawns
function 1 beside it at the same slot. Each function is a full instance of
this model, with its own register file, rings, status block, PHY and
interrupt. Used in :doc:`/system/ia64/altix330`, where it is fitted only when
a ``-nic`` names a ``bcm570x``. The Altix 330 guide labels the part "Broadcom
Dual GigE" and prints no part number, so which chip it is stays *unknown*; the
BCM5704C is the best fit (*inferred*; chips ``devices/bcm5704/README.md`` at
``fb39fc8b``).

.. list-table::
   :header-rows: 1

   * - Fact
     - Model
     - Rating
   * - Two functions of one device, INTA and INTB
     - Function 0 has INTA and function 1 INTB in the interrupt pin byte.
     - *observed* on a real 330's console (``02:01.0`` INTA, ``02:01.1``
       INTB) and *inferred* in the ``lspci`` listing of a real Altix 4700; that the
       part is dual-MAC is *established* for the BCM5704
       (``57XX-PG105-R`` p. 25)
   * - PCI ids ``14e4:1648``, subsystem ``10a9:8013``, revision ``0x00``
     - The defaults, both functions.
     - ids *inferred*; subsystem and revision are model choices, each an
       *approximation* (a 330 ``lspci -nnvv`` would settle both)
   * - PCI revision ``0x00`` against chip id ``0x2003``
     - The revision byte at config ``0x08`` is the class default ``0x00`` on
       both functions and both models. The chip id in config ``0x68`` reads
       ``0x2003`` (ASIC revision 2) and is not derived from the byte, so the
       two do not agree.
     - *observed* in the model; the revision byte of a real 5704 and whether
       it follows the ASIC revision are *unknown*, so ``0x00`` is an
       *approximation*
   * - Config ``0xb8`` (dual-MAC control): bit 2 is the MAC id, bits 1:0
       read zero
     - ``0x0`` on function 0 and ``0x4`` on function 1, read-only, the same
       through the BAR alias. The boot code's channel-mask writes are not
       modelled.
     - *inferred* (chips ``devices/bcm5704/README.md``); the read-only
       treatment is an *approximation*
   * - PCI-X capability present on a conventional bus
     - Always present on ``model=bcm5704`` (``tg3`` refuses a 5700 to 5704
       without it); only ``pci-x=on`` clears the conventional-PCI bit of
       ``PCISTATE`` and so declares a PCI-X bus. Its status word does not
       carry the function number.
     - *software expectation* for the capability; the 330's 66 MHz slot as
       conventional PCI is *inferred*; the status word is an *approximation*
   * - Station addresses
     - Function 1 takes the next ``-nic`` naming a ``bcm570x`` and an
       address one above function 0's, unless that ``-nic`` gives one.
     - *approximation*: no source gives a 330 port's address
   * - ``pci-x``, ``pm-cap`` and ``link-change-status``
     - Passed to function 1.
     - model behaviour

NVRAM
-----

The 5704 has an NVRAM interface at ``0x7000``-``0x7020`` that the 5701 lacks
(``tg3`` and the :term:`PROM` driver read the part through it).

.. list-table::
   :header-rows: 1

   * - Fact
     - Model
     - Rating
   * - Command, address, write data, read data registers; ``doit`` runs a
       word read or write, ``done`` sets and clears by writing one
     - A read returns the four bytes at the address, first byte in the high
       bits; a write stores them. Both finish at once. Erase is accepted and
       does nothing (``LOG_UNIMP``). The Mode Control write enable is not
       checked.
     - registers *established* (``57XX-PG105-R`` Tables 500 to 504); byte
       order a *software expectation* from ``tg3``; the rest an
       *approximation*
   * - Config 1 register
     - Stored; reads ``0x00016200`` after reset, flash and buffered mode
       clear, so ``tg3`` sees a serial EEPROM and does not translate
       addresses.
     - reset fields *established*; the strapped mode bits are *unknown*, the
       choice an *approximation*
   * - Software arbitration (``0x7020``)
     - Requests 0 to 3 set and clear by writing bits 3:0 and 7:4; bits 15:12
       reflect them; the lowest request wins and keeps the part until it
       clears. Each function has its own arbiter, so one function's lock
       never blocks the other's. A function's core reset (and a system
       reset) drops its requests.
     - the register *established* (``57XX-PG105-R`` Table 508); the lock
       dropped by that function's reset *inferred* (chips
       ``devices/bcm5704/README.md``); the two arbiters not chained, as the
       guide's figure 10 chains them, an *approximation*: the two functions
       never contend in the model
   * - One part for both functions, 256 bytes, addresses wrap at 256
     - Function 1 reads and writes function 0's copy. The PROM's size probe
       has no upper bound, so the address is masked to the size.
     - the part and its size *unknown*, the choice an *approximation*; the
       probe a *software expectation* from the reverse-engineering notes
   * - Contents: magic ``0x669955aa`` at 0, the address tag ``0x484b`` and
       function 0's address at ``0x7c``, function 1's at ``0xcc``
     - Everything else is zero.
     - offsets and tag a *software expectation* (``tg3``); the contents
       otherwise *unknown*, an *approximation*
   * - The MAC address registers (``0x410``, ``0x414``) load from the
       function's copy when the function resets
     - Done at a system reset and at a core reset.
     - *inferred* (chips ``devices/bcm5704/README.md``)

The part is not backed by a drive and a write does not outlive the machine.
The image and the two request fields migrate in a subsection that only a
``model=bcm5704`` device sends, so a BCM5701 stream is unchanged.

``tests/qtest/bcm570x-test.c`` covers each row with a per-function check on
the generic bridge head; ``tests/qtest/sgi-altix330-test.c`` covers the
placement and the INTB route to PIC input 4.

.. _sgi-bcm570x-migration:

Migration
=========

The ``bcm570x`` state carries the register file, SRAM, window bases, ring
and status indices, interrupt latches, coalescing counters and timers, the
buffer manager's pending startup, the receive arrival line, the EEPROM
configuration and the PHY. The PHY state (control, advertisement, 1000BASE-T
control, negotiation flags and the settle timer) is a nested section. On
load the model re-derives the interrupt line and the backend's link state,
rebuilds a missing coalescing timer from the restored registers, and
rejects a stream whose EEPROM configuration or buffer-manager timer state
is inconsistent. Migration works only between identical builds.

.. _sgi-bcm570x-measurements:

Measurements
============

No read of this part has been taken on a physical machine for this
project. Every register value above comes from the cited specification,
the public drivers or the model. The one observed fact, the PCI identity
at device 4 of IP53 machines, comes from published inventories and is
stated under :ref:`sgi-bcm570x-identity`. It does not establish any
register value, reset value, interrupt route or PHY behaviour.

.. _sgi-bcm570x-limits:

Model limits
============

- The part is identified from the IO9's published PCI vendor, device and
  slot only. Its subsystem identity, PCI revision, PHY, EEPROM and
  interrupt routing are unmeasured.
- The bootcode, the on-chip processors, firmware patching, the on-chip
  send ring, the mini ring and ASF/APE management are absent. The
  firmware word and the progress register are static stand-ins.
- Only 32-bit register accesses (and the byte and halfword reads of the
  station address) succeed.
  Everything else fails the transaction.
- Unmodelled registers keep what is written, log ``LOG_UNIMP`` on writes
  and stay silent on reads. Unexpected indices, descriptors and DMA
  failures log ``LOG_GUEST_ERROR``.
- ``MISC_CTL`` bits other than the two interrupt controls are stored;
  ``PCISTATE`` is read-only.
- The MAC has no statistics, flow control, VLAN or wake-on-LAN logic. MAC
  status changes only with ``link-change-status``, which sets the
  link-state-changed bit when negotiation settles.
- Autopolling the PHY is absent. The PHY has no forced mode, no loopback
  and no power-down, and answers every MII address.
- Frame size is limited to 9600 bytes both ways.
- Interrupt coalescing is at the stated criteria; coalesce-now is absent.
  Tagged status is as above.
- Timing is invented: 8 ms buffer manager startup, 100 ms negotiation,
  200 microseconds arrival latency, immediate MII, EEPROM and DMA
  completion.
- The IO9's 64-bit bus width and the slot's byte-lane placement are the
  PIC's concern, not this device's; the device's own PCI-X capability is
  above.
- Migration works only between identical builds.

Tests
=====

``tests/qtest/bcm570x-test.c`` is the register-contract test for the MAC and
PHY behind a test PCI bridge head. It covers the PCI identity, both indirect
windows, the reset handshake and progress register, self-clearing mode bits,
buffer manager startup, MII reads and writes, PHY readback and link, the
station address registers and mailbox, the EEPROM controller and its migration
checks. It also covers the interrupt mailbox, masks and acknowledge, status
block gating, byte order and word swap, transmit with its errors, source
address, segmentation and checksum offload, split doorbells and coalescing,
receive on both rings with every checksum case, shortages, oversize frames and
ring wrap, the arrival deadline, DMA errors, reset during coalescing, state and
link migration, and the dual-port variant. The additions for the Altix 350 are
covered by the PCI-X and power-management capabilities, the DMA self-test round
trip, the link-changed status post after the PHY settle, the mailbox alias, the
tagged-status interrupt and the register-window guard.

``tests/qtest/sn-builder-test.c`` covers the IP53 instantiation:
``sn/builder/ip53-static-bcm5701-network-backend`` and
``sn/builder/ip53-static-bcm5701-nic-none`` check the device, its model
and PCI identity at device 4 and the backend selection;
``sn/builder/ip53-bcm5701-direct64-tx-no-swap`` and
``sn/builder/ip53-bcm5701-direct64-tx-swap-control`` move frames through
the PIC's 64-bit direct window with the swap bits clear and set.

``tests/qtest/sn0-bcm570x-test.c`` covers DMA placement and swap
behaviour behind the Origin 200 :term:`Bridge`. It is the Bridge's placement
contract, not the PIC's.

The functional tests ``tests/functional/mips64/test_irix_io9_tg_perf.py``,
``test_irix_tg_arp.py``, ``test_irix_tg_frag.py`` and
``test_irix_tg_perf.py`` boot an installed IRIX 6.5.30 disk and move ping,
ARP, fragmented and bulk TCP and UDP traffic through the ``tg`` driver.
The first runs on the Origin 350 IO9, the others on an Origin 200
option card. ``test_irix_tg_perf.py`` also runs the bring-up checks that
``test_irix_tg.py`` holds as helpers (board settings, link, ping counters,
ARP and ICMP on the wire) before its transfers. The tests need local assets
and show model behaviour.
