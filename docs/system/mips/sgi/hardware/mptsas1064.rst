.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-mptsas1064:

==========================================
LSI Logic LSISAS1064: PCI-X SAS controller
==========================================

Used in :ref:`altix330`: the node board carries one at PCI device 1, bus
``01`` in the guest (*observed*), on head 0 of the :term:`PIC` (*inferred*),
where it drives the module's system disks.

.. seealso::

   Platform pages: :ref:`altix330`, :ref:`altix4700`.

The LSISAS1064 is LSI Logic's four-phy PCI-X SAS and SATA controller. QEMU
models it as the ``mptsas1064`` type (``hw/ia64/sgi-mptsas1064.c``), a
subtype of the ``mptsas1068`` model (``hw/scsi/mptsas.c``) that changes the
PCI identity and answers two configuration pages the parent lacks
(:ref:`sgi-mptsas1064-pages`). The doorbell handshake, the request and reply
queues, the other configuration pages and the SCSI path are the parent's.
They are an implementation of the Fusion-MPT interface as Linux uses it, not
a description of this part, and several values the guest can read differ from
the real controller (see :ref:`sgi-mptsas1064-departures`). A subtype, ``sgi-mptsas1068``, is the Altix
4700's controller: the same model with device id ``0x0054``, revision 1 and
subsystem ``1000:1000``, as a real 4700's ``lspci`` listing prints them
(*inferred*; the listing is its owner's unpublished read and no primary source
is held, see :ref:`altix4700`). No LSI data
sheet or MPI specification for the part is held. Facts are rated as
described in :ref:`sgi-ratings`.

.. _sgi-mptsas1064-sources:

Sources
=======

- The chips repository's ``devices/lsisas1064/README.md@87f026a7`` and
  ``platforms/sn2/altix-330-onboard-devices.md@1b3ebe3a``. They hold the
  contract this page follows and the open points in
  ``questions/altix-330-onboard-devices.md@1b3ebe3a``.
- The chips repository's ``software/firmware/snprom/efi-lsisas.md@87f026a7``,
  a reading of the :term:`PROM`'s own SAS driver (``drv_lsisas.efi``, FIT entry 12 of
  the 5.04 PROM image, addresses at image base ``0x400000``). Its
  configuration-page needs, and the choice of the request queue for CONFIG
  messages (the submit routine at ``0x40b200``), are a *software expectation*
  for :ref:`sgi-mptsas1064-pages`. The queue choice, the batch's page lengths
  and the page order are from a separate read of the same image, in an
  unpublished note, "MPI transport and the IO Unit Page 2 store" (not yet in
  chips).
- A PROM run of this model on 2026-11-26, described in
  :ref:`sgi-mptsas1064-run`, and six Linux logins on the 330 the same day,
  described in :ref:`sgi-mptsas1064-linux`.
- *SGI Altix 330 System User's Guide*, :src:`007-4790-001 printed page 76`.
  Figure 3-4 draws the controller as "LSI SAS/SATA Controller" on the PIC's
  133 MHz PCI-X bus.
- A 2005 boot console of a real Altix 330 (SUSE kernel 2.6.8, Fusion MPT base
  driver 3.02.18), posted to the debian-ia64 list under the message-id
  ``64028F45-B91F-4490-A8F2-DB35EC4BF796@chiark.greenend.org.uk``. Cited as
  "the 330 console". It is a software-printed log, not a register read.
- Linux ``drivers/message/fusion/mptbase.c``, ``mptsas.c`` and
  ``mptscsih.c`` and the headers under ``drivers/message/fusion/lsi/`` at
  ``c339f4010dea``, as software expectations. For BIOS Page 1, ``lsi/mpi_cnfg.h``
  at ``db2ddb87143519e20a95aa36c60b36107b736a58`` (line 1194):
  ``MPI_BIOSPAGE1_PAGEVERSION`` is ``0x03``, and the layout is the one the
  model builds. That revision was read, not ``c339f4010dea``, which could not
  be resolved.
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
     - ``0x1000:0xffff``
     - The vendor is a *software expectation*: the PROM's PCI diagnostic
       expects ``0x1000`` and its result is dropped, so it tests a driver's
       expectation rather than a read of the part (:re:`chips
       devices/lsisas1064/README.md#pci-identity-and-resources @a0754035dc21; software
       expectation; software`). The device id is an *approximation* and
       *unknown* on the 330's board. The model uses a placeholder, as the
       Lucent OHCI model does, where the parent's ``0x1000:0x8000`` is a
       value QEMU chose for its own SAS1068. An ``lspci -nnvv`` of a real
       330 would settle it.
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

