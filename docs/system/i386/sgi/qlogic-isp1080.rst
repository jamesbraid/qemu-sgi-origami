.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-visws-qlogic-isp1080:

==========================================
QLogic ISP1080: Ultra2 SCSI option card
==========================================

Used in the SGI Visual Workstation 320 and 540 as an optional PCI card.

The QLogic ISP1080 is a single-channel Ultra2 (LVD, 16-bit) SCSI host adapter
on a PCI card. It is a stock QLogic part, not an SGI chip. The machines'
firmware (the "PROM") boots from it, and Windows NT 4.0 and Windows 2000 use it
through QLogic's own miniport drivers. This page covers what the model
provides, how it differs from the other parts in the same device, and what is
not known. The register contract, mailbox commands and rings are those of
the ISP1040 on :doc:`../../mips/sgi/hardware/qlogic-isp`; only the differences
are listed here.

The rating words are on :ref:`sgi-ratings`. Statements about "the model"
describe the device model, not the hardware.

Sources
=======

The chips repository (``jamesbraid/chips``, commit ``5a810d29``)
page ``platforms/visws/scsi.md`` reads the PROM 1.0006 and 1.1005 drivers,
the SGI NT 4.0 install media (``ql1080.sys`` 1.14R2.13.14) and the Windows
2000 setup tables. No QLogic programming manual for the part is held, so
register facts beyond what those binaries do rest on the public NetBSD
``ispreg.h`` and Linux ``qla1280`` driver family.

Identity and placement
======================

