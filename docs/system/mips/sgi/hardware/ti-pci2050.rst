.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-ti-pci2050:

=============================
TI PCI2050: PCI-to-PCI bridge
=============================

Used in :ref:`sgi-ip53`: the Tezro tower with an IP53 board carries
one at device 2 of its IO9 head, with the audio controller behind it.
The PCI2050 is Texas Instruments' 33 MHz conventional PCI-to-PCI bridge,
with the PCI identity ``104c:ac28``. QEMU models it as ``ti-pci2050``
(``hw/pci-bridge/ti-pci2050.c``): QEMU's generic PCI bridge with this
part's identity, status registers, 32-bit I/O addressing, secondary device
range and bus master gate. It can
go on any PCI bus with ``-device ti-pci2050,bus=...,addr=...``, and devices
go on its secondary bus with ``bus=<id of the bridge>``. Facts are rated as
described in :ref:`sgi-ratings`.

.. seealso::

   Platform pages: :ref:`sgi-ip53`. Related parts: :doc:`pic`,
   :doc:`sgi-dm8`.

.. _sgi-ti-pci2050-sources:

Sources
=======

- *PCI2050 PCI-to-PCI Bridge Data Manual*, Texas Instruments SCPS053B,
  2003, :src:`ti-pci2050-scps053b`. It supplies the configuration header and
  the secondary device selection. Page numbers below are its printed pages.
  It is the original PCI2050 manual, not the PCI2050B's, which lists a
  different revision ID.
- A 1 GHz Tezro's :term:`PROM` listing (:src:`irixnet-thread-3613`) and a
  quad-processor Tezro's IRIX inventory (:src:`graphica-tezro-hinv`), which
  print the part at device 2 of the IO9 head. The listing is of a
  four-processor board with 16 MB secondary caches, not an IP53; the
  inventory is of the IP53 board the tower model follows. They give the
  identity and nothing of the bridge's other registers: no configuration
  dump of the part is published.

.. _sgi-ti-pci2050-identity:

Identity
========

.. list-table::
   :header-rows: 1
   :widths: 24 38 38

   * - Field
     - Model
     - Basis
   * - Vendor and device ID
     - ``104c:ac28``
     - *established* (data manual p. 4-2); the same pair is printed
       by the PROM and the IRIX inventory, *observed* on a published capture
       of one machine type (:re:`chips
       platforms/ip53/product-configurations.md#short-answers
       @54384fb55f09; observed; measurement`)
   * - Class code
     - ``0604``, programming interface ``00``
     - *established* (data manual p. 4-5; :re:`chips
       platforms/ip35/tezro-ti-bridge.md#what-the-ti-manual-fixes-and-two-driver-steps-not-yet-recorded
       @54384fb55f09; established; spec page`)
   * - Header type
     - ``01``, single function
     - *established* (data manual p. 4-6; :re:`chips
       platforms/ip35/tezro-ti-bridge.md#what-the-ti-manual-fixes-and-two-driver-steps-not-yet-recorded
       @54384fb55f09; established; spec page`)
   * - Revision ID
     - ``01``
     - *inferred*: the PROM's printed "PCI Revision" of ``40001`` matches
       the low 24 bits of the class and revision dword for the other three
       functions on that capture, which would make this part's revision
       ``01``. The data manual gives ``00`` as the default, and says it
       reflects the silicon, so the printed value is not a contradiction
       (:re:`chips
       platforms/ip53/tezro-fitment.md#io9-population-as-the-prom-scan-prints-it-1-ghz-deskside-widget-0xf-head-0
       @54384fb55f09; inferred; software`).
   * - Status
     - ``0x0280``: DEVSEL timing medium (bits 10:9 = ``01``), fast
       back-to-back capable (bit 7), 66 MHz clear (bit 5) and no
       capabilities list (bit 4)
     - *established* for bits 10:9, 7 and 5, hardwired (data manual p. 4-4,
       Table 4-3). The part's default is ``0x0290``: bit 4 is set there
       because it has a capability list, which the model lacks, an
       *approximation* (see the limits below)
   * - Secondary status
     - ``0x0280``: the same bits
     - *established* (data manual p. 4-10, default ``0280h``)
   * - Interrupt pin
     - ``00``, none
     - *established* (data manual p. 4-15; :re:`chips
       platforms/ip35/tezro-ti-bridge.md#what-the-ti-manual-fixes-and-two-driver-steps-not-yet-recorded
       @54384fb55f09; established; spec page`)
   * - I/O base and limit
     - read ``01``, 32-bit I/O addressing
     - *established* (data manual p. 4-9; :re:`chips
       platforms/ip35/tezro-ti-bridge.md#what-the-ti-manual-fixes-and-two-driver-steps-not-yet-recorded
       @54384fb55f09; established; spec page`)