.. _sgi-mptsas1064-pages:

Configuration pages the model adds
==================================

The PROM's driver reads one batch of five pages, and only if IOC Page 0
reports a non-zero ``TotalNVStore``: IO Unit pages 1 and 2, IOC Page 0, BIOS
Page 1 and SAS IO Unit page 2. If any one fails it discards the whole batch,
which leaves BIOS Page 1's ``NumberOfDevices`` at 0, and then publishes no
disk (*software expectation*,
``software/firmware/snprom/efi-lsisas.md@87f026a7``, which also gives the two
``0x20`` lengths). The lengths 8, ``0x1c`` and ``0x14`` of IO Unit 1, IOC
Page 0 and SAS IO Unit 2 are not in that page: they are from the separate
read named under :ref:`sgi-mptsas1064-sources`, which is not yet in chips,
and they equal the parent's page lengths, which a qtest asserts through both
transports. The parent has every one of those pages but BIOS Page 1, and its
IOC Page 0 reports no NV store, so the subtype answers these two itself.

The PROM sends CONFIG messages through the request queue (a post at offset
``0x40``) whenever the IOC is operational (*software expectation*). The model
serves the two pages from that post, before the parent's bottom half sees
the frame, and also from the last word of a doorbell handshake so that a
guest using the handshake reads the same bytes; the PROM does not use the
handshake for CONFIG, and a qtest reads both ways. Only these requests are
taken: a CONFIG frame whose type and number are IOC 0 or BIOS 1 and whose
action is header, read current, default, read default or read NVRAM, while the
IOC is operational and the request FIFO has room. Every other register access
and every other frame goes to the parent unchanged. The two registers are
watched by 4-byte windows over the parent's register region, in both BARs;
the BAR sizes and every other register are the parent's.

