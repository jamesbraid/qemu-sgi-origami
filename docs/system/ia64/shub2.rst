.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-shub2:

SHub 2: node controller
=======================

The ``sgi-shub2`` device is the node controller of the second chip generation
of the Itanium 2 NUMAlink machines, the one in the Altix 4700 and Altix 450
(the 4700's compute blades are SHub 2 based, *established*). No machine uses
it. It exists as a device and as the ``x-shub2-test`` test fixture, and it
models only the rows that identify the chip and the node. Every other offset
is refused and logged, never answered. It is a separate device from the SHub 1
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
- The SHub 2 model rows page (chips ``devices/shub/shub2-model-rows.md`` at
  ``2ae41273``, review pending), for the rows the first-stage firmware reads
  before its first console message.
- Linux v5.3 ``arch/ia64/include/asm/sn/addrs.h``, for the local and global
  window offsets ``SH2_LOCAL_MMR_OFFSET`` (``0x2_0000_0000``) and
  ``SH2_GLOBAL_MMR_OFFSET`` (``0x3_0000_0000``).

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
property. What the address mode is on a real chip is *unknown*, so its value
is an *approximation*, default 0 (shift 40, ten NASID bits).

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

``sgi_shub2_nasid()`` returns the NASID now in the node identification word.
``sgi_shub2_add_nasid_notifier()`` adds a notifier that runs with the device
as data after every write to the node identification word that the model
accepts, and on reset.

Register map
------------

Every row is 64 bits wide and little endian. Offsets are window offsets. The
letters and numbers in parentheses (S2, B6 and so on) are rows of chips
``devices/shub/shub2.md``, given as locators only.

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
     - *approximation*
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
     - Reset 0. Bits 53:32 and bit 55 take a write; a write that changes any
       other bit is refused and changes nothing. An accepted write moves the
       global window to the NASID in the word and runs the notifiers.
     - the fields the firmware reads and writes are a *software expectation*;
       the reset value is an *approximation*, as for the SHub 1's NASID 0
   * - ``0x2002_0010``
     - Slice presence (M2b)
     - Bit k reads 1 for each linked ``slice<k>-cpu``, k = 0 and 1, and does
       not change. Writes are refused.
     - *approximation*; the meaning is *inferred* from the firmware's use

The sharing fields and the range check are stored and read back. The model
does nothing with them. The revision field of the node identification word is
read-only and reads 0.

Refusals
--------

An access the model does not implement is logged and fails, as in the SHub 1
model. The failure is ``MEMTX_DECODE_ERROR`` where no row is at the offset, and
``MEMTX_ERROR`` where a row is but the access is not one it takes: a width other
than 8 bytes, a write to a read-only row, or a write that changes a bit the
node identification word does not take. Each refusal logs one line under
``-d unimp``, of the form ``sgi-shub2: unsupported write at 0x... size N value
0x...: reason``. Nothing is stored, a refused read returns no made-up value,
and the processor sees the same bus error as for any other refused access:
``ia64_cpu_do_transaction_failed()`` in ``target/ia64/cpu.c`` takes a
processor checkstop for either code.
This is instrumentation, not a claim about the chip's error response.

Reset and migration
-------------------

A reset sets the node identification word to 0, which returns the global window
to its base address and runs the notifiers. The device state is saved with a
``VMStateDescription`` holding that word, and a restore moves the global window
to the saved NASID. The IA-64 processor cannot migrate, so no machine built on
this device can.

Model limits
------------

- **Approximation inputs.** The address mode, the processor-type word, the
  chip revision, the node identification word's reset value and the slice
  presence word are each an *approximation*. The model's value is stated in
  the table; what the chip returns is *unknown*.
- **Not modelled.** Every other register: scratch and lock words, the clock,
  interrupts, the junk bus, memory and directory, the network interface, the
  L1 link and the remote region. Each is refused. No remote region, DMA
  memory link, chardev or cable exists on the device.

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
every row alike; and that the device refuses to realize with an address mode
above 4. They do not prove any hardware value: they test the model against this page.
