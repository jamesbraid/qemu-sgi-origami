.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-mptsas1064:

==========================================
LSI Logic LSISAS1064: PCI-X SAS controller
==========================================

Used in :ref:`altix330`: the node board carries one at PCI device 1, bus
``01`` in the guest (*observed*), on head 0 of the :term:`PIC` (*inferred*),
where it drives the module's system disks.

.. seealso::

   Platform pages: :ref:`altix330`.

The LSISAS1064 is LSI Logic's four-phy PCI-X SAS and SATA controller. QEMU
models it as the ``mptsas1064`` type (``hw/ia64/sgi-mptsas1064.c``), a
subtype of the ``mptsas1068`` model (``hw/scsi/mptsas.c``) that changes only
the PCI identity. The doorbell handshake, the request and reply queues, the
configuration pages and the SCSI path are the parent's. They are an
implementation of the Fusion-MPT interface as Linux uses it, not a
description of this part, and several values the guest can read differ from
the real controller (see :ref:`sgi-mptsas1064-departures`). No LSI data
sheet or MPI specification for the part is held. Facts are rated as
described in :ref:`sgi-ratings`.

.. _sgi-mptsas1064-sources:

Sources
=======

- The chips repository's ``devices/lsisas1064/README.md@0b3a785d`` and
  ``platforms/sn2/altix-330-onboard-devices.md@0b3a785d``. They hold the
  contract this page follows and the open points in
  ``questions/altix-330-onboard-devices.md@0b3a785d``.
- *SGI Altix 330 System User's Guide*, :src:`007-4790-001 printed page 76`.
  Figure 3-4 draws the controller as "LSI SAS/SATA Controller" on the PIC's
  133 MHz PCI-X bus.
- A 2005 boot console of a real Altix 330 (SUSE kernel 2.6.8, Fusion MPT base
  driver 3.02.18), posted to the debian-ia64 list under the message-id
  ``64028F45-B91F-4490-A8F2-DB35EC4BF796@chiark.greenend.org.uk``. Cited as
  "the 330 console". It is a software-printed log, not a register read.
- Linux ``drivers/message/fusion/mptbase.c``, ``mptsas.c`` and
  ``mptscsih.c`` and the headers under ``drivers/message/fusion/lsi/`` at
  ``c339f4010dea``, as software expectations.
- LSI Logic, *PCI-X to 3.0 Gbits/s Serial Attached SCSI (SAS) Host Adapters
  User's Guide*, ``DB15-000333-02``, printed page vi, for the part's four
  phys against the 1068's eight.

.. _sgi-mptsas1064-identity:

Identity
========

.. list-table::
   :header-rows: 1
   :widths: 20 24 56

   * - Field
     - Model value
     - Basis
   * - Vendor and device
     - ``0x1000:0x0050``
     - *software expectation*: the first row of Linux's ``mptsas_pci_table``,
       and the device id of the SAS1064 in ``lsi/mpi_cnfg.h``. The 330
       console names the part "LSISAS1064".
   * - PCI revision
     - ``0x04``
     - *approximation*. The real value is *unknown*. Linux names revisions
       ``0x00`` to ``0x03`` A1 to A4 and prints the plain name for any other
       value. The model uses ``0x04`` so that the driver prints the plain
       "LSISAS1064" the 330 console shows, where ``0x00`` would print "A1".
       An ``lspci -nnvv`` of a real 330 would settle it.
   * - Class
     - SCSI storage, interface ``0x00``
     - *approximation*. The real class code is *unknown*: the driver never
       reads it and chips only recommends the SCSI class. The model takes
       the parent's class and a zero interface byte.
   * - Subsystem vendor and device
     - ``0xffff:0xffff``
     - *approximation*. The real ids are *unknown* on the 330's board and no
       dump of them is held. The model uses a placeholder, as the Lucent OHCI
       model does, where the parent's ``0x1000:0x8000`` is a value QEMU chose
       for its own SAS1068. An ``lspci -nnvv`` of a real 330 would settle it.
   * - PCI function
     - device 1, function 0, INTA
     - *observed* in the 330 console, which reports the controller as
       ``0000:01:01.0`` on interrupt pin A.
   * - Memory BAR
     - BAR 1, ``0x4000`` bytes; BAR 0 is a 256-byte I/O BAR and BAR 2 a
       ``0x10000``-byte memory BAR
     - *approximation*. The real layout is *unknown*. The driver maps the
       first memory BAR it finds and needs at least ``0x4c`` bytes there, for
       the highest register, a *software expectation*. The model's three sizes
       are pinned by a qtest.

.. _sgi-mptsas1064-placement:

Placement and interrupts
========================

