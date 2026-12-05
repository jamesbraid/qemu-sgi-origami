.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-tioca:

TIOCA: AGP and PCI host bridge
==============================

The TIOCA is the AGP and PCI host bridge on one corelet of a TIO, the I/O
chip of the SGI Prism's graphics module. The ``sgi-tioca`` device
(``hw/pci-host/sgi-tioca.c``) models its registers, the windows through which a
processor reaches a PCI bus behind it, that bus, and the DMA and interrupt
paths of the cards on it. No machine builds it: the device is tested on the
``x-tioca-test`` fixture, which gives it 16 MiB of RAM for its ``dma-memory``
link and a ``sgi-bridge-dma-test`` PCI card, and no TIO. It is not
user-creatable.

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
The PROM reads the word with a 4-byte load and the klconfig builder with an
8-byte one: the model answers both, and a 4-byte read returns the low 32 bits
of the 8-byte answer (*software expectation*, the PROM's load). A 4-byte read
of any other register is refused.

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
     - storage, decoded by DMA as under GART
     - *software expectation*
   * - ``0x38``, ``0x40``
     - ``ca_inta_dest_addr``, ``ca_intb_dest_addr``
     - storage, used by the pins as under Interrupts
     - *software expectation*
   * - ``0x48``
     - ``ca_err_int_dest_addr``
     - storage; its vector is logged when an error interrupt is not delivered
     - *software expectation*
   * - ``0x50``, ``0x60``
     - ``ca_int_status``, ``ca_mult_error``
     - storage; a GART fetch error sets bit 4 of ``ca_int_status``
     - *software expectation*, *approximation* for the latch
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
     - storage; bit 0 enables translation
     - *software expectation* for the store, *unknown* for the bit's meaning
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

What the PROM leaves behind, and what Linux then does to it, are all plain
stores and read-modify-writes (*software expectation*). The PROM sets
``ca_int_mask`` to ``0xffff_ffff_ffdf_c01e`` and ``ca_control2`` field 52:40
to ``0x1ff`` with 25:16 clear. Linux's nine GART stores then set bit 42 of
``ca_control1``, set ``ca_control2`` bits 33:32 to 2, clear 35:34, write
``0x10`` to both aliases, clear bit 4 of ``ca_int_mask`` and store
``ca_gart_aperature`` and ``ca_gart_ptr_table`` last. The model checks none of
it. It keeps the written values, so ``ca_int_mask`` ends at
``0xffff_ffff_ffdf_c00e``, which is the proof that Linux's clear is a real
change, and no stale bit of the PROM's ``ca_control2`` field survives.

PCI configuration
-----------------

The model has one PCI bus behind the bridge. A configuration cycle to the
window at ``0x100_0000`` selects a device by one-hot bits 23:16, a function by
bits 10:8 and a register by bits 7:0, so the PROM's ``0x101_0000 | function <<
8 | register`` is device 0 (*software expectation*; the one-hot rule is
*inferred* from PCI type 0 addressing). The PROM reads the vendor and device
IDs of function 0 as 2-byte loads, probes with 4-byte accesses, reads the
header type as a byte and writes the interrupt line as a byte (*software
expectation*: its instructions at ``0xffb7a8b0`` and ``0xffb7bb50`` do the
1-byte read of register ``0x0e`` and the 1-byte write of ``0x3c``). The model accepts 1, 2 and 4 bytes,
aligned, for reads and writes, and refuses 8 bytes (*approximation*).
Around each cycle the PROM sets ``ca_int_mask`` bit 0, clears ``ca_pcierr_type`` and writes 1 to ``ca_int_status_alias``, then tests
bit 0 of ``ca_int_status`` for an error (*software expectation*); the model
stores those writes and never sets that bit. A cycle with bits 15:11 set, or with zero or several
device-select bits, is refused with a decode error. A function with no card
reads all ones, and a store to it is dropped; no error is latched
(*approximation*). The PROM accepts either that or a master abort (*software
expectation*).

The model has no BAR allocator. The PROM sizes each BAR, takes a block and
writes the address back, and the model decodes what it wrote (*software
expectation*).

GART and DMA
------------

A card's DMA address selects one of four paths. The model has no translation
cache: every access reads the table (*approximation*, which also makes the
revision-A TLB flush unnecessary; nothing in a model can tell).

- **Aperture.** With bit 0 of ``ca_gart_ptr_table`` set, an address inside the
  aperture is looked up. The aperture size is ``(0x400 - field) * 4 MiB``, with
  the field in ``ca_gart_aperature`` bits 21:12, and its base is bits 63:22
  (*software expectation*, from the provider). Bit 1 selects 16 KiB pages and
  clear selects 4 KiB. The provider's words are ``0x8020_0007`` for a 2 GiB
  aperture of 16 KiB pages at ``0x8000_0000`` and ``0x8020_0005`` for 4 KiB
  pages (*software expectation*). The table is at ``ca_gart_ptr_table`` with
  bit 0 cleared, taken as a coretalk address, and entry *k* is the 8-byte
  little-endian word *k* (*software expectation*). An entry is the coretalk
  page address shifted right by 12 with bit 63 valid (*software expectation*).
  The 2 GiB aperture holds the 1 GiB AGP window at ``0x8000_0000`` and the PCI
  32-bit window at ``0xc000_0000``, which uses the table's second half.
  Which of bits 0 and 2 of ``ca_gart_aperature`` gates which window is
  *unknown*: the model stores them and ignores them.
- **64-bit direct.** An address with 1 in bits 63:60 is the coretalk address in
  bits 53:0 (*software expectation*). Another type is refused.
- **Refused.** AGP 48-bit direct addresses (``0x4000_0000`` up to 48 bits) and
  PCI 32-bit direct addresses (``0xc000_0000`` and above) outside the
  aperture are refused and logged, as is everything else (*approximation*).
  Linux does not use them. The header says an addressing flaw makes PCI
  32-bit direct unusable, which supports that choice and is not a statement
  that the chip refuses it. The 48-bit form depends on
  ``ca_agp_dma_addr_extn``, whose field layout conflicts in the header.

An entry with bit 63 clear refuses the access, logs it and latches bit 4 of
``ca_int_status`` (``CA_GART_FETCH_ERR``). Linux's name for the bit is
*software expectation*; that an invalid entry sets it is an *approximation*,
and a store to ``ca_int_status_alias`` clears it. The error interrupt is not
delivered: with bit 4 of ``ca_int_mask`` clear the model logs that vector 0x35,
the one the PROM puts in ``ca_err_int_dest_addr`` and the one Linux's handler
serves, would be raised (*approximation*; delivery is *unknown*).

Prefetch bits and the TLB flush are stored without effect (*approximation*).

``bypass-iommu`` is a property every PCI host bridge has. The PCI core honours
it by giving cards ``address_space_memory`` in place of the bridge's address
space, so DMA skips the GART and never reaches the ``dma-memory`` link. It is
not a TIOCA feature, and no machine that builds a TIOCA sets it.

Interrupts
----------

The bus has two interrupt inputs, INTA and INTB. A card's INTA and INTC reach
the bridge's INTA, and its INTB and INTD reach INTB (*approximation*: no
source routes the pins, and a machine that wires a card's INTA to the bridge's
INTB needs a mapping the model does not offer yet). A pin going high stores an
8-byte value at the coretalk address in bits 53:3 of the matching
``ca_inta_dest_addr`` or ``ca_intb_dest_addr``, with the vector from bits 63:56
in bits 63:56 of the value and the rest 0. A pin that stays high stores once.
The PROM points that address at a TIO interrupt slot's trigger (*software
expectation*); what the chip stores there is *unknown*, so the store is an
*approximation*. INTA and INTB use their own registers and never the error
one.

