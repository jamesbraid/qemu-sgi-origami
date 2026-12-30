.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-shub2:

SHub 2: node controller
=======================

The ``sgi-shub2`` device is the node controller of the second chip generation
of the Itanium 2 NUMAlink machines, the one in the Altix 4700 and Altix 450
(the 4700's compute blades are SHub 2 based, *established*). The Altix 4700
machine (:ref:`altix4700`) and the ``x-shub2-test`` test fixture use it. It
models the rows that identify the chip and the node, the registers the firmware
uses up to the EFI shell, the four words of its link to the L1 controller, the
board's flash, the block transfer engines, the interprocessor interrupt and
the hard reset.
Every other register the chip has is storage. An offset with no register is
refused and logged, never answered. It is a separate device from the SHub 1
(:ref:`sgi-shub`): the two share no registers, no reset values and no ratings.

Facts are rated *established*, *observed*, *software expectation*,
*inferred*, *approximation* or *unknown*, as in the SGI pages of the manual.
No SHub 2 reference manual is held and no read of a real chip exists, so no
SHub 2 register has an established reset value. Every value a row returns is
what the firmware or Linux needs, a *software expectation*, or the model's
own choice, an *approximation*.

Sources
-------

- The SHub 2 address map and identification register page (chips
  ``devices/shub/shub2.md`` at ``314cb1ac``, sections 1 and 2, independently
  reviewed). It reads the stock PROM image.
- SGI's register list for the chip, as its ``sscope`` tool carries it
  (``shub2_01_mmrs`` on :src:`cd-ist-3.24 shub2_01_mmrs`, the file
  ``stand/sysco/lib/sscope/shub2_01_mmrs.pm`` in the ``sscope`` RPM of the
  tarball): names, one-line
  notes and fields, with no access types and no reset values.
- The SHub 1 behaviour it is compared with, rated *inferred*, rests on the
  unpublished Altix 350 reads cited on :doc:`shub`.
- The SHub 2 model rows page (chips ``devices/shub/shub2-model-rows.md`` at
  ``2ae41273``, review pending), for the rows the first-stage firmware reads
  before its first console message.
- The SHub 2 PROM's path from the memory test to the jump into EFI (chips
  ``devices/shub/shub2-to-shell.md`` at ``43d1fe04``, review pending), for
  the interrupt configuration pairs and the per-port words, and the
  initial-write tables of ``devices/shub/shub2.md`` at ``43d1fe04`` (review
  pending), for the registers the firmware only writes and for the L1 link
  words.
- Linux v5.3 ``arch/ia64/include/asm/sn/addrs.h``, for the local and global
  window offsets ``SH2_LOCAL_MMR_OFFSET`` (``0x2_0000_0000``) and
  ``SH2_GLOBAL_MMR_OFFSET`` (``0x3_0000_0000``), and ``shub_mmr.h`` for the
  names ``SH2_RTC``, ``SH2_RTC1_INT_CONFIG``, ``SH2_RTC1_INT_ENABLE``,
  ``SH2_EVENT_OCCURRED_ALIAS``, ``SH2_IPI_ACCESS0`` to ``3`` and
  ``SH2_REAL_JUNK_BUS_LED0`` to ``3``. A register without a Linux name below
  has a description and an offset only.

- SGI's register list for the chip, above, which names every register, its
  offset and its fields. The offsets and the names below that begin ``SH2_`` and
  are not in Linux come from it. Its reset column is zero throughout, so it
  settles no reset value.

Address map
-----------

Each of the two sysbus regions is 4 GiB and holds the same rows at the same
offset. The offsets below are offsets in a window.