Whether the part on the board is a PCI2050 or a PCI2050B, which share the
IDs and differ in the revision ID, is *unknown* (:re:`chips
platforms/ip35/tezro-ti-bridge.md#grades-in-one-place @54384fb55f09; unknown;
spec page`).

What the model does
===================

The bridge is QEMU's generic type 1 header and forwarding. The type 1
configuration cycle reaches the secondary bus when its number lies between
the secondary and subordinate numbers (:re:`chips
platforms/ip35/tezro-ti-bridge.md#what-the-ti-manual-fixes-and-two-driver-steps-not-yet-recorded
@54384fb55f09; established; spec page`). An I/O or memory access reaches a
secondary device only through the base and limit registers, and only while
the matching enable bit of the command register is set, which is
*established* for the part (data manual p. 4-3). Secondary devices 0 to 15
exist, one IDSEL line each (data manual p. 3-4, *established*; :re:`chips
platforms/ip35/tezro-ti-bridge.md#what-the-ti-manual-fixes-and-two-driver-steps-not-yet-recorded
@54384fb55f09; established; spec page`): the model
refuses a device at 16 or above.

A secondary device's DMA goes upstream as the bridge's own requester, and
only while the bridge's bus master bit (command bit 2) is set; with it
clear the transfer fails, as the data manual says the bridge then does not
respond to secondary transactions (p. 4-3, *established*). That a requester
behind a conventional bridge is seen as the bridge is QEMU's rule, and
*inferred* for the Tezro's IO9 head.

A device's interrupt pin reaches the primary bus through the PCI-to-PCI
bridge swizzle, QEMU's own mapping and the rule in the Linux PCI core
(``pci_swizzle_interrupt_pin``, :src:`linux db2ddb871435
drivers/pci/irq.c`), a *software expectation*: pin A of secondary device
*d* arrives at the primary bus on the bridge's own device as pin number
*d* mod 4, counting pin A as 0 (:re:`chips
platforms/ip35/tezro-ti-bridge.md#what-irix-writes-established-as-driver-code-not-observed-on-hardware
@54384fb55f09; software expectation; software`).

.. _sgi-ti-pci2050-placement:

Placement on the Tezro tower
============================

