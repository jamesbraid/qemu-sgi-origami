.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-nec-usb-hcd:

=================================================
NEC 1033:0035 and 1033:00e0: USB host controllers
=================================================

Used in no machine. The factory four-port USB card of the Onyx 350
(:ref:`sgi-ip35-onyx350`) is read to carry these functions, *inferred*, and
no catalogue entry places them.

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
  fifth edition was not read. A second reader checked the manual's identity,
  revision, subsystem and interrupt pin tables independently, so those facts
  are not single-reader.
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
       :src:`nec-upd720101-um-4 pp. 34, 43, 49`. *inferred* for the card:
       the OpenHCI and EHCI specifications define these interface codes, and
       the Linux ``ohci-pci`` and ``ehci-pci`` drivers match on them.
   * - Functions
     - two OHCI functions, one EHCI function
     - *observed*: the inventory lists three NEC functions together, and
       two USB controllers of type OHCI. That they are one card is
       *inferred* from the guide's single card.
   * - Revision
     - ``0x43`` (``nec-ohci``), ``0x04`` (``nec-ehci``)
     - the chip's value :src:`nec-upd720101-um-4 pp. 34, 43, 49`,
       *established* for the chip. The card's silicon revision is unknown,
       so for the card it is an *approximation*.
   * - Subsystem vendor and device
     - ``0x1033:0x0035`` (``nec-ohci``), ``0x1033:0x00e0`` (``nec-ehci``)
     - the chip's value :src:`nec-upd720101-um-4 pp. 34, 43, 49`,
       *established* for the chip. The card's EEPROM may override the
       subsystem ids :src:`nec-upd720101-um-4 pp. 124-125 (Table 8-1)`, so
       for the card they are an *approximation*.
   * - PCI placement
     - none
     - *unknown*. The inventory's "PCI slot 2" is a group heading, not a
       bus and device number.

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
EEPROM byte map has no entry for it :src:`nec-upd720101-um-4 pp. 124-125
(Table 8-1)`, and the data sheet names only the
INTA0, INTB0 and INTC0 pins :src:`nec-upd720101-ds-4 p. 3`, *established*.
The model reports these values, an *approximation* for the card:
``nec-ohci`` takes INTA at PCI function 0
and INTB at function 1, and refuses the other function numbers.
``nec-ehci`` reports INTC at any function. Whether the Onyx 350 card wires
them to a machine's interrupt inputs is *unknown*; this page makes no
placement claim.

The generic OHCI wrapper sets INTA and the EHCI wrapper INTD, and each binds
its interrupt line to that pin when it realizes. The types move the line with
the byte, so the interrupt arrives on the pin the guest reads.

.. _sgi-nec-usb-hcd-limits:

Model limits
============

- The chip's configuration extensions (the EXT1 and EXT2 registers, legacy
  keyboard and mouse emulation, power management and the serial EEPROM) are
  *unknown* for the card and not modelled. The capability list, Min_Gnt and
  Max_Lat are the wrappers'.
- The model does not route ports between the cores. The two OHCI functions
  and the EHCI function each own their ports, and no companion link is set.
- Every register and reset value other than those listed is QEMU's core, not
  a fact about this part.
- PCI function 0 needs ``multifunction=on`` for the other two functions to
  be placed beside it, as for any multifunction PCI device in QEMU.

Tests
=====

``tests/qtest/usb-nec-hcd-test.c`` places the three functions in one slot
behind a :term:`Bridge` test head. It checks the identities, class codes, interrupt
pins, revisions, subsystem ids, port counts, that each function's interrupt arrives on the Bridge
input its pin selects, that the pin and delivery survive a system reset,
that the EHCI port registers stop after the fourth port, and that
``nec-ohci`` refuses PCI function 2. The
Bridge sends INTA and INTC to one input, so the test cannot tell those two
apart.
