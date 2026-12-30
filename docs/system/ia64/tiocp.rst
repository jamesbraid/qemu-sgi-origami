.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-tiocp:

TIOCP: PCI-X host bridge
========================

The TIOCP is the PCI-X host bridge on corelets 0 and 1 of a TIO
(:ref:`sgi-tio`). The ``sgi-tiocp`` device (``hw/pci-host/sgi-tiocp.c``) models
its registers, the windows through which a processor reaches the PCI bus behind
it, that bus, and the DMA and interrupt paths of the cards on it. The
``altix4700`` machine builds both on the TIO of its base I/O blade
(:ref:`altix4700`). The device is also tested on the ``x-tiocp-test`` fixture,
which gives it RAM for its ``dma-memory`` link and a PCI card, and no TIO. It is
not user-creatable.

Facts are rated *established*, *observed*, *software expectation*,
*inferred*, *approximation* or *unknown*, as in the SGI pages of the manual.

Sources
-------

- Linux ``arch/ia64/include/asm/sn/tiocp.h``, ``pcibr_provider.h`` and
  ``arch/ia64/sn/pci/pcibr/`` (4.19): the register layout, the DMA address
  forms and the interrupt set-up. *software expectation*.
- The register description of SGI's diagnostic scan tools for the TIO: every
  register's offset and fields. It gives no reset value and no behaviour.
- The SHub 2 PROM, SAL 1.54 of snprom 10.54: which part numbers it accepts, and
  what it stores and reads (in a model run).

Connections
-----------

``dma-memory`` is a required link: the TIO's coretalk space. ``corelet`` is 0 or
1. MMIO region 0 is the 4 GiB widget space. The PCI bus is ``tiocp0-pci`` or
``tiocp1-pci``. ``revision`` (0 to 15, default 0) sets bits 31:28 of the ID
register. Which revision a real TIOCP reports there is *unknown* (:re:`chips
devices/tiocp/README.md#open @2f9dc46508b2; unknown; software`): SGI's table
shows 0 as the reset value of every field, so its 0 says nothing, and the PROM
never compares the field, so the default 0 is an *approximation* that does no
harm. No PROM or Linux path tests it (the revision they test is the TIO's).

.. list-table:: Widget space
   :header-rows: 1

   * - Offset
     - What
   * - ``0x0`` to ``0xbff``
     - registers
   * - ``0x10000``, 8 KiB
     - 1024 map entries; ``0x14000`` is the same RAM with parity by hand
   * - ``0x18000`` to ``0x1efff``
     - write request and read response buffers, storage only
   * - ``0x21000`` to ``0x27fff``
     - type 0 configuration, 4 KiB for each of devices 1 to 7
   * - ``0x28000``, 4 KiB
     - type 1 configuration, bus and device from ``cp_pci_cfg``
   * - ``0x200000``, ``0x400000``, ``0x600000``, ``0x700000``
     - device windows 0 to 3, placed by ``cp_device``; again at ``0xa00000``
   * - ``0x40000000``, 1 GiB
     - PCI memory from address 0, as on the PIC (*inferred*)

Any other offset fails with a decode error and one ``sgi-tiocp`` line under
``-d unimp``.

Registers
---------

The ID word has part ``0xe000`` for corelet 0 and ``0xe010`` for corelet 1. The
PROM takes either for a TIOCP; which corelet has which is an *approximation*.
The manufacturer, ``0x24``, and revision 0 are also an *approximation*. The
status register reads 0, which is conventional PCI: the blade's buses run
PCI-X, so that is an *approximation* that software accepts.

Registers take 8-byte accesses, and 4-byte loads, which the PROM uses for the ID
word. All are storage but the ID, the status, the interrupt status, the
interrupt reset, the flush registers, which read 0, and the force registers. No
error is ever raised or latched.

A configuration access is little-endian and takes 1, 2 or 4 bytes: the PROM
reads the class code a byte at a time at each byte's own offset (in a model
run). An empty slot reads all ones (*approximation*).

DMA
---

.. list-table::
   :header-rows: 1

   * - PCI address
     - Coretalk address
   * - bits 63:60 are 1 (memory) or 3 (MSI)
     - bits 53:0
   * - ``0x80000000`` to ``0xffffffff``
     - the 2 GiB region ``cp_dir_map`` gives
   * - ``0x40000000`` to ``0x5fffffff``
     - the map entry's page, 4 KiB, or 16 KiB with control bit 21

These are the forms Linux builds (*software expectation*). Transfer attributes
are ignored. A form with byte swap, an entry that is not valid and any other
address are refused with a log line.

Interrupts
----------

INTA and INTC of device *d* reach pin *d* - 1, INTB and INTD pin *d* + 3. That
is the PROM's rule for the PIC, and the wiring of the two chips on the base I/O
blade in SGI's scan netlist agrees with it (*software expectation* for those
two: a diagnostic's link list, not a statement about the chip).

A pin that rises while it is enabled stores the vector, bits 63:56 of its host
address register, in bits 7:0 of an 8-byte word at the coretalk address in bits
53:3. That the bridge drives the vector on data bits 7:0, the lane of the TIO
trigger's ``idx`` field, is *inferred* (:re:`chips
devices/tio/bridge-interrupts-prom.md#the-address-one-slot-of-the-tios-own-interrupt-block-established
@2f9dc46508b2; inferred; software`). Bits 63:56 are where ``cp_int_addr`` keeps
the vector, not the data lane. The fields are the register description's. A pin
that is already high stores when it is enabled (*inferred*). What a pin does
when its address register holds no coretalk address (bits 53:3 clear) is
*unknown* (:re:`chips devices/tiocp/README.md#open @2f9dc46508b2; unknown;
software`): the PROM writes the address before it sets the pin's enable, so the
model logs it and stores nothing (*approximation*). A write to a force-with-pin
register stores if the pin is high and enabled, and one to a force-always
register always.

Reset and migration
-------------------

Reset clears every register and the internal RAMs (*approximation*: no source
gives the chip's reset values, so a register that resets to something else
reads 0 here; ``/sgi-tiocp/registers`` checks that the control and a device
register read 0 after a reset). The registers, the RAMs and
the pin levels migrate.

Model limits
------------

Errors, the read response buffers, prefetch, the performance counters, PCI-X
modes and timings and byte swapping are not modelled.
