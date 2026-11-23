.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-tioca:

TIOCA: AGP and PCI host bridge
==============================

The TIOCA is the AGP and PCI host bridge on one corelet of a TIO, the I/O
chip of the SGI Prism's graphics module. The ``sgi-tioca`` device
(``hw/pci-host/sgi-tioca.c``) models its registers, the windows through which a
processor reaches a PCI bus behind it, and that bus. A card's DMA goes to
system memory and its interrupt pins are logged and dropped. No machine builds
it: the device is tested on the ``x-tioca-test`` fixture, which gives it a
``sgi-bridge-dma-test`` PCI card and no TIO. It is not user-creatable.

Facts are rated *established*, *observed*, *software expectation*,
*inferred*, *approximation* or *unknown*, as in the SGI pages of the manual.
Linux's register header and its provider are *software expectation* here, even
where the chips repository grades a definition *established*: they say what
software computes, not what the chip does. No TIOCA specification is held and
no hardware has been read, so no register has a known reset value.

Register names are the members of Linux's ``struct tioca`` and its ``CA_``
masks. Every register the model keeps has a Linux name. Where the page says
the PROM, it means SAL 5.04 in ``shub1snprom.bin`` from snprom 10.54-70399, as
read in the chips repository.

Sources
-------

- Linux ``arch/ia64/include/asm/sn/tioca.h`` and
  ``arch/ia64/sn/pci/tioca_provider.c`` at the ``linux-history`` commit
  ``981a2edd1922``: register names, offsets, fields, the PIO and DMA address
  ranges, and the nine register stores of the provider's GART set-up
  (``tioca_gart_init``).
- chips ``devices/tioca/README.md`` and its register list at ``0f8e025``: the 35
  registers and their fields. Reviewed for names, offsets and fields; not for
  access directions or reset values.
- chips ``devices/tio/prom-access-shub1.md`` at ``6ca128ef`` (SAL 5.04 only,
  not independently reviewed): what the PROM writes to a TIOCA, how it probes
  the bus behind it and the window offsets it uses.
- chips ``platforms/sn2/prism.md`` at ``69611310``: a reading of Linux
  2.6.5-7.308's use of the bridge, whose source is not at hand.

Identity
--------

The ID word is the Crosstalk widget layout: revision in bits 31:28, part number
in 27:12 and manufacturer in 11:1. The chips TIO README and register list give
the layout (*software expectation*); the PROM's widget walk gives only the part
and the revision. The part is ``0xe020`` and the manufacturer ``0x24`` (*software
expectation*, ``TIOCA_PART_NUM`` and ``TIOCA_MFGR_NUM``). The model also reads
0 in bit 0 (*unknown*) and 0 in the revision field (*approximation*): the PROM
records the TIO's revision instead, and Linux takes the revision from the
firmware's bus record and never reads this word. A store to the ID word is
logged and dropped, not refused (*approximation*: no source says what it does).

Address map
-----------

