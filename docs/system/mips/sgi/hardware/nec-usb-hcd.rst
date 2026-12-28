.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-nec-usb-hcd:

=================================================
NEC 1033:0035 and 1033:00e0: USB host controllers
=================================================

Used in the Onyx 350 (:ref:`sgi-ip35-onyx350`), with either node board. The
factory four-port USB card is read to carry these functions, *inferred*, and
the catalogue places them at device 2 of the IO9 head, see
:ref:`sgi-nec-usb-hcd-placement`.

.. seealso::

   Platform pages: :ref:`sgi-ip53`. Related part: :doc:`lucent-ohci`.

The two types model PCI functions of one USB 2.0 host controller family: an
OHCI core as ``nec-ohci`` (``hw/usb/nec-ohci.c``, a subtype of the generic
``pci-ohci`` wrapper) and an EHCI core as ``nec-ehci`` (``hw/usb/nec-ehci.c``,
a subtype of the generic PCI EHCI). Transfers, registers and reset values
are QEMU's own OHCI and EHCI cores. This page covers only the identity, the
port counts and the interrupt pins the types change. Facts are rated as
described in :ref:`sgi-ratings`.

.. _sgi-nec-usb-hcd-sources:

Sources
========

- *Onyx 350 Visualization System User's Guide*, :src:`007-4632-001`. It
  lists a "4-port USB card" among the base module's factory PCI boards.
- A published Onyx 350 inventory, :src:`nekonomicon-16722294`. It lists PCI
  adapters ``1033:0035`` twice and ``1033:00e0`` once, in one group headed
  "PCI slot 2", and two USB controllers of type OHCI.
- NEC *uPD720101 USB2.0 Host Controller* data sheet, :src:`nec-upd720101-ds-4`,
  and user's manual, :src:`nec-upd720101-um-4`, fourth edition of each. The
  pin values below come from the manual's configuration tables; the fifth
  edition was not read.
- The ``pci.ids`` names "OHCI USB Controller" for ``1033:0035`` and
  "uPD72010x USB 2.0 Controller" for ``1033:00e0``.

That the Onyx 350's card carries a uPD720101 is *unknown*: the guide prints
no part, and the ``pci.ids`` name covers other NEC chips. The facts below
about the chip describe that part. They are the model's choice for the card,
an *approximation* until a capture of the card says otherwise.

.. _sgi-nec-usb-hcd-identity:

Identity
========

.. list-table::
   :header-rows: 1
   :widths: 22 24 54

   * - Field
     - Model value
     - Basis
   * - Vendor and device
     - ``0x1033:0x0035`` (``nec-ohci``), ``0x1033:0x00e0`` (``nec-ehci``)
     - *observed* in the Onyx 350 inventory
       :src:`nekonomicon-16722294`. *established* for the uPD720101's own
       functions :src:`nec-upd720101-um-4 pp. 33, 42, 48`.
   * - Class
     - serial bus, USB, OHCI interface ``0x10`` and EHCI interface ``0x20``
     - *established* for the uPD720101
       :src:`nec-upd720101-um-4 pp. 34, 43, 49`. *software expectation*
       for the card: OpenHCI and EHCI drivers match on these class codes.
   * - Functions
     - two OHCI functions, one EHCI function
     - *observed*: the inventory lists three NEC functions together, and
       two USB controllers of type OHCI. That they are one card is
       *inferred* from the guide's single card.
   * - Revision
     - ``0x43`` (``nec-ohci``), ``0x04`` (``nec-ehci``)
     - the chip's value :src:`nec-upd720101-um-4 pp. 34, 43, 49`,
       *established* for the chip. The card's silicon revision is unknown,
       so for the card it is an *approximation*. The ``prism`` machine
       reports ``0x41`` for its OHCI function, *observed* on one Prism
       (:ref:`prism-usb`).
   * - Subsystem vendor and device
     - ``0x1033:0x0035`` (``nec-ohci``), ``0x1033:0x00e0`` (``nec-ehci``)
     - the chip's value :src:`nec-upd720101-um-4 pp. 34, 43, 49`,
       *established* for the chip. A serial EEPROM can replace the ids, so
       for the card they are an *approximation*.
   * - Min_Gnt and Max_Lat
     - ``0x01`` and ``0x2a`` (``nec-ohci``), ``0x10`` and ``0x22``
       (``nec-ehci``)
     - the chip's values :src:`nec-upd720101-um-4 pp. 33-50`, *established*
       for the chip (:re:`chips devices/upd720101/README.md#the-users-manual-ehci-bar-size-hccparams-hcsparams-configflag-established
       @a0754035dc21; established; spec page`). For the card they are an
       *approximation*.
   * - EHCI ``HCSPARAMS``
     - ``0x00002294``: four ports, port power control, port routing rules,
       two companions of two ports
     - the chip's four-port value :src:`nec-upd720101-um-4 p. 76`,
       *established* for the chip (same page of the RE notes). For the
       card an *approximation*. ``HCCPARAMS`` stays QEMU's core value, and
       so do the PCI capability list and the legacy-support registers.
   * - PCI placement
     - device 2 of the Onyx 350's IO9 head, functions 0 to 2
     - an *approximation*. The inventory's "PCI slot 2" is a group heading
       (*observed*), not a bus and device number, and prints no part or bus.
       Device 2 is the one free device between the :term:`IOC4` and the ISP12160.

