.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-shub:

SHub 1: SN2 node controller
===========================

Used by the Altix 350 machine. The SHub is the node controller of the Altix 3000
family and the Altix 350: one chip per node, joining the Itanium 2
processors and memory to NUMAlink and I/O. The ``sgi-shub`` device models
the registers that reviewed public sources define and that the stock PROM's
reset path touches. It is not a model of the chip. Everything else is
undocumented and is refused when touched.

Lowercase register names on this page, such as ``lb_lock_status`` or
``md_reg_0003_0400``, are this tree's own labels. Each is the register's public
name in lower case or a name built from its address and role. None is a symbol
from a firmware image. Uppercase ``SH_`` names are SGI's public Linux names.

Facts are rated *established*, *observed*, *software expectation*,
*inferred*, *approximation* or *unknown*, as in the SGI pages of the manual.
``devices/shub/registers.md`` in the chips repository grades the Linux platform
headers and the PROM readings *established*. Here they are *software expectation* for hardware behavior: a
definition or a PROM requirement says what software computes or needs, not
what the chip does. No SHub reference manual is held, so no register has an
established reset value.

Sources
-------

- The reviewed SHub description (chips ``devices/shub/README.md``).
- SGI's register list for the chip, as its ``sscope`` tool carries it
  (``shub_01_mmrs`` on :src:`cd-ist-3.24 shub_01_mmrs`, the file
  ``stand/sysco/lib/sscope/shub_01_mmrs.pm`` in the ``sscope`` RPM of the
  tarball): names, one-line
  notes and fields, with no access types and no reset values.
- ``errdmp`` register dumps of an Altix 350, one of them at the EFI shell.
  Their owner has not published them, so a fact that rests only on them is
  *inferred*.
- The PROM's I/O interface setup (chips ``devices/shub_ii/README.md``,
  independently reviewed).
- The interrupt delivery page (chips ``devices/shub/interrupts.md``,
  independently reviewed).
- The memory bring-up and memory-test engine page (chips
  ``devices/shub/memory-init.md``, independently reviewed) and the I/O
  interface header for the block transfer engines.
- The reviewed PROM reset-path register list (chips
  ``devices/shub/prom-reset.md``) for SAL 5.04: each access, the value the code needs back, and its grade.
  It cites the stock SHub 1 PROM image by address.
- Its generated register header, ``generated/c/shub.h``, copied to
  ``include/hw/ia64/sgi-shub-regs.h`` with a source notice. The header
  records Linux v5.3 ``arch/ia64/include/asm/sn/shub_mmr.h`` and the SN2
  code that uses it, plus the PROM readings.
- The reviewed SN2 address map (chips ``platforms/sn2/address-map.md``).
- SGI 007-4660-001 pp. 100--105 for the Altix 350 node that carries one
  SHub.

A chips page cited without a commit of its own is as of ``7e7f3d68caf9``, except
``software/firmware/snprom/efi-qlogic.md``, which is as of ``a5d52987``.

Address map
-----------

The device exposes two 32 GiB regions with the same registers, and a third
region for other nodes (see Board connections). A register's address is the
window base plus the offset in the table.

``0x80_0000_0000``
    The local MMR window: node field value 2 at NASID shift 38
    (*software expectation*, the kernel's fallback layout; the PROM's
    accesses at ``0x81_xxxx_xxxx`` fit it, *inferred*).

``0x8_0000_0000 + (NASID << 38)``
    The global MMR window of this node (*software expectation*). The device
    moves it when the firmware writes a new NASID to ``shub_id``. A reset
    returns it to the reset NASID.

Board connections
-----------------

``slice0-cpu`` to ``slice3-cpu``
    Links to the processor on each slice of this SHub. With none set, every
    processor in the machine is a candidate, as on a lone node. With any set,
    only the linked processors count: slice presence and interrupt delivery
    come from them alone, so a second node's processors are never this SHub's.

``no-cpus``
    This node has no processor. Slice presence reads 0 and every interrupt
    that names a processor is refused, where without it the SHub would fall
    back to the machine's processors. Setting it with a slice link is an error.

``ni0-cable``, ``ni1-cable``
    Links to the ``sgi-net-cable`` on the NUMAlink ports NI0 and NI1. The SHub
    implements the network port interface (``sgi-net-port``) with ports 0
    and 1 and forwards. With neither set a lone node behaves as before: both
    ports read down and a vector request gets no reply.

``dma-memory``
    The node's DMA view. Block transfers and inbound DMA address it with the
    target node's NASID in bits 48:38 of a cacheable address, so own memory
    works while NASIDs still collide and another node's memory is reached
    through the machine's claim on it.

System bus MMIO 2, the remote region
    Spans the NASID space (``SGI_SHUB_NASID_SPACE``, bits 48:0). The board maps
    it at offset 0 of the processors' address space, at priority -2, so an
    address equals its offset; it answers only what no higher layer does, and
    it reaches other nodes through the cables. An address in
    another node's global window (``0x8_0000_0000 + (NASID << 38) + offset``)
    is looked up in the NASID map below and forwarded to the target that holds
    it. An even NASID names a SHub and an odd one a TIO (*software
    expectation*: the PROM treats an odd NASID as a TIO; that its numbering
    produces them is not shown). So an even NASID reaches only a SHub and an
    odd one only a target that is not a SHub, and the other pairing is refused
    and logged (*approximation*: what hardware does is *unknown*). An odd
    NASID is also reached with bit 35 clear, at ``NASID << 38 | offset``,
    where the PROM reads a TIO's corelet windows (*software expectation*);
    that access is forwarded with its offset's bit 35 clear. For an even NASID
    a bit-35-clear address is refused and logged, as before. With no
    reachable node holding the NASID, or two, the access is refused
    and logged: the model never guesses between two. A down cable leaves its
    far side unreachable, so its accesses are refused as hardware would fail
    them. An address in the memory space (address space 3, bits 37:36) that no
    memory claim answers takes a store, drops it and logs it, and refuses a
    load. That is the PROM's scrub store to a NASID it never assigns (*software
    expectation* for the store, *inferred* for the NASID). What hardware does
    with it is *unknown*, so accepting it is an *approximation*. GET (address
    space 1) and AMO (address space 2) are refused and logged. A refused store
    latches a PIO write error on the issuing SHub, on the slice of the issuing
    processor (*inferred*).

The NASID map
    Each SHub keeps its own map from NASID to the targets it can reach over up
    cables, through the ports that forward (``sgi_net_port_find()``). A target
    is any peer that implements ``sgi-sn2-nasid-target``, keyed by its
    ``nasid()``. It is rebuilt on the next remote access after any target's
    NASID changes (a SHub's write, reset or state load, or a call to
    ``sgi_sn2_nasid_changed()``) or a cable goes down or up, and never walked
    per access, because the PROM polls remote registers millions of times. The generation
    counter that triggers it is shared by every SHub and target in the
    process. The map is an
    *approximation*: it is the SHub's own and applies no routing tables and no
    coherence, and the PROM's table writes change nothing here.

``sgi_shub_global_rw()``
    Dispatches an access into this SHub's global window for another SHub: the
    issuing SHub, its slice, the offset in the window, the size and the value.
    The window's ordinary handlers run, so every register, the flash, the
    junk bus and the widget windows answer as they do to a local processor. A
    store to the unnamed register that raises a PIO write error latches it on
    the issuing SHub's slice, not on the SHub that took the store (*inferred*:
    the error belongs to the issuer's PIO).

``sgi-sn2-nasid-target``
    A QOM interface for anything a NASID names. ``nasid()`` gives the NASID
    now held, and ``access()`` takes an access from a SHub: the issuer, its
    slice, the address-space-0 node offset (bit 35 set for the global window,
    clear for widget space), the value, the size and the direction. This SHub
    implements it: with bit 35 set it calls ``sgi_shub_global_rw()``, and with
    bit 35 clear it refuses and logs, as it always has. A device on a NUMAlink
    cable, such as a TIO, implements it and ``sgi-net-port``.
    ``sgi_sn2_nasid_changed()`` moves the shared generation counter, for a
    target whose NASID changes. This is the SHub 1 form; the Prism design
    gives the generation-neutral form separately.

``sgi_shub_deliver_vector()``
    Raises a vector on the processor a pid names, as an IPI to this SHub does:
    the linked processor of the slice in pid bits 10:7, the pid's NASID bits
    ignored (*approximation*, as for the IPI). With no such processor or a
    reserved vector it logs and returns false.

``sgi_shub_nasid()`` returns the NASID now in ``shub_id``.
``sgi_shub_add_nasid_notifier()`` registers a notifier, called with the SHub
as its data after a write of ``shub_id``, after a reset and after a state
load. It is called on any write, whether or not the NASID changed.

Register map
------------

Offsets are the generated header's ``SHUB_`` names. Every register is 64 bits
wide except the LED, which is written with 16 bits. An access of another
width up to 8 bytes is refused. A wider access is rejected by the memory
core as a bus error. Access is little endian.