.. list-table::
   :header-rows: 1
   :widths: 56 14 30

   * - Fact
     - Rating
     - Source
   * - The controller is device 1 of PIC head 0 (B0, 133 MHz PCI-X), seen by
       Linux as bus ``01``. The model puts it at device 1 of head 0.
     - *observed* (device, bus); *inferred* (head 0)
     - the 330 console; :src:`007-4790-001 printed page 76`
   * - The controller asserts INTA. The PIC joins slot 1's INTA to its input
       0, by the :term:`PROM`'s rule for the PIC, which is a *software expectation* for
       the Altix 350 riser and *inferred* for the 330's PIC.
     - *inferred*
     - :ref:`altix350`
   * - Linux requests a shared INTx line. MSI is off unless a module
       parameter turns it on. The PIC offers no MSI, and the model falls
       back to INTx silently.
     - *software expectation*
     - ``mpt_interrupt`` and ``mpt_attach`` at ``c339f4010dea``
   * - The controller masters the bus after the driver has read the IOC
       facts. Its DMA goes through the PIC's translation for slot 1.
     - *software expectation*
     - ``mpt_attach`` at ``c339f4010dea``

.. _sgi-mptsas1064-registers:

Register map
============

All accesses are 32-bit and little-endian in the memory BAR. The model
decodes the registers the Linux driver uses and ignores the rest. Every
offset and meaning is a *software expectation* (``mptbase.h`` at
``c339f4010dea``).

.. list-table::
   :header-rows: 1
   :widths: 9 20 71

   * - Offset
     - Name
     - Model
   * - ``0x00``
     - Doorbell
     - Reads the IOC state in bits 31:28 (``0x0`` reset, ``0x1`` ready; the
       model is ready after reset), bit 27 while a handshake is in progress,
       and the reply halfword in bits 15:0 during one. A write starts a
       handshake (function ``0x42``, request length in bits 23:16) or an IOC
       message unit reset; during a handshake it takes the request dwords.
   * - ``0x04``
     - WriteSequence
     - The five-key sequence that opens diagnostic mode.
   * - ``0x08``
     - Diagnostic
     - Reads the stored value. A write with reset adapter set resets the
       model.
   * - ``0x30``
     - IntStatus
     - Bit 0 is the doorbell interrupt, bit 3 the reply interrupt. A write
       clears the doorbell interrupt at once when the doorbell is idle or
       taking a request. During a reply it clears nothing and only ends the
       reply once the last halfword has been read.
   * - ``0x34``
     - IntMask
     - Bits 0 and 3 mask the doorbell and reply interrupts; both are set
       after reset.
   * - ``0x40``
     - RequestFifo
     - A frame bus address in bits 31:2; the frame is fetched by DMA.
   * - ``0x44``
     - ReplyFifo
     - A read pops the next reply, or returns ``0xffffffff`` when none is
       queued. A write returns a free reply frame's address.
   * - ``0x48``
     - RequestHiPriFifo
     - Inside the BAR, not decoded. Reads return zero and writes are
       ignored. IOCFacts leaves the capability bit that makes the driver use
       it clear, so Linux sends task management through the doorbell.

Behaviour
=========

Reset leaves the IOC ready, with the doorbell idle and the interrupts masked,
which is the state ``MakeIocReady`` continues from without a reset
(*software expectation*). IOCFacts, PortFacts, IOCInit, PortEnable and
EventNotification go through the doorbell handshake, and the IOC ends each
with one more doorbell interrupt, the event the driver waits for after the
last reply halfword (*software expectation*). IOCInit makes the IOC
operational and records the high address words and the reply frame size
that every later frame address uses.

A request frame is read from the address in RequestFifo. Its reply is written
to the next free reply frame the driver gave through ReplyFifo, and the
frame's address, shifted right by one with bit 31 set, is queued for the
driver to read back (*software expectation*). IOCFacts reports the download
boot flag clear, so no firmware is ever loaded. The flag being clear is
*inferred* (the console shows no firmware error); the driver's use of it is a
*software expectation*; whether the real part holds its firmware in flash is
*unknown*. A SCSI I/O to a disk behind the controller is the parent's
SCSI path. SAS Device page 0 reports each disk as an SSP target, and a
``-drive if=scsi`` unit becomes a ``scsi-hd`` on the controller's bus, one
per target number below eight.

.. _sgi-mptsas1064-departures:

Where the model differs from the 330
====================================

The parent builds these values from constants in ``hw/scsi/mptsas.c``, which
the model does not change. The model keeps the 1068's values for good, each an
*approximation*. A qtest asserts the model's value of each row and of the
list after it, except where that list says otherwise, so a change to the
parent shows as a failure rather than as a silent drift. A
``/proc/mpt/ioc0/info`` and ``/proc/mpt/ioc0/summary`` of a real 330 would
settle the real values, not remove the difference.

