.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-sonic-usp:

=======================
Sonic USP: audio board
=======================

Used in no machine: QEMU has no model of this board. The Sonic USP is an
audio board from Sonic Solutions. No public source cited here describes
it, so this page records the little that public sources establish, so
that a model starts from what is settled, and lists what is not settled
and what would settle it. Facts are rated as described in
:ref:`sgi-ratings`.

.. seealso::

   Related parts: :doc:`sonic-hdsp` (a different Sonic Solutions audio
   board, which does have a model).

.. _sgi-sonic-usp-sources:

Sources
=======

- The public PCI ID list, :src:`pci-ids-20261001 line 17985`. It is
  community identification data, not a specification of the board.
- The *DSP56000/DSP56001 User's Manual*,
  :src:`motorola-dsp56000-dsp56001-users-manual-1990`, for the host
  interface of the DSP56001, cited as a reference in case the board's
  processors turn out to be that part. Page numbers are printed pages.
  What a board's firmware and wiring do with that interface is not in it.

No Sonic datasheet, schematic or hardware guide for the USP is in the
public record the manual cites. An NCR 53C90-class SCSI controller on the
board is an unconfirmed expectation, so no controller datasheet is cited.

.. _sgi-sonic-usp-identity:

Identity
========

.. list-table::
   :header-rows: 1
   :widths: 40 14 46

   * - Fact
     - Rating
     - Source
   * - PCI vendor ``0x1263`` is Sonic Solutions.
     - *established*
     - :src:`pci-ids-20261001 line 17985`.
   * - The public list has no device under that vendor, so it does not
       publish the USP's device ID.
     - *established*
     - :src:`pci-ids-20261001 line 17985`.
   * - That the board is PCI, its device ID, class code, BAR types and
       sizes, subsystem IDs and interrupt pin.
     - *unknown*
     - none held.

.. _sgi-sonic-usp-dsp-host-port:

Processor host interface
========================

Whether the board's processors are DSP56001 parts, or any other member of
the DSP56000 family, is *unknown*, and so are the host address of each
processor and how the host bus presents the interface's bytes. For
reference, the DSP56001 host interface is a byte-wide port with three
address lines. Its eight host addresses are ICR, CVR, ISR, IVR, one unused
address and the three bytes of the 24-bit transmit and receive word, high,
middle and low
(:src:`motorola-dsp56000-dsp56001-users-manual-1990 printed p. 10-18`,
*established* for the chip). In ISR, bit 0 is RXDF, bit 1 is TXDE and
bit 2 is TRDY
(:src:`motorola-dsp56000-dsp56001-users-manual-1990 printed pp. 10-23 to 10-24`,
*established* for the chip). In CVR, bit 7 is HC, the host command bit:
the host sets it to request a host-command exception and the host
interface clears it when the DSP accepts the exception
(:src:`motorola-dsp56000-dsp56001-users-manual-1990 printed pp. 10-22 to 10-23`,
*established* for the chip).

.. _sgi-sonic-usp-limits:

Model limits
============

Nothing about this board is modelled. The facts below would be needed
first, each with what would settle it.

.. list-table::
   :header-rows: 1
   :widths: 36 14 50

   * - Needed
     - Rating
     - What would settle it
   * - Whether the board is PCI, its device ID, class code, BAR types and
       sizes, subsystem IDs and interrupt pin.
     - *unknown*
     - A configuration-space dump of a real board, or a Sonic hardware
       document that lists them.
   * - Where the processors' host interfaces and the board's control and
       status registers sit in the board's memory window, how many
       processors there are and how far apart they are.
     - *unknown*
     - Analysis of the vendor's host software, recorded with its image
       address, or a board capture.
   * - The meaning of each bit of the control and status registers: reset,
       clock selection, interrupt status, interrupt enable and any SCSI
       control registers.
     - *unknown*
     - The same analysis, checked against a board capture, since a
       program's register use shows only the bits it touches.
   * - Which processor type the board carries, and how the host loads a
       program into one: the bootstrap path, the monitor program and the
       status words checked afterwards.
     - *unknown*
     - The processor images the vendor's software loads, parsed to find
       the instruction set they use, and its load routines read against
       the DSP56001 manual's bootstrap chapter if the part is that one.
   * - Whether the board has an on-board SCSI controller, which part it is,
       and its register layout, clock, DMA path, buffer memory and
       interrupt wiring.
     - *unknown*
     - The datasheet of the part once it is identified; for an NCR
       53C90-class part that is the 53C90A and 53C90B datasheet. The
       host-software analysis above settles the wiring.
   * - How the AudioStore disk the Discreet programs name is laid out and
       formatted and, if the board has its own SCSI controller, how a
       disk shared with a separate host adapter on one cable is addressed
       by each.
     - *unknown*
     - A Sonic disk format description, or an image of a formatted
       AudioStore disk from a real system. Each QEMU SCSI bus is created
       by one controller, so a disk with two initiators is a design
       question as well.
   * - Which Discreet releases accept this board, and which can use the
       HDSP instead.
     - *unknown*
     - Booting each release with and without the board and recording the
       audio initialisation messages; this is a guest observation, not a
       hardware fact.