The device has one MMIO region: the corelet's widget space, 4 GiB. A TIO places
it at its corelet window, so the first 256 MiB is the corelet's small window
and PCI memory above ``0x4000_0000`` is reached through the TIO's big windows
(*software expectation*, from the PROM's window set-up; the model has no TIO).
Offsets are into that region.

.. list-table::
   :header-rows: 1

   * - Offset
     - Window
     - Model
     - Rating
   * - ``0x0`` to ``0x247``
     - registers, the size the PROM maps
     - 8-byte accesses at every word, named or not
     - *software expectation*
   * - ``0x2_0000`` to ``0x2_3fff``, ``0x3_0000`` to ``0x3_1fff``
     - two internal arrays
     - aligned 8-byte stores accepted and discarded, logged once; reads refused
     - *approximation*
   * - ``0x100_0000``
     - PCI type 0 configuration, 16 MiB
     - see below
     - *software expectation*
   * - ``0x300_0000``
     - PCI I/O, ``0x500_0000`` bytes
     - PCI I/O addresses from 0
     - *software expectation*
   * - ``0x800_0000``
     - PCI memory below 128 MiB
     - PCI memory addresses from 0 while ``ca_control1`` bits 31:24 are 0;
       otherwise refused
     - *software expectation*
   * - ``0x4000_0000``
     - PCI memory, ``0xc000_0000`` bytes
     - PCI memory addresses from 0
     - *software expectation*

The rest of the first 64 KiB, the graphics write buffer (``0x1_0000``), the
type 1 configuration window (``0x200_0000``) and every other offset are not
decoded: the access is refused with a decode error and logged under
``-d unimp`` (*approximation*, the policy of :doc:`shub`). Which PCI address the nonzero ``ca_control1``
offset field selects is *unknown*, so the model refuses the legacy window
rather than guess. The window offsets are *software expectation* from Linux's
``CA_PIO_*`` constants and the PROM's windows for configuration, I/O and legacy
memory; that the PROM places a memory BAR at its PCI address plus
``0x4000_0000`` is *software expectation* as well.

Registers
---------

All 35 registers of the chips page are kept, at 8 bytes. Every other word of
the block, ``0x0`` to ``0x247``, accepts an 8-byte store and reads it back
(*approximation*: the PROM and Linux touch only named words, and the block's
size is the PROM's mapping). That includes ``ca_gart_tlb_addr``'s eight words
at ``0x208`` to ``0x240``, which Linux's header declares as an array (*software
expectation*). A register access of another width or alignment is refused with
a bus error and logged under ``-d unimp`` (*approximation*). Every reset value
is *unknown*, so every word but the ID resets to 0 (*approximation*; no test
can tell). Access directions are *unknown* too: the model keeps every
register as storage except the three rows marked below. The model traces
every accepted register store, in order, with the offset and the value
(``sgi_tioca_reg_write``).

.. list-table::
   :header-rows: 1

   * - Offset
     - Name
     - Model
     - Rating
   * - ``0x0``
     - ``ca_id``
     - read-only, see Identity
     - *inferred*
   * - ``0x8``
     - ``ca_control1``
     - storage; the provider sets bit 42 with a read-modify-write. A store with
       a byte-swap bit (5:0) set is logged and has no effect
     - *software expectation* for the use, *approximation* for the swap
   * - ``0x10``
     - ``ca_control2``
     - storage; read-modify-writes set the GART memory parameter (33:32) and
       clear the prefetch enables (35:34)
     - *software expectation*
   * - ``0x18``, ``0x20``
     - ``ca_status1``, ``ca_status2``
     - storage
     - *approximation*
   * - ``0x28``
     - ``ca_gart_aperature``
     - storage
     - *software expectation*
   * - ``0x38``, ``0x40``
     - ``ca_inta_dest_addr``, ``ca_intb_dest_addr``
     - storage
     - *software expectation*
   * - ``0x48``
     - ``ca_err_int_dest_addr``
     - storage
     - *software expectation*
   * - ``0x50``, ``0x60``
     - ``ca_int_status``, ``ca_mult_error``
     - storage
     - *software expectation*
   * - ``0x58``, ``0x68``
     - ``ca_int_status_alias``, ``ca_mult_error_alias``
     - a store clears the written bits of ``ca_int_status`` and
       ``ca_mult_error``; a read returns that register
     - *inferred* from the names and the provider's use
   * - ``0x78``
     - ``ca_int_mask``
     - storage; a set bit masks, which the provider's clear of bit 4 relies on
     - *inferred*
   * - ``0x200``
     - ``ca_gart_ptr_table``
     - storage
     - *software expectation* for the store
   * - ``0x30``, ``0x70``, ``0x80`` to ``0xb8``, ``0xd8`` to ``0x118``,
       ``0x208`` to ``0x240``
     - ``ca_gfx_detach``, ``ca_first_error``, the CRM and PCI error words,
       ``ca_pci_rd_buf_flush``, the address extension, force and debug words,
       ``ca_gart_tlb_addr``
     - storage
     - *approximation*
   * - ``0xe8``
     - ``ca_agp_dma_addr_extn``
     - storage. The PROM's TIOCA, monitor and I/O code have no writer for it
       (*inferred*: the search did not cover every instruction); Linux only
       reads it, expecting the DMA target's node id in bits 35:20 (*software
       expectation*). Who writes it is *unknown*
     - *approximation*

The PROM's attach stores and Linux's later read-modify-writes are all plain
stores (*software expectation*). The model checks none of them: every word
reads back what was written.

PCI configuration
-----------------

The model has one PCI bus behind the bridge. A configuration cycle to the
window at ``0x100_0000`` selects a device by one-hot bits 23:16, a function by
bits 10:8 and a register by bits 7:0, so the PROM's ``0x101_0000 | function <<
8 | register`` is device 0 (*software expectation*; the one-hot rule is
*inferred* from PCI type 0 addressing). The PROM reads the vendor and device
IDs of function 0 as 2-byte loads and probes with 4-byte accesses: the model
accepts those two widths, aligned, for reads and writes, and refuses 1 and 8
bytes (*approximation*). Around each cycle the PROM sets ``ca_int_mask`` bit 0,
clears ``ca_pcierr_type`` and writes 1 to ``ca_int_status_alias``, then tests
bit 0 of ``ca_int_status`` for an error (*software expectation*); the model
stores those writes and never sets that bit. A cycle with bits 15:11 set, or with zero or several
device-select bits, is refused with a decode error. A function with no card
reads all ones, and a store to it is dropped; no error is latched
(*approximation*). The PROM accepts either that or a master abort (*software
expectation*).

The model has no BAR allocator. The PROM sizes each BAR, takes a block and
writes the address back, and the model decodes what it wrote (*software
expectation*).

Reset and migration
-------------------

Reset clears every register. The device saves its registers and the one-shot
array log flag.

Model limits
------------

There is no TIO, so nothing reaches the corelet window but the fixture. A
card's DMA goes to system memory and its interrupt pins are logged and
dropped: the GART, the direct DMA forms and the interrupt stores come with the
next change. The error interrupt, PCI parity and abort errors, the byte-swap
bits, fast write, AGP calibration and the credit and buffer status words are
not modelled. The ``ca_pcierr_type`` error form the PROM accepts for an absent
function is not raised. A card that raises PCI error cycles gets no error.

Tests
-----

``tests/qtest/sgi-tioca-test.c`` runs on the ``x-tioca-test`` fixture with a
``sgi-bridge-dma-test`` card behind the bridge. It covers the ID word, storage
and reset of every word of the block, stores to unnamed and unlisted offsets,
refusals and widths, the aliases, configuration cycles and absent functions,
the PIO windows, and the internal arrays and their alignment.