.. list-table::
   :header-rows: 1
   :widths: 24 16 60

   * - Register
     - Offset
     - Model behavior
   * - ``shub_id``
     - ``0x1_1006_0580``
     - Reads and writes the stored word. Reset is the ``shub-id`` property,
       default NASID 0, revision 3. Bits 27:0 always read ``0x4363049``: part
       number ``0x4363``, manufacturer ``0x24`` and a fixed 1 (*inferred*,
       see `Hardware comparison`_). A write may change only bits 42:32
       (NASID), 45:44 and 52:48. Bits 27:0 of a write are ignored; a write
       that changes any other bit is refused.
   * - Identification word
     - ``0x1_0000_0000``
     - Read-only: part number ``0x4363`` in bits 27:12 and the ``shub_id``
       revision in bits 31:28. Other bits read 0. Read by a vector request
       from the network, the NASID is also in bits 42:32 and the port the
       request arrived on in bit 56.
   * - ``rtc_ctl``
     - ``0x1_1006_0280``
     - Stores the written word, reset ``0x1_0000_0000`` (the header's initial
       value: internal source, counter disabled). Bit 0 enables the counter and
       bits 13:4 give the tick period, ``10 * (field + 1)`` ns.
   * - ``rtc``
     - ``0x1_101c_0000``
     - 55-bit counter running at the ``rtc_ctl`` period while its enable bit
       is set in own-clock mode (clock source, bits 33:32, equal to 1). A node
       with another source is a slave and reads its master's count, the
       reachable own-clock node of lowest NASID (see the approximations).
       Writes set the counter of an own-clock node.
   * - ``SH_RTC0_INT_CONFIG`` and ``rtc_int_config`` (4, stride 0x100)
     - ``0x1_1000_1380``
     - Stores the value, reset 0. Bits outside the defined fields are refused.
   * - ``SH_RTC0_INT_ENABLE`` and ``rtc_int_enable`` (4, stride 0x100)
     - ``0x1_1000_1400``
     - Stores the enable bit, reset 0. Enabling arms the comparator. Other
       bits are refused.
   * - ``SH_INT_CMPA`` and ``int_cmp`` (4, stride 0x80)
     - ``0x1_101b_0000``
     - Stores a 55-bit value, reset 0. Wider values are refused.
   * - ``SH_SCRATCH1`` / ``SH_SCRATCH1_ALIAS``
     - ``0x1_101d_0080`` / ``0x1_101d_0088``
     - One stored word, reset 0. A write to ``SH_SCRATCH1`` sets it. A write to
       the alias sets it only while it reads 0. Both read the word (*inferred*).
   * - ``SH_SCRATCH2_ALIAS``
     - ``0x1_101d_0108``
     - Reads ``SH_SCRATCH2`` (*inferred*). A write is refused.
   * - ``SH_VEC_STATUS_ALIAS``
     - ``0x1_1007_4108``
     - Reads the vector status (*inferred*). A write is refused.
   * - ``lb_lock_status`` / ``lb_lock``
     - ``0x1_101d_0208`` / ``0x1_101d_0200``
     - ``SH_SCRATCH4_ALIAS`` and ``SH_SCRATCH4``, one bit. A read of the
       status returns the lock bit and sets it, so a second read
       sees the lock held until a write of 0 to the lock register frees it.
       The lock register refuses any other value or a read.
   * - ``lb_lock2_status`` / ``lb_lock2``
     - ``0x1_101d_0188`` / ``0x1_101d_0180``
     - ``SH_SCRATCH3_ALIAS`` and ``SH_SCRATCH3``, one bit: the
       second lock pair, used by the firmware's method tables around the
       ``0x1_5003_1540`` flag word. It behaves like the first.
   * - ``md_reg_0003_0400``, ``md_reg_0005_0400``
     - ``0x1_0003_0400``, ``0x1_0005_0400``
     - ``SH_MD_DQLP_MMR_DIR_TIMER`` and ``SH_MD_DQRP_MMR_DIR_TIMER``.
       Write-only: any write is accepted and ignored. Reads are refused.
   * - ``SH_PIO_RQ_CRD_CTL``
     - ``0x1_0001_0068``
     - Stored word, reset 0. The PROM compares it with a credit count.
   * - ``SH_X_DIMM_CFG``, ``SH_Y_DIMM_CFG``, ``SH_JNR_DIMM_CFG``
     - ``0x1_0001_0000``, ``0008``, ``0010``
     - Stored words, reset 0. They must read back what the PROM wrote: the
       memory test reads them to find the banks and their sizes.
   * - ``SH_Y_CFG``, ``SH_Y_DQCT_CFG``, ``SH_Y_REFRESH_CONTROL``
     - ``0x1_0001_0040``, ``0048``, ``0050``
     - Stored words, reset 0. The PROM reads them first and merges.
   * - ``SH_X_REFRESH_CONTROL``
     - ``0x1_0001_0030``
     - Stored word, reset ``0x9c_c300`` (the 2.4 header's INIT). The PROM writes
       it during memory bring-up and reads it back from a routine outside the
       bring-up path (:re:`chips devices/shub/prom-reset.md#accesses-not-on-the-reset-path
       @a0754035dc21; software expectation; software`).
   * - ``SH_X_CFG``, ``SH_X_DQCT_CFG``, ``SH_MEM_RED_BLACK``,
       ``SH_MISC_MEM_CFG``, ``SH_PI_MD_RP_CRD_CTL``
     - ``0x1_0001_0020``, ``0028``, ``0058``, ``0060``, ``0078``
     - Stored words with the header's reset values and masks.
   * - ``md_reg_0003_0000``, ``SH_MD_DQRP_MMR_DIR_CONFIG``
     - ``0x1_0003_0000``, ``0x1_0005_0000``
     - ``SH_MD_DQLP_MMR_DIR_CONFIG`` and its twin: the system size in bits 2:0,
       directory ECC correction in 3 and poisoning in 4. Stored words, reset 0
       (read-modify-write).
   * - The pattern registers ``md_bist_data_*`` (4 blocks, stride 0x1_0000), the
       directory access words
     - ``0x1_0003_8000``, ``0x1_0003_1000``, ``0x1_0005_1000``
     - Stored words with the header's masks. They start nothing.
   * - ``SH_MMRBIST_BASE``, ``SH_MMRBIST_ERR``
     - ``0x1_0002_0080``, ``0x1_0000_0080``
     - Stored words, reset 0. Nothing sets the failure bit (36) of the status.
   * - ``SH_MMRBIST_CTL``
     - ``0x1_0002_0088``
     - A write with go (bit 40) set and an operation in bits 38:32 of 0, 1, 2,
       7, 16, 48, 64 or 80 completes at once: the value is stored with go and fail
       (bit 41) clear. Another operation is refused. A write with go clear
       is stored. Every run passes. Operation 80 reads a directory entry; no
       directory is modelled, so the result registers below read 0, an
       *approximation* that holds because the PROM never tests them.
   * - the directory read results
     - ``0x1_0003_2000``, ``0x1_0003_2800``, ``0x1_0005_2000``,
       ``0x1_0005_2800``
     - ``SH_MD_DQLP_MMR_XPIORD_XDIR_ENTRY`` and ``YPIORD_YDIR_ENTRY``, and the
       same of ``DQRP``: the data a directory read through programmed I/O
       returns. Read 0. Writes are refused.
   * - ``SH_JTAG_CONFIG``
     - ``0x1_1006_0500``
     - Reads 0 (200 MHz). Writes are refused.
   * - the I/O interface registers (``iio_*``, 49 rows of the header: widget
       control, access protection, graphics map, interrupt and error words, PIO
       read entries, CRB words, performance counters)
     - ``0x180_0000`` plus the II offset ``0x40_0000`` and up (global form)
     - Stored cells, reset 0, read back what was written, except the next two
       and these (*inferred*). The widget identity resets to
       ``0x3c12_0049``. The big window entries (``ITTE``) keep only bits 12:8
       and 4:0, their defined fields. The PIO request blocks (``IPRB``)
       drop bits 47:43, the overflow count (seen for bit 43, *inferred* for
       the others).
       The local window reaches the same block at ``0x100_0000`` plus the
       offset.
   * - ``llp_control_status``
     - ``0x1c0_0128``
     - Stored, except bit 13: it reads 1 while an XIO peer is linked to the
       SHub's I/O interface and 0 when none is, whatever was written. The PROM
       reads it as an I/O brick being attached and skips I/O discovery on a
       node that reads 0 (*software expectation*: chips ``devices/shub_ii/README.md``,
       "Skips on a single node"). The other bits of an empty port are
       *unknown*; the model returns them as stored (*approximation*).
   * - ``error_clear``
     - ``0x1c0_01f8``
     - Write-only, accepted and ignored. Reads are refused.
   * - ``bte_length_status``, ``bte_source``, ``bte_destination``,
       ``bte_control``, ``bte_notify``, ``bte_interrupt`` (2 engines, stride
       0x1_0000)
     - ``0x1c1_0000`` + ``0``, ``8``, ``0x10``, ``0x18``, ``0x20``, ``0x28``
     - Stored words except as follows. A length write sets busy. A control
       write of zero-fill (bit 0), with or without notify (bit 4), writes
       zeros over length * 128 bytes at the destination when one has been
       set, then finishes the transfer at once: busy and length clear. A control write of
       ``0x10`` (notify, a plain copy) copies length * 128 bytes from the
       source to the destination, both node-physical addresses in this
       node's RAM, and then clears busy and length. With the notify bit set
       either transfer then writes 0 to the notification address. Any other control value
       is refused. A control read returns the stored value.
   * - ``SH_INT_NODE_ID_CONFIG``, ``ipi_int_enable``, ``local_int_config`` and
       ``SH_LOCAL_INT0_ENABLE`` (6 each, stride 0x100), ``event_overflow``
     - ``0x1_1000_0300``, ``0400``, ``0480``, ``0500``, ``0x1_1001_0080``
     - Stored words, reset 0. They deliver nothing by themselves.
   * - ``ptc_parms``
     - ``0x1_101a_0100``
     - Stored word, reset ``0x7_ffff_ffff`` (*inferred* from the chips
       notes). It delivers nothing by itself.
   * - ``SH_EVENT_OVERFLOW_ALIAS``
     - ``0x1_1001_0088``
     - A write of ones clears bits in ``event_overflow``. A read returns
       ``event_overflow``.
   * - ``SH_CRB_MESSAGE_CONTROL``
     - ``0x1_2000_0000``
     - Stored whole, reset 6. At boot the PROM reads it and ORs in
       ``0x3b03f7`` (shub_id revision above 2) or ``0x3f1``, inside a set and
       restore of bit 24 of ``pi_reg_2001_0100``, which serializes the
       processors' transactions (``SERIALIZE_FSB_EN``). A write of
       ``0x1_0001_0000_0000`` through the local window is refused: that is
       the PROM's fatal-error exit, taken when PAL reported a fault (SAL_A, and
       the processor self-test's failure tail), which one known cause explains (the
       ALAT test, :ref:`altix350`). Through the global window or
       a vector it is stored and the model logs (``-d unimp``) the four
       progress history words, because the die routine and the claim walk
       store it there before parking a node (*software expectation*, chips
       ``devices/shub/prom-reset.md`` at ``b02871fb8314``). The value clears bits
       31:0 and sets the system flush duration and interval to 1; that effect is
       not modelled.
   * - ``crb_nack_limit``, ``crb_timeout_prescale``, ``crb_timeout_skid``
     - ``0x1_2000_0080``, ``0100``, ``0180``
     - Stored words. They reset to 0, 0 and 7 (*inferred* from the 2.4
       header: the PROM reads them first, so a read cannot be refused). The PROM sets
       bits of the skid word outside the header's mask, so every bit is kept.
   * - ``SH_II_INT0`` / ``SH_II_INT1`` (2, stride 0x100)
     - ``0x1_1000_0000``
     - Write-only. The PIC writes its interrupt packet here: ``0x100`` plus the
       vector, at the first target for slice 0 and the second for others. The
       model raises the vector on the processor the pid in bits 19:4 of the
       matching ``ii_int_config`` names, or on processor id 0 (the first
       processor) until the PROM has written that register, which resets to 0
       (an *approximation*: the packet names no processor). It sets event bit
       29 (INT0) or 30 (INT1) (*inferred*, from the bits' names). With slice
       links only a linked processor can be the target. Any other layout is
       refused, and a refused packet sets no bit.
   * - ``ii_int_config``, ``ii_int_enable`` (2 each)
     - ``0x1_1000_0080`` and ``0180``; ``0200`` and ``0280``
     - Stored words, reset 0.
   * - ``SH_SCRATCH2``
     - ``0x1_101d_0100``
     - Stored word. It resets to the board's ``scratch2-reset`` property, the node's
       identity word, and to 0 (unwritten) when the board gives none.
   * - ``SH_JUNK_BUS_LED0`` (4, stride 0x80)
     - ``0x1_1003_0000``
     - Reads 0. Writes are refused.
   * - ``SH_JUNK_BUS_TIME``
     - ``0x1_1002_0000``
     - Write-only: any 64-bit write is accepted and ignored. Reads are refused.
   * - ``pi_reg_2001_0100``
     - ``0x1_2001_0100``
     - Stored word, reset 0.
   * - ``fsb_vga_remap``
     - ``0x1_2001_0180``
     - Stored word, reset 0 (the 2.4 header's INIT, *inferred* from the chips
       notes). The PROM
       reads it, deposits bits 60:49 and writes it back; nothing reads it
       after, so the header's mask is not applied.
   * - ``SH_FSB_SYMMETRIC_AGENT_STATUS``
     - ``0x1_2002_0080``
     - Reads one bit per front-side bus that has a processor: bit 0 for
       slice 0, bit 1 for slice 2 (CPU id ``0x0100``), so ``0x3`` with two
       processors. Writes are refused. The PROM counts a processor only if its
       bit is set; what the register means in hardware is *inferred* from
       that use.
   * - ``cpu_hist`` (4, stride 0x10)
     - ``0x1_5003_1500``
     - Stored word, reset 0.
   * - ``fw_word_1540``, ``cpu_bits``, ``fw_debug_word``
     - ``0x1_5003_1540``, ``1550``, ``1560``
     - Stored words, reset 0.
   * - the XN compare words the PROM zeroes
     - ``0x1_5003_1220``, ``1230``, ``13c0``, ``13e0``, ``15b0``, ``15c0``, ``15a0``, ``1360``, ``1370`` and 39 more listed in the reviewed page (``1270``, ``1110`` to ``1210``, ``1240``, ``1260``, ``1300`` to ``1340``, ``1570`` to ``1600``, ``1610`` to ``1670``, ``13d0``, ``13f0``)
     - Stored words, reset 0.
   * - ``SH_XNNI0_VCSWITCH_FLOW`` / ``SH_XNNI1_VCSWITCH_FLOW`` and ``SH_XNNI0_INJECT_AGE`` / ``SH_XNNI1_INJECT_AGE`` (2 ports, stride 0x200)
     - ``0x1_5003_03a0``, ``0x1_5003_0400``
     - Stored words, reset 0 (*inferred*, the header's INIT). The PROM's
       route set-up reads each and writes it back with a bit XORed or ORed in.
       The header's masks (``0x7_0101_0101`` and ``0xffff``) are not applied
       and the words act on nothing.
   * - ``SH_NI0_LLP_STAT`` / ``SH_NI1_LLP_STAT`` (2 ports, stride 0x2000)
     - ``0x1_5000_0000``
     - Reads 9 while the port has a peer across an up cable and 0 otherwise.
       Read-only.
   * - ``SH_NI0_LLP_ERR`` / ``SH_NI1_LLP_ERR`` (2 ports, stride 0x2000)
     - ``0x1_5000_0048``
     - Reads 0. A write of 0 is accepted and any other value is refused.
   * - ``SH_XNNI0_LINK_0_FLOW`` to ``_3_FLOW`` and the NI1 set (4 words each, stride 16)
     - ``0x1_5000_1040``, ``0x1_5000_3040``
     - Read ``0x1_0000`` while the port is linked and 0 otherwise. Read-only.
   * - ``SH_VEC_DATA``, ``SH_VEC_ROUTE``, ``SH_VEC_RDDATA``
     - ``0x1_1006_6000``, ``0x1_1006_6100``, ``0x1_1007_4000``
     - Stored words, reset 0. The route holds the nibbles after the first, 0
       or ``0xf`` ending it. A reply to a read fills ``SH_VEC_RDDATA``.
   * - ``SH_VEC_PARMS``
     - ``0x1_1006_6080``
     - Stores the written word without bit 62 (start) and bit 63 (busy). A
       write with bit 62 set sends the request at once: address in bits 34:3,
       the NI port in bit 1 (0 for NI0, 1 for NI1) and the type in bit 0 (0
       read, 1 write). Busy always reads 0.
   * - ``SH_VEC_STATUS``
     - ``0x1_1007_4100``
     - Reset 0. A reply sets bit 63, copies bits 45:35 and the address from
       the request and holds the type in bit 0. No reply leaves it 0. A write of 0
       clears it and any other value is refused.
   * - ``SH_LB_ERROR_SUMMARY``
     - ``0x1_1005_0580``
     - Reads 0, in the local window and through the global one, so a node
       reading a peer's sees no error pending (*inferred*: no error is raised
       and the PROM only tests bit 16). A write is refused.
   * - ``llp_reset_en`` (2 ports, stride 0x2000)
     - ``0x1_5000_0010``, ``0x1_5000_2010``
     - One-bit stored words, reset 1 (the header's INIT, *inferred*). The
       PROM's partition fence writes 0 to both on a lone node. A warm reset
       is never delivered, so the word acts on nothing.
   * - PI-to-memory credit adjust
     - ``0x1_2005_0d80``, ``0x1_2006_0980``
     - The first is stored, reset ``0x88c`` (the header's INIT, and *inferred*),
       which is what the PROM writes. The second reads 8 and takes no writes. The PROM tops up
       credits with a block transfer only when bits 5:0 read below 8.
   * - ``pio_write_status`` (2, stride 0x80)
     - ``0x1_2007_0200``
     - Reads ``0x3f00_0000_0000_0000`` (the idle count the kernel waits for)
       plus the error bits: bit 2 write error, bit 0 more than one, and the
       first error's address in bits 49:3. Bit 1 (``DEADLOCK``) always reads
       0, also after a purge store.
   * - ``SH_PIO_WRITE_STATUS_0_ALIAS`` / ``SH_PIO_WRITE_STATUS_1_ALIAS`` (2, stride 0x80)
     - ``0x1_2007_0208``
     - Accepts 7 and ``0x3_ffff_ffff_fffd`` and clears those bits of the
       status, the address included for the second. Other values are refused.
   * - local block hole
     - ``0x1_1005_0608``
     - Write-only, any value. No register is named here; the write raises a
       write error in the status of the issuing processor's slice pair and
       latches the error in ``lb_error_detail_1`` (valid, command ``0xea``),
       ``lb_error_detail_2`` (the address >> 3) and ``pi_error_detail_1``
       (address bits 32:3), as the header's fields say.
   * - ``pi_cam_control``
     - ``0x1_2005_0300``
     - Accepts ``0x8000_0000_0000_0010`` and a lookup, bit 63 with a 7-bit
       entry number (the PROM stores ``0x8000_0000_0000_0020`` to ``..3f``),
       and ignores both. A lookup's effect is *unknown*; that it is one is
       *inferred* from the PROM's use. Other values are refused.
   * - CAM entry words (3, stride 0x80)
     - ``0x1_2006_0100``
     - Read 0, an empty CAM (*inferred*: the PROM repeats a lookup until two
       passes agree, and an all-zero first pass is one pass). A write is
       refused.
   * - ``md_dqlp_dir_privilege_vector``, ``md_dqrp_dir_privilege_vector``,
       ``SH_IPI_ACCESS``
     - ``0x1_0003_0300``, ``0x1_0005_0300``, ``0x1_1006_0480``
     - Stored words, reset 0, 0 and all ones (the header's INIT).
   * - The 421 registers of ``hw/ia64/sgi-shub-cells.c.inc``: tags, credits,
       flow control, compare, debug, trigger, performance, profile, diagnostic
       message, graphics and time stamp words
     - Theirs
     - Stored words. Offset, reset value and implemented bits are those of the
       2.4 header. 174 of them were read on an Altix 350: no bit outside a mask
       was ever set, and 85 words held the reset value (*inferred*); the
       others are credits, counters and status words the hardware or the PROM
       changes. Nothing counts or changes here, an *approximation*. Fourteen
       start something (a reset, a clock stop, a message, an injected error):
       they read their reset value and refuse a write that is not 0.
   * - ``SH_JUNK_BUS_LED0``..``SH_JUNK_BUS_LED3`` (4, stride 0x1_0000)
     - ``0x7_fed0_0000``
     - 16-bit writes are stored. Reads are refused.
   * - ``ipi_int``
     - ``0x1_1000_0380``
     - Write-only. With the send bit set and delivery type 0, it latches the
       vector in bits 59:52 on the processor and sets event bit 28. Type 5
       (INIT) parks the processor and sets no event bit. Other types, reserved
       vectors and a clear send bit are refused.
   * - ``event_occurred`` / ``event_occurred_alias``
     - ``0x1_1001_0000`` / ``0x1_1001_0008``
     - The register reads the pending bits, reset 0. A write to it ORs the
       bits in, as the PROM does to raise an event. A write of ones to the
       alias clears them. The alias is write-only. Bit 20 latches the
       rising edge of the junk-bus 16550's interrupt line. The alias clears it even while the line is high and the bit is not set again (an *approximation*): a Linux 2.6.x interrupt entry re-reads the register after the handlers and sends itself a message if bit 20 is set, so a re-latch would loop until something clears the UART source (*inferred*, from public source; the machine page's estimates table has the evidence). A message is sent only when the bit goes from clear to set, as
       its first rule says. When the line rises with the bit clear and ``SH_LOCAL_INT5_ENABLE``
       has bit 13 set, the message in ``SH_LOCAL_INT5_CONFIG`` is delivered, which
       is vector ``0xe9`` for the PROM's value. SGI's register list names the
       bit ``UART_INT`` and makes it the enable of that interrupt
       (*established*, :src:`cd-ist-3.24 shub_01_mmrs`).
   * - ``SH_PTC_0`` / ``SH_PTC_1`` (2, stride 0x80)
     - ``0x1_101a_0000``, ``0x1_101a_0080``
     - Write-only, 8 bytes. A write to the first stores the parameter word:
       bit 0 the ``ptc.ga`` flag, bits 7:2 the log2 page size, bits 31:8 the
       region id. A write to the second, which must follow a first, takes
       the virtual address and purges that page from the translation cache of
       each processor linked to the node, with the ALAT as well when bit 0
       was set. Bit 63 of either word is not tested. A second word with no
       first is refused and the pair then needs a new first word. See Purge
       stores under Ratings.

Every other offset is refused.

Ratings
-------

- The offsets, the PIO idle value, the PI CAM value, the alias clear value and
  the register widths are *software expectation*: the kernel's definitions,
  or what the PROM's code uses, read in the stock image.
- Purge stores. The register offsets and the field positions (bit 0, bits
  7:2, bits 31:8 of the first word; the address in the second) are *software
  expectation*, except that bit 0 as the ``ptc.ga`` flag is *inferred*
  (``target-ia64.rst`` says the same). They come from Linux's
  ``sn2_global_tlb_purge`` and ``shub_mmr.h`` as chips
  ``devices/shub/README.md`` reads them. Linux sends them to the
  target's NASID through its global window, which here the remote region and
  ``sgi_shub_global_rw()`` carry to the target SHub. That the pair purges
  every processor of the node it reaches is *inferred*: Linux never checks.
  That the second store does the work, and that a store to the node's own
  window does the same, are *inferred* too (Linux uses ``ptc.ga`` for its own
  node). The width of the region id field is an *approximation*: 24 bits, the
  width of a region id. Linux sets start bit 63 in both words (*software expectation*, chips
  ``devices/shub/README.md``, ``7e7f3d68caf9``). What the bit does, in the first word (the header
  calls it start) or in the second for regions 4 to 7, is *unknown*, and the model ignores it, so a region 0 to 3
  address with bit 63 set is purged on its own region id. The region bits of
  the address never select the page, because the processor model matches on
  the region id. A processor not linked to the target SHub keeps its
  translation. Bit 1 of the PIO write status is ``DEADLOCK`` and writing 7 to the alias
  clears it (*software expectation*: Linux's header and ``ptc_deadlock.S``, chips
  ``devices/shub/README.md``, ``7e7f3d68caf9``); what causes one is *unknown*, and the model never sets it. The purge reaches
  the processor through ``ia64_cpu_purge_tc()``, which queues the work
  (:ref:`ia64-device-tlb-purge`), so it lands when the processor next runs
  queued work, not when the store completes (*approximation*, see Purge under
  Model limits).
- The election pair is stored as one word. A write to ``SH_SCRATCH1_ALIAS`` is
  visible at ``SH_SCRATCH1`` only if that reads 0, so the first writer wins.
  Both read the same value on hardware (*inferred*). What a write to the
  alias does there is *unknown*; the first-writer
  latch is an *approximation* that lets exactly one processor win the PROM's
  election. It would be settled by a read of the register after two
  processors have written the alias.
- The slice-present word (``SH_FSB_SYMMETRIC_AGENT_STATUS``) has an active bit
  for each front-side bus with a processor, in bits 1:0, and a ready bit 2.
  An Altix 350 with both buses in use reads 7 (*inferred*). Ready with one
  active bit, and all bits 0 without a processor, are *inferred*.
- The part number ``0x4363`` is *inferred*. The locks are a *software
  expectation*: the PROM requires both to proceed. A part number outside the four its method tables know leaves a null
  method table, and the PROM calls through low memory with translation off.
  The model has no other part number to offer. Whether the hardware locks behave this way is *unknown*.
- The block transfer copy moves its data and finishes inside the control
  write (*approximation*: the hardware's timing is *unknown*). With the notify bit set
  the engine ends by writing the final status word to the notification
  address, a *software expectation* from Linux's ``bte_copy``
  (``arch/ia64/sn/kernel/bte.c``) and ``devices/shub_ii/README.md`` in the chips
  repository (``7e7f3d68caf9``). The word written is 0, no length, busy or error, which is
  *inferred* for what the chip stores: Linux waits for anything but its busy
  marker (every bit except 21), then tests only bit 16 (*software expectation*, from that code), and
  the PROM wants not all ones and bit 16 clear.
  A failed transfer reaches the kernel through the CRB interrupt, which then
  writes bit 16 itself; that is not modelled. Without the notify bit nothing is
  written. The zero fill
  writes zeros to the destination, and the second window form of the
  engines at ``0x141_0000`` is not decoded (*unknown* whether it is the same
  block).
- The credit count of 8 at ``0x1_2006_0980``,
  ``SH_PI_PI2MD_REQUEST_VC_STATUS`` (``OUTPUT_CRD_STAT`` in bits 5:0), is what an
  Altix 350 reads at the EFI shell (*inferred*), and the PROM needs 8 to skip its
  top-up. Its reset value and how the ``0x88c`` write to
  ``SH_PI_MD2PI_REQUEST_VC_CONFIG`` (``0x1_2005_0d80``) changes it are
  *unknown* (*approximation*).
- That a write to the local block address ``0x1_1005_0608`` raises a
  PIO write error is *inferred*: the PROM's self-test polls for bit 0 or bit 2
  after it and spins forever without one. SGI's register list has nothing at
  that address, 8 bytes past ``SH_LB_FIRST_ERROR``, which has no alias, so the
  PROM probably picks it because nothing is there. The latched address and detail
  words follow the header's fields (*software expectation* for the layout, from the public header; *inferred*
  for the command code ``0xea``, which the PROM tests as a software
  expectation). The PROM then runs its error clear lists, whose writes land in
  stored cells. The error summary and first-error registers are not set
  because no source maps this error to their bits (*unknown*: an Altix 350 at
  the EFI shell reads 0 in them, after the PROM's clears). Bit 0 on a
  second error follows the header's field text. The alias clear is
  write-one-to-clear (*inferred*).
- The second ``SH_PIO_WRITE_STATUS_0_ALIAS`` / ``SH_PIO_WRITE_STATUS_1_ALIAS`` instance, ``rtc_ctl`` bits other than
  the period field, and the meaning of bits in ``cpu_bits`` are *inferred*.
- The tick period formula, 10 ns times bits 13:4 plus one of the control word,
  is a *software expectation* from the PROM code (the code only computes the
  number), and so is the PROM writing 4, which gives 50 ns (20 MHz, as a RHEL
  5.11 boot prints). That the 10 ns unit is a 100 MHz source is *inferred*
  (chips ``software/firmware/snprom/smp-and-timers.md``, ``7e7f3d68caf9``).
- The 48 XN compare words in the table are stored words with reset 0
  (*inferred*: the SN2 2.4 header gives 64-bit masks and an initial value of
  0 for the words checked, and the page that lists them is reviewed). The
  PROM writes 0 to them in register lists, mostly through the global
  window. The three flag words ``15a0``, ``1360`` and ``1370`` it reads back
  and ORs a mask into, and ``1580`` is a counter it reads and increments,
  so all keep what is stored. The PROM runs this once, on the node's own
  chip. No remote-node path was found, and a call through a computed table
  is not excluded.
- The memory set-up writes the directory vectors of both memory ports: the
  four presence words at ``0x1_0003_0100`` and ``0x1_0005_0100`` (``0110``
  to ``0130``), the local vectors 1 to 7 at ``0200`` and the privilege
  vectors 1 to 7 at ``0300`` (step 0x10), and the four present-SHub words at
  ``0x1_1006_0600``, ``0680``, ``0700`` and ``0780``. Each is a stored cell
  that resets to 0 and reads back what was written (*approximation*: the
  PROM only writes them, the offsets come from a trace of the node set-up
  that has no review on record, and the reset values are *unknown*).
- The PROM also read-modify-writes four link-buffer words, ``lb_liq_ctl``
  (``0x1_1004_0000``, which it reads, ORs ``0x40000`` into and writes back 63
  times, never testing the value), the request and reply credit counts at
  ``0x1_1004_0100`` and ``0x1_1004_0180``, and ``0x1_1004_0300``. Each is a
  stored cell, in the same table as the words below. Bit 18 of ``lb_liq_ctl``,
  the credit force the PROM sets, is a pulse and reads 0 (*inferred*). The two credit counts
  reset to ``0x1f`` and the others to 0 (*approximation*: the reset values
  are *inferred* from the 2.4 header, and the page that lists them is not
  yet reviewed). The PROM then writes the CPU and I/O permission words
  (``0x1_1006_0000``, ``0100``, ``0180``, ``0380`` and ``0400``) from a
  table in memory. They are stored cells. ``0000``, ``0180`` and ``0400``
  reset to all ones and ``0100`` and ``0380`` to 0, from the 2.4 header
  (*inferred*). The mask rule and the fields are *unknown*.
- The PROM's node set-up writes 100 error, mask and alias words outside the XN
  block: the event, error summary, overflow, first-error, time-stamp, detail
  and mask words of the processor, memory, network, crossbar and local-block
  units, listed in ``devices/shub/registers.md`` in the chips repository. Each is a stored 64-bit cell that reads back what was written
  (*approximation*), but for the rules in the next item, and resets to 0,
  except the three processor interface
  error masks (``pi_afi_error_mask``, ``pi_crbp_error_mask`` and
  ``pi_error_mask``), whose valid bits all reset set as the header's initial
  value says (*inferred*, ``devices/shub/registers.md`` in the chips repository; the other masks' initial
  values are *unknown*).
  The PROM only writes them, with 0, masks or all valid bits. What the masks
  mask is not modelled, and the offsets come from the ``devices/shub/prom-reset.md`` in the chips repository. The event alias words keep their own rows. Other widths are
  refused.
- Among those words, 23 are the alias of an error, overflow or summary
  register 8 bytes below. A one written to an alias clears its bit, and the
  register and its alias read the same. The two first-error words at
  ``0x1_2006_0080`` and ``0x1_2006_0480``, which have no alias, clear the same
  way. The model raises no error in any of them, so all read 0. On hardware
  every alias whose register held still read the same as it, and all of these
  words read 0 where the PROM had written ones (*inferred*); that a one clears,
  and not any write, is *inferred*. A write to one of the registers
  themselves is refused, its effect being *unknown*.
- Some words keep only part of a write (*inferred*, with the field layout of
  SGI's register list): the arm bit of the directory and data error captures
  (bit 38 at ``0x1_0003_3000``, ``3020``, ``3800`` and ``3820``, bit 62 at
  ``3040`` and ``3840``, the same in ``0x1_0005_xxxx``, and bit 32 at
  ``0x1_0004_a000`` and ``0x1_0006_a000``) reads 0, and
  ``pi_crbp_error_mask`` has 21 bits.
- The PROM reads the two network interface port status words at ``0x1_5000_0000``
  and ``0x1_5000_2000`` and counts a port as down unless the low nibble is 9
  (*software expectation*, ``devices/shub/memory-init.md`` in the chips repository).
  A linked port reads exactly 9 (*inferred*). A port with no cable reads 3, so
  the PROM skips neighbour discovery on it. On hardware such a port moves
  among 1 to 6 and was read as 3 most often (*inferred*); holding it at 3 is
  an *approximation*.
- The PROM's neighbour probe reads each port's error word at ``+0x48`` and
  wants bit 27 clear and the two counters constant, and reads the four flow
  words at ``0x1_5000_1040 + 16 * i`` until bits 22:16 are non-zero
  (*software expectation*, ``software/firmware/snprom/numalink-neighbours.md``
  in the chips repository, revision 792d8f5). The error word of a linked port
  reads 0, and that of a port with no cable ``0x0a00_0000``: ``POWER_NOT_OK`` in
  bit 27 and ``RCV_LINK_RESET`` in 25 (*inferred*, on every open port of an
  Altix 350, some with ``0xff00`` in the check-byte error count below them). The
  PROM writes the word back without ``POWER_NOT_OK``, waits, and takes the port
  as unpowered if the bit has returned (*software expectation*). A write of any
  value is accepted and changes nothing (*approximation*: a real linked port
  counts errors here, and a write probably sets the counts).
  The flow words hold credit counts for one virtual channel each: a cap in
  bits 30:24, a dynamic count in 22:16 and a test count in 14:8. A linked port
  reads ``0x1817_1800`` and a port with no cable ``0x1800`` (*inferred*). On
  hardware a linked port's counts move with traffic (``0x1717_1800`` and
  ``0x1818_1800`` were also read) and here they do not (*approximation*).
  The flow words refuse writes.
- Before the memory test the PROM sets up each network port's link: it
  read-modify-writes the link configuration (``0x1_5000_0020`` plus
  ``0x2000`` per port, reset ``0x7fc6_ffd00``) and three flow-control words
  (``0x1_5003_03c0``, ``03d0`` and ``03f0``, ``0x200`` apart per port), reads
  the channel mode (``0x18``), and writes the link reset (``0x08``) and test
  control (``0x28``) while the port reads down. All are stored cells except the
  link reset, whose two bits are pulses and read 0 (*inferred*). The channel
  mode resets to 5 and the test control to ``0xa0_0000_0a5f_ffff``, which
  hardware reads on every port, up or down (*inferred*); there the test
  control's bit 61, a captured packet, is also set at times. With the channel
  mode at 5 the PROM does not write the test control (in a model run). The reset pulse does not change the status
  word, so the port stays down. The
  offsets and accesses are a *software expectation* from the reviewed
  ``devices/shub/prom-reset.md`` in the chips repository. The reset value comes from the 2.4 header
  (*inferred*). Link training and the flow-control fields are *unknown* and
  not modelled.
- The NASID-change step walks 21 interrupt CONFIG and ENABLE pairs and, for
  each whose ENABLE is nonzero, rewrites the CONFIG processor field. The
  processor error and advisory pairs and the profile pair (``0x1_1000_0a80``
  to ``0x1_1000_1300``) are stored cells that reset to 0, so the walk skips
  them. The other pairs already have rows. The offsets are a *software
  expectation* from the PROM's own pair table, read in the listing. The
  reset values come from the 2.4 header for two of the registers and are
  *inferred* for the rest. The page that lists them has no review on record.
- The PROM's routing walk writes the network, memory, I/O interface and
  processor routing tables for the node (``0x1_5002_0000`` to
  ``0x1_5002_4480``: 128 local and 16 global words per table, a per-port copy
  of the network pair, and an override word for each) and
  read-modify-writes two flow words per port (``0x1_5003_03a0`` and
  ``0400``, ``0x200`` apart). All 729 words are stored 64-bit cells. The
  I/O interface's local and global tables keep only the valid bit and bits
  5:0, so the ``0xf0f`` the PROM writes reads back as ``0xf`` (*inferred*). The
  others keep every bit, including the direction bits above the header's 6-bit
  mask. They reset to 0, except the five override words, which reset to the
  header's values (``0x8000_0000_0000_0000``, and ``0x8000_0000_0000_2000``
  for the memory and processor tables; *inferred*, as ``devices/shub/registers.md`` grades header
  initial values). No route is used because both ports are down, so the
  contents do nothing. The offsets and the access order are a *software
  expectation* from ``devices/shub/prom-reset.md`` in the chips repository (the topology walk). The values
  the PROM writes for a lone node (local entry 0 with the valid bit, then
  ``0xf`` in the network words and ``0xf0f`` in the others) are not checked
  (*approximation*).
- ``SH_IPI_ACCESS``, the privilege vectors, ``SH_SCRATCH2``, ``pi_reg_2001_0100``,
  the PROM's firmware words and the memory controller words are stored and
  read back as plain registers.
  SGI's register list gives their layouts; their write behavior and reset
  values are *unknown*.
- Every register the PROM reads before it writes and tolerates any value from
  (``pi_reg_2001_0100``, ``cpu_hist``, ``cpu_bits``, ``SH_SCRATCH2``, the
  election word, ``fw_word_1540``, ``fw_debug_word``, the bank, timing and
  refresh words, ``SH_PIO_RQ_CRD_CTL``) resets to 0. That is an
  *approximation*: the hardware's reset value is *unknown*, and the PROM
  accepts any. Registers it never reads before writing are refused on a read before
  the first write instead.
- ``shub_id`` resetting to NASID 0 is an *approximation*. Revision 3 is what an
  Altix 350 reads (*inferred*). The
  PROM accepts any NASID and either revision constant, and 0 is the default
  a single node gets. Revision 3 selects the PROM's newer constants.
- That a read of a lock status takes the lock is *inferred*: the header only
  names the registers (one bit wide, reset 0), the PROM polls the status for 0
  and releases by writing 0, and two processors could not share a lock any
  other way. Whether the status read sets bits beyond bit 0 is *unknown*.
- The I/O interface registers the PROM sets up are stored and read back, and
  ``llp_control_status`` bit 13 follows the XIO peer (see the table). The peer
  is recorded when the machine joins the link, which is construction, not guest
  state, so a reset keeps it and a migration rebuilds it. All of that is an
  *approximation*: the PROM tolerates any other value, and no source gives
  the cells' reset values or side effects. The local-window form of the II
  block is *inferred* to be the same registers.
- The junk bus decodes 64 KiB per device, from the LED stride of 0x1_0000
  (*inferred*). The board may map one device, a 16550, at slot 4
  (``0x7fed4_0000``) in both windows with ``sgi_shub_map_junk_bus``. Every
  other junk bus offset, including offsets past the mapped device's own
  registers, is refused. The device's behaviour is the board's to qualify.
- The PROM flash is 8 MiB at ``0x7ff800000`` in both windows
  (``sgi_shub_add_prom_flash``). It is an AMD-command-set flash on 16-bit
  words: reset ``0xf0``, autoselect, CFI query, program, sector erase, 128
  sectors of 64 KiB. That the PROM drives such a flash there, with those
  command sequences and a CFI query it checks (``QRY``, command set 2, size
  at least 8 MiB), is a *software expectation* from the ``software/firmware/snprom/images.md`` in the chips repository, as is the PROM-log header layout. The firmware image at flash offset
  ``0x200000`` is *inferred*: the image's pointer to itself and the 8 MiB
  extent agree, and nothing reads it through the flash window. The
  manufacturer and device ID words (``0x0001``, ``0x227e``) are *inferred*:
  the PROM keeps them and never compares them. Contents start erased
  (``0xff``) with the firmware image given with ``-bios`` copied to the top
  6 MiB, and are migrated. The machine maps the top 6 MiB at ``0xffa00000`` as the
  CPU's reset window, a read view of the array bytes, so a program or erase
  here shows there. The
  kernel's read of the firmware table pointer at ``0x6_ffff_ffe0`` is
  answered from the same flash: both windows also answer at
  ``0x6_ff80_0000`` to ``0x6_ffff_ffff``, with the same contents for reads. A
  write to the alias is refused. That is *inferred*: a 2.6.5 kernel (``lookup_fit`` in
  ``prominfo_proc.c``) reads the pointer at the end of the PROM space, keeps its
  low 36 bits, adds ``0x7_0000_0000`` and reads the table there, and the two
  addresses differ only in bit 32, so the decode is *inferred* to ignore it. How
  many of bits 35:32 it ignores and what a write to the alias does are
  *unknown*. Later kernels get the table through a SAL call, so only a
  2.6.5-era kernel reads this. Stores take 16 bits and reads 16 or aligned 64
  bits. Anything else is refused.
- Small windows other than 1 forward to a widget the board maps into the
  device (``sgi_shub_widget_window``). A widget register is one 64-bit
  little-endian value, so a narrow access at ``+0`` is the low bits. The
  adapter hands narrow accesses to big-endian models at the mirrored offset
  with the value unchanged. That ``+0`` is bits 31:0 is a *software expectation* (the
  PROM's part and status tests depend on it) and that PIO data is not swapped
  is a *software expectation* from what the PROM's tests depend on
  (``devices/shub_ii/README.md`` in the chips repository). The ``+4`` half is *inferred*: no code reads an ``8n+4`` widget word.
  The PIC's PCI configuration windows (offsets ``0x2_0000`` to ``0x2_9000``
  of each 8 MiB head), its device windows (``0x20_0000`` and up) and its PCI
  memory aliases (``0x4000_0000`` and up) are the exception: they are byte
  addressed, so the ID dword is at ``+0``, a narrow access reaches the model
  at ``o ^ (4 - N)`` only, and an 8-byte access moves as two little-endian
  dwords. The configuration rule is a *software expectation* (the PROM's
  accessors apply no swap there). For the PCI memory aliases the lane rule
  comes from the sibling XBridge's memory swap bit, which is PIC control bit
  22 (*inferred*): with it clear, a processor access of any width sees a
  little-endian device's registers at the same PCI address, which is what
  the model does. Setting the bit would reverse the bytes within the access
  width; the PIC does not accept the bit yet, so the byte-stream case is
  *unknown*. The PIC register words keep the rule above.
- The seven big windows, 512 MiB each at ``0x2000_0000 * n`` of the global
  window (node offset bits 31:29 = n), go through entry n of the translation
  table at ``ii + 0x400160`` (stored words, reset 0): widget in bits 11:8,
  bit 12 the I/O space flag (not modelled; a window with it set is refused), and
  bits 4:0 the Crosstalk address above the window's 29 offset bits. The
  PROM maps its PIC's PCI memory alias with ``0xf02`` (widget 15, Crosstalk
  address ``0x4000_0000``, head 0). The decode and the table are
  a *software expectation*, from the PROM's use.
  An access no widget answers is refused.
- A PIC bus master's request to memory arrives at the packet face with bit 47
  clear. The NASID in bits 46:36 must be the node's and the offset in bits
  35:0 reaches its RAM as the cacheable view, so a read returns the bytes and
  a write stores them, one to eight bytes at a time (*inferred*: no SHub
  specification gives the II's address decode). A request from a widget whose
  bit in ``IIO_IIWA`` is clear is refused, because what the
  requester sees from a refused request is *unknown*. ``IIO_IIDEM``,
  the request buffers and the completion order are not modelled; every
  inbound write is treated as coherent and completes before the next packet.
- The device implements the XIO port interface, so a PIC can link to it. Interrupt
  packets go to the node's own ``SH_II_INT0`` / ``SH_II_INT1`` registers and must be
  8 bytes wide; other widths are refused. The packet address carries the target node in bits 46:36, two
  bits below the processor's ``nasid << 38`` form, and bit 47 for a register
  write. Both are *inferred* from the Linux code that builds the address,
  not from a hardware description. A packet for another node's NASID leaves
  as a store to that node's ``SH_II_INT0`` or ``SH_II_INT1`` through the
  remote path, and the target SHub delivers it to its own processor and
  latches the event bit (*approximation*: no source describes the route a
  packet takes, and a node nobody holds, or a down cable, refuses it). A write
  to the interrupt register with bit 8 clear (a
  clear packet) is also refused: the layout of that half is *unknown*.
  A packet that targets memory is a PIC bus master's request. It reaches node
  RAM through the ``dma-memory`` link, at the cacheable address of the node
  its address names, when the widget's inbound access bit is set, and is
  refused otherwise; the crosstalk address translation has no reviewed
  source. Another node's request needs that node's memory to be reachable
  through ``dma-memory``; if it is not, the request is refused.
- The PIC behind window 15 is the shared PIC model. Its head registers that
  model does not implement (offsets such as ``+0x4000`` and ``+0x100000``)
  read 0 and accept writes, logging the access under the mirrored offset. The
  SHub window does not refuse them (*approximation*).
- The PIC interrupt packet's layout (``0x100`` plus the vector) is *inferred*
  from the register layout, and that the write sets event bit 29 or 30 is
  *inferred* from the bits' names, so the write latches it. Each slice's
  target reaches the processor the matching ``ii_int_config`` pid names: an
  *approximation*.
- ``SH_CRB_MESSAGE_CONTROL`` resets to 6 (*software expectation*: the 2.4 header's
  init value, reviewed). In SGI's register list (*established*) its fields are
  the coherence and speculation enables and the message colour (4:0), five
  attribute-mismatch checks (9:5), a bogus-write suppression bit (10), the
  invalidate-acknowledge consolidation (11), a snoop error enable (12), a
  revision (15:13), eight scratch bits (23:16), the system flush interval
  (47:32) and its duration (63:48). The 2.4 header names the last two
  differently and lists 21:16 as reserved. The boot OR ``0x3b03f7`` sets some of
  the scratch bits, so the model stores the whole word and applies no write
  mask. What clearing the
  enables does in hardware is *inferred*, since no source states it. The
  quiesce store is refused through the local window only, because accepting
  it there would hide a PAL fault behind a silent spin (*software
  expectation*: the two fatal tails store through the local window, and
  ``0xffa9fc70`` through the global window or a vector; chips
  ``devices/shub/prom-reset.md`` at ``b02871fb8314``). The window is the whole
  discriminator in the model, an *approximation*: a die or claim store from
  the local window of the same node would be refused too, and
  ``SH_SCRATCH1`` bit 41 does not separate the cases (the same page), so the
  model does not test it.
- ``SH_JUNK_BUS_LED0`` reading 0 is an *approximation*: the PROM accepts any
  value and turns its low byte into a progress code.
- ``SH_JUNK_BUS_TIME``, ``md_reg_0003_0400`` and ``md_reg_0005_0400`` accept
  and ignore any write. That is an *approximation*: their effects and roles
  are *unknown*, and the PROM never reads them.
- The counter runs while ``rtc_ctl`` bit 0 is set (the header's
  ``ENABLE_COUNTER``) in own-clock mode, source 1 in bits 33:32. With any
  other source the node is a slave. A slave that can reach an own-clock SHub
  over the NUMAlink cables reads that master's count at every instant, at the
  master's period, and holds while the master is disabled. That is an
  *approximation* on *software expectation*: the master's board walk puts the
  other nodes in slave mode (source 0 or 2), writes one value to every
  counter, starts the master and wants each to read higher after 5 us, and a
  node that fails is disabled (*inferred*). A write to a slave's counter is
  not kept while a master is reachable, and a slave whose master disappears
  resumes from its own last write to its counter or its control register,
  whichever is later, and counts on from there at its own period. A slave
  with no reachable master counts on the virtual clock without its enable bit
  (*unknown*: the hardware's behaviour; the earlier model's rule, kept for a
  lone node). What would settle it is a pair of ``SH_RTC`` reads on both
  nodes of a real 3300, or a PROM trace on one. Two behaviours here have no
  test: a slave's comparators are not re-armed when its master turns slave,
  and the re-arm of a master's slaves in the migration ``post_load``. No
  migration test exists for this device; one that saves and loads a master
  and slave pair with a slave comparator pending would exercise the second.
  The earlier model let each slave count from its own
  write, and the master only from its enable. On the 3300 the PROM wrote the
  slave's count about 293 us before enabling the master with the same count,
  so node 1 led node 0 by 3104 to 6861 counts in four runs (in a model run) and
  ProPack 4 SP3 hung at ``Setting up the CMOS clock`` in 2 of 4 runs
  (in a model run). That the hang follows from the skew is *inferred*: a clock
  step on a CPU of one node and a tick on the other would give the kernel's
  time interpolator a negative interval. Whether the slaves' hardware clock
  is exactly the master's is *unknown*. The slaves' real rate and what the
  source select does beyond that are *unknown*. Other bits change nothing
  (*inferred*).
- The vector engine registers and the request layout (start bit 62, busy bit
  63, address 34:3, NI port bit 1, type bit 0, the reply's valid bit 63 and
  the echoed ID and address) are a *software expectation*, read in the stock
  image (``devices/router_nl4/node-access.md`` in the chips repository,
  revision 792d8f5). The first route nibble picks the port (the PROM stores it
  minus one in the NI port field) and each later nibble names the exit port
  at the next hop, 1 for NI0 and 2 for NI1 (*inferred*). That a 0 or ``0xf``
  nibble ends a route is *inferred* from the PROM's ``0xf`` in nibble 8. A
  request finishes inside the start write (*approximation*: the hardware's
  latency is *unknown*). A request that nothing answers, a down cable or a
  refused register leaves the status clear, so the PROM's poll times out;
  what hardware returns for a refused register is *unknown*.
- A SHub forwards a request that has nibbles left out of the port the next
  nibble names, so a route can cross a peer and return to its issuer, which
  answers its own identification word (*inferred*: the PROM's crawl depends
  on it, ``software/firmware/snprom/numalink-neighbours.md``). That bit 56 of the word is the arrival
  port is *inferred*; that the field exists is a *software expectation*.
- A request that ends at a SHub reads or writes the identification word
  (read-only), ``SH_SCRATCH1``, ``SH_SCRATCH2``, ``shub_id``, ``fw_word_1540``,
  ``cpu_bits``, the tree-barrier words, the two network port link
  blocks, the five routing tables and the flow and age words at ``0x1_5003_03a0``
  to ``0x1_5003_0620`` as the local registers behave (*software expectation*:
  the registers a claimed neighbour must answer). Other registers are
  refused, and the refusal is logged (``-d unimp``). The tree-barrier words
  are ``0x1_5003_13f0`` and ``0x1_5003_13d0``, the slots a node writes in its
  peer or parent by vector request, ``0x1_5003_1570``, the slot its peer
  writes in it, and ``0x1_5003_1580``, the counter the PROM polls. The roles
  are read from who writes and who polls; the fact seen in a model run is a vector write
  of 1 then 0. ``13f0`` and ``1570`` are a *software expectation* (the stock
  PROM's tree barrier writes them into the peer in a two-module ring boot
  trace); ``13d0`` is *inferred* (the SHub reset notes,
  ``devices/shub/prom-reset.md`` in the chips repository, list it as a
  tree-barrier word; no traced boot touched it). They are plain storage: the
  model has no barrier logic and the PROM implements the barrier by polling.
  With them listed, 20 two-module ring boots (a fast no-debug build with no
  diagnostic patches, run with ``-d unimp,guest_errors``, the stock SHub 1
  PROM image, ``-smp 4 -m 4G``, host load 68 to 139, no unpatched control,
  on a branch that carries the multi-module ring commit) reached ``Shell>``
  on node 0 in 58 to 70 s, median 62 s, and node 0's last console line
  was ``Shell>`` in every boot, with no PAL fault, no halt and no
  tree-barrier timeout. Node 1's last console line was the end of local I/O
  discovery in all 20, with no router-not-replying or global-barrier-wait
  line in the three node-1 consoles kept raw (boots 1 to 3; the other 17
  rest on the driver's last-line fields). The full ``-d unimp`` logs of the
  20 boots were not kept, so absence of a refusal is shown only for the
  17-line stderr tail of boot 1. Five earlier boots on an older composition
  agreed; their consoles were not kept. This is evidence for that tip, not
  acceptance of the final stack. Node 1's console ends after local I/O
  discovery because, in the SHub 1 PROM image (chips ``676e4e3fa073``,
  ``software/firmware/snprom/smp-and-timers.md``) every processor but one
  boot processor machine-wide parks in a slave loop and only the partition
  master gets the EFI console, a *software expectation* for the code with
  the machine-wide scope *inferred*. What a non-master node prints is
  *unknown*. The failed board-information read in the local I/O discovery
  line is non-fatal in that image (*software expectation*,
  ``software/firmware/snprom/l1-requests.md``), and its peer wait is bounded
  at 300 s with a non-fatal timeout
  (``software/firmware/snprom/numalink-neighbours.md``). These facts are
  from the SHub 1 image: how two SHub 2 nodes behave is *unknown*.
- The CRB message control word at ``0x1_2000_0000``, which a local-window
  store of the quiesce value turns into an exit, only stores the value from the
  global window or a vector (*approximation*: what that value does to a node
  or a neighbour is *unknown*).
- Every 4096th read of ``SH_RTC`` logs (``-d unimp``) its value, the period
  field of ``SH_GC_SRC_CTRL`` and whether the last two reads of
  ``fw_word_1540`` both saw bit 6 set, the PROM's lock spin. It changes
  nothing: it marks reads the PROM could mistime, for a later check.
- The identification word at ``0x1_0000_0000`` takes its revision from
  ``shub_id``. That is an *approximation*:
  no source ties the two, and the PROM stores both separately.
- After a NASID write the global window sits only at the new NASID. The PROM
  writes the ID through the old window, which works, but any later access
  formed from a stale NASID is refused. Decoding both is an alternative the
  review noted, not needed on a single node.
- The local window answers for the node; the PROM also writes the ID through
  the node's own global window, which the device follows.
- NASID targets. That an odd NASID names a TIO and an even one a SHub, and
  that the PROM reaches a TIO's corelet windows with bit 35 clear at
  ``NASID << 38 | n << 28``, are each a *software expectation* from a reading of
  the stock image (chips ``devices/tio/prom-access-shub1.md`` at
  ``66230170``, unreviewed). That a TIO hangs off a SHub's NUMAlink port and
  is found by walking the cables is *inferred*: nothing attaches a TIO over
  XIO, and the Prism design takes the cable. That hardware routes a
  bit-35-clear access by the NASID alone, and what it does with one to a
  SHub's NASID, are *unknown*; the model refuses the latter to keep the
  access visible. Refusing an even NASID held by a non-SHub and an odd one
  held by a SHub is an *approximation*. Delivering a vector by pid picks the
  processor as the IPI does and is an *approximation* for the same reason.
  Not modelled: no TIO device exists yet, only a test fixture implements the
  interface; the vector-route access path to a target, forwarding through a
  target's second port, and a target's own routing tables.

Model limits
------------

- **Unsupported accesses.** An access the model does not implement is logged
  with its offset, direction, width and value (``-d unimp``) and fails:
  ``MEMTX_DECODE_ERROR`` where no register is modelled and ``MEMTX_ERROR``
  where the register is but the value or effect is not. Nothing is stored and
  a read returns no made-up value. A processor access that fails is a
  checkstop of the CPU, and ``-action panic`` decides what the VM does (see
  the machine page). This is instrumentation, not a
  claim about the chip's error response.
- **Interrupts.** The comparator at ``SH_RTC0_INT_CONFIG`` is the firmware's: it
  sets event bit 23, the others 24 to 26. Delivery follows what the PROM
  and kernel code do, which is *software expectation*: an IPI message or a comparator reaching its
  compare value raises the configured vector and sets its event bit. The
  rest is an *approximation*. A message goes to the processor whose id
  equals its pid, and is refused if none does; with one processor every
  pid names it. With slice links the message goes to the linked processor
  of the slice in pid bits 10:7 (*approximation*: whether the hardware also
  compares the pid's NASID bits is *unknown*, and the model ignores them);
  no linked processor on that slice refuses it. Event bits other than
  the comparators' (23 to 26), the IPI's (28), the UART's (20) and the PIC
  interrupts' (29 and 30) are set only by a write, so the error bits stay 0.
  The IPI enable register and
  the local interrupt destinations are stored but not acted on, because
  how an enable bit maps to an event bit is *unknown*. An IPI to another
  node is a store to its ``SH_IPI_INT`` through the remote path, and the
  target SHub delivers it to its own processor (*approximation*, as for the
  PIC packet above). A comparator fires
  only while the counter is enabled (*inferred*: the counter stands still
  otherwise) and when the counter reaches its value, at once if it already
  has when it is programmed (a later write of the counter, or a state
  load, does not fire it again), which is
  the reading that satisfies every site the review read; whether
  hardware fires on a passed compare is *unknown*. A compare so far ahead
  it would take years (the driver's all-ones) never fires. The IPI is not
  gated on the IPI enable register, because nothing settles whether it
  gates (*unknown*). Type 5 (INIT) is a *software expectation* as the encoding, and a
  delivery that parks the target and sends no reply is *software expectation*
  (the stock PROM sends it before a reset and reads nothing back); what the
  chip does besides is *unknown*, and the park itself is the processor
  model's *approximation*. PMI and NMI are refused, because the processor
  model exports only the vector latch. Type 5 reaches the CPU through
  ``shub_deliver``; the other callers' use of type 5 is not exercised.
- **Purge.** A purge store completes quietly: it takes no time, the issuer's
  write status reads idle with ``DEADLOCK`` clear afterwards, and so Linux's
  retry through ``ptc_deadlock.S`` never runs (*approximation*: no deadlock
  is modelled, and what the chip does on one is *unknown*). A SHub with no
  processor linked, or with ``no-cpus``, purges nothing and logs it under
  ``-d unimp``: the unlinked every-processor rule that routes interrupts does
  not apply, because a purge reaching a processor of another node would hide
  a missing link. The guest's own ``ptc.g`` and ``ptc.ga`` instructions are
  the processor model's: the code sends them to every other processor in the
  machine, which ``docs/system/target-ia64.rst`` does not yet describe, and a
  purge store reaches only the target SHub's linked processors.
- **PIO write status.** PIO writes complete synchronously in QEMU, so the
  pending count always reads idle. This is an *approximation*, sound for a
  model without posted writes and wrong for one that adds them. A purge
  store reads as complete too, though the target processor drops the
  translation only when it next runs queued work, so a kernel that waits on
  the status can go on while a processor still uses the old mapping (see
  Purge; a stale access was not produced).
- **Real-time clock.** The counter's value at reset is *unknown*, and the
  model starts it at 0. The PROM zeroes it before reading, so the start value
  is not observable by the firmware.
- **Processors.** One or two processors are supported, in slices 0 and 2. The
  slice-present word's active bits follow the slice links when set and the CPU
  ids otherwise; the PIO write-error latch follows the CPU ids, or the issuing
  slice when the store came from another SHub; the
  lock and election behavior are modelled for the processors present.
- **Memory test.** Every engine operation completes at once and passes. No
  DRAM is modelled, so a compare cannot fail, and no operation writes memory.
  RAM starts zeroed, which is what the PROM's zero fills want. The processor
  reaches bank 0 through the cacheable alias at ``0x30_0000_0000`` for NASID 0
  only.
- **Block transfers.** A zero fill writes zeros over the destination and a
  plain copy moves its data; both write 0 to the notification address when the notify bit is set.
  A copy address carries its node's NASID in bits 48:38 and reaches that
  node's memory through ``dma-memory`` (*inferred*: no source describes the
  SHub's DMA path); an address in no reachable node's memory is refused.
  The accesses come from ``devices/shub_ii/README.md`` in the chips repository. A control
  read returns the stored value and a length write of 0 leaves the engine
  idle. The header gives no reset values, so the reset of 0 is *inferred*.
- **Not modelled.** Directory contents, the network
  interface beyond the ports above (no routing tables are applied, no
  registers of a peer outside the list above), the I/O interface, memory sizing through the L1 controller,
  SHub 2.

Hardware comparison
-------------------

The values rated *inferred* above on the strength of a read come from reads of
an Altix 350 that its owner has not published (one
C-brick, two processors, a NUMAlink 4 router on NI0 and nothing on NI1) over
its L2 with SGI's own diagnostic tools. It sat at the EFI shell on PROM 4.56
with no operating system started. The model was run to the same point on the
same PROM and the same registers were read. SGI's register list from those
tools gave the field layouts.

The ranges given for the link status and flow words, and the constant channel
mode and test control, come from about a hundred further dumps made with the same tools, most of
them under Linux.

The comparison covers one machine at one moment. Memory configuration, vector contents
and leftover I/O state differ between any two machines and were not taken as
evidence. Of the 739 SHub registers compared, the model refused 419 before
these changes, and most are still refused. The I/O interface reported itself
at Crosstalk widget ``0xb`` where the model uses ``0xa``; whether the PROM or
the hardware picks it is *unknown*, so the model was left as it was.

Migration
---------

The device state is saved with a ``VMStateDescription``: the stored ID, the
clock base and the stored register words with their written flags, the
pending event bits, the UART line level, the blind cells, the comparator and
LED values. Restore moves the global window to the saved NASID.
Migration is supported between identical builds only.

Tests
-----

``tests/qtest/sgi-shub-test.c`` runs on the ``x-shub1-test`` fixture machine
and covers the junk-bus UART and its event bit, the comparator gate, the PROM
flash, the XN and blind cells, the error aliases, the bits a register does not
keep, the identity words, two processors, the slice links, the NASID
notifier, block transfers and inbound DMA into another node's memory, event
bits 29 and 30, and, with a peer SHub on a cable, the link status, the vector
engine, the chip word, a route that loops back and the remote region: a window
that follows the peer's NASID and is refused for none or two holders and with
the cable down, the dropped scrub store, the write error at the issuer, and a
PIC interrupt and an IPI reaching the peer's processor. A fixture target at
an odd NASID on a cable from a NUMAlink port is reached by a global-window
access and by a bit-35-clear widget-space access, each with the offset the
target should see. An even NASID reaches only a SHub (a target at an even
NASID and a SHub at an odd one are refused, as is a bit-35-clear access to a
SHub), the cable down refuses the target, a new NASID on the target moves the
answer, and a delivered vector reaches only the processor its pid names.
Purge stores are
tested with a guest: a probe on a processor maps a page with ``itc.d``, stores
through it and loads an ALAT entry, the test then stores a purge pair through
the target's global window, and the probe stores again and checks the ALAT. A
pair from node 0 drops the peer's translation (and a 128 KiB size covers the
page), another page, another region id or node 0's own window leave it, bit 0
empties the ALAT, a store to the node's own global or local window purges its
processor, a SHub with no linked processor purges nothing and says so, the
issuer's write status reads idle with ``DEADLOCK`` clear, a pair over a down
cable is refused as a write error and purges nothing, and a second word with no
first is refused. The probe proves the page, size and region id decode and the
ALAT bit for one 4 KiB page. It does not prove the 24-bit width of the region
id, that a purge reaches both processors of a node (a node has one linked
processor in these tests), the order of words from two issuers, or anything
the hardware does on bit 63 or on a deadlock. The state-load
notification is untested: the IA-64
processor cannot migrate yet. The rest of the register
behaviour is covered through the ``altix350`` machine by
``tests/qtest/sgi-altix350-test.c``: reset, storage, widths, the ID fields and
the global window following the NASID, the election and lock, the clock
sequence the PROM issues, the PIO write-error latch, block transfers, PIC DMA
and the refusals.

.. _shub-open-rows:

Open rows
---------

Each row is a statement this page rates *approximation* or *unknown*, with
where its evidence stands: "cited" names a source (chips paths are from the
root of the chips repository, at ``7e7f3d68caf9``), "reached" says a recorded boot
takes the path, and a row with no source says what would settle it.
Manufacturer-only fields no supported guest reads stay deferred until one
does.

.. list-table::
   :header-rows: 1
   :widths: 28 12 60

   * - Row
     - Rating
     - Disposition
   * - Odd/even NASID pairing other than the expected one is refused and
       logged
     - *approximation*
     - No source for silicon's response. Not shown to be reached by a
       recorded boot. A guest or PROM that writes a mismatched pair
       would settle it.
   * - Hardware response to the PROM's scrub store to an unassigned NASID
     - *unknown*
     - The store is made only with a network port up; on a lone node the PROM
       does not make it, and all 29 recorded single-module consoles
       print "no NI ports are up" (chips
       ``devices/shub/prom-reset.md``, section "The memory scrub
       ``0xffae3160`` on a lone node"). Not shown to be reached by a
       recorded boot. No source gives the hardware's response.
   * - Accepting that scrub store
     - *approximation*
     - Same path as the row above, so not shown to be reached by a recorded
       boot. The model accepts and drops the store; no source says
       what silicon does with it.
   * - NASID map (no routing tables, no coherence)
     - *approximation*
     - The model has no routing tables and no coherence, by design; the limit
       is on the page. The two-module boots read remote registers
       through the map.
   * - Vector by pid ignores the pid's NASID bits
     - *approximation*
     - No source. Not shown to be reached by a recorded boot.
   * - MMRBIST op 80 result registers read 0
     - *approximation*
     - Reached on every single-node boot: the PROM issues operation 80 16384
       times and reads the result register ``0x1_0003_2800``,
       discarding the field, so any value passes (chips
       ``devices/shub/memory-init.md``, section "Operation 80").
       Nothing tests the value. What the hardware returns is unknown.
   * - Other bits of an empty llp port
     - *unknown*
     - Cited: chips ``devices/shub_ii/README.md`` (check B3 tests ILCSR bit
       13 only, a software expectation; the other bits are not read). Reached:
       the PROM reads it and skips I/O when bit 13 is clear.
   * - Model returns other llp bits as stored
     - *approximation*
     - Cited: chips ``devices/shub_ii/README.md``, same check. The PROM reads
       bit 13 only, so the other bits are the model's choice.
   * - INT0/INT1 packet names no processor
     - *approximation*
     - No source. Not shown to be reached by a recorded boot.
   * - Effect of the write of 0x88c to the PI-to-memory credit register
     - *unknown*
     - Cited: chips ``devices/shub_ii/README.md`` section D: the PROM writes
       ``0x88c`` to ``SH_PI_MD2PI_REQUEST_VC_CONFIG`` when its
       block-transfer credit step runs (the section is marked
       conditional); ``0x88c`` is the 2.4 header's INIT value, and
       that it matches the credit count the PROM waits for is
       inferred. The effect of the write is unknown.
   * - Effect of a PI CAM lookup
     - *unknown*
     - Cited: chips ``devices/shub/registers.md`` (``pi_cam_control`` is
       write-only with no known reset; the three CAM read-data
       registers are header-inferred, read by the PROM after the
       control write). No source gives the lookup's effect.
   * - Event bit 20 re-latch after alias clear while line high
     - *approximation*
     - Cited: Linux 2.6.x interrupt entry; chips
       ``devices/shub/interrupts.md`` notes that no PROM code reads
       bit 20. Every kernel that reaches login runs with the rule;
       latch versus level is unknown.
   * - Region id field width
     - *approximation*
     - Cited: Linux ``sn2_global_tlb_purge``, ``shub_mmr.h`` and chips
       ``devices/shub/README.md`` (the purge register and its SHub 1
       and SHub 2 differences). Not shown to be reached by a recorded
       boot.
   * - Effect of start bit 63 in purge words
     - *unknown*
     - Cited: chips ``devices/shub/README.md`` (SHub 1 purge takes the region
       id and the address in the data). Not shown to be reached by a
       recorded boot.
   * - Cause of PIO DEADLOCK
     - *unknown*
     - The model never sets DEADLOCK. chips ``devices/shub/registers.md``
       records ``pio_write_status`` bit ``write_deadlock`` by name and
       offset only; no source gives the cause.
   * - Timing of purge (queued until CPU runs work)
     - *approximation*
     - Cited as the purge rows above. Not shown to be reached by a recorded
       boot.
   * - How the two election registers relate in hardware
     - *unknown*
     - Reached by the PROM election. chips ``devices/shub/registers.md``
       lists ``SH_SCRATCH1`` and ``fw_word_1540`` (zeroed by the
       election) as the PROM uses them; nothing says how the two
       relate in hardware.
   * - First-writer latch lets one CPU win
     - *approximation*
     - Reached by the PROM election. No source for a hardware latch; the rule
       is the model's.
   * - Hardware behaviour for a part number outside the four known
     - *unknown*
     - Boots use ``0x4363``, the part number the model offers; the PROM names
       three more, ``0x3017``, ``0x239`` and ``0x4422``, and any other
       value ends in a call through a null table (chips
       ``devices/shub/registers.md``, ``part_number``, a software expectation).
       What silicon does with another value is unknown.
   * - Block copy completes inside the control write
     - *approximation*
     - Cited: Linux ``bte_copy`` and chips ``devices/shub_ii/README.md``
       (notify write, a software expectation). Not shown to be reached by a
       recorded boot.
   * - Second window form of block engines at 0x141_0000
     - *unknown*
     - Cited: Linux ``bte_copy`` and chips ``devices/shub_ii/README.md`` (big
       and small windows). Not shown to be reached by a recorded boot.
   * - Credit count 8 at 0x1_2006_0980 and effect of 0x88c write
     - *approximation*
     - Cited: chips ``devices/shub_ii/README.md`` section D (the PROM reads
       ``SH_PI_PI2MD_REQUEST_VC_STATUS`` and takes bits 5:0; the match
       with ``0x88c`` is inferred). The model returns 8; the effect of
       the write is unknown.
   * - Error summary and first-error not set by write to local block hole
     - *unknown*
     - Cited: chips ``devices/shub/registers.md`` (the local block hole: the
       PROM stores 0 to an unmapped offset on purpose to force a PIO
       write error, inferred; the error mechanism is not documented).
       Reached by the PROM; the hardware's error state is unknown.
   * - Directory vector and presence cells read back what was written
     - *approximation*
     - Cited: chips ``devices/shub/registers.md`` (the PROM writes the bit
       mask of present nodes into the directory presence vector
       words). No source for the cells' read behaviour.
   * - Link-buffer credit counts reset 0x1f, others 0
     - *approximation*
     - Cited: chips ``devices/shub/registers.md`` (``lb_max_rep_credit_cnt``
       and ``lb_max_req_credit_cnt`` INIT ``0x1f`` from the 2.4
       header, inferred; ``lb_liq_ctl`` written by the PROM).
   * - Mask rule and fields of CPU/I/O permission words
     - *unknown*
     - Cited: chips ``devices/shub/registers.md`` (``cpu_perm``,
       ``ext_io_perm`` and ``ext_ioi_access``: the PROM writes them,
       and what a cleared bit blocks is in no source read). Reached by
       the PROM's node set-up.
   * - 100 error, mask and alias words read back what was written
     - *approximation*
     - Cited: chips ``devices/shub/registers.md`` (``pi_error_mask`` and
       ``pi_crbp_error_mask`` as the PROM writes them through its list
       writer). Reached by the PROM's node set-up.
   * - Initial values of the other masks
     - *unknown*
     - Cited: chips ``devices/shub/registers.md`` (resets are the 2.4
       header's INIT values, inferred; no source states a power-on
       default). The PROM only writes these masks.
   * - Write-one-to-clear and mask effects
     - *unknown*
     - Cited: chips ``devices/shub/registers.md`` and chips
       ``devices/shub/prom-reset.md`` (offsets the PROM writes). The
       write-one-to-clear and mask effects have no source.
   * - Empty network port reads 0 (other bits)
     - *approximation*
     - Cited: chips ``devices/shub/prom-reset.md`` (section "The NI port
       set-up before memory discovery": the probe reads
       ``SH_NI0_LLP_STAT`` and a low nibble other than 9 means the
       link is not up). Reached on a lone node. What other bits read
       is unknown.
   * - Linked network port reads exactly 9
     - *approximation*
     - Cited: chips ``devices/shub/prom-reset.md`` (the probe's low nibble 9
       test, a software expectation). Reached only with a cable; the
       two-module boots read it.
   * - Error word accepts a write of 0 (write effect)
     - *approximation*
     - Cited: chips ``software/firmware/snprom/numalink-neighbours.md`` (node
       set-up writes 0 to ``LLP_ERR`` on both ports). The write effect
       has no source.
   * - Flow word 0x1_0000 on a linked port
     - *approximation*
     - The value ``0x10000`` is the model's stand-in choice (chips
       ``software/firmware/snprom/numalink-neighbours.md``, table of
       the PROM's per-port checks), not a hardware fact. Linked ports
       only.
   * - Link training and flow-control fields
     - *unknown*
     - Cited: chips ``devices/shub/prom-reset.md`` and the 2.4 header. The
       PROM sets up each port link before the memory test; no source
       gives the field effect.
   * - Values the PROM writes for a lone node are not checked
     - *approximation*
     - Cited: chips ``devices/shub/prom-reset.md`` (what the PROM writes for
       a lone node with both ports down; the walk reads back only the
       vector registers). Reached on every boot.
   * - Layouts, write behaviour, reset of misc registers
     - *unknown*
     - Cited: chips ``devices/shub/registers.md`` (each register graded;
       resets are the 2.4 header's INIT, inferred, with no power-on
       source). Reached: the PROM writes and reads them.
   * - Reset 0 for registers PROM reads before writing
     - *approximation*
     - Cited: chips ``devices/shub/registers.md`` (resets inferred from the
       header; no source states a power-on default). Reached.
   * - shub_id reset NASID 0, revision 3
     - *approximation*
     - Cited: chips ``devices/shub/registers.md`` (``shub_id`` reset
       ``0x10300000000000``, inferred) and chips
       ``devices/shub/README.md`` (SAL 5.04 names revision 3 "SHub
       1.2"). The 3 is evidenced for the 330 (inferred, see that
       page); no source gives the revision of a 350's chip, so it
       stays an approximation here.
   * - Lock status read: bits above bit 0
     - *unknown*
     - Cited: chips ``devices/shub/registers.md`` (``lb_lock_status``, reset
       unknown, graded inferred). Reached: the PROM polls the lock;
       only bit 0 is used.
   * - I/O interface cells: reset values and side effects
     - *approximation*
     - Cited: chips ``devices/shub_ii/registers.md`` (the register table).
       Reached: the PROM sets up the I/O interface. Resets are
       header-inferred.
   * - Flash decode of bits 35:32; effect of alias write
     - *unknown*
     - Cited: the 2.6.5 kernel ``lookup_fit`` in ``prominfo_proc.c``. Reached
       only by 2.6.5-era kernels, not by the RHEL 5.11 guest.
   * - Byte-stream case under PIC memory swap bit
     - *unknown*
     - Cited: chips ``devices/shub_ii/README.md`` (other points). Not shown
       to be reached by a recorded boot.
   * - What a requester sees from a refused request
     - *unknown*
     - No source. Not shown to be reached by a recorded boot.
   * - Route a remote interrupt packet takes
     - *approximation*
     - Cited: Linux address build. Not shown to be reached by a recorded
       boot. Single-module boots send no remote packets.
   * - Layout of clear packet (bit 8 clear)
     - *unknown*
     - Cited: Linux address build. Not shown to be reached by a recorded
       boot.
   * - PIC head registers outside the model
     - *approximation*
     - No source. Not shown to be reached by a recorded boot.
   * - PIC interrupt reaches CPU named by ii_int_config pid
     - *approximation*
     - No source beyond the kernel's use. Not shown to be reached by a
       recorded boot. Every kernel that reaches login takes PIC
       interrupts this way.
   * - SH_JUNK_BUS_LED0 reads 0
     - *approximation*
     - Cited: chips ``devices/shub/registers.md`` (``junk_bus_led`` is
       write-only, reset unknown). The PROM writes it as a progress
       code, so a read is not reached.
   * - TIME and md_reg_0003/0005_0400 writes ignored
     - *approximation*
     - Cited: chips ``devices/shub/registers.md`` (``md_reg_0003_0000``,
       ``md_reg_0003_0200`` and ``md_reg_0005_0400`` are written by
       the PROM, a software expectation at its sites). The ignored writes are the
       model's rule.
   * - Slave counter follows master count
     - *approximation*
     - No source. Multi-node only; the two-module boots run it.
   * - Slave with no reachable master
     - *unknown*
     - No source. Multi-node only. Not shown to be reached by a recorded
       boot.
   * - Slave hardware clock equals master's
     - *unknown*
     - No source. Multi-node only.
   * - Slave real rate and source select
     - *unknown*
     - No source. Multi-node only.
   * - Vector request finishes inside the start write
     - *approximation*
     - Cited: chips ``devices/router_nl4/node-access.md``. Not shown to be
       reached by a recorded boot.
   * - What hardware returns for a refused register
     - *unknown*
     - Cited: chips ``devices/router_nl4/node-access.md``. Not shown to be
       reached by a recorded boot.
   * - What a non-master node prints
     - *unknown*
     - Cited: chips ``software/firmware/snprom/smp-and-timers.md``. In a model
       run of the two-module boot, node 1 prints it.
   * - How two SHub 2 nodes behave
     - *unknown*
     - No machine here boots SHub 2 from this page. The Altix 4700 boot would
       settle it.
   * - Neighbour's quiesce effect
     - *approximation*
     - No source. Not shown to be reached by a recorded boot.
   * - Identification word revision taken from shub_id
     - *approximation*
     - Follows the ``shub_id`` row; see chips ``devices/shub/README.md``. Not
       shown to be reached by a recorded boot.
   * - Bit-35-clear access to a SHub's NASID
     - *unknown*
     - Cited: chips ``devices/tio/prom-access-shub1.md``. Not shown to be
       reached by a recorded boot. No TIO device exists.
   * - Mismatched NASID pairing refused (even held by non-SHub, odd by SHub)
     - *approximation*
     - Cited: chips ``devices/tio/prom-access-shub1.md``. No TIO device
       exists yet.
   * - Vector by pid picks processor as IPI does
     - *approximation*
     - Cited: chips ``devices/tio/prom-access-shub1.md``. Not shown to be
       reached by a recorded boot.
   * - IPI message goes to processor whose id equals pid
     - *approximation*
     - Cited: chips ``devices/shub/interrupts.md`` (section "Processor id and
       message layout the PROM uses", a software expectation from the PROM's
       sites: the ``pid`` field is bits 31:16 of the target's
       ``cr.lid``). Linux sends IPIs on SN2 and the two-CPU boots
       reach login with it.
   * - Slice route for vector or interrupt (NASID bits compared?)
     - *approximation*
     - No source. Not shown to be reached by a recorded boot.
   * - How an enable bit maps to an event bit
     - *unknown*
     - No source. Not shown to be reached by a recorded boot.
   * - IPI to another node delivered by target SHub
     - *approximation*
     - No source. Multi-node only.
   * - Comparator fires on a passed compare
     - *unknown*
     - Cited: chips ``devices/shub/interrupts.md`` (section on the RTC
       comparators the PROM programs; the PROM only reads RTC1 to
       RTC3). The passed-compare case is not shown to be reached.
   * - IPI gated by IPI enable register
     - *unknown*
     - No source. Not shown to be reached by a recorded boot.
   * - Chip effect of an INIT beyond parking
     - *unknown*
     - The PROM sends INIT (type 5) to the other processors before its
       system-reset and power-down calls (chips
       ``devices/shub/interrupts.md``, table of interrupt uses). No
       source gives a chip effect beyond the processor's.
   * - Park of the target processor
     - *approximation*
     - Same INIT path as the row above. The model parks the target; no source
       describes the hardware park.
   * - Deadlock on purge (none modelled)
     - *approximation*
     - The model never sets DEADLOCK; see the PIO deadlock row.
   * - PIO pending count always idle
     - *approximation*
     - Cited: chips ``devices/shub/registers.md`` (``pio_write_status``: the
       kernel spins until the pending count shows idle, and treats all
       ones as idle). Whether a real count is ever non-idle has no
       source.
   * - Real-time clock value at reset
     - *unknown*
     - Cited: chips ``devices/shub/prom-reset.md`` (access A23: the PROM
       writes 0 to the real-time clock before reading, so the clock
       restarts from zero, inferred). The value at reset is unknown.