.. _sgi-nec-usb-hcd-ports:

Ports
=====

.. list-table::
   :header-rows: 1
   :widths: 30 20 50

   * - Fact
     - Model
     - Basis
   * - The chip has two to five downstream ports, set by a configuration
       field, and the EHCI port count follows it
     - n/a
     - *established* for the uPD720101
       :src:`nec-upd720101-ds-4 p. 1`;
       :src:`nec-upd720101-um-4 pp. 40, 76`.
   * - The card has four ports
     - ``nec-ehci``: 4
     - *established* by the guide's "4-port USB card"
       :src:`007-4632-001 p. 47`. That the four are the EHCI function's
       ports is *inferred*.
   * - OHCI ports 1 and 3 belong to the first OHCI core, ports 2 and 4 to
       the second
     - ``nec-ohci``: 2 each
     - *established* for the chip's routing
       :src:`nec-upd720101-ds-4 p. 3`. Two ports on each core with four
       enabled is *inferred*.

.. _sgi-nec-usb-hcd-interrupts:

Interrupt pins
==============

Configuration byte ``0x3d`` is read-only on the uPD720101. The manual gives
``0x01`` (INTA) for the first OHCI function, ``0x02`` (INTB) for the second
and ``0x03`` (INTC) for the EHCI function, with no INTD
:src:`nec-upd720101-um-4 pp. 34, 43, 49`, *established*. The manual's
EEPROM byte map has no entry for it, and the data sheet names only the
INTA0, INTB0 and INTC0 pins :src:`nec-upd720101-ds-4 p. 3`, *established*.
The model reports these values: ``nec-ohci`` takes INTA at PCI function 0
and INTB at function 1, and refuses the other function numbers.
``nec-ehci`` reports INTC at any function.

The generic OHCI wrapper sets INTA and the EHCI wrapper INTD, and each binds
its interrupt line to that pin when it realizes. The types move the line with the byte, so the
interrupt arrives on the pin the guest reads.

.. _sgi-nec-usb-hcd-limits:

Model limits
============

- The chip's configuration extensions (the EXT1 and EXT2 registers, legacy
  keyboard and mouse emulation, power management and the serial EEPROM) are
  *unknown* for the card and not modelled. The capability list is the
  wrappers'. ``HCCPARAMS`` (the chip's ``0x0000e806``, with the extended
  capability pointer at ``0xe8`` and power management at ``0x40``) and the
  chip's port-power reset state (``PORTSC`` reset ``0x2000``) are not
  modelled: the core powers the ports at reset, an *approximation*.
- The chip routes the ports alternately to its two OHCI cores. QEMU's
  companion link takes a contiguous range, so the first OHCI owns EHCI
  ports 0 and 1 and the second ports 2 and 3, an *approximation*: a guest
  that hands a particular port to its companion sees the other core.
- Every register and reset value other than those listed is QEMU's core, not
  a fact about this part.
- PCI function 0 needs ``multifunction=on`` for the other two functions to
  be placed beside it, as for any multifunction PCI device in QEMU. The
  machine builder sets it when a device carries more than one function.
- Whether the card carries a uPD720101 at all is *unknown*; so is whether
  its EHCI function has the four ports, and the board's interrupt wiring.

.. _sgi-nec-usb-hcd-placement:

Placement in the Onyx 350
=========================

The catalogue lists the functions at IO9 device 2 as OHCI function 0, OHCI
function 1 and EHCI function 2. The machine builder realizes the EHCI first
and then the two OHCI functions as its companions (``masterbus`` is the
EHCI's bus, ``usb-bus.0``, and ``firstport`` is 0 and 2). The launcher puts a
keyboard and mouse on ``usb-bus.0``, which a full-speed device reaches
through the companion that owns the port.

The interrupts follow :ref:`the PIC's route rule <sgi-pic-interrupts>`: INTA
of function 0 and INTC of function 2 reach input 1 of head 0, OR-ed, and INTB
of function 1 reaches input 5. INTA and INTC at input 1 is *inferred* from
the device-minus-one convention. The model's choice of input 5 for INTB,
(*d* - 1) XOR 4, is an *approximation*: the wiring of INTB is *unknown* and
the Linux Origin 350 port differs. The placement at device 2 is an
*approximation* (see above). On the IP59 topology the same card is
*inferred* from the IP53 observation.

Tests
=====

``tests/qtest/sn-builder-test.c`` enumerates the card on the Onyx 350, raises
INTB and checks input 5, raises INTA and INTC and checks that input 1 stays
high until both are down and starts low after a reset, and puts a keyboard
on ``usb-bus.0``.

``tests/qtest/usb-nec-hcd-test.c`` places the three functions in one slot
behind a :term:`Bridge` test head. It checks the identities, class codes, interrupt
pins, port counts, that each function's interrupt arrives on the Bridge
input its pin selects, that the two OHCI functions register as companions of
the EHCI, and that ``nec-ohci`` refuses PCI function 2. The Bridge sends INTA
and INTC to one input, so the test cannot tell those two apart.