.. list-table::
   :header-rows: 1
   :widths: 14 15 31 40

   * - Value
     - Model
     - The 330
     - What would settle the real value
   * - IOCFacts ``NumberOfPorts``
     - 8
     - 1, *observed*: the 330 console prints ``Ports=1``. The driver loops
       its PortFacts over this value, and the model answers every port below
       it, so the probe completes.
     - ``/proc/mpt/ioc0/info`` of a real 330, to say whether 1 is the part's
       own answer.
   * - Phys in SAS IO Unit page 0
     - 8
     - four on the part, *established*; how many the node board wires out is
       *unknown*.
     - ``/sys/class/sas_phy`` and ``lsscsi -t`` of a real 330.
   * - IOCFacts ``ProductID``
     - ``0x2102``, the 1068 family
     - *unknown*. Linux's firmware header names family ``0x0001`` for the
       1064, a *software expectation* for firmware images, not for this word.
       Two qtests read it: the IOCFacts test checks the product bits
       (``0x0f00``) are at most ``0x0300``, as the driver does, and the
       departures test asserts the whole word. The model clears the
       driver's integrated-RAID check.
     - ``/proc/mpt/ioc0/info`` of a real 330.
   * - IOCFacts ``FWVersion``
     - ``0x01329200``
     - ``0x00040200``, *observed* (``FwRev=00040200h`` in the console).
     - Nothing further: the value is known, the model keeps the 1068's.
   * - IOCFacts ``GlobalCredits``
     - 128
     - at least 203: the console prints ``MaxQ=203`` from it, *observed*;
       equal to 203 is *inferred*.
     - ``/proc/mpt/ioc0/info`` of a real 330.
   * - Disk type
     - SSP target
     - A SATA disk behind the controller, over STP (the console shows an
       ``ATA`` vendor string), *observed*. Linux accepts an SSP target, so
       the disk is found.
     - ``lsscsi -t`` and the SAS Device page dump of a real 330.
   * - Manufacturing page 0 strings
     - the parent's board name
     - *unknown*. The driver only prints them.
     - ``/proc/mpt/ioc0/info`` of a real 330.

The model also fixes these values where the real one is *unknown*, each an
*approximation* with no console line or register read to check it against.
``/proc/mpt/ioc0/info`` of a real 330, and an ``lspci -nnvv`` for the PCI
items, would settle them.

- IOCFacts ``MsgVersion`` (``0x0105``), ``MaxChainDepth`` (``0x22``),
  ``BlockSize`` (13 dwords), ``ReplyQueueDepth`` (128) and
  ``RequestFrameSize`` (128), and ``IOCCapabilities`` with the high-priority
  queue bit clear.
- PortFacts ``MaxDevices`` and ``PortSCSIID``, 8 each.
- The SAS address in manufacturing page 5: the parent derives it from
  QEMU's own OUI ``0x525400`` and the controller's bus, slot and function.
  The OUI, slot and function are pinned, the bus number is not.
- The class code's zero interface byte, and BAR 0 as a 256-byte I/O BAR that
  the parent decodes as the same registers as BAR 1. The BAR sizes are pinned.
  No qtest exercises the I/O decode.

Whether the 2005 driver's older probe path would also take the model's
eight ports is a *software expectation* (it loops PortFacts the same way)
and has not been run.

.. _sgi-mptsas1064-limits:

Model limits
============

- The values in :ref:`sgi-mptsas1064-departures`.
- No firmware, flash, diagnostic memory (BAR 2 reads zero) or download-boot
  path. Nothing decodes RequestHiPriFifo.
- No STP or SATA identity, no expander, no hot plug and no integrated-RAID
  pages. The SAS PHY page 0 DeviceInfo carries no SSP bit (*approximation*;
  the SAS Device pages and the phy entries of SAS IO Unit page 0 carry
  ``0x401``, which a qtest asserts for phy 0). No qtest reads PHY page 0, and
  a real 330's value is *unknown*.
- BAR sizes, the class interface byte, the PCI revision and the subsystem ids
  are the model's choices (*approximation*), listed above. BAR 0's I/O decode
  is untested.
- Migration works only between identical builds.

Tests
=====

``tests/qtest/sgi-altix330-test.c`` covers the controller in these groups:

- Identity and BARs: the ids, class (including the interface byte), revision,
  interrupt pin and single function, and the three BAR sizes. The class
  interface byte, the revision, the subsystem ids and the BAR sizes are pinned
  as the model's approximations.
- Ready state, IOCFacts, PortFacts and configuration pages: the driver's own
  checks, each port as an initiator with a SCSI id, the model's values from the
  departures table and the list after it, and the phy count, disk protocol,
  manufacturing strings (with their terminators) and SAS address.
- A request frame posted through the PIC's translation, the reply written into
  the frame the driver gave, and the address read back.
- INTA reaching PIC input 0, and staying low while the interrupt is masked.
- ``-drive if=scsi`` attaching a disk, which ``info qtree`` shows as a
  ``scsi-hd`` under the controller's own ``scsi.0`` bus.

The test that every other PIC function reads all ones skips the controller's
function.

Review
======

The contracts this page follows and the page itself are not yet independently
reviewed. The approximations above are the model's permanent values; each
needs that review, with its pinning test, before it lands.