Reset and migration
-------------------

Reset clears every register and the pin levels. The device saves its registers,
the pin levels and the one-shot array log flag, and the qtest checks that a
save and a load keep a held pin and the flag.

Model limits
------------

There is no TIO, so nothing reaches the corelet window but the fixture and
nothing delivers an interrupt vector to a processor: the store lands in the
``dma-memory`` region. The error interrupt, PCI parity and abort errors, the
byte-swap bits, fast write, AGP calibration and the credit and buffer status
words are not modelled. The ``ca_pcierr_type`` error form the PROM accepts for an absent
function is not raised. A card that raises PCI error cycles gets no error.

Tests
-----

``tests/qtest/sgi-tioca-test.c`` runs on the ``x-tioca-test`` fixture with
``sgi-bridge-dma-test`` cards behind the bridge. It covers the ID
word, storage and reset of every word of the block, stores to unnamed and
unlisted offsets, refusals and widths, the aliases, the PROM's attach stores
followed by the nine Linux GART stores in order (checked on the register-store
trace), the aperture decode for 16 KiB and 4 KiB pages, both windows and the
size field, invalid entries and the error latch, the direct forms and
refusals, configuration cycles and absent functions, the PIO windows, the
internal arrays and their alignment, INTA and INTB delivery, a pin held high by
two cards that stores once, and a save and load that keeps registers, a held
pin and the log-once flag.