The IP53 ``tezro`` builds the bridge at device 2 of the IO9 head
(:term:`PIC` widget 15, head 0) and the ICE1724 as the :doc:`sgi-dm8` ``ac97`` variant
at device 2 of the bridge's secondary bus. The catalogue records the
placement with the ``behind`` field, accepted on the IO9 only: ``pci_device``
of a function with ``behind`` is its slot, 0 to 15, on the secondary bus of
the head's function at that device, and the builder accepts ``behind`` only
where that function is of a kind marked as a PCI-to-PCI bridge. It places
no limit on the number of functions behind a bridge. Only the head pins A
and C of a bridge device have a PIC rule, so a function whose swizzled pin
is B or D is refused. Each fact of the placement has its own rating:

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Fact
     - Rating
   * - A TI PCI-to-PCI bridge, ``104c:ac28``, on the IO9 of the IP53 tower
     - *observed*: the inventory of an IP53 Tezro
       (:src:`graphica-tezro-hinv`) prints the pair at PCI slot 2, as
       other single-module Tezro inventories do (:re:`chips
       platforms/ip53/product-configurations.md#short-answers
       @54384fb55f09; observed; measurement`)
   * - That bridge at device 2 of the widget 15 head 0
     - *inferred* for the IP53: the PROM scan that lists it there
       (:src:`irixnet-thread-3613`) is of a four-processor board with 16 MB
       secondary caches, not an IP53, and the IO9 part is taken to carry
       over as a component. Reading slot 2 of the IP53 inventory as the
       configuration device number is also *inferred*
   * - The ICE1724 behind that bridge
     - *inferred* (:re:`chips devices/ice1724/README.md#tezro-placement
       @54384fb55f09; inferred; software`): device 2 of the head is the bridge,
       and no other
       bridge is listed. No capture scans the secondary bus. The
       inventory's slot 2 for the controller is read as its secondary
       device number, *inferred*
   * - Secondary device 2
     - *inferred*, as above; the IDSEL wiring is *unknown*
   * - Whether the bridge is on the IO9, the interface board or the
       daughtercard
     - *inferred* to be the interface board or the I/O daughtercard, not the
       IO9: the bridge follows the interface-board type across inventories,
       not the IO9 part number (:re:`chips
       platforms/ip35/tezro-ti-bridge.md#grades-in-one-place
       @54384fb55f09; inferred; measurement`). Which of those two is
       *unknown*
   * - Pin A of the card reaches the head as pin C of device 2
     - *software expectation*: the PCI-to-PCI bridge swizzle, as the Linux
       PCI core applies it (:src:`linux db2ddb871435 drivers/pci/irq.c`);
       the board's own wiring is *unknown* (:re:`chips
       platforms/ip35/tezro-ti-bridge.md#what-irix-writes-established-as-driver-code-not-observed-on-hardware
       @54384fb55f09; software expectation; software`)
   * - That line, device 2 pin C, reaches PIC input 1
     - *software expectation*: INTA and INTC of device *d* reach input
       *d* - 1 (:src:`linux-ip35 9f613a321ea0 arch/mips/pci/pci-sgipic.c`;
       :re:`chips
       platforms/ip53/product-configurations.md#g-onyx-350-usb-card-interrupts
       @54384fb55f09; software expectation; software`)
   * - The route as built
     - *approximation*: the catalogue generator computes the head pin and
       the PIC input from the two rules, not from a capture of the board,
       and the machine builder checks both again
   * - The part is built on the tower's two/four-processor IP53 board only
     - *approximation*: whether the 1 GHz IP59 boards carry it is
       *unknown*, the one-processor board has no capture, and the two rack
       captures show neither the bridge nor the controller
       (:re:`chips platforms/ip53/product-configurations.md#short-answers
       @54384fb55f09; unknown; measurement`)
   * - The card's subsystem ID and codec
     - *unknown*: the model reports the ``ac97`` variant's ``1412:1724``
       and no codec registers

The IRIX audio driver attaches only if something enables the bridge's I/O
window and bus mastering before it reads the card, since this bridge
forwards nothing while the command register is clear (*established* for the
part, data manual p. 4-3). Which software does that on a Tezro is
*unknown*.

.. _sgi-ti-pci2050-limits:

Model limits
============

.. list-table::
   :header-rows: 1
   :widths: 30 70

   * - Topic
     - Model
   * - Extension registers
     - The part's registers from ``0x40`` (chip control, arbiter control,
       the SERR event disable, GPIO) are not modelled: they read 0, ignore
       writes and are logged as unimplemented. The arbiter control register
       resets to ``0200h`` on the part (data manual p. 5-3), so a read of 0
       there is wrong. Values on the real part after firmware are
       *unknown*.
   * - Capabilities
     - The part has a power-management capability list: status bit 4 is set
       and the capability pointer at ``0x34`` reads ``DCh`` (data manual
       p. 4-4 and 4-14). The model has none: bit 4 and the pointer read 0.
       This is an *approximation*.
   * - Arbiter and 9 secondary masters
     - The part's internal arbiter and its nine-master limit are not
       modelled (:re:`chips
       platforms/ip35/tezro-ti-bridge.md#what-the-ti-manual-fixes-and-two-driver-steps-not-yet-recorded
       @54384fb55f09; established; spec page`). A bus with more devices works,
       and each can master. This
       is an *approximation*.
   * - Revision
     - The model reports ``01``, chosen as above (*inferred*, :re:`chips
       platforms/ip53/tezro-fitment.md#io9-population-as-the-prom-scan-prints-it-1-ghz-deskside-widget-0xf-head-0
       @54384fb55f09; inferred; software`).
   * - Power management, hot swap, parity
     - Not modelled. The bridge never signals a parity error or a system
       error.

Tests
=====

``tests/qtest/ti-pci2050-test.c`` puts the bridge at device 2 of a PIC head
with a test device behind it. Cases cover the identity and configuration
header, the status registers and their read-only bits, the absent
capability list, the command register, the bus number and I/O upper
registers and their reset, the type 1 walk to a secondary device, memory
and I/O forwarding with the enable bits, the bus master gate, the unmodelled
extension registers and their log, eleven devices on the secondary bus with
DMA from the last, the secondary device range, the interrupt swizzle onto
the PIC head's line, and migration.
