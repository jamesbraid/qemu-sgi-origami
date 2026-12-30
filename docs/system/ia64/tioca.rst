.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-tioca:

TIOCA: AGP and PCI host bridge
==============================

The TIOCA is the AGP and PCI host bridge on one corelet of a TIO, the I/O
chip of the SGI Prism's graphics module. The ``sgi-tioca`` device
(``hw/pci-host/sgi-tioca.c``) models its registers, the windows through which a
processor reaches a PCI bus behind it, that bus, and the DMA and interrupt
paths of the cards on it. The ``prism`` machine builds one on corelet 2 of each
of its two TIOs, with that TIO's coretalk space as ``dma-memory``
(:ref:`prism-graphics`).
The device is also tested on the ``x-tioca-test`` fixture, which gives it 16 MiB
of RAM for its ``dma-memory`` link and a ``sgi-bridge-dma-test`` PCI card, and
no TIO. It is not user-creatable.

Facts are rated *established*, *observed*, *software expectation*,
*inferred*, *approximation* or *unknown*, as in the SGI pages of the manual.
Linux's register header and its provider are *software expectation* here, even
where the chips repository grades a definition *established*: they say what
software computes, not what the chip does. SGI's register list gives every
register's name and fields (*established*) but no access types and no reset
values. Values read from register dumps of a real Prism with a FireGL X3 on
each of its two TIOCAs are *inferred*, because their owner has not published
the dumps. One of them was taken as the machine restarted, before the PROM had
set the bridges up, so it shows a warm restart and not a reset.

Register names are the members of Linux's ``struct tioca`` and its ``CA_``
masks; field names in capitals are SGI's. Every register the model keeps has a Linux name. Where the page says
the PROM, it means SAL 5.04 in the SHub 1 image of snprom 10.54-70399, as
read in the chips repository.

Sources
-------

- SGI's register list for the TIO, as its ``sscope`` tool carries it
  (``tio_01_mmrs`` on :src:`cd-ist-3.24 tio_01_mmrs`, the file
  ``stand/sysco/lib/sscope/tio_01_mmrs.pm`` in the ``sscope`` RPM of the
  tarball): the ``TIO_CA_``
  registers, their one-line notes and every field.
- Four register dumps of a Prism (SAL 5.02, three SHub 1.2 nodes, two TIOs)
  taken with SGI's ``errdmp`` on 2026-11-01, and the Linux console capture of
  the same machine. Dump ``15_44`` holds the reset values: the machine had
  restarted after a machine check, and both TIOs still have the NASID and the
  masks of a reset. The others were taken with Linux up.
- Linux ``arch/ia64/include/asm/sn/tioca.h`` and
  ``arch/ia64/sn/pci/tioca_provider.c`` at the ``linux-history`` commit
  ``981a2edd1922``: register names, offsets, fields, the PIO and DMA address
  ranges, and the nine register stores of the provider's GART set-up
  (``tioca_gart_init``).
- chips ``devices/tioca/README.md`` and its register list at ``0f8e025``: the 35
  registers and their fields. Reviewed for names, offsets and fields; not for
  access directions or reset values.
- chips ``devices/tioca/pio-windows.md`` at ``da1539eab5c0``: the path of a
  processor load through a TIO big window to PCI space, and how the PROM sets
  the windows of the Prism's TIOCA. The byte-lane, size and split rules of a
  PIO cycle, the data a read returns after a master abort and whether the
  processor sees a bus error are *unknown* there, and so here.
- chips ``devices/tio/prom-access-shub1.md`` at ``6ca128ef`` (SAL 5.04 only,
  not independently reviewed): what the PROM writes to a TIOCA, how it probes
  the bus behind it and the window offsets it uses.
- chips ``platforms/sn2/prism.md`` at ``69611310``: a reading of Linux
  2.6.5-7.308's use of the bridge, whose source is not at hand.
- Linux ``linux-sn2`` commit ``eb5ca12536d3``, the kernel of the T2 Linux
  live image for the Prism (its ``sgi-agp.c``, ``tioca_provider.c`` and
  ``tioca_provider.h``), and chips ``devices/tioca/gart-and-agp.md`` at
  ``67f4f3837058`` (sections 2 and 2b) and
  :src:`voyager b4f5b41 software/linux-sn2/radeon-r350-probe-and-modeset.md`:
  which registers the provider and the AGP backend read, write and never touch,
  with the values they store. Nothing from the image was run.