.. list-table::
   :header-rows: 1
   :widths: 24 14 62

   * - Field
     - Model
     - Basis
   * - IOC Page 0 ``TotalNVStore`` (``+4``)
     - ``0x1000``
     - Non-zero is a *software expectation*: the driver tests it and skips
       the batch otherwise. The PROM run published the disk with it set
       (in a model run); it did not run with it clear, so that the gate is needed
       is not shown. The value is an *approximation*, the real one
       *unknown*. That a real 330's is non-zero is *inferred* from its PROM
       publishing disks.
   * - IOC Page 0 ``FreeNVStore`` (``+8``)
     - 0
     - *approximation*. Whether the driver compares it with ``TotalNVStore``
       is *unknown* (not traced).
   * - IOC Page 0, other fields
     - the parent's, from the PCI identity
     - Unchanged from the parent's page (a qtest pins every byte), and so an
       *approximation* like the identity itself.
   * - BIOS Page 1 header
     - type 2, number 1, ``0x20`` bytes, ``PageVersion`` ``0x03``
     - Type, number and length are a *software expectation* (the driver
       asks for them). ``0x03`` is what Linux's ``mpi_cnfg.h`` names for this
       layout, a *software expectation*; the real part's version is
       *unknown*.
   * - ``BiosOptions`` (``+4``), ``Reserved1``, ``ExpanderSpinup``,
       ``Reserved2``
     - 0
     - *approximation*. The driver was not seen to read ``BiosOptions``.
   * - ``IOCSettings`` (``+8``)
     - ``0x30``
     - Bit 4 set is a *software expectation*: with it clear the driver skips
       port enable, the bus reset and enumeration. The PROM run sent a
       port enable and the enumeration, and saw a SCSI_TASK_MGMT request whose
       task type was not decoded, with the bit set (in a model run); it was not run
       with it clear. Bit 5 and the value are
       an *approximation*: ``0x30`` is the driver's own default, which it
       restores when a read fails, and not hardware evidence.
   * - ``DeviceSettings`` (``+0x10``)
     - ``0x0f``
     - *approximation*: the driver's own default.
   * - ``NumberOfDevices`` (``+0x14``, 16 bits)
     - 8
     - The driver refuses a child once the children it has published reach
       this, so it is a total cap (*software expectation*). The PROM run
       published its one disk with 8 (in a model run); it was not run with another
       value, so that the cap is needed is not shown. 8 is
       ``MPTSAS_NUM_PORTS`` (the 330's description lists targets 0 to 3): an
       *approximation*, the real value *unknown*. The bus is not limited to
       eight disks: it takes target ids 0 to 8, because its largest id is set to
       ``MPTSAS_NUM_PORTS``, so a ninth disk binds at id 8, which is also the id
       ``PORT_FACTS`` reports for the controller itself (*approximation*; the
       real ids are *unknown*). A bus that refuses id 8 would need a change in
       this shared device; the 4700's test places disks at 0 and 7 only.
   * - The four I/O timeouts (``+0x18`` to ``+0x1e``)
     - 10 each
     - *approximation*: the driver's own default.

A ``lspci -nnvv`` and a dump of these two pages from a real 330, or the LSI
manual ``DB14-000274-xx``, would settle every *unknown* above.

.. _sgi-mptsas1064-run:

What the PROM did with the controller
=====================================

One session of the stock 5.04 :term:`PROM` on :ref:`altix330` with a
SAS disk on the controller (in a model run). A second, PROM-only run with the
CONFIG page types read through a debugger agreed on the request sequence.
Both ran a build with a draft of the catalogue change that lists this
controller as the 330's disk adapter. The disk was a SLES 9 / ProPack image.

- The shell's ``map -r`` lists ``fs0:`` on this controller's disk, and ``fs0:``
  and ``ls`` work. ``devices`` lists handle ``1F`` as "LSI Logic SAS
  Controller", and ``dh -d 1F`` shows it with child ``32``, the disk.
- The requests the model saw: IOC_FACTS, IOC_INIT, PORT_FACTS, PORT_ENABLE and
  SCSI_TASK_MGMT once each, and 51 CONFIG. The windows (the overlay windows
  this subclass puts over the controller's request and doorbell registers)
  answered 6: IOC 0 twice and BIOS 1 once, each as a header and a read, so the
  PROM did use the request queue. The parent answered the other 45. The SCSI
  commands were INQUIRY four times (58 bytes), INQUIRY page ``0x83`` (255
  bytes), TEST UNIT READY twice (CHECK CONDITION first, then good), READ
  CAPACITY(10) once, and READ(10) in bulk. The INQUIRYs, TEST UNIT READY
  and READ CAPACITY come between target 1's SAS Device page and target 2's,
  so the CONFIG requests and the SCSI commands interleave. The run's counts
  hold six INQUIRY commands, one more than the five above; the extra one is
  not explained. No unhandled register access, queue overflow or invalid-type
  reply was traced.
- The CONFIG order, each page a header then a data request: IOC 0 (answered
  by the window); IO Unit 1 and IO Unit 2, both read from NVRAM; IOC 0 again;
  BIOS 1; SAS IO Unit 2 (extended type ``0x10``); IO Unit 2 written to NVRAM;
  IOC 2, 3 and 5; the same three again; then SAS Device page 0 for targets 0
  to 7, each preceded by an IOC 2 read.
- Two answers were not zero. The write of IO Unit 2 got ``0x25`` ("cannot
  commit", the parent's answer) and no write-current followed. SAS Device page
  0 for targets 0 and 2 to 7 got ``0x22`` (invalid page, no disk there), and
  only target 1 got a page.
- ``drvdiag 28 1F -s`` reports PASSED but still prints "The device is not
  configured at 133 MHz" from its PCI configuration test (expected
  ``00000001``, actual ``00000000``). The disk is published regardless, so
  that line does not gate publication.
- ELILO's default entry loaded the ``sn2`` kernel and initrd, and the kernel
  booted to the initrd, which loads only the SCSI core, disk, ``qla1280`` and
  ``reiserfs`` modules, then printed "Waiting for device /dev/sda3 to appear"
  and "No root device found". The module list is from the console; the
  initrd was not opened. It loads no driver for this controller, so the guest
  never saw the disk and no login was reached.

The run shows the model's answers are enough for the PROM to publish the disk.
It does not show that any one of them is necessary, or that the pages hold for
a real 330. With an initrd that carries the MPT modules a Linux guest does
drive the controller: see :ref:`sgi-mptsas1064-linux`.

.. _sgi-mptsas1064-linux:

What Linux did with the controller
==================================

Linux login in 6 of 6 model runs on the 330 with a hand-rebuilt boot image,
not installed from media (the first with an in-guest initrd rebuild, five with
the initrd copied into the boot partition of the same disk), one processor,
ELILO default entry ``sn2``. The six runs show that the SAS path works and
nothing more. :ref:`altix330-linux` has the disks, the build and the limits. Every run's
kernel (2.6.5-7.244-sn2, SLES 9 SP3 with ProPack 4 SP3) printed::

   Fusion MPT base driver 3.02.62suse
   Fusion MPT SAS Host driver 3.02.62suse
   ioc0: SAS1064: Capabilities={Initiator}
   scsi0 : ioc0: LSISAS1064, FwRev=01329200h, Ports=8, MaxQ=128, IRQ=60
   Attached scsi disk sda at scsi0, channel 0, id 1, lun 0

``/proc/scsi/scsi`` listed the disk at host ``scsi0``, id 1, lun 0, and a 16 MiB
read of ``/dev/sda`` completed (in a model run, 6 of 6 runs).

The installed system's stock initrd cannot reach the disk: an inventory of its
contents found none of the five MPT modules (in a model run), and the PROM run
above stopped at "No root device found". The boot initrd of the SLES 9 SP3 GM
CD1 installer has ``mptsas`` (:ref:`altix330-linux`), so the fault was the
installed system's initrd, not the media. The kernel's MPT drivers are modules, and ``mptsas`` needs
``mptscsih``, ``mptbase`` and ``scsi_mod``. ``scsi_transport_sas`` does not
exist in this kernel (in a model run, from the guest's ``/boot/config`` and
modules). The initrd that worked comes from an in-guest ``mkinitrd`` run on the
Altix 350 model and is not published.

Only the controller's probe, one disk and a 16 MiB read were exercised: no
deliberate write test, no second disk and one processor.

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
       it, so the probe completes. Linux 2.6.5-7.244-sn2 with driver
       3.02.62suse accepted the model's 8: ``ioc0: SAS1064:
       Capabilities={Initiator}`` and ``scsi0 : ioc0: LSISAS1064,
       FwRev=01329200h, Ports=8, MaxQ=128, IRQ=60``, then attached the disk at
       scsi0 channel 0, id 1, lun 0 (in a model run, 6 of 6 runs). The real part's
       value is still *unknown*: 8 stays an *approximation*.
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
   * - IOC Page 0 ``TotalNVStore``
     - ``0x1000``
     - *unknown*; non-zero is *inferred*.
     - A dump of IOC Page 0 from a real 330.
   * - BIOS Page 1 ``NumberOfDevices``
     - 8
     - *unknown*.
     - A dump of BIOS Page 1 from a real 330.

The model also fixes these values where the real one is *unknown*, each an
*approximation* with no console line or register read to check it against.
``/proc/mpt/ioc0/info`` of a real 330, and an ``lspci -nnvv`` for the PCI
items, would settle them.

- IOCFacts ``MsgVersion`` (``0x0105``), ``MaxChainDepth`` (``0x22``),
  ``BlockSize`` (13 dwords), ``ReplyQueueDepth`` (128) and
  ``RequestFrameSize`` (128), and ``IOCCapabilities`` with the high-priority
  queue bit clear.
- PortFacts ``MaxDevices`` and ``PortSCSIID``, 8 each.
- BIOS Page 1's other fields and ``FreeNVStore``, each an *approximation* in
  :ref:`sgi-mptsas1064-pages`.
- The SAS address in manufacturing page 5: the parent derives it from
  QEMU's own OUI ``0x525400`` and the controller's bus, slot and function.
  The OUI, slot and function are pinned, the bus number is not.
- The class code's zero interface byte, and BAR 0 as a 256-byte I/O BAR that
  the parent decodes as the same registers as BAR 1. The BAR sizes are pinned,
  and a qtest reads BIOS Page 1 through BAR 0's request post.

Whether the 2005 console's driver (3.02.18) would also take the model's
eight ports is a *software expectation* (it loops PortFacts the same way)
and has not been run: the Linux runs used driver 3.02.62suse.

.. _sgi-mptsas1064-limits:

Model limits
============

- The values in :ref:`sgi-mptsas1064-departures` and the pages' table in
  :ref:`sgi-mptsas1064-pages`.
- The two pages are served to any guest that asks, not only the PROM. The NV
  store reports a size and commits nothing: a write of IO Unit page 2 or IOC
  Page 0 is the parent's "cannot commit", and a write of BIOS Page 1 is its
  invalid-type reply, as for every other BIOS page.
- A reply to one of these pages is posted when the request is, where the
  parent answers from a bottom half, so it can overtake an earlier request
  still queued. The PROM never had two requests outstanding, so
  overtaking was not exercised. Nothing in the driver is known to depend on
  it, a *software expectation* that no run tests. Such a request skips the
  parent's trace points.
- The windows are owned by the device and skip the core's re-entrancy guard,
  which the parent's regions engage when forwarded to. The model sets the
  device's guard by hand around the DMA of these two pages, so a page buffer
  aimed at the controller's own registers could not re-enter them. No test
  covers it: the PIC's DMA view is an alias of system memory, which holds no
  BAR on this machine, so a mutant that drops the guard survives.
- The check that the request FIFO has room before a post is answered here is
  not covered by a test either: no qtest can exercise it, and a mutant that
  removes it survives.
- The 330 cannot migrate (its CPU blocks migration), so no round trip of
  this model exists. Its ``-dump-vmstate`` output is byte for byte what it
  was before these pages (sha256 ``44417ff8e694...``, 198518 bytes), as the
  model holds no state of its own.
- No firmware, flash, diagnostic memory (BAR 2 reads zero) or download-boot
  path. Nothing decodes RequestHiPriFifo.
- No STP or SATA identity, no expander, no hot plug and no integrated-RAID
  pages. The SAS PHY page 0 DeviceInfo carries no SSP bit (*approximation*;
  the SAS Device pages and the phy entries of SAS IO Unit page 0 carry
  ``0x401``, which a qtest asserts for phy 0). No qtest reads PHY page 0, and
  a real 330's value is *unknown*.
- No capability list: the status register's capability bit is clear, so there
  is no PCI-X capability and no 133 MHz status (*approximation*; the real part
  is PCI-X). The PROM's own diagnostic of the controller reports it "not
  configured at 133 MHz" (in a model run), yet it publishes the disk behind it and
  Linux attaches the driver (see :ref:`altix330-disks`). No qtest reads the
  capability pointer.
- BAR sizes, the class interface byte, the PCI revision and the subsystem
  device id are the model's choices (*approximation*), listed above.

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
- IOC Page 0 and BIOS Page 1 over the request queue and the doorbell, byte
  for byte, with the header action; both again with a 64-bit page buffer
  address; BIOS Page 1 through BAR 0's request post; the five pages of the
  driver's batch at its lengths; the other BIOS pages, a write, a post before
  IOCInit and three other pages answered as the parent does.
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