- PCI vendor ``0x1077`` and device ``0x1080``, class SCSI bus controller,
  interrupt pin A (*software expectation*: the PROM's driver table and the NT
  4.0 miniport's text compare of ``10771080``).
- Base address register 0 is a 256-byte I/O window and register 1 a 256-byte
  memory window onto the same registers. The PROM probes over port I/O and
  sets only the I/O space enable; the NT 4.0 miniport uses the second range
  through 16-bit memory accesses (*software expectation*).
- There is no expansion ROM. The PROM runs its legacy BIOS task if a card has
  one (*software expectation*), so the model leaves it out (*approximation*;
  whether SGI's cards had one is *unknown*).
- The card sits on a PCI bus behind a Lithium bridge. Whether the Visual
  Workstation's SCSI controller is a card or a board part is *unknown*; the
  540 guide lists no SCSI port on the system board, which makes a card
  *inferred* (:ref:`sgi-visws-board`). The model has no default controller:
  add ``-device qlogic-isp1080,bus=pci.1,addr=0`` to put one at device 0 of
  bridge A, which has pin A wired to Cobalt line 0 (:ref:`sgi-visws-lithium`).
  The slot is the model's choice (*approximation*).
- ``-device scsi-hd`` and the other SCSI devices attach to the card's bus,
  target 0 to 15.

Differences from the ISP1040
============================

The 1080 part takes the ISP1040's register contract except where this list
says otherwise.

- PCI revision ``0x04`` and bus configuration 0 reading 0 (*approximation*:
  no source gives either, and no known driver reads them).
- The window at ``0x80`` is banked by bits 9:8 of bus configuration 1, as on
  the ISP12160, and the flat DMA blocks at ``0x20`` and ``0x40`` are absent
  (*software expectation*, NetBSD's 1080-family accessors). Bit 3 is not kept
  (*approximation*). The FIFO threshold and burst enable bits are kept: the
  PROM writes ``0x0060`` and ``0x0004`` of them.
- RAM commands past the end of RAM fold back to word 0, as on the ISP1040,
  and the abort commands ``0x0015`` to ``0x0017`` are accepted
  (*approximation*: taken from the two existing parts, no 1080 source).
- The about-firmware command reports version 2.13.0, the number in the
  firmware banner carried by the NT 4.0 miniport (*approximation*: the
  value a real part's own ROM reports is *unknown*).
- A bus reset with a nonzero delay holds no command off the bus. The PROM
  sends its first inquiry 1.7 s after a bus reset with a delay of 5 and gives
  up on a command that has not completed (on the model with the
  hold enabled; the real part's behaviour is *unknown*), so the model
  completes commands at once (*approximation*).
- Registers ``0xcc``, ``0xce`` and ``0xf2`` are accepted and read as zero. The
  PROM writes ``0x000c`` to ``0xcc`` and ``0x000f`` to ``0xce``, and the NT 4.0
  miniport reads ``0xf2``; their meaning is *unknown*.
- Serial EEPROM reads fail, so both drivers use their built-in defaults
  (initiator id 7, bus reset delay 5, selection timeout 250), as on the ISP1040
  (*approximation*).

Guest runs on the model
=======================

These run on the model, so they show what the model does, not the hardware.
PROM 1.1005 with the card at device 0 of bridge A on a ``visws320``:

- The PROM's inventory command lists ``SCSI Disk`` and the Hardware Inventory
  menu lists ``QL1080 SCSI 2 Disk 0``. ``ls scsi(2)disk(0)rdisk(0)partition(1)``
  lists a FAT volume written by Windows. The PROM numbers the card's
  controller 2, which agrees with the ARC names in its boot entries
  (*software expectation*).
- Windows 2000 Professional RTM finds the card with its in-box driver
  (``QLogic PCI-QLA1080, 64 bit PCI LVD SCSI HBA``, 5.0.2183.1), with I/O
  ``0x8000``, memory ``0x80000000`` and interrupt 1. Disk Management shows
  the disk, and a format and a file copy compared byte for byte pass.
- Windows NT 4.0 Workstation boots with the card present and no driver. The
  SCSI Adapters applet installs QLogic's ``ql1080.sys`` from the OEM disc,
  after which Disk Administrator sees the disk, creates a partition, and
  ``format`` and a file copy compared byte for byte pass.
- After a clean shutdown the host reads both FAT volumes with mtools and
  finds a 3 MiB file written by each guest identical to its source. Copies
  of the installed systems on the card as the only disk, with the ARC
  variables ``scsi(2)disk(0)rdisk(0)partition(1)`` and ``partition(2)``, boot
  to the desktop in both guests: Windows 2000's Device Manager lists only
  ``QEMU QEMU HARDDISK SCSI Disk Device``, and NT 4.0's Disk Administrator
  lists one disk. NT 4.0 needs ``ql1080.sys`` installed before the copy is
  made, because the card is port 2 behind the two IDE ports. SGI's NT
  miniport was not tried on Windows 2000.

Model limits
============

No SCSI bus timing, termination or width negotiation is modelled, and the
firmware is accepted and never run, as on the other parts. The ISP1240 (two
channels, ``1077:1240``) is not provided. PROM 1.1005 has no driver for it
(*software expectation*), and only NT 4.0's ``ql1240.sys`` and PROM 1.0006
use it.

Tests
=====

``tests/qtest/qlogic-isp-test.c`` runs the register, mailbox and ring tests
of the ISP1040 against the 1080 where they apply, and adds the identity with
no expansion ROM, the PROM's reset sequence, the banked window and the bus
reset delay. ``tests/qtest/visws-test.c`` probes the card over port I/O at
the address the PROM assigns and takes its interrupt to Cobalt line 0.

Open questions
==============

1. The PCI revision byte and bus configuration 0 of a real ISP1080.
2. The purpose of registers ``0xcc``, ``0xce`` and ``0xf2``, and the value the
   miniport expects to read at ``0xf2``.
3. Whether a bus reset's delay holds the SCSI bus on the real firmware, and
   how long the PROM waits for a command.
4. Whether the controller is an on-board part or a card on either product,
   which slot a card uses, and how the PROM numbers it on a 540 with one IDE
   channel.
5. Whether SGI's cards carried an expansion ROM.