Identity
--------

The ID word is the Crosstalk widget layout: revision in bits 31:28, part number
in 27:12 and manufacturer in 11:1. The chips TIO README and register list give
the layout (*software expectation*), and SGI's list agrees (*established*); the
PROM's widget walk gives only the part and the revision. The part is ``0xe020`` and the manufacturer ``0x24`` (*software
expectation*, ``TIOCA_PART_NUM`` and ``TIOCA_MFGR_NUM``). Bit 0 reads 1
(*established*: the list calls it ``READ_ONE``). The model reads 0 in the
revision field (*approximation*): the PROM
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
(*software expectation*, from the PROM's window set-up; :ref:`sgi-tio` says how
a window's entry picks the 1 GiB of this region it reaches). Offsets are into
that region.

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
     - PCI I/O addresses from 0. A port no card claims reads all ones and drops
       a write; no error is latched
     - *software expectation*; that such a port is no bus error is *inferred*:
       the PROM reads port ``0x14`` when it runs the ROM of SGI's own FireGL X3,
       and real machines start with that card. The value read is an
       *approximation*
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
a bus error and logged under ``-d unimp`` (*approximation*). After a reset
``ca_control1`` reads ``0x05f0_0000_0a7f``, ``ca_control2``
``0x611f_ff0c_0000_0000``, ``ca_int_mask`` ``0x3e_dff1``, the ID and the status
words what they read below, and every other named word 0. These are the words
both bridges of a Prism held in a dump taken at a warm restart, which is not a
reset value, so the whole choice is *inferred* (the owner's unpublished read).
One bit differed: the bridge whose card had been drawing kept bit 17 of
``ca_int_status``, so a real restart leaves that register alone. The model
clears it, an *approximation* limited to that one register; the
``/sgi-tioca/registers/storage-and-reset`` qtest reads it back as 0 after a
reset, so a change of the choice fails it.
So every interrupt is masked and the byte-swap, fast-write
and prefetch enables are all set until the PROM writes them. Unnamed words
reset to 0 (*approximation*). Access directions are *inferred* from the list's
notes: the model keeps every register as storage except the rows marked below.
The model traces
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
     - storage; the provider sets bit 42 (``AGPDMA_OP_ENB_COMBDELAY``) with a
       read-modify-write. A store with a byte-swap bit (5:0) set is logged and
       has no effect
     - *software expectation* for the use, *approximation* for the swap
   * - ``0x10``
     - ``ca_control2``
     - storage; read-modify-writes set the GART memory parameter (33:32) and
       clear the prefetch enables (35:34). A store with bit 36
       (``GART_FLUSH_TLB``) set empties the TLB field of ``ca_status1``
     - *software expectation*; *inferred* (bit 36)
   * - ``0x18``
     - ``ca_status1``
     - read-only: ``0x406e`` with both pins idle, which is ``CRM_SPACE_AVAIL``
       ``0x40``, ``CRM_CREDIT_AVAIL`` 6, the pins' inverted levels in bits 3
       (INTB) and 2 (INTA) and the corelet number, 2. ``GART_TLB_VAL`` (23:16)
       is 0 until the first aperture translation and then ``0xff``
     - *inferred* (the words ``0x406e`` and ``0xff_406e``, before and after
       radeon ran); *approximation* (the credits never move, and all eight TLB
       bits come at once)
   * - ``0x20``
     - ``ca_status2``
     - read-only: ``0x0388_c080_8080_8000``, every buffer and queue free
     - *inferred*, in every dump; *approximation* (it never moves)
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
     - storage. A GART fetch error sets bit 4 of ``ca_int_status``, or of
       ``ca_mult_error`` when it is latched already; a pin going high sets bit
       17 (INTA) or 18 (INTB) of ``ca_int_status``. The unmasked error bits of
       ``ca_int_status`` are the error interrupt line (see Interrupts)
     - *inferred* (``0x2_0000`` in ``ca_int_status``, with the pin idle);
       *approximation* for the error latches
   * - ``0x70``
     - ``ca_first_error``
     - storage; a GART fetch error with none latched leaves bit 4 alone set
     - *inferred* from the name
   * - ``0x58``, ``0x68``
     - ``ca_int_status_alias``, ``ca_mult_error_alias``
     - a store clears the written bits of ``ca_int_status`` and
       ``ca_mult_error``; a read returns that register
     - *inferred* from the names and the provider's use
   * - ``0x78``
     - ``ca_int_mask``
     - a set bit masks; a store re-evaluates the error interrupt line and
       sends the interrupt of a pin that is high and newly unmasked. Only the
       bits SGI's list defines exist: 0, 4 to 12, 14, 15 and 17 to 21, together
       ``0x3e_dff1``. The rest read 0
     - *established* (the sense and the bits); *inferred* (the reset value is
       exactly those bits, and ``0x14_c000`` with Linux up)
   * - ``0xf0``, ``0xf8``
     - ``ca_force_inta``, ``ca_force_intb``
     - a store of any value sends that pin's interrupt if ``ca_int_mask``
       allows it; a read returns 0
     - *established* (the store, from the list's note); *approximation* (the
       read of a write-only register)
   * - ``0x200``
     - ``ca_gart_ptr_table``
     - storage; bit 0 (``GART_PTR_VAL``) enables translation, and the table's
       address is in bits 55:12
     - *established*
   * - ``0x30``, ``0x80`` to ``0xb8``, ``0xd8`` to ``0xe0``, ``0x100`` to
       ``0x118``, ``0x208`` to ``0x240``
     - ``ca_gfx_detach``, the CRM and PCI error words,
       ``ca_pci_rd_buf_flush``, the PCI address extension and debug words,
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
stores and read-modify-writes (*software expectation*). The PROM stores
``0xffff_ffff_ffdf_c01e`` to ``ca_int_mask``, which keeps ``0x1e_c010`` of it,
sets ``ca_control2`` field 52:40 to ``0x1ff`` with 25:16 clear, and clears the
low enables and the calibration field of ``ca_control1``. Linux's nine GART
stores then set bit 42 of ``ca_control1``, set ``ca_control2`` bits 33:32 to 2,
clear 35:34, write ``0x10`` to both aliases, clear bit 4 of ``ca_int_mask``
(``0x1e_c000``) and store ``ca_gart_aperature`` and ``ca_gart_ptr_table`` last;
the interrupt set-up clears mask bits 17 and 19 (``0x14_c000``). A Prism with
Linux up reads ``0x05f0_0000_0800`` in ``ca_control1``,
``0x6101_ff02_0000_0000`` in ``ca_control2`` and ``0x14_c000`` in
``ca_int_mask`` (*inferred*), and the model ends at the same three values when
the stock PROM and Linux run on it.

What Linux's AGP backend reads
------------------------------

Linux's TIOCA provider and ``sgi-agp`` access every register as a 64-bit load
or store to the block the PROM mapped, and the provider's ``set`` and ``clear``
helpers are a load, the change and a store, so each such step is a read of the
register (*software expectation*, Linux ``eb5ca12536d3``). The model keeps
every word it reads back, so each step below returns what the previous one
stored.

.. list-table::
   :header-rows: 1

   * - Register
     - Linux's access
     - The model
     - Rating
   * - ``ca_control1`` (``0x8``)
     - sets bit 42 with a read-modify-write, once
     - keeps every other bit, so the PROM's calibration field (bits 9:7)
       survives
     - *software expectation*
   * - ``ca_control2`` (``0x10``)
     - three read-modify-writes: clear 33:32, set ``2 << 32``, clear 35:34
     - each field holds what was written
     - *software expectation*
   * - ``ca_control2``, after each table update
     - only on a revision A part: clear 33:32, set bit 36, set ``2 << 32``,
       then one read, result discarded, nothing polled. On any other part a
       flush touches no register
     - bit 36 stays set as stored and empties ``GART_TLB_VAL``; the model has no
       translation cache to flush. Whether the PROM reports revision A is
       *unknown*
     - *software expectation* for the sequence, *approximation* for bit 36
   * - ``ca_int_mask`` (``0x78``)
     - clears bit 4 with a read-modify-write
     - the PROM's ``0x1e_c010`` becomes ``0x1e_c000``
     - *software expectation*
   * - ``ca_int_status_alias``, ``ca_mult_error_alias``
     - ``0x10`` stored to each, never read
     - clears the written bits, as in Registers
     - *software expectation*
   * - ``ca_gart_aperature``, ``ca_gart_ptr_table``
     - stored once, never read
     - decoded by DMA as under GART and DMA
     - *software expectation*
   * - ``ca_agp_dma_addr_extn`` (``0xe8``)
     - read only for a device whose DMA mask is exactly 48 bits; radeon sets 32
     - storage, so the read returns what was last stored
     - *software expectation*
   * - ``ca_status1``, ``ca_status2``, ``ca_int_status``, ``ca_first_error``,
       ``ca_gart_err`` and the other error words
     - never read by Linux (only the PROM touches them)
     - as in Registers
     - *software expectation*

Linux enables the AGP path only for a TIOCA that has a device on its bus
(*software expectation*). The AGP bridge ``sgi-agp`` registers is for the class
``0x030000`` function with an AGP capability, and its mode word is
``0x7d00023a``: request depth 125, sideband addressing, 64-bit addressing,
fast write, AGP 3.0 and 8x only. radeon's ``agpmode=8`` hands ``agp_enable``
``0x7d00022a`` and never reaches fast write, so ``ca_control1`` bit 6 stays as
the PROM left it (*software expectation*). The aperture is fixed in Linux's
source at 1024 MiB from ``0x8000_0000``, and the PCI 32-bit window follows
at ``0xc000_0000``.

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
  32-bit window at ``0xc000_0000``, which uses the table's second half. A
  table entry on a Prism holds the target's NASID in coretalk bits 53:40, so
  the NASID in an entry selects which node's memory the page is in, and the
  model passes those bits on to the corelet's coretalk space (*software
  expectation*, Linux's ``PHYS_TO_TIODMA``). The kernel's page size on the
  T2 image is 16 KiB (*software expectation*, read from the size of its
  zero page symbol), so Linux writes ``0x8020_0007`` and a table of 131,072
  entries covers the 2 GiB.
  Bit 0 of ``ca_gart_aperature`` is ``GART_AP_ENB_AGP`` and bit 2
  ``GART_AP_ENB_PCI`` (*established*), so Linux's words enable the aperture for
  both kinds of request. The model cannot tell a card's AGP requests from its
  PCI ones, so it stores the two bits and ignores them.
- **64-bit direct.** An address with 1 in bits 63:60 is the coretalk address in
  bits 53:0 (*software expectation*). Another type is refused.
- **Refused.** AGP 48-bit direct addresses (``0x4000_0000`` up to 48 bits) and
  PCI 32-bit direct addresses (``0xc000_0000`` and above) outside the
  aperture are refused and logged, as is everything else (*approximation*).
  Linux does not use them. The header says an addressing flaw makes PCI
  32-bit direct unusable, which supports that choice and is not a statement
  that the chip refuses it. The two forms take the rest of the target address
  from an extension register (*established*, SGI's list):
  ``ca_agp_dma_addr_extn`` has the node in bits 25:20 and the memory type in 28,
  and ``ca_pci_dma_addr_extn`` the node in 25:12, the chiplet in 9:8, the upper
  node offset in 5:0 and the memory type in 28. Linux's header gives the AGP
  one's node field two layouts, and its provider reads bits 35:20.

An entry with bit 63 clear, or a table the bridge cannot read, refuses the
access, logs it once per latch (``-d guest_errors``) and latches bit 4 of
``ca_int_status`` (``CA_GART_FETCH_ERR``). The card sees a failed transaction
and the machine runs on. Linux's name for the bit is *software expectation*;
that an invalid entry sets it is an *approximation*, and a store to
``ca_int_status_alias`` clears it. What the real bridge returns for a bad entry is *unknown*.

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
one. The PROM's allocator at ``0xffb7cf30`` stores each card line's destination
and clears ``ca_int_mask`` bits 17 and 19 (18 and 20 for INTB), a *software
expectation* from the image listing in the chips repository
(``platforms/sn2/prism-t2-kernel.md`` section 3 at ``851cbb27``).

A pin's rise sets its bit of ``ca_int_status``, 17 or 18, whether or not
``ca_int_mask`` masks it, and only a store to the alias or a reset clears it
(*inferred*). A Prism's first bridge read ``0x2_0000`` there with the pin idle in
three dumps, and its interrupts kept coming (*inferred*), so the latch outlives
the pin and does not hold back a later interrupt. Its second bridge read 0 in
all of them, so a pin's rise may not be all that the bit needs. A masked pin stores no vector; if it is still high when its mask bit
is cleared, the vector goes then (*inferred*). Bits 19 and 20, a second
assertion of either pin while the first is latched, are never set by the model:
those reads show them clear, so what sets them is *unknown*.

The error interrupt is one level, the unmasked error bits of ``ca_int_status``
(*approximation*: only the GART fetch error sets a bit here). When the level
rises the model stores the vector in bits 63:56 of ``ca_err_int_dest_addr`` at
the coretalk address in its bits 53:3, as for INTA. The PROM programs vector
``0x35`` there, and Linux's handler for that vector, on a line it shares, makes
one firmware call and reads and clears nothing in the TIOCA itself, so it is
the firmware that clears ``ca_int_status`` (*software expectation*). That the
line must therefore drop when the status is cleared, or the kernel would
re-enter the handler without end, is *inferred*: a store to
``ca_int_status_alias`` that clears the last unmasked bit drops the line, and
the next error is a new rising edge. The same holds for a mask store: setting
bit 4 of ``ca_int_mask`` while the error is latched drops the line, and
clearing it raises the line again. A line held high stores once. A rise with
no destination programmed (``ca_err_int_dest_addr`` bits 53:3 zero) stores
nothing and is logged under ``-d guest_errors``, so an early error cannot write
to address zero (*approximation*). A raw store to ``ca_int_status`` is
storage and does not re-evaluate the line until the next mask, alias or error
event. Whether the chip raises the error interrupt as a level or an edge, and
what it stores, are *unknown*.

Reset and migration
-------------------

Reset gives every register its value above and clears the pin levels and the
error line. The device
saves its registers, the pin levels, the error line and the one-shot array log
flag, and the qtest checks that a save and a load keep a held pin and the
flag.

Model limits
------------

On the ``x-tioca-test`` fixture there is no TIO, so nothing reaches the
corelet window but the fixture and no interrupt vector reaches a processor: the
store lands in the ``dma-memory`` region. On the Prism that region is the TIO's
coretalk space, which turns a store to one of its interrupt slots into a
vector for the processor the slot targets. PCI parity and abort errors, the
byte-swap bits, fast write, AGP calibration, the enables in bits 0 and 2 of
``ca_gart_aperature``, a self-clearing of ``ca_control2`` bit 36 and the
movement of the credit and buffer counts are not modelled. The ``ca_pcierr_type`` error
form the PROM accepts for an absent function is not raised. A card that raises
PCI error cycles gets no error.

The model takes a card's write of any length. The real bridge does not: a
Prism whose radeon wrote its fence and read-pointer words back to memory, a few
bytes of a cache line at a time, took a bad byte-enable error in the TIO
(``WRC_CT_WR_REQ_BAD_BE``), which its ICE reports as fatal and which ended in a
machine check (*inferred*). The same copies ran to the end with the write-back
off, as radeon has it in AGP mode. So a
driver set-up that works here can stop a real Prism.

Tests
-----

``tests/qtest/sgi-tioca-test.c`` runs on the ``x-tioca-test`` fixture with
``sgi-bridge-dma-test`` cards behind the bridge. It covers the ID
word, the reset value of every word of the block and what each keeps of a
store, the three words a running Prism reads after the PROM's and Linux's
changes, stores to unnamed and
unlisted offsets, refusals and widths, the aliases, the PROM's attach stores
followed by the nine Linux GART stores in order (checked on the register-store
trace), the registers Linux's AGP backend reads, the aperture decode for
16 KiB and 4 KiB pages, both windows and the size field, invalid entries, the
error latch and the error interrupt as a level (rising edge, held line, clear,
mask, no destination), the direct forms and
refusals, configuration cycles and absent functions, the PIO windows, the
internal arrays and their alignment, INTA and INTB delivery with their latches,
the mask's hold on a pin, the force words, a pin held high by
two cards that stores once, and a save and load that keeps registers, a held
pin and the log-once flag. ``tests/qtest/sgi-prism-test.c`` adds the bridge
on the machine: Linux's GART stores, a card ring and indirect buffer fetched
through the aperture from two nodes' memory, the card's INTA and the error
interrupt reaching their destinations (:ref:`prism-graphics`).