``SGI_SHUB2_LOCAL_MMR_BASE`` (``0x2_0000_0000``)
    The local window, MMIO 0. Whoever builds the node maps it at this
    constant; the device does not place it. The address is *software
    expectation* (Linux's ``SH2_LOCAL_MMR_OFFSET``).

``SGI_SHUB2_GLOBAL_MMR_BASE | NASID << (40 - address-mode)`` (base ``0x3_0000_0000``)
    The global window of this node, MMIO 1. The device moves it when the
    node identification word's NASID changes and on reset. The form is a
    *software expectation* (Linux's ``SH2_GLOBAL_MMR_OFFSET`` and the firmware's
    address arithmetic). That bit 33 selects the register space and bit 32
    the use of the NASID field is *inferred*.

The device derives the shift from ``address-mode`` as ``40 - address-mode``
(*software expectation*, the firmware's reading); the board sets the one
property. SGI's register list describes the word as following the
``ADDRESS_MODE`` JTAG data register (*established*,
:src:`cd-ist-3.24 shub2_01_mmrs`), so the system controller sets
it and it depends on the configuration, not on the chip. Which value a system
gets is *unknown*, so the default of 0 (shift 40, ten NASID bits) is an
*approximation*.

Board connections
-----------------

``address-mode``
    Property, 0 to 4, default 0. What the address-mode word reads, and the
    NASID shift of the global window (40 minus this). A larger value is an
    error at realize.

``slice0-cpu``, ``slice1-cpu``
    Links to the processor on slice 0 and slice 1. Slice presence reads from
    them alone, and reads 0 with none linked. Slice i is the numbering the
    firmware tests (*inferred*).

``dma-memory``
    Link to the memory the block transfer engines reach. Without it every
    transfer ends with the error bit.

``chardev``
    Chardev property, unset by default: the L1 link. The four link words
    send to it and receive from it. With none set the device has no L1 (see
    the L1 link rows below). The ``x-shub2-test`` fixture takes the id of a
    ``-chardev`` in its own ``l1-chardev`` property.

``sgi_shub2_flash()`` returns the flash array: the board puts the PROM image in
its last 12 MiB and maps those at the reset window.

``sgi_shub2_nasid()`` returns the NASID now in the node identification word.
``sgi_shub2_add_nasid_notifier()`` adds a notifier that runs with the device
as data after every write to the node identification word that the model
accepts, and on reset.

Register map
------------

Every row is 64 bits wide and little endian, except the progress ports and the
two byte registers in front of the flash.
Offsets are window offsets. The rows follow chips ``devices/shub/shub2.md`` at
the commit under Sources.

Identity rows
~~~~~~~~~~~~~

.. list-table::
   :header-rows: 1
   :widths: 14 30 36 20

   * - Offset
     - What it is
     - Model behavior
     - Rating
   * - ``0x2011_0000``
     - Address-mode word, V in bits 2:0
     - Reads ``address-mode``. Writes are refused.
     - *approximation* (V is unknown); the read is a *software expectation*
   * - ``0x2011_0010``
     - Processor-type word; the first stage compares the whole word with
       zero to choose which two bits of a PAL value become the slice bits
     - Reads 0. Writes are refused.
     - *approximation*; like the address mode, a copy of a JTAG data register,
       here of one bit (*established*)
   * - ``0x0``
     - Chip identification word: part number in bits 27:12, revision in
       31:28
     - Reads ``0x254000``: part ``0x254``, revision 0, every other bit 0.
       Writes are refused.
     - the part is a *software expectation* (the firmware's method-table walk
       accepts ``0x254`` first); that ``0x254`` is the SHub 2 part is
       *inferred*; the revision and the other bits are an *approximation*
   * - ``0x1006_0f00``
     - Node identification word: NASID in bits 45:32,
       sharing fields in 47:46 and 53:48, sharing-domain size in bit 54,
       range check in bit 55, revision in 31:28
     - Reset 0. Bits 55:32 take a write; a write that changes any
       other bit is refused and changes nothing. An accepted write moves the
       global window to the NASID in the word and runs the notifiers.
     - the fields the firmware reads and writes are a *software expectation*,
       and so is the write of bit 54, which one branch of the node set-up
       method makes (:re:`chips devices/shub/shub2.md#the-node-set-up-method-and-the-crb-timeout-skid-0xff4a9aa0-progress-0x12
       @a0754035dc21; software expectation; software`);
       the reset value is an *approximation*, as for the SHub 1's NASID 0.
       SGI's register list also puts a part number in 27:12, a manufacturer in
       11:1, a 1 in bit 0, the arrival port in 56 and the system type in 58
       (*established*). A SHub 1 and a TIO read theirs there, so a real SHub 2
       probably does not read 0 (*inferred*)
   * - ``0x2002_0010``
     - Slice presence (M2b)
     - Bit k reads 1 for each linked ``slice<k>-cpu``, k = 0 and 1, and bit 2
       with either; it does not change. Writes are refused. Bit 2 is the
       CPUs-ready bit, which a SHub 1's word has there (*inferred* on an Altix
       350).
     - *approximation*; the meaning is *inferred* from the firmware's use

The sharing fields and the range check are stored and read back. The model
does nothing with them. The revision field of the node identification word is
read-only and reads 0.

Local rows
~~~~~~~~~~

A *plain* row is 64-bit storage that reads 0 from reset and returns what was
written. Its reset value is an *approximation* wherever it is listed so: no
SHub 2 reset value is established. A *named* row is the same storage, for a
register the model gives no behaviour; a read of one before its first write
also logs that the 0 is not a known value.

.. list-table::
   :header-rows: 1
   :widths: 14 30 36 20

   * - Offset
     - What it is
     - Model behavior
     - Rating
   * - ``0x1006_0700``
     - RTC clock control: enable bit 0, count field 13:4, source field from
       bit 32
     - Plain. Setting the enable bit starts ``SH2_RTC``; the count field sets
       its rate. With source 1, internal, the node counts for itself; any
       other source makes it a slave, which reads the count of the reachable
       source-1 SHub 2 of lowest NASID, and its own if there is none.
     - the writes are a *software expectation*; the field names are
       *established* (SGI's register file for the chip gives 0 external, 1
       internal, 2 "SHub2"); what a slave reads and reset 0 are an
       *approximation*
   * - ``0x101c_0000`` (``SH2_RTC``)
     - Real-time counter
     - Reads the held count, 0 from reset, while the enable bit is clear.
       While it is set the count advances on ``QEMU_CLOCK_VIRTUAL`` by one
       tick every ``10 * (count field + 1)`` ns, so the PROM's control value
       ``0x1_0000_0041`` (count 4) gives 20 ticks a microsecond and 1 ms
       reads 20000. A write sets the count. A write to the clock control
       does not move the count.
     - the rate the PROM assumes is a *software expectation*; the hardware
       rate, the counter width and the value held while stopped are an
       *approximation*
   * - ``0x101d_0080``, ``0x101d_0088``
     - Election word and its write alias
     - One word, reset 0. A write to ``0x080`` sets it. A write to ``0x088``
       sets it only while it reads 0, so the first writer wins. A read of
       ``0x088`` is refused.
     - the firmware's use is a *software expectation*; the first-writer rule
       is an *approximation*, as in the SHub 1 model
   * - ``0x101d_0100``
     - L1 link mailbox word
     - Plain.
     - storage a *software expectation*; reset 0 an *approximation*
   * - ``0x101d_0280``, ``0x101d_0300``, ``0x101d_0380``
     - Three firmware words: claim bits, slice and barrier word, second word
     - Plain.
     - storage a *software expectation*; reset 0 an *approximation*
   * - ``0x101d_0180``, ``0x101d_0188``
     - Second firmware lock: release side and take side
       (``devices/shub/shub2.md`` section 3)
     - A read of the take side returns the old value and sets it to 1. The
       release side takes a write of 0; any other value, a read, or a write
       to the take side is refused. Reset 0.
     - *approximation*, as the SHub 1 model's lock words: the chips page
       says a plain register reading 0 satisfies the firmware, and read to
       take on hardware is *unknown*
   * - ``0x101d_0200``, ``0x101d_0208``
     - Node lock: release side and take side
     - As the lock above, and independent of it.
     - *approximation*
   * - ``0x2001_0008`` (``SH2_FSB_POWER_ON_CONFIG``)
     - Front-side-bus power-on configuration, read by the node set-up method
       for the processor clock in bits 63:60
     - Reads 0, which the firmware takes as 200 MHz. Writes are refused.
     - the read a *software expectation* (:re:`chips devices/shub/shub2.md#the-node-set-up-method-and-the-crb-timeout-skid-0xff4a9aa0-progress-0x12
       @a0754035dc21; software expectation; software`); the value 0 an
       *approximation*, since the reset value is *unknown*
   * - ``0x5002_0000``, ``0x5002_2000``, ``0x5002_4000``, ``0x5002_6000``,
       ``0x5002_8000``, each 513 words (256 local entries, 256 global entries
       from ``+0x800`` and the override word at ``+0x1000``)
     - Routing tables of the interrupt, processor, two network and memory
       units, written after the nodes are numbered
       (``devices/shub/shub2-ni-routing-tables.md``)
     - Plain, reading 0 until written; no routing happens.
     - the storage a *software expectation* (:re:`chips devices/shub/shub2-ni-routing-tables.md#5-what-the-model-must-do
       @a0754035dc21; software expectation; software`); the page says 0
       satisfies the firmware and the reset value is *unknown*, so 0 is an
       *approximation*
   * - ``0x5003_0520``, ``0x5003_0720``, ``0x1006_8300``
     - Words the table writer reads, modifies and writes back: two network
       port words and ``SH2_MCAST_MASK``
     - Plain.
     - the accesses a *software expectation*; reset 0 an *approximation*
   * - ``0x1006_8200`` (``SH2_MCAST_INV_CONFIG``)
     - Multicast invalidate configuration, written 0 by the table writer
     - Named.
     - the write a *software expectation*; stored only, an *approximation*
   * - ``0x101d_0c00``
     - Firmware's address-table row pointer
     - Plain, all 64 bits.
     - *software expectation*
   * - ``0xf000_0000`` + ``0x1_0000`` * n, n = 0 to 3
       (``SH2_REAL_JUNK_BUS_LED0`` to ``3``)
     - Progress code port; port n is ``cr.lid`` bits 24:23 of the writer
     - A 16-bit store is accepted and logged as ``sgi-shub2: progress at
       0x... value 0x...``. Other widths and every read are refused.
     - *software expectation*
   * - ``0x1003_0000`` + ``0x80`` * n, n = 0 to 3
     - Per-slice copy of the progress code, which the firmware reads only to
       keep the code across a lock wait (``devices/shub/shub2.md`` section 3,
       progress write)
     - Reads 0. Writes are refused.
     - *approximation* (nothing branches on it)
   * - ``0x1002_0000``, ``0x1_00d8``, ``0x1006_0c00`` + ``0x80`` * n, n = 0 to 3
       (``SH2_IPI_ACCESS0`` to ``3``)
     - Junk-bus timing, PIO request credit depth, IPI access words
     - Named.
     - accepted writes a *software expectation*
   * - ``0x2011_0008`` (``SH2_FIRMWARE_REMAP``)
     - Remap enable (bit 60) and offset (32:24), written when the firmware
       shadows its image (``devices/shub/shub2-to-shell.md`` section 3)
     - Named; no remap happens.
     - the write a *software expectation*; the meaning
       *established* (SGI's list: it redirects requests to the node's 16 MB
       firmware region); stored only, an *approximation*
   * - ``0x3_1000``, ``0x5_1000``
     - ``SH2_MD_DQLP_MMR_PIOWD_DIR_ENTRY`` and its ``DQRP`` twin, the directory
       entry to write: access in 57:55, priority in 54:52, entry B in 51:26 and
       A in 25:0. ``6 << 55``, access 6, is written before the
       copy of the SAL (``devices/shub/shub2-to-shell.md`` section 3)
     - Named.
     - the write a *software expectation*; the fields *established*; stored
       only, an *approximation*
   * - ``0x1000_0400``
     - ``SH2_IPI_INT_ENABLE``, set to 1 at the start of the second stage and in
       the PMI set-up (``devices/shub/shub2-to-shell.md`` section 4)
     - Named.
     - the write a *software expectation*; bit 0 enables the IPI interrupt
       (*established*); stored only, an *approximation*
   * - ``0x1006_4380``, ``0x1006_4400``
     - ``SH2_OB_LA_START_ADDRESS`` and ``SH2_OB_LA_END_ADDRESS``, where in memory
       the on-board logic analyzer stores its data (bits 37:7), which the node
       set-up method writes (``devices/shub/shub2.md``, section 3)
     - Named.
     - the writes a *software expectation*; the meaning *established*; stored
       only, an *approximation*
   * - 27 pairs from ``0x1000_0480`` to ``0x1000_1a00``, listed below
       (``SH2_RTC1_INT_CONFIG`` and ``SH2_RTC1_INT_ENABLE`` are the pair at
       ``0x1000_1480`` and ``0x1000_1500``)
     - Interrupt configuration words and their enables
     - Plain. Local interrupts 0 to 9 are raised by a word from the L1 when
       their enable has bit 17, and by a word sent to the L1 when it has bit 16;
       no other event raises one.
     - the stores a *software expectation*; reset 0 an *approximation*; the
       field layout is *established*: vector in 59:52, processor in 19:4, agent
       in 3 and type in 2:0, and enable bit 17 is ``L1_TO_ASIC``; the console's
       vector ``0xe9`` and ``local_int9_config``, and the names of bit 31
       (``ASIC_TO_L1``) and bit 16 of ``0x1000_0e00``, rated *established* on
       the chips page (:re:`chips devices/shub/shub2.md#the-console-interrupt
       @2f9dc46508b2; software expectation; software`); that a transmitted
       word raises bit 31 and the chip then sends the message itself is
       *inferred* on the same page
   * - ``0x1001_0000`` (``SH2_EVENT_OCCURRED``), ``0x1001_0080``
       (``SH2_EVENT_OVERFLOW``)
     - Pending events and those that came twice. Bits 31 and 32 are the L1
       mailbox's two interrupts, bit 28 the interprocessor interrupt
     - A one written to the first word sets a bit, as on the SHub 1, and an
       accepted interprocessor interrupt sets bit 28. A word presented by the L1
       sets bit 32 and, if it was clear, sends the mapped local interrupts:
       Linux's console takes its input this way. A word sent to the L1 sets bit
       31 at once, because the link is never busy, and, if it was clear, sends
       the interrupts mapped by enable bit 16: one message for each change
       from clear to set, as for bit 32 and as the SHub 1's bit 20 is read
       (*inferred*). Whether the chip sends again while a bit stays set is
       *unknown*; the model does not, so a second word sent before the bit is
       cleared raises nothing. The firmware sends the message itself when it
       enables a source that is already pending, so the model sends nothing
       when an enable is written (chips ``devices/shub/shub2.md``, "The console
       interrupt"). No other source raises one.
       The second reads 0 and takes no write.
     - *approximation*
   * - ``0x1001_0008`` (``SH2_EVENT_OCCURRED_ALIAS``), ``0x1001_0088``
     - Aliases of the two event words
     - Each reads its word. A write clears the bits written as 1 and is logged
       as ``sgi-shub2: event clear at 0x... value 0x...``.
     - the writes a *software expectation*; the clear is *inferred* from the
       SHub 1's
   * - ``0x1000_0380`` (``SH2_IPI_INT``)
     - Interprocessor interrupt: send bit 63, vector 59:52, processor id 19:4,
       type 2:0
     - Raises the vector, or an INIT for type 5, on this node's processor with
       that id. Anything else is refused.
     - the fields are SGI's and Linux's; that only the node's own processors
       answer is an *approximation*, there being one node
   * - ``0x1006_1400`` + ``8`` * n, n = 0 to 127 (``SH2_NODE_PRESENT_TABLE``)
     - One presence bit for each node
     - Plain.
     - the length is the PROM's, a *software expectation*
   * - ``0x2007_0200``, ``0x2007_0600``, each 4 words ``0x80`` apart, and their
       aliases 8 above
     - PIO write status
     - Read bit 63, writes OK, with none pending. Writes change nothing.
     - *approximation*: every write completes at once
   * - ``0x2_0088`` (``SH2_MMRBIST_CTL``)
     - Memory self-test control
     - A run ends inside the write and passes: the go, fail and reset bits
       (40, 41 and 44) clear and idle (42) sets. No memory is written.
     - the bits are SGI's and the SHub 1's; no failure is an *approximation*
   * - ``0x1006_0780`` (``SH2_HARD_RESET``)
     - Hard reset, bit 0 ``HARD_RESET``, bits 63:1 reserved. The POD ``reset``
       command makes one 8-byte store of 1 here and returns (image address
       ``0xff529c40``)
     - Write-only. An 8-byte store of 1 resets the machine: every device on
       it, as a machine reset does, with the flash kept and the node's memory
       cleared (the node's own reset does that, an *approximation*). A store
       of 0 is accepted and does nothing. A store with any of bits 63:1 set
       resets nothing and is refused and logged. Reads and other widths are
       refused. The row exists in both windows and resets the one node there
       is. A reset beyond the node and which registers return to their reset
       values on a real chip are not modelled (tests
       ``/sgi-shub2/local/hard-reset`` and
       ``/sgi-altix4700/hard-reset-clears-node-memory``).
     - the name, the offset and bit 0 *established* (:re:`chips
       devices/shub/registers.shub2.md#register-hard_reset
       @5805e50e6ccf; established; spec page`); the PROM's store a *software
       expectation* (:re:`chips software/firmware/snprom/reset.md#pod-reset
       @5805e50e6ccf; software expectation; software`); that the store resets
       the SHub and restarts the node's processors at the PROM reset entry, and
       that the flash keeps its contents, *inferred* (:re:`chips
       software/firmware/snprom/reset.md#what-the-store-does-on-hardware
       @5805e50e6ccf; inferred; software`); the reach beyond the node, the
       fate of memory and the register values after it *unknown*, so a whole
       machine reset, which clears node memory, is an *approximation*; a store
       with a reserved bit set *unknown*, so refused
   * - ``0x5003_15e0``, ``0x5003_15f0``, ``0x5003_1590``, ``0x5003_15b0``
     - Per-slice words the processor lookup reads before any write
     - Plain. Reading 0 sends the lookup to its fallback, the first present
       processor.
     - *approximation*; the fallback is a read code path
   * - ``0x101d_0400``, ``0x101d_0480``, ``0x5003_1570``
     - Words the firmware zeroes before the memory test
       (``devices/shub/shub2-to-shell.md`` section 2)
     - Plain.
     - the accesses a *software expectation*; reset 0 an *approximation*
   * - Per network port p = 0, 1: ``0x5000_0020`` + ``0x2000`` * p;
       ``0x5003_04b0``, ``0x5003_04c0``, ``0x5003_04d0``, ``0x5003_04e0``,
       ``0x5003_0500`` + ``0x200`` * p
     - Port words the firmware read-modify-writes: the low 10 bits of the
       first become ``0x190``; the masks of the others are unknown
       (``devices/shub/shub2-to-shell.md`` section 2)
     - Plain.
     - the accesses a *software expectation*; reset 0 an *approximation*
   * - ``0x5003_0490`` and ``0x5003_0690`` (``SH2_XNNI0_VCSWITCH_FLOW``, port 1)
     - Flow words the firmware reads, then writes back XOR ``0x100_0000``
       (``devices/shub/shub2-to-shell.md`` section 9)
     - Plain.
     - the accesses a *software expectation*; reset 0 an *approximation*; the bits'
       meaning *unknown*
   * - ``0x5000_1040`` + ``0x10`` * k, k = 0 to 3
     - Link-quality words the NUMAlink test polls for bits 22:16 not 0
       (``devices/shub/shub2-to-shell.md`` section 4a)
     - Plain; they read 0, which with the link words reads as link down.
     - the accesses a *software expectation*; reset 0 an *approximation*
   * - The initial-write offsets listed below, 185 in all
     - Registers the local master writes once at start
     - 26 are write-1-to-clear aliases (below); the rest are named.
     - accepted writes a *software expectation*; every offset was compared
       with the image's tables by chips review
   * - Error summary, error overflow and status registers with an ``_ALIAS``
     - The alias is 8 above its register, except ``SH2_BT_ERROR_SUMMARY`` and
       ``SH2_BT_ERROR_OVERFLOW``, whose aliases are ``0x80`` below
     - The alias reads its register and clears the bits written as 1.
     - offsets SGI's; write 1 to clear is stated for the ``BT`` pair and
       *inferred* for the rest, where the SHub 1's do so (*inferred*)
   * - ``SH2_SCRATCH`` aliases other than those above
     - 8 above each scratch register
     - Read the register. A write is refused: what it does is *unknown*.
     - *approximation*
   * - Every other register SGI names (``hw/ia64/sgi-shub2-regs.c.inc``)
     - Memory, directory, credit, permission, timeout and error registers
     - Named.
     - the offsets are SGI's; that the values have no effect is an
       *approximation*

The 27 interrupt pairs are, as configuration and enable offsets in the
``0x1000_xxxx`` range: ``0480/0500``, ``0580/0600``, ``0680/0700``,
``0780/0800``, ``0880/0900``, ``0980/0a00``, ``0a80/0b00``, ``0b80/0c00``,
``0c80/0d00``, ``0d80/0e00``, ``1780/1800``, ``1880/1900``, ``1980/1a00``,
``1a80/1b00``, ``0080/0200``, ``0180/0280``, ``0f80/1100``, ``1080/1180``,
``1b80/1c00``, ``1c80/1d00``, ``1d80/1e00``, ``1e80/1f00``, ``1280/1300``,
``1380/1400``, ``1480/1500``, ``1580/1600`` and ``1680/1700``.

The initial-write offsets are the 187 writes of the firmware's tables, less
the two event offsets above. In the local window:

- ``0x88`` to ``0xb0`` step ``0x8``, ``0xc0``, ``0xd0`` to ``0xf0`` step
  ``0x8``, ``0x100``
- ``0x3_3000`` to ``0x3_3040``, ``0x3_3800`` to ``0x3_3840``,
  ``0x5_3000`` to ``0x5_3040``, ``0x5_3800`` to ``0x5_3840``, all step
  ``0x20``; ``0x4_a000``, ``0x6_a000``
- ``0x1005_0280`` to ``0x1005_0580`` and ``0x1005_0608`` to ``0x1005_0688``,
  step ``0x80``; ``0x1005_0700``
- ``0x1007_1000`` to ``0x1007_1400`` and ``0x1007_1880`` to ``0x1007_1980``,
  step ``0x80``
- ``0x2005_0080``, ``0x2005_0500``, ``0x2005_0a80``, ``0x2005_2060`` to
  ``0x2005_2070`` step ``0x8``, ``0x2006_0080``, ``0x2006_0480``,
  ``0x2006_0608``, ``0x2006_0688``, ``0x2006_0788``
- ``0x3000_0080``, ``0x3000_0180``, ``0x3000_0200``, ``0x3000_0280``
- ``0x5000_0048`` to ``0x5000_0058`` and ``0x5000_2048`` to ``0x5000_2058``,
  step ``0x8``
- ``0x5003_1110`` to ``0x5003_1170``, ``0x5003_1280``, ``0x5003_1290``,
  ``0x5003_12c0``, ``0x5003_12d0``, ``0x5003_1300`` to ``0x5003_1390``,
  ``0x5003_15c0``, ``0x5003_15d0``, ``0x5003_1700``, ``0x5003_1710``,
  ``0x5003_17d0`` to ``0x5003_17f0``, ``0x5003_1800`` to ``0x5003_1830``,
  ``0x5003_1900`` to ``0x5003_1970``, ``0x5003_19c0`` to ``0x5003_19f0``,
  ``0x5003_1a00`` to ``0x5003_1a30``, ``0x5003_1b40`` to ``0x5003_1b70``,
  ``0x5003_1bc0`` to ``0x5003_1bf0``, all step ``0x10``
- the ``0x5004_xxxx`` block: ``0x0008``, ``0x0028``, ``0x0040``, ``0x0060`` to
  ``0x0080``, ``0x00a0`` to ``0x00d0``, ``0x00f0`` to ``0x0170``,
  ``0x0208`` to ``0x0238``, ``0x0240`` to ``0x0270``, ``0x0308``, ``0x0328``,
  ``0x0340``, ``0x0360``, ``0x0408`` to ``0x0438``, ``0x0440`` to ``0x0470``,
  ``0x0508`` to ``0x0538``, ``0x0540`` to ``0x0590``, ``0x0608`` to
  ``0x0638``, ``0x0640`` to ``0x0690``, all step ``0x10`` except the pairs
  ``0x0308``/``0x0328`` and ``0x0340``/``0x0360`` (step ``0x20``)

The values the firmware writes are not modelled: the registers are storage.
Offsets below ``0x1_0000``, such as ``0xd8``, are literal offsets and not the
memory configuration registers at ``0x1_0000`` and above.

Global TLB purge
~~~~~~~~~~~~~~~~

An 8-byte store to ``SH2_PTC`` purges one page on every processor of the node.
The region id is in offset bits 27:4 above ``0x7000_0000``, and the data holds
START in bit 63, the page in 60:12, the log2 page size in 7:2 and the ALAT form
in bit 0 (*software expectation*: Linux ``sn2_smp.c``; SGI's diagnostic register
description gives the same data fields). There is no second word, unlike the
SHub 1. A store without START, of another width or not on a 16-byte step is
refused, and so is a load (*approximation*). The purge never deadlocks.

Block transfer engines
~~~~~~~~~~~~~~~~~~~~~~

Four engines, n = 0 to 3, at ``0x3004_0000`` + ``0x1_0000`` * n. The PROM uses
one while it sets up memory and Linux's ``bte_copy()`` uses them all.

.. list-table::
   :header-rows: 1
   :widths: 14 40 46

   * - Offset
     - What it is
     - Model behavior
   * - ``+0``
     - Control and status: length in 128-byte lines 15:0, error 16, busy 20,
       zero fill 24, notify 28, PIO modes 32 and 33
     - A write with busy set runs the whole transfer. It leaves busy and the
       length 0, and error set if an address reached no memory.
   * - ``+0x80``, ``+0x100``, ``+0x180``
     - Source, destination and notification address, bits 53:7
     - Storage of those bits.
   * - ``0x3002_0100``
     - ``SH2_BT_ENG_ERROR_STAT``
     - The error bit of engine n at bit 8n + 1; the rest reads 0.

An address has the NASID from bit 40, a quarter of the node's memory in bits
37:36 and the offset in it below (Linux's ``SH2_TIO_PHYS_TO_DMA``, a *software
expectation*). With the notify bit the engine writes its final control word to
the notification address. That it does so on hardware is *inferred*: Linux
waits for the word to change and tests its bit 16. The error code hardware puts
in bits 41:36 is *unknown* and reads 0. A PIO mode sets the error bit. No
interrupt is raised.

Flash
~~~~~

The board's 16 MiB flash answers at ``0xff00_0000`` of both windows, and its
last 12 MiB at the processors' reset window. Two byte registers at
``0xf004_0000`` and ``0xf004_0008`` come first. The PROM names its flash driver
class "SHub2 LBI Device", so this page calls them the LBI registers (*software
expectation*, :re:`chips
devices/shub/shub2.md#the-flash-open-and-the-lbi-byte-registers
@c58b591a175c; software expectation; software`). Whether they belong to the
junk bus or to a separate local-bus block is *unknown*:

- ``0xf004_0000``: bit 0 enables writes to the flash; stored.
- ``0xf004_0008``: status, read-only 0, which the PROM takes as flash that is
  written in 16-bit words, with no error.

With writes enabled the PROM stores data directly and ``0xffff`` to erase, with
no command cycles, and the model does the same; without, a write is refused.
All of this is a *software expectation*, read from the PROM's flash routines
(SAL 1.54). The array is erased at start and keeps its contents over a reset.
The ``flash`` drive property binds the first 4 MiB to a block node of exactly
that size, and so does ``-drive if=pflash``, the drive node 0 takes as its
flash (``/sgi-shub2/local/flash-drive``, ``/sgi-altix4700/pflash-drive``). Either
way it loads at start, a guest's write there reaches the file, and loading a
saved state writes the range back (the model's own arrangement, an
*approximation*). The rest of the array has no file. An incoming migration
leaves the destination's flash file untouched, on the assumption that both ends
share it (*approximation*). The IA-64 processor cannot migrate, so no shipped
machine reaches this path; the test machine's ``migratable`` property exercises
it (``/sgi-shub2/local/flash-drive-migration``).

L1 link rows
~~~~~~~~~~~~

The four link words follow the scheme of the NUMAlink 4 router's L1 mailbox
(:ref:`sgi-sn2-l1`, "Mailbox front end"): the firmware sends a frame as
64-bit words of eight bytes, first byte in bits 7:0, padded with ``0x7e``, and
takes the reply the same way. The rows are in both windows.

.. list-table::
   :header-rows: 1
   :widths: 14 30 36 20

   * - Offset
     - What it is
     - Model behavior
     - Rating
   * - ``0x1003_8000``
     - L1 transmit word
     - Each write passes its eight bytes, first byte from bits 7:0, to the
       ``chardev``. A read is refused.
     - *software expectation*; the refused read is the model's choice, since
       nothing reads it
   * - ``0x1003_8080``
     - L1 transmit status, bit 0 busy
     - Reads 0 whenever the link can take a word, which is always. Writes are
       refused.
     - *software expectation* for the polarity; never busy is an
       *approximation*
   * - ``0x1003_8100``
     - L1 receive word
     - The next eight reply bytes, first byte in bits 7:0. The word stays
       until it is released. A read with no word waiting is refused, and so
       is a write.
     - *software expectation*
   * - ``0x1003_8180``
     - L1 receive status, bit 0 a word waiting
     - Reads as stated. A write of 0 releases the word, or does nothing when
       none waits (the firmware writes 0 at bring-up). Any other value is
       refused and releases nothing.
     - *software expectation*
   * - ``0x1003_8200``
     - Rack and slot word supplied by the L1 side. The first stage reads it
       only when the PAL call chooses a PAL pair, and spins for ever if bit
       39 is set and bit 3 of PAL's ``r33`` is set (first stage, reason 3)
     - Reads 0. Writes are refused.
     - bit 39 clear is the *software expectation*; the other bits are an
       *approximation*

Reply bytes come from the ``chardev`` into a queue of 512 bytes, which is not
read from the link while it is full, so a long reply waits in the link and is
not lost. The device presents the queue eight bytes at a time, padding a short
last word with ``0x7e``, and holds one word until it is released; the status
reads 1 while a word is held. A word is presented as soon as one byte has
arrived, so a frame the L1 sends in several writes can reach the firmware
with padding inside it, as with the router's front end. The padding follows
that front end; when a word becomes ready is an *approximation*.

With no ``chardev``, a transmit word is dropped and logged once as
``sgi-shub2: L1 transmit word dropped, no L1 is attached``, the receive status
stays 0 and the receive word is refused. The firmware waits 3 s for each
request and then takes an error path. The model never relies on that: a
machine attaches an L1 that answers, and the no-link case exists for the
device qtests. The firmware's error path for a silent L1 is not read for
SHub 2.

What a machine must supply is an L1 that answers: the firmware's requests and
the frames they use are the L1 device's (:ref:`sgi-sn2-l1`). The node builder
realizes a SHub 2 node's hub with this property set to the L1 link's chardev and
adds no UART.

Refusals
--------

An access the model does not implement is logged and fails, as in the SHub 1
model. The failure is ``MEMTX_DECODE_ERROR`` where no row is at the offset, and
``MEMTX_ERROR`` where a row is but the access is not one it takes: a width other
than 8 bytes (16 bits for a progress port), a write to a read-only row, a read
of a write-only row, a value the row does not take, a read of the L1 receive
word with none waiting, or a flash write that is not enabled. Each refusal logs one line under
``-d unimp``, of the form ``sgi-shub2: unsupported write at 0x... size N value
0x...: reason``. Nothing is stored, a refused read returns no made-up value,
and the processor sees the same bus error as for any other refused access:
``ia64_cpu_do_transaction_failed()`` in ``target/ia64/cpu.c`` takes a
processor checkstop for either code.
This is instrumentation, not a claim about the chip's error response.

Reset and migration
-------------------

A store of 1 to the hard reset register asks for the same machine reset. A
reset sets the node identification word to 0, which returns the global window
to its base address and runs the notifiers, and returns every plain row, the
election word, the locks, the events, the transfer engines, the clock control
and the counter to 0. It drops the L1 reply queue and the word held, and clears
the flash's write enable but not the flash. Progress writes leave no state. The device state is saved with a
``VMStateDescription`` holding the node identification word, every stored word
and valid flag, the election word, the locks, the clock control and the
counter's base time and count, and the L1 reply queue and the word held, and a
restore moves the global window to the saved NASID. The IA-64 processor cannot migrate, so no machine built on
this device can.

Model limits
------------

- **Approximation inputs.** The address mode, the processor-type word, the
  chip revision, the node identification word's reset value, the slice
  presence word, every reset value of a plain row, the lock and election
  rules, the counter's rate, width and stopped value, and the progress copy
  are each an *approximation*. The model's value is stated in
  the table; what the chip returns is *unknown*.
- **Not modelled.** What the named registers do: the memory and directory
  configuration, permissions, timeouts and errors.
  The interrupt pairs raise nothing but the L1 receive interrupt. The L1 link
  has no timing: a word goes out at once and a
  reply word is ready as soon as its bytes arrive.
- **Properties.** ``chardev``, ``address-mode`` and ``rack-slot`` (the identity
  word at ``0x1003_8200``), the ``flash`` drive and the memory, slice and
  ``ni0-cable`` and ``ni1-cable`` links.
- **Remote stores are posted.** A store that nothing takes is logged as lost and
  does not fail at the processor; a load does. The PROM stores progress codes to
  a NASID that does not take them and carries on (in a model run).
- **Progress and event writes** go to the ``-d unimp`` log, the only log
  channel the device has, because ``hw/ia64`` has no trace events.

Network
-------

The PROM's discovery reads two NUMAlink ports on a SHub 2 and reaches other
chips through its vector engine (*software expectation*, :re:`chips
devices/shub/shub2-numalink-neighbour.md#what-the-prom-walks-established
@c58b591a175c; software expectation; software`). The node's remote region
carries a register access to another node through those ports (*inferred*, as
on :doc:`altix350`), so it crawls and reaches the IRU's routers and the TIO of
a base I/O blade. The
:ref:`altix450` machine puts up to four SHub 2 nodes on two routers. Each reads and writes the
others' registers through their global windows, so an interrupt message or a TLB
purge written there acts on the node it names, and their memory at its cacheable
address. NASID 0's global window, ``0x3_0000_0000``, lies inside the hole a node
has from 4 GiB to 32 GiB; the node lets it through, because the PROM moves a node
off NASID 0 and then stores to the one that keeps it (a *software expectation*).
Two chips on one NASID answer for neither, as after a reset.

The PROM starts the clocks of a system by setting the other nodes to source 0,
writing one count to every node and enabling the first node's counter. It then
expects each to advance and disables the processors of a node that does not (in a
model run).

Tests
-----

``tests/qtest/sgi-shub2-test.c`` runs on the ``x-shub2-test`` fixture
machine, which has one SHub 2, up to two processors linked by its
``slice-cpus`` property, both windows mapped at their base addresses, a counter
of notifier runs, and a ``probe`` property whose access result a qtest reads
back as ``probe-result``, since a qtest read cannot tell the two failure codes
apart. The tests check that the address-mode word reads the property for
modes 0, 3 and 4 and refuses a write; the chip word's whole value and fields;
the processor-type word; that a NASID write moves the global window, with the
shift following the address mode (mode 0 gives 40, mode 2 gives 38), so the
rows answer at the new address and not the old one, with one notifier run per
write; which bits of the node identification word take a
write, and that a refused write leaves the NASID and the window alone; that a
reset returns both; slice presence for each link combination and for no
links; that an unlisted offset fails with a decode error and a
wrong width with a bus error, each logging one line; that both windows answer
every row alike; that named words read 0, store and reset; that error aliases
read and clear their register; the self-test control; the flash and its write
enable; and that the device refuses to realize with an address mode
above 4. ``tests/qtest/sgi-altix4700-test.c`` runs a fill, a copy, a notification
and a failure on the transfer engines, and on four nodes the remote windows,
the remote memory and the slave clocks.

The local rows are tested against offsets listed from the chips page, not
read back from the model. Storage and initial-write rows read 0 or refuse a
read until written, as their row says, keep their own value, answer through
both windows and start again after a reset. Offsets within ``0x100`` of the
listed ones in the ``0x5004_xxxx`` and ``0x1007_1xxx`` blocks fail with a
decode error, so a range cannot grow unnoticed. The routing tables are
tested at the first and last entry of each local and global table and each
override word, and the front-side-bus word for its read and refused write.
The election word, the two locks, the clock (20000 after 1 ms with the PROM's control value, writes
while stopped and while running, continuity across control writes), the
progress ports and copy and the event clear words each have a test of the
behaviour above. They do not prove any hardware value: they test the model
against this page.

The L1 link is tested over a unix socket the test serves and the device
connects to as its ``chardev``: a written word arrives as eight bytes in order
through either window, a reply of 16 bytes is two words with the status set
and then clear after the writes of 0, a five-byte reply is padded with
``0x7e``, a write of 0 with nothing waiting is accepted and any other value
is refused without releasing, a read of the receive word with nothing waiting
is refused, the transmit status stays 0 and refuses writes, the rack and slot
word reads 0 and refuses writes, a reset drops the held word and the queued
bytes, and a 1200-byte reply comes through in order. With no ``chardev`` the
status stays 0 and two transmit words log one line. A word sent sets event
bit 31 and raises its mapped vector once, not again until the bit is cleared
(``/sgi-shub2/l1/transmit-interrupt``). The tests do not prove
that real firmware finds the link usable: no firmware runs against it.
