.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-pic:

=================
PIC: PCI-X bridge
=================

Used in :ref:`sgi-ip53` (the Origin 350, Onyx 350, Tezro and Onyx4 host
machines) and in the Origin 3000 IX- and PX-bricks (:ref:`sgi-bricks`),
which QEMU describes for reference only.

.. seealso::

   Platform pages: :ref:`sgi-ip53`.

.. seealso::

   - :term:`Bridge` (:doc:`bridge`) and :term:`XBridge` (:doc:`xbridge`): the earlier XIO-
     to-PCI bridges.

PIC is SGI's XIO-to-PCI-X bridge. One PIC is one :term:`XIO` widget
with two bridge heads, each with its own register block and its own PCI
bus. QEMU models it as ``sgi-pic`` in ``hw/pci-host/sgi-pic.c``, with the
two heads as internal ``sgi-pic-head`` children. The model reports PIC
revision 3, the revision a published Origin 350 boot reports. No PIC
specification is public, so the model is a compatibility profile: it
gives public drivers, the stock IP35 :term:`PROM` and IRIX 6.5.30 the registers
and transfers they use, and it is not a revision-matched description of
the chip. Facts are rated as described in :ref:`sgi-ratings`.

The machine-level choices for these products, such as which widgets carry
a PIC and which IO9 devices sit behind it, are on :ref:`sgi-ip53-pic` and
:ref:`sgi-ip53-serial-profiles`.

.. _sgi-pic-sources:

Sources
=======

- *SGI Origin 350 Server System User's Guide*,
  :src:`007-4566-001 p. 69-70`: the PIC on the PCI riser, four
  PCI/PCI-X slots as two buses of two slots, and the factory IO9 card in
  bus 1, slot 1.
- *Tezro Hardware User's Guide, Tower Configuration*,
  :src:`007-4564-001 p. 29, 38-39`: the Tezro slot layout.
- Miod Vallat's OpenBSD Origin 350 announcement, part 5 of
  :src:`miod-openbsd-sgi-story part 5`: an OpenBSD dmesg reporting
  ``PIC revision 3`` at widget 15 on a 1 GHz R16000 Origin 350, and the
  author's account of an interrupt address truncated to 32 bits.
- OpenBSD ``sys/arch/sgi/xbow/xbridgereg.h``, ``xbridge.c``,
  ``widget.h``, ``xbow.c``, ``xbow.h``, ``xbowdevs`` and
  ``sys/arch/sgi/sgi/ip27_machdep.c`` at ``2df91d80c104``, as software
  expectations: the register offsets, the second head at ``0x800000``,
  the identity codes, the direct DMA window, interrupt programming, the
  PCI configuration layout and the PIO byte-address rules.
- The out-of-tree Linux IP35 port's ``arch/mips/include/asm/sn/pic.h``,
  ``arch/mips/pci/pci-sgipic.c`` and ``arch/mips/sgi-ip35/ip35-xtalk.c``
  at ``linux-ip35:9f613a321ea0``, as software expectations: the register
  structure, direct-map programming, the 64-bit DMA address fields,
  interrupt destinations and the slot-to-device numbering.
- Linux/MIPS ``linux-2.4`` branch ``include/asm-ia64/sn/pci/pic.h``,
  ``include/asm-ia64/sn/pci/pcibr_private.h``,
  ``include/asm-ia64/sn/pci/pciio.h`` and
  ``arch/ia64/sn/io/sn2/pcibr/`` at ``8ef7d46c94d5``, as software
  expectations: the identity codes, the register access rule, the
  full-width store workaround and the byte-stream and word-values flags
  with the swap bits they set.
- *Bridge ASIC Specification*, revision 4.0, :src:`bridge-asic-spec-4.0`:
  the control and Device register swap bits and the Appendix A byte
  placement tables for the sibling chip.
- *XBridge ASIC Specification*, revision 0.5,
  :src:`xbridge-asic-spec-0.5 p. 71, 132`: bit 0 of the sibling chip's
  identity words.
- The stock IP35 PROM, :src:`ip35-prom-6.210`, run on the ``origin350``
  model. What it reads and writes is a software expectation seen in a model
  run.

.. _sgi-pic-identity:

Identity and placement
======================

One PIC is one XIO widget. Its two heads share the widget: head 0's
registers start at widget offset 0 and head 1's at ``0x800000``, a
*software expectation* from OpenBSD ``xbridgereg.h`` and ``xbridge.c``
and the Linux IP35 port. The PIC of one 1 GHz Origin 350 is widget 15
at revision 3, *observed* in the one published dmesg
(:src:`miod-openbsd-sgi-story part 5`). Whether every Origin 350 places
its PIC at widget 15, and whether every IP53-family board carries
revision 3, is *unknown*; further published inventories or boot logs
would settle it.

The Origin 350 riser has four PCI/PCI-X slots on two buses, two slots
each, and IO9 sits in bus 1, slot 1 :src:`007-4566-001 p. 69`,
*established*. Which head drives bus 1 is *unknown*; the model puts IO9
behind head 0. The Tezro tower has four slots on two buses with one
processor, and eight slots on four buses with two or four
:src:`007-4564-001 p. 38-39`, *established*. That the four-bus tower
carries two PICs is *inferred* from two buses per PIC.

The model places the PIC wherever the machine profile says. The
``origin350``, ``onyx350`` and ``onyx4`` machines fit one PIC at
widget 15, and ``onyx4-g2`` a second at widget 10 for its G2
graphics brick, with no IO9 behind it. ``tezro-rack``, and the one-processor
board of ``tezro``, fit one PIC at widget 15, and the two/four-processor
board of ``tezro`` PICs at widgets 11 and 15.
IO9 is behind head 0 of the widget-15 PIC on every Tezro board
(:ref:`sgi-ip53-serial-profiles`).

No register of a physical PIC has been read for this model.

.. _sgi-pic-faces:

Views of the widget
===================

The model presents each PIC through two address views of one 4 GiB
widget window:

- the *processor view*, which processor programmed I/O reaches through
  the :term:`Bedrock` and the crossbar. It is the device's system-bus region;
- the *packet view*, which XIO packets from other widgets reach.

Both views hold the same per-head state. In the two runtime profiles the
processor view adds three behaviours the packet view lacks: the 32-bit
word view (:ref:`sgi-pic-word-view`), the processor byte-lane rule for
PCI programmed I/O (:ref:`sgi-pic-pio-lanes`) and the link-error write
(:ref:`sgi-pic-error-interrupt`). It alone also follows the system's byte
order (:ref:`sgi-pic-little-endian`). These are each an *approximation*: whether the
Bedrock or PIC performs any of them, and how, is *unknown*.

.. list-table::
   :header-rows: 1
   :widths: 26 20 54

   * - Widget offset
     - Size
     - Contents
   * - ``0x000000``
     - 8 MiB
     - Head 0: registers, configuration windows, request RAM and short
       device windows (layout below).
   * - ``0x800000``
     - 8 MiB
     - Head 1, same layout.
   * - ``0x40000000``
     - 1 GiB
     - Head 0 PCI memory window. The offset is the PCI memory address.
   * - ``0xc0000000``
     - 1 GiB
     - Head 1 PCI memory window.

The two large windows follow OpenBSD's PIC address map, a *software
expectation*. OpenBSD marks PIC's direct PCI I/O window unsupported; the
model has none. PCI I/O space is reachable only through the short device
windows.

.. _sgi-pic-profiles:

Profiles
========

The ``compatibility-profile`` property selects a profile:

``pic-rev3-bedrock-experimental``
  The runtime profile of the Origin 350, Onyx 350 and Onyx4 host.
``pic-rev3-bedrock-tezro-experimental``
  The Tezro runtime profile. Its PIC behaviour is identical to the first;
  only the name differs, so migration can tell the two apart.
``pic-rev3-shub-compat``
  The Altix 350 host's runtime profile: the first profile's behaviour plus
  the SHub opt-ins described on the Bridge page (:ref:`sgi-bridge-config`
  and the paragraphs after it).
``pic-rev3-enclosure-experimental``
  The IX-brick and PX-brick PICs behind the enclosure crossbar
  (:ref:`sgi-sn-family-ixpx`). It takes the processor byte-lane rule, the
  processor word view, the reset values of control, timeout and Device 0 to
  3 (:ref:`enclosure reset values <sgi-pic-enclosure-reset>`), the identity
  bit 0, the timeout and destination slots, the ``+0x7c`` error test and
  64-bit direct DMA below, and none of the other runtime-profile behaviours.
  Packets travel through the enclosure's crossbar.
``pic-rev3-bedrock``
  A synthetic register fixture for qtest, with ``test-fixture=on``. It
  refuses to realize outside qtest.

The SHub profile takes the enclosure transport when ``enclosure`` is on, which
puts a PIC in an Altix 3000 IX-brick (:ref:`sgi-pic-ixbrick`). The property
needs the SHub profile.

The rest of this page describes the runtime profiles unless it says
otherwise. The fixture keeps simpler masks, zero reset values, a
synthetic PCI function at device 0, and 32-bit direct DMA only.

.. _sgi-pic-registers:

Register map
============

Offsets are relative to a head; add ``0x800000`` for head 1. Every
register is a 64-bit slot. The offsets follow OpenBSD ``xbridgereg.h``,
``widget.h`` and the Linux IP35 ``pic.h`` structure, each a *software
expectation*. No public source gives PIC reset values; every reset value
below is a model choice, an *approximation*, unless the notes say
otherwise. "64" means aligned 64-bit access on both views; "+4" means the
processor view's 32-bit word view also reaches the slot.

.. sgi-registers: base=0x100000000000 width=64
   map=/machine/peripheral/fabric:1:0x100000000000
   skip=0x0:per-head-value,0x200:see-below,0x208:see-below,0x210:see-below,0x218:see-below
   qemu="-M none -cpu R10000 -S -device sgi-xio-test-target,id=fabric,size=65536,pic-peer=on,pic-runtime-profile=on,pic-linked=off,pic-bedrock-interrupts=off"

.. list-table::
   :header-rows: 1
   :widths: 12 18 10 18 12 30

   * - Offset
     - Name
     - Width
     - Reset
     - Access
     - Notes
   * - ``0x000``
     - Widget identity
     - 64, +4
     - ``0x3d102049``, head 1 ``0x3d112049``
     - read-only
     - See :ref:`sgi-pic-identity-word`. Writes are refused.
   * - ``0x008``
     - Widget status
     - 64
     - ``0``
     - read-only
     - Bit 33 is the PCI-X mode flag, clear here. Under the SHub profile the
       read is supported, as the SHub 1 PROM reads it and accepts any value
       (:re:`chips devices/pic/README.md#what-an-opbrick-pic-must-answer-at-the-end-of-the-attach
       @a0754035dc21; software expectation; software`). Writes are refused.
       Under every other profile the read is unsupported and returns 0.
   * - ``0x020``
     - Widget control
     - 64, +4
     - ``0x0f00320f``
     - read/write
     - Write mask ``0x0fe0f20f``. Bits 3:0 are the head's widget number.
       The runtime profiles keep bits 27:24, 23:22, 21, 15:12, 9 and 3:0, the
       enclosure profile the same without bit 21, and the fixture profile
       bits 3:0 only. Bit 21 selects 16 KiB translation pages. The Linux SN2
       attach sets it when the kernel page is 16 KiB or larger
       (``pcibr_provider.c``), and the stock Onyx 350 PROM sets it before it
       maps its USB buffers (both *software expectation*; the PROM's write was
       seen in a model run). Under ``pic-rev3-shub-compat`` bits 23:22 are not
       kept and bits 31:29 are, which the SHub 1 PROM sets (31 and 29) and
       clears (30) in a read-modify-write (:re:`chips devices/pic/README.md#what-an-opbrick-pic-must-answer-at-the-end-of-the-attach
       @a0754035dc21; software expectation; software`); the mask is then
       ``0xef20f20f``.
   * - ``0x028``
     - Request timeout
     - 64, +4
     - ``0xfffff``
     - read/write
     - Stored, no timeout is modelled.
   * - ``0x030``
     - Interrupt destination, upper
     - 64, +4
     - ``0``
     - read/write
     - Used only by the link-error interrupt. See
       :ref:`sgi-pic-error-interrupt`.
   * - ``0x038``
     - Interrupt destination, lower
     - 64, +4
     - ``0``
     - read/write
     - Used only by the link-error interrupt. Target widget in bits 51:48,
       address in bits 47:0. Under the SHub profile in an enclosure, bits
       51:48 also steer every interrupt packet (:ref:`sgi-pic-ixbrick`).
   * - ``0x050``
     - Widget flush
     - 64
     - ``0``
     - read-only
     - Reads return 0 at once. Writes and word reads are refused.
   * - ``0x078``
     - Link error address
     -
     -
     - unsupported
     - A 32-bit processor write at ``+0x7c`` raises the link error.
   * - ``0x080``
     - Direct map
     - 64, +4
     - ``0``
     - read/write
     - Write mask ``0xf1ffff``. See :ref:`sgi-pic-direct32`.
   * - ``0x0c8``
     - Type-1 configuration selector
     - 64, +4
     - ``0``
     - read/write
     - Bus in bits 23:16, device in bits 15:11.
   * - ``0x100``
     - Interrupt status
     - 64, +4
     - ``0``
     - read-only
     - Pin levels in bits 7:0, PCI master timeout in bit 11, invalid
       address in bit 24.
   * - ``0x108``
     - Interrupt enable
     - 64, +4
     - ``0``
     - read/write
     - One bit per pin, bit 11 for timeout status, bit 24 for the link error.
   * - ``0x110``
     - Interrupt clear
     - 64, +4
     - ``0``
     - write-one-to-clear
     - Error groups and individual errors. Reads return 0.
   * - ``0x118``
     - Interrupt mode
     - 64, +4
     - ``0``
     - read/write
     - A set bit sends a clear packet when that pin falls.
   * - ``0x120``
     - Device-to-pin map
     - 64, +4 read
     - ``0``
     - stored
     - Writes log ``LOG_UNIMP`` and have no effect.
   * - ``0x128``
     - Host error interrupt
     - 64, +4
     - ``0``
     - read/write
     - Number sent by the link-error interrupt.
   * - ``0x130``-``0x168``
     - Pin destinations 0-7
     - 64, +4
     - ``0``
     - read/write
     - Vector (Bedrock level) in bits 55:48, address in bits 47:0.
       Bits 63:56 are stored and ignored.
   * - ``0x180``-``0x1b8``
     - Force always 0-7
     - 64, +4
     - none
     - write
     - Sends the pin's set packet. See :ref:`sgi-pic-force`.
   * - ``0x1c0``-``0x1f8``
     - Force with pin 0-7
     - 64, +4
     - none
     - write
     - Sends the set packet while the pin is high.
   * - ``0x200``-``0x218``
     - Device 0-3
     - 64, +4
     - see below
     - read/write
     - Write mask ``0x18583fff``. See :ref:`sgi-pic-device`.
   * - ``0x290``
     - Read response buffer status
     - 64
     - ``0``
     - read-only
     - Under the SHub profile reads 0: no read response buffer is ever
       outstanding, which is what the SHub 1 PROM needs to leave its
       buffer-clear loop (:re:`chips devices/pic/README.md#what-an-opbrick-pic-must-answer-at-the-end-of-the-attach
       @a0754035dc21; software expectation; software`). Writes are refused.
       Under every other profile the read is unsupported.
   * - ``0x298``
     - Read response buffer clear
     -
     -
     - write
     - Under the SHub profile a write is accepted and has no effect. Reads,
       and writes under every other profile, are unsupported.
   * - ``0x600``-``0x638``
     - PCI-X error and timeout
     -
     -
     - unsupported
     -
   * - ``0x10000``-``0x11fff``
     - Address translation entries
     - 64
     - ``0``
     - read/write
     - 1024 entries, stored. See :ref:`sgi-pic-mapped`. A 32-bit access is
       unsupported.
   * - ``0x12000``-``0x13fff``
     - Entry parity-write view
     -
     -
     - unsupported
     - The public header's second array of 1024 entries.
   * - ``0x18000``-``0x197ff``
     - Write-request RAM
     - 64, +4
     - ``0``
     - read/write
     - Three banks of 256 entries. Stored, no effect.
   * - ``0x20000``-``0x28fff``
     - Configuration windows
     - 8, 16, 32
     -
     -
     - See :ref:`sgi-pic-config`.
   * - ``0x30000``
     - Interrupt acknowledge
     -
     -
     - unsupported
     -
   * - ``0x200000``-``0x7fffff``
     - Short device windows
     - 8 to 64
     -
     -
     - See :ref:`sgi-pic-short-io`.

The register map is *software expectation* for offsets and field names
and *approximation* for everything the model does with them. In the
fixture profile the slots at ``0x28``, ``0x30`` and ``0x38`` are
unsupported, control keeps only bits 3:0 with reset 0, the Device
registers keep bits 22, 20, 19, 13, 12 and 11:0 with reset 0, and the
identity word has bit 0 clear.

.. _sgi-pic-identity-word:

Widget identity
---------------

The common widget identity word packs the revision in bits 31:28, the part
number in bits 27:12 and the manufacturer in bits 11:1 (OpenBSD
``widget.h`` lines 34-45; Linux ``arch/mips/include/asm/xtalk/xwidget.h``
at ``db2ddb871435``), a *software expectation*. The public PIC definitions
give manufacturer ``0x24`` and parts ``0xd102`` for head 0 and ``0xd112``
for head 1 (OpenBSD ``xbowdevs``; Linux/MIPS ``linux-2.4``
``include/asm-ia64/sn/pci/pic.h`` lines 98-105). The manufacturer field
therefore holds ``0x48``. The model reports revision 3.

Bit 0 is set in the runtime profiles and clear in the fixture, an
*approximation*; the enclosure profile sets it too, *inferred* from the
PROM's requirement below. The XBridge specification hardwires bit 0 to one on
its own identity words :src:`xbridge-asic-spec-0.5 p. 71, 132`,
*established* for XBridge; no source gives the PIC bit. The stock IP35
PROM rejects the identity when bit 0 is clear and then runs the diagnostic
of the older Bridge parts, a *software expectation* (:src:`ip35-prom-6.210
0x1fc42184, 0x1fc4ca98`) seen in a model run. The physical revision-3
word is *unknown*: a raw identity read from a real PIC would settle it.

OpenBSD's IP35 discovery reads the identity with a 32-bit load at head
base plus 4 (``ip27_machdep.c`` lines 589-632), a *software expectation*.
Both views answer the 64-bit read at offset 0 and the 32-bit read at
offset 4 with the same word on both heads. The head-1 read at
``0x800004`` is an extrapolation; OpenBSD reads only head 0.

.. _sgi-pic-control:

Widget control
--------------

Bits 3:0 hold the head's widget number. The model uses them as the source
widget on every DMA and interrupt packet the head sends. The runtime reset
value ``0x0f00320f`` makes that widget 15 on every PIC, including the
Tezro two/four-processor board's PIC attached at widget 11, until
software rewrites
the field. Bit 9 is the system's byte order
(:ref:`sgi-pic-little-endian`). Bit 22 selects a byte stream for processor
accesses through the large PCI memory window and is used as described in
:ref:`sgi-pic-pio-lanes`. Bit 23 is the same control for PCI I/O space
above the widget's registers. The model stores it, and it has no effect
because the model has no large I/O window, which the public driver also
does not use on PIC (``pcibr_dvr.c``), a *software expectation*. Other
stored bits, in the credit and endianness fields Linux ``xwidget.h`` names
for the common widget, have no modelled effect. Bits outside the mask,
``0x0fe0f20f`` (``0x0fc0f20f`` under the enclosure profile, ``0xef20f20f``
under ``pic-rev3-shub-compat``), are logged (``LOG_UNIMP``) and dropped.
The reset value and mask are chosen from the stock PROM's bridge checks, an
*approximation*.

.. _sgi-pic-device:

Device registers
----------------

Each head has four Device registers, one per internal slot. Internal slot
*n* is PCI configuration device *n* + 1 (Linux IP35 ``pic.h`` and
``pci-sgipic.c``), a *software expectation*. The model reads them as
follows:

.. list-table::
   :header-rows: 1
   :widths: 14 86

   * - Bits
     - Model use
   * - 11:0
     - Short-window base in 1 MiB units.
   * - 12
     - Short window targets PCI memory when set, PCI I/O when clear.
   * - 13
     - Programmed-I/O byte stream for this window: set keeps byte
       addresses, clear is word values (:ref:`sgi-pic-pio-lanes`). The
       packet view ignores it.
   * - 19
     - 32-bit direct DMA byte stream for this slot's requests: set keeps
       byte addresses, clear exchanges the bytes of each 32-bit word
       (:ref:`sgi-pic-direct32`).
   * - 20
     - Stored; no modelled effect.
   * - 22
     - Target size. A short-window access with it set is refused.
   * - 28:27
     - Stored; no modelled effect.

The runtime reset values are ``0x18001000``, ``0x18001002``,
``0x18001004`` and ``0x18001005`` for Device 0 to 3: PCI memory at bases
0, 2 MiB, 4 MiB and 5 MiB. These are chosen to satisfy the stock PROM, an
*approximation*.

.. _sgi-pic-enclosure-reset:

The enclosure profile loads the same reset values for control, the timeout
slot and Device 0 to 3, and keeps the runtime profiles' write masks for
control and Device. That reverses its earlier rule of leaving the PROM's
reset values out, for these registers only; held-input reassertion and the
other IP53 behaviours stay out. It is an *approximation* by the sibling-chip
rule. The XBridge specification resets control to ``0x0f00320f``, the timeout
to ``0xfffff`` and Device bits 28, 27 and 12 to one
(:src:`xbridge-asic-spec-0.5 p. 134-135, 161-163`, *established* for
XBridge). The Device offsets 0, 2, 4 and 5 are the ones the stock PROM
compares and the runtime profiles already use; the XBridge specification
leaves that field's reset to another chapter, so they are *unknown* for a
real PIC. No PIC specification is held. The PROM compares all of these
against fixed words in its register self-test (:src:`ip35-prom-6.210
0x1fc4ca98`), a *software expectation*. It may also store control itself
before the compare (:src:`ip35-prom-6.210 0x1fc4c5e4`), *inferred*; if it
does, that compare cannot tell a reset value from the PROM's own store.
Device bit 12 also makes an unprogrammed short window address PCI memory at
the base the reset value gives, 0, 2, 4 or 5 MiB. The tests that
discriminate it are ``enclosure/ixbrick/prom-reset-values`` and
``enclosure/pxbrick/prom-reset-values`` in the builder tests.

.. _sgi-pic-word-view:

Processor word view
-------------------

The public drivers and the stock PROM access these registers
differently. OpenBSD's PIC
driver uses only aligned 64-bit register accesses, which it attributes to
hardware bugs, and the Linux IA64 PIC header calls a 32-bit access at
``+4`` unsupported. The stock IP35 PROM nevertheless reads and writes
32-bit words at slot plus 4: the timeout at ``+0x2c``, the destinations at
``+0x34`` and ``+0x3c``, and the host-error field at ``+0x12c``, a
*software expectation* seen in a model run.
With control bit 9 clear the low word is at ``+0``, not ``+4``
(:ref:`sgi-pic-little-endian`).

The runtime profiles answer a 32-bit access at slot plus 4 on the
processor view, an *approximation*. A read returns bits 31:0 of the
slot. A write replaces bits 31:0, keeps bits 63:32 and then applies the
slot's normal 64-bit write, including its mask and side effects. A word
write to the clear register passes only the written word, never the
stored upper half. The view reaches every slot marked "+4" in the table
and the write-request RAM. It refuses writes to identity, flush, status
and the device-to-pin map, and both directions at flush. A 32-bit access
at the aligned slot, byte or halfword control accesses and misaligned
accesses stay refused. The packet view never has this word view, except
the identity read at ``+4``. How the Bedrock turns a 32-bit processor
load into an XIO request is *unknown*.

The enclosure profile answers them too, an *inferred* extension. The stock
PROM sets the Device bases and runs its diagnostics with accesses of this
kind (reads at ``+0x104`` and ``+0x204`` to ``+0x21c``, writes at
``+0x114``, ``+0x34``, ``+0x3c``, ``+0x10c`` and ``+0x12c``). An IX-brick
model that refused them left every base at zero in a model run,
while the same PROM maps the :term:`IOC4` on the Origin 350 model, whose
profile answers them. No source describes the enclosure PIC's processor
path. The word view reaches the timeout and interrupt destination slots
(``+0x28``, ``+0x30``, ``+0x38``) there too, at 32 and 64 bits, and the
``+0x7c`` write raises the error test below. The stock PROM's register
diagnostic does all of these with 32-bit accesses, a *software
expectation*: it writes the host-error number at ``+0x12c``, points the
destination slots at the processor interface's interrupt register, enables
status bit 24 through ``+0x10c``, writes ``0xdeadbeef`` to ``+0x7c`` and
polls ``+0x104`` for exactly ``0x01000000`` (:src:`ip35-prom-6.210 0x1fc4ca98,
0x1fc4c5e4`). The same diagnostic checks the reset values of the timeout
slot, control and Device 0 to 3, which the enclosure profile loads
(:ref:`enclosure reset values <sgi-pic-enclosure-reset>`). What the
hardware does with any of this is *unknown*.

.. _sgi-pic-buses:

PCI buses
=========

Each head drives one PCI bus. The products' slots are PCI-X capable
:src:`007-4566-001 p. 69`, *established*. The model's buses are
conventional PCI: no PCI-X mode, capability or split transaction is
modelled, and the widget status register that reports the bus mode is
unsupported. Each bus takes devices 1 to 4; device 0 is reserved for the
bridge itself, a *software expectation* from the Linux IP35 ``pic.h``.
The model presents no PCI function for PIC itself because no PIC PCI
vendor and device identity is known, *unknown*.

The Linux IA64 PIC header reserves device 0 and names four internal
slots. The Origin 350 has two external connectors per bus
:src:`007-4566-001 p. 69`. Internal slots are not connectors, so the
four internal slots do not show that there are more connectors,
*inferred*. On the IO9 bus the model uses internal slots 0, 2 and 3 for
the IO9's own devices (:ref:`sgi-pic-interrupts`).

.. _sgi-pic-config:

Configuration space
-------------------

Type-0 cycles use a ``0x1000``-byte window per device starting at
``0x20000``: the address is ``0x20000 + (device << 12) + (function << 8)
+ register``. Type-1 cycles use the window at ``0x28000``, with the bus
and device taken from the selector at ``0xc8``. Both layouts follow
OpenBSD ``xbridge.c``, a *software expectation*. Accesses of 8, 16 and 32
bits are accepted. The model forms the PCI register address by XORing the
low two bits of the offset with ``4 - width``, so a big-endian processor
sees each 32-bit configuration register in its natural numeric order. With
control bit 9 clear the model applies no correction
(:ref:`sgi-pic-little-endian`).

A cycle that finds no device logs ``LOG_GUEST_ERROR``. A read then
returns all ones, as OpenBSD's guarded probe expects; a write is dropped.
What PIC's own error status records on a miss is *unknown*.

.. _sgi-pic-short-io:

Short device windows
====================

Each head has four short windows for programmed I/O to PCI devices,
following OpenBSD ``xbridgereg.h``, a *software expectation*:

.. list-table::
   :header-rows: 1

   * - Window
     - Head offset
     - Size
     - Device register
   * - 0
     - ``0x200000``
     - 2 MiB
     - ``0x200``
   * - 1
     - ``0x400000``
     - 2 MiB
     - ``0x208``
   * - 2
     - ``0x600000``
     - 1 MiB
     - ``0x210``
   * - 3
     - ``0x700000``
     - 1 MiB
     - ``0x218``

The window's Device register supplies the base. For PCI memory the model
uses base bits 9:0, PCI address bits 29:20; for PCI I/O it uses all
twelve. Windows 0 and 1 clear base bit 0 so the base is 2 MiB aligned.
The PCI address is the base plus the offset within the window. The
window index selects only the translation; PCI BAR decoding and each
device's Command register decide who answers.

A request that would cross the end of its window is refused before any
PCI cycle and logs ``LOG_GUEST_ERROR``. Device bit 22 set refuses the
request with ``LOG_UNIMP``, and so does bit 13 under ``pic-rev3-shub-compat``
(:ref:`sgi-pic-pio-lanes`); the physical effect of both is *unknown*. A
failed PCI cycle logs ``LOG_GUEST_ERROR``; a failed read returns zero.
These are each an *approximation*: PIC's real error response is *unknown*.

.. _sgi-pic-pio-lanes:

Processor byte lanes
--------------------

Two swap controls choose the byte placement, as on the sibling Bridge and
XBridge. Widget control bit 22 governs the large PCI memory windows and
Device bit 13 governs each short window (:src:`bridge-asic-spec-4.0 p.
21-23`, Table 11, and :src:`bridge-asic-spec-4.0 p. 41-43`, Table 36),
*established* for the Bridge. A set bit is a byte stream and a clear bit
is word values (:src:`bridge-asic-spec-4.0 p. 132, 136`, Appendix A,
Tables 65 and 73), *established* for the Bridge. The public driver sets
or clears the same bits on PIC for its byte-stream and word-values
requests, and keeps one setting for each large space on a head
(``pcibr_dvr.c``), a *software expectation*. That PIC silicon places
bytes as the Bridge does is *inferred*. The model reads both bits at each
access, so a guest can change them while running.

Under ``pic-rev3-shub-compat`` the Altix 350's PIC keeps the placement its
qtests encode and its SN2 Linux drivers rely on: widget control bit 22 is not
kept and Device bit 13 is refused, so neither selects a byte stream there,
and a self-ordered function is placed as any other. The rule in this section
applies to the other runtime profiles. That the SHub profile differs is
*inferred*; no source states its lane rule.

OpenBSD's PIC bus accessors place a byte at address XOR 3 and a halfword
at address XOR 2 for ordinary PCI devices, without swapping the value,
and use the address unchanged for :term:`IOC3`, :term:`IOC4` and RAD1
(``xbridge.c``), a *software expectation*. The stock IP35 PROM's 16-bit
writes to the IO9 SCSI controller arrive two bytes off their registers
unless the same correction applies, a *software expectation* seen in a model
run.

In the runtime profiles and the enclosure profile, with control bit 9 set
as at reset, the model applies the rule to aligned 1-, 2- and 4-byte
processor accesses through the short windows and the large PCI memory
windows, an *inferred* placement at the processor interface. With the swap
bit clear:

.. list-table::
   :header-rows: 1

   * - Width
     - Ordinary device
     - Self-ordered device
   * - 1 byte
     - address XOR 3, value kept
     - address and bytes kept
   * - 2 bytes
     - address XOR 2, value kept
     - address and bytes kept
   * - 4 bytes
     - address kept, value kept
     - address and bytes kept

For an ordinary device the value is written to PCI as little-endian
bytes, so a 32-bit write of ``0x12345678`` produces PCI bytes ``78 56 34
12``. A self-ordered device receives the processor's byte order, ``12 34
56 78``. With the swap bit set the two columns exchange: an ordinary
device receives the processor's bytes at their own addresses, ``12 34 56
78``, and a self-ordered device is treated as the ordinary device is with
the bit clear. A device declares itself self-ordered with the read-only
QOM property ``byte-lane-self-ordered``; the IOC4 model does, because the
chip numbers its bytes big-endian across the PCI lanes, *inferred* from
SGI's Linux IOC4 drivers. The model decides by finding which PCI
function's BAR actually answers the address.
An aligned eight-byte processor access in the runtime profiles and the
enclosure profile, through a short window or a large PCI memory window, is
two 32-bit cycles with the
more significant half at the lower PCI address, each word placed by the
four-byte rule above. A failed first cycle ends the access, and a failed
read returns zero. The half order is *inferred*: the vendor's published
driver guide and the shipped network drivers expect it, but no PIC
specification is held. One
little-endian eight-byte transfer would put the less significant half at
the lower address instead. The model gives a PCI function no 64-bit data
phase. Unaligned eight-byte accesses, the packet view and the fixture
profile use plain little-endian transfers with no address change, and
ignore both swap bits. Which chip performs the physical correction is
*unknown*.

What the IRIX 6.5.30 IP35 kernel expects is a *software expectation*. It sets
up every PIC it meets the same way: it asks for the brick type at one site
and uses it only to choose bus names, slot limits and read-response buffer
splits, and its Control write sets no swap bit (:src:`ip35-pic-6.5.30 0x42c,
0x9d8 to 0xf10, 0xb70 to 0xbc0`). It reaches the IOC4 in plain processor
order, with 32-bit loads and stores on BAR 0 and byte accesses on the UART,
and polls bit 7 of BAR 0 + 0x20 with a 32-bit load (:src:`ip35-ioc4-serial-6.5.30
0x93c to 0x984`). For other devices it places configuration bytes at address
XOR 3 and halfwords at XOR 2 (:src:`ip35-pcibr-6.5.30 0xbb68`, its store
routine). These are static readings of the shipped objects; nothing was run.
They support the rule on a MIPS host, but the kernel cannot say which part
reverses the lanes, so the placement at the processor interface stays the
*inferred* one above. Which chip does it, whether the hardware behind an outer
PIC behaves as behind the Origin 350 PIC, and whether the PROM's BaseIO monitor
sets the swap bits are *unknown*. The SHub profile is unchanged.

.. _sgi-pic-little-endian:

Little-endian system mode
-------------------------

Control bit 9 is named ``sys_end`` in SGI's Linux IA64 ``pic.h`` (listed
under Sources), *established*; no source says what either state does. That clear means little-endian is *inferred*
from the sibling XBridge's bit, which has that sense
(:src:`xbridge-asic-spec-0.5 p. 135`, Table 42), and from the SN2 PROM,
which clears the bit by read-modify-write. The chips repository's
``devices/pic/README.md`` at ``08c8955d`` records the PROM's write and
its 8-byte register accesses.

The PROM and the register accesses below come from an Itanium host on
the SHub, the ``pic-rev3-shub-compat`` profile, which keeps the
big-endian rules with the bit clear because the SHub model already
mirrors the lanes for it. They show what
software expects of the PIC, not what the PIC does behind a Bedrock. The
processor view of the two Bedrock runtime profiles reads the bit on each
access; the packet view, the fixture and the SHub profile do not. The mode exists
for little-endian guests, such as Windows NT for MIPS (see
:ref:`sgi-ip30`); none runs on these profiles in this repository. A guest that clears the bit declares its processor
little-endian; the model does not look at the processor's mode, and that
the bit alone selects the order is *unknown*. With the bit clear and the
swap bits clear a little-endian processor sees:

.. list-table::
   :header-rows: 1
   :widths: 30 46 24

   * - Access
     - Model
     - Rating
   * - 64-bit register
     - The numeric doubleword.
     - *software expectation*
   * - 32-bit access at ``+0``
     - The register's low word, which is how the identity reads. The
       word view of :ref:`sgi-pic-word-view` is also at ``+0``.
     - *software expectation* for the identity, *approximation* for
       the other registers
   * - 32-bit access at ``+4``
     - The same low word, as before, so a guest that clears the bit with a
       whole-word write finds the register where it left it. The XBridge
       does the same.
     - *approximation*
   * - Configuration register
     - At its own offset, any width, with its natural value.
     - *software expectation* for 32-bit, *approximation* for narrower
   * - Ordinary function
     - A byte at PCI byte *a*, halfwords and words with their values, so
       a processor's 32-bit store of ``0x12345678`` puts ``78 56 34 12``
       on PCI.
     - *inferred*
   * - Self-ordered function (the IOC4)
     - A byte at *a* XOR 3 and a halfword at *a* XOR 2, each with its
       bytes in big-endian order; a word at *a* with its value.
     - *inferred*
   * - Aligned eight-byte access to a function
     - Two 32-bit cycles, the less significant half at the lower address.
     - *inferred*

The register rows follow the SN2 PROM's 8-byte register accesses and its
4-byte identity read at ``+0``; Linux's header says the PIC does not take a
write to only the low half of a register. The PROM issues only 4-byte configuration
accesses with no address change; whether configuration cycles follow bit 9
or the Device swap bit is *unknown*, as on the XBridge. The ordinary-function
row is the sibling XBridge's little-endian tables with the swap bit clear
(:src:`xbridge-asic-spec-0.5 p. 228-244`); no PIC table is held. The IOC4
byte and word rows follow the chips repository's ``devices/ioc4/README.md``
at ``08c8955d``: SGI's Linux on an Itanium lays the UART registers
mirrored against IRIX's. The IOC4 halfword is derived from the same
geometry, not observed; the Altix page records only the 16-bit ATA data
register at the base of its word.

The swap bits (Device bit 13 and Control bit 22) still exchange the
columns of the :ref:`sgi-pic-pio-lanes` table, so the rows below are for
both clear. How a guest sees the two controls together is not stated by any
source, an *approximation*. 32-bit direct DMA
follows control bit 9 (:ref:`sgi-pic-direct32`), an *approximation*. The
64-bit window does not read it, and whether it should is *unknown*: no
source ties address bit 55 to bit 9 (:ref:`sgi-pic-direct64`). A guest that
clears the bit therefore gets little-endian programmed I/O with the
big-endian sense of address bit 55: for 64-bit direct DMA a clear bit
still exchanges bytes.

A PIC specification's byte-placement tables, or a bus capture of narrow
accesses by a little-endian processor behind a PIC with the bit clear,
would settle every *inferred* row and the *unknown* ones.

.. _sgi-pic-dma:

DMA
===

A PCI requester's DMA address selects one of two decoders. Requests from
device 0 are refused silently; requests from a device above 4 are refused
with ``LOG_GUEST_ERROR``. A refused translation returns an error to the
requesting device.

.. _sgi-pic-direct32:

32-bit direct DMA
-----------------

PCI addresses ``0x80000000`` to ``0xffffffff`` form a 2 GiB direct
window (OpenBSD ``xbridge.c``; Linux IP35 ``pci-sgipic.c``), a *software
expectation*. The direct-map register at ``0x80`` supplies the target:
bits 23:20 name the destination widget, and bits 16:0 become destination
address bits 47:31. The destination address is::

    (direct_map[16:0] << 31) | (pci_address & 0x7fffffff)

The Linux IP35 port programs the master widget shifted left by 20, a
*software expectation* that agrees. The runtime mask keeps only these two
fields; other bits are logged and cleared, an *approximation*.

The swap control for this window is the requesting slot's Device bit 19,
a per-device setting, not an address bit. With the bit set, the model
moves bytes unchanged. With it clear, each byte moves to address XOR 3,
reversing every 32-bit word, one write per word as for 64-bit direct
DMA below. This is the sense of the Bridge's ``SWAP_DIRECT`` bit and
of the XBridge's bit 19: set gives a byte stream and clear reverses
(:src:`bridge-asic-spec-4.0 p. 41-43`, Table 36, and Appendix A;
:ref:`sgi-bridge-dma-byte-order`; :ref:`sgi-xbridge-dma-placement`),
*established* for the Bridge. The public driver sets bit 19 for a
byte-stream request and clears it for a word-values request on PIC
(``pcibr_dvr.c``, with the flags in ``pciio.h``), a *software
expectation*. IRIX 6.5.30 writes bit 19 clear in all four Device
registers of both heads, the IOC4's included, a *software expectation*
read off a model run of the guest, which shows what the guest writes and
not what silicon does. That PIC silicon follows the Bridge is *inferred*.

The Bridge and XBridge state the sense with control bit 9 set, and the
Bridge swaps the two meanings with it clear: Appendix A's little-endian
tables keep a word's bytes in their lanes on a clear swap bit and reverse
them on a set one (:src:`bridge-asic-spec-4.0 p. 131-146`, Tables 81, 83
and 91, against Tables 65 and 73; Control bit 9 is the system's byte order,
Table 11). The tables run from the system bus to PCI only, so using their
permutation for DMA is *inferred*. In the runtime profiles the model follows
control bit 9 here, an *approximation*; no PIC specification is held. With
bit 9 set a clear bit 19 reverses each word, and with bit 9 clear a clear
bit 19 keeps each byte at its address:

.. list-table::
   :header-rows: 1
   :widths: 20 20 40 20

   * - Control bit 9
     - Device bit 19
     - Each aligned 32-bit word of an ordinary card
     - Rating
   * - set (big-endian)
     - set
     - Keeps byte addresses
     - *software expectation*
   * - set
     - clear
     - Reversed
     - *inferred*
   * - clear (little-endian)
     - clear
     - Keeps byte addresses
     - *software expectation*, *inferred* from the Bridge for why
   * - clear
     - set
     - Reversed
     - *inferred*

The clear-and-clear row rests on SGI's Linux 2.4 for Itanium, whose PROM
leaves bit 9 clear and whose driver layer never asks a PIC for a byte
stream: in the Linux 2.4 SGI SN2 tree, ``arch/ia64/sn/io/snia_if.c`` strips
the byte-stream flag and ``sn2/pcibr/pcibr_dvr.c`` sets bit 19 only on that
flag (no commit is recorded for the tree). Mainline Linux
``arch/ia64/sn/pci/pcibr/pcibr_dma.c`` writes no swap on its 32-bit direct
path (``pcibr_dmatrans_direct32``). A PIC that ignored bit 9 would
hand every little-endian driver word-reversed rings. Nothing observed on a
PIC separates "follows the Bridge" from "always uses the bit-9-set sense", so
the limitation is that the bit-9-clear sense is carried over from the Bridge.
A PIC specification, or a read on silicon of a word-structured ring behind a
PIC with bit 9 clear, would settle it. The qtest
``/sgi-pic/direct-dma-swap-follows-bit9`` runs all four settings. The
64-bit window and the SHub profile do not read bit 9
(:ref:`sgi-pic-direct64`).

Under ``pic-rev3-shub-compat`` the sense is the other one: a set bit
exchanges each word and a clear bit keeps the bytes, as the Altix 350's
qtests encode and its SN2 Linux drivers, which leave the bit clear, rely on
(*inferred*; no source states the SHub lane rule). A self-ordered function is
not treated differently there.

A self-ordered function (:ref:`sgi-pic-pio-lanes`) numbers its own
bytes the other way, so for it a clear bit moves bytes unchanged and a
set bit reverses each word. The IOC4 is one, *inferred* from SGI's
Linux IOC4 drivers. No guest exercises its ring DMA, since IRIX
never advances the transmit produce index (a *software expectation*, seen in
a model run), so only qtests check this. The model reads the property from the
slot's function 0, because the Device register belongs to the slot. PCI
addresses below ``0x80000000`` are not direct: ``0x40000000`` and up is the
mapped window (:ref:`sgi-pic-mapped`) in the runtime profiles, and the rest
log ``LOG_UNIMP`` and are refused.

.. _sgi-pic-mapped:

Mapped DMA
----------

In the runtime profiles PCI addresses ``0x40000000`` to ``0x7fffffff`` are the
page-mapped window, a *software expectation* from the public Linux SN2 PCI
provider (``pcibr_dma.c``, ``pcibr_provider.h``, ``pic.h``;
``PCI32_MAPPED_BASE``). The 1024 translation entries at ``0x10000`` translate
it one page per entry. The page is 4 KiB, or 16 KiB when widget control bit 21
is set (``PCIBR_CTRL_PAGE_SIZE``), which every runtime profile keeps. The
entry index is the window offset divided by the page. An entry holds the
valid flag in bit 0, the target widget in bits 11:8 and the target address in
bits 47:12 (a 16 KiB page ignores bits 13:12). Bits 4:1 (coherence, message
interrupt, prefetch, BAR) are stored and ignored.

The XBridge specification gives an entry its own swap bit, bit 5
(:ref:`sgi-xbridge-ate`); the public Linux header defines bits 0 to 4 only, so
what bit 5 does on a PIC is *unknown* and it is stored with no effect. Linux
instead sets PCI address bit 29 of the address it hands the device, and the
model reads that, with the sense of Device bit 19 in the direct 32-bit
window: a set bit keeps byte addresses and a clear one exchanges each 32-bit
word, and a self-ordered function cancels it (:ref:`sgi-pic-direct32`). Under
``pic-rev3-shub-compat`` the window follows the SHub sense described there
and not this one: a set bit exchanges and a clear bit keeps the bytes, which
is what the Altix 350's tests encode (*inferred*). Whether PIC maps 512 or 1024 entries is *unknown*, as
on the XBridge; the header has 1024 and the model maps them all. The entries'
reset contents are *unknown*; they clear to invalid.

An invalid entry, or an index past the 1024 entries, logs ``LOG_GUEST_ERROR``
and is refused, an *approximation*: what a PIC does with such an address is
*unknown*, and a bus capture or a PIC specification would settle it
(``sgi-pic-test``'s mapped DMA test is the discriminating check here). With the linked transport the packet goes to the direct map's
widget, so an entry that names another widget is refused with ``LOG_UNIMP``,
an *approximation*. A 32-bit access to an entry is unsupported here, where the
Bridge pages serve one at ``+4``.

.. _sgi-pic-direct64:

64-bit direct DMA
-----------------

In the runtime profiles and the enclosure profile a PCI address above 4 GiB
is decoded as a 64-bit direct address. The Linux IP35 port's producer
places the target widget in bits 63:60 and the attribute bits below it over
the physical address (``pci-sgipic.c``), a *software expectation*. The model
reads the fields as:

.. list-table::
   :header-rows: 1
   :widths: 14 30 56

   * - Bits
     - Field
     - Model behaviour
   * - 63:60
     - Destination widget
     - Selects the packet destination. Zero is refused.
   * - 59
     - Prefetch
     - Accepted. Moves only the requested bytes.
   * - 58
     - Precise
     - Accepted. Failures always reach the requester.
   * - 57
     - Virtual channel 1
     - Accepted. Same path as channel 0.
   * - 56
     - Barrier
     - Accepted. Transfers are already synchronous.
   * - 55
     - Swap
     - Set: bytes move unchanged. Clear: byte placement below.
   * - 54
     - Unknown on PIC
     - Refused.
   * - 53:48
     - Undocumented
     - Refused.
   * - 47:0
     - Physical address
     - Sent unchanged. Bit 47 set (Bedrock register space) is refused.

A refusal logs ``LOG_GUEST_ERROR`` with the head, requester device, full
address and reason, and the transfer fails. A transfer that would run
past bit 47 is refused. The direct-map register and Device bit 19 do not
affect 64-bit direct DMA.

The enclosure profile decodes the address the same way and sends the packet
into the crossbar at the PIC's own port, so a transfer to widget 10 reaches
the host's memory. The layout in the table is what the PIC code of the IRIX
6.5.30 IP35 kernel builds, a *software expectation*: it forms the address
from the physical address and the master widget number, sets bits 59 to 55
from its request flags, never sets bits 54:48 and never reads the brick type
on this path (:src:`ip35-pcibr-6.5.30 0x0, 0x32a0, 0x2228`). Whether the
Origin 350 and Tezro kernels use the same code is *unknown*. In PCI-X mode
that code keeps only bits 56 and 55, so the top byte reads ``0xa1`` where PCI
mode gives ``0xa3`` or ``0xaa``; the model accepts both forms and models no
PCI-X mode. The ISP12160 driver loads the card's RAM through an
``0xaa8...`` address, bits 59, 57 and 55 set, and gives it its request and
response queues at ``0xa38...`` (:src:`ip35-ql-6.5.30 0x6488, 0x6ad0,
0x6b7c`). An IRIX guest on the IX-brick model does the same, widget 10 with
bit 55 set (a *software expectation*, seen in a model run). That a PIC decodes
the address this way in hardware, and the reading of bit 33 as a node number,
are *inferred*, from the sibling XBridge and the offset the guest used.
Whether an IX-brick or PX-brick outer PIC differs is *unknown*: no source
describes it, and an IX-brick capture or the vendor's enclosure PIC
documentation would settle it. The ``REQ64#`` sampling and the exchange with
bit 55 clear are carried over unchanged, *inferred* as the rest of this page
has them.

With bit 55 clear the model maps each PCI byte address *a* to memory
address *a* XOR 3, so 32-bit numeric values keep their meaning between a
little-endian device and big-endian memory. A self-ordered function
(:ref:`sgi-pic-direct32`) gets the opposite: bit 55 clear moves its
bytes unchanged and bit 55 set reverses them, except under
``pic-rev3-shub-compat``, which treats it as any other function. This
is *inferred* from the IOC4's own byte numbering and checked only by a
qtest. For a device whose slot
drives ``REQ64#`` and which accepts it at PCI reset, the model uses *a*
XOR 7 instead, reversing each 64-bit doubleword. The board sets the
``REQ64#`` slots through the ``req64-slots-head0`` and
``req64-slots-head1`` properties; the IO9 profiles set it for the
BCM5701 at device 4. The model samples each device's width at the end of
reset.

The model receives a device's transfer as naturally aligned pieces of 1,
2, 4 or 8 bytes, and writes each piece to memory once per data phase it
touches: an aligned 4-byte word, or an 8-byte doubleword for a
``REQ64#`` slot. No aligned field of up to 8 bytes is split between two
writes, and a burst as a whole is not atomic. A partial data phase of 3,
5, 6 or 7 bytes at a ragged end is written as two or three pieces, where
the hardware is expected to write only its enabled bytes in one access,
an *approximation*. Transfers with bit 55 set are cut into the same
pieces.

Under the ``pic-rev3-shub-compat`` profile the sense of bit 55 is reversed:
clear puts each byte at its own address, as for a little-endian processor's
memory, and set applies the exchange above. The Altix 350 selects it, because
its drivers never set bit 55 and expect descriptors to arrive in order. No
source states the net lane rule for this host, so it is *inferred* from that
use. Under the other profiles the placements are as above.

These placements are each an *approximation*. They rest on two software
expectations: the Linux IP35 port's producer, which names bit 55 the
swap attribute (``pci-sgipic.c``), and the IRIX 6.5.30 BCM5701 driver,
which writes big-endian descriptors with the chip's own swap bits
clear. The XBridge uses bit 55 the same way, a byte stream when set and
a byte exchange within each 32-bit or 64-bit data phase when clear, with
no halfword or word swap (:ref:`sgi-xbridge-dma-placement`), and its
DMA write packets carry an enable for each byte, so a ragged end writes
only the enabled bytes. No PIC specification is held, so that data
path and the one-write-per-phase rule are *inferred* for PIC from its
sibling. PIC's physical byte placement, the IO9 ``REQ64#`` wiring and
the real effect of prefetch, precise, barrier and virtual channel are
*unknown*.

.. _sgi-pic-interrupts:

Interrupts
==========

Each head has eight interrupt inputs. The board wires PCI INTx lines to
them: output ``pci-intx`` line ``4 * device + pin`` (INTA is pin 0) goes
to one input of the head. An asserted line with no board wiring logs
``LOG_UNIMP``. The Origin 350, Onyx 350 and Onyx4 host profiles connect
INTA of IOC4 at device 1 to input 0, the ISP12160 at device 3 to input 2
and the BCM5701 at device 4 to input 3. That follows the Linux IP35
port's rule that internal slot *n*, configuration device *n* + 1, uses
input *n*, a *software expectation*. The physical IO9 wiring is
*unknown*. A function behind a bridge on the head raises the bridge's
device line with the pin the bridge swizzle gives, and takes its input by
the same rule at the bridge's device (:ref:`sgi-ti-pci2050-placement`).

The IO9's functions take their input from one rule, shared by the catalogue
generator and the machine builder. For configuration device *d* from 1 to 4,
INTA and INTC reach input *d* - 1, *inferred* from the Linux IP35 port's
device-minus-one convention for INTA. The model sends INTB and INTD to
(*d* - 1) XOR 4, the rule a head with no IO9 below uses. That is an
*approximation*: the board wiring of INTB and INTD is *unknown*, and the
Linux Origin 350 port differs for those two pins (see the next paragraph).
A catalogue input that disagrees with the rule is refused, and so is any pin
but INTA for the IOC4, ISP12160, BCM5701 and ICE1724: only the NEC USB card
(:ref:`sgi-nec-usb-hcd-placement`) raises other pins. Lines that reach one
input, such as INTA and INTC of a card, are OR-ed there, so the input stays
high until every line is low. This replaces the earlier rule that accepted
only INTA of each device.

A head with no IO9 (a free head of a Tezro or Origin 350) has no
catalogue wiring, so the machine wires its pins to the Bedrock itself.
For configuration device *d* from 1 to 4, INTA and INTC reach input
*d* - 1, and INTB and INTD reach (*d* - 1) XOR 4. The INTA route is
*inferred* board wiring. The INTB and INTD route follows IRIX, OpenBSD
and SN2 convention, a *software expectation*; the Linux Origin 350 port
differs. Wiring both is an *approximation*: no capture shows a free-head
input raising an interrupt.

Status bits 7:0 follow the input levels, a *software expectation* from
:re:`chips devices/pic/README.md#interrupt-packets-edge-only-delivery-recovery-by-software
@43820f51e94b; software expectation; software`. A rising input sends a set
packet if enabled. Enabling an input that is already high sends one set
packet. If the mode bit is set, a falling input sends a clear packet;
OpenBSD enables it this way. Changing mode or destination sends nothing.

Writing the interrupt clear register neither changes pin levels nor
resends packets. SGI's design revision 01 table assigns bits 5:0 to
error groups (:re:`chips devices/pic/registers-extra.md#word-int_reset_reg
@43820f51e94b; established; spec page`). Applying that layout to revision
3 is *inferred*. Of the errors the model raises, bit 0 clears the PCI
master timeout (status bit 11) and bit 3 clears the invalid address
(status bit 24). The other groups and the multiple-error clear have no
modelled errors to clear. OpenBSD also clears individual errors by
writing their status bits, a *software expectation*. A write can combine
both forms. Any write clears the error view at ``0x170``.

A destination register holds the Bedrock interrupt level (the vector) in
bits 55:48 and the target address in bits 47:0, a *software expectation*.
IRIX 6.5.30 sets the two fields with separate read-modify-writes and
never writes bits 63:56. SGI's Linux 2.4 stores the whole word with bits
63:56 zero. SGI's Linux 5.3 retargets only bits 47:0. No software that
we hold reads bits 63:56, so the model stores them and ignores them;
what the chip does with them is *unknown*. The head writes an eight-byte big-endian packet
to that address: ``0x100 | level`` to set, ``level`` to clear, also with a
target that is not a Bedrock, because no source gives another form,
*inferred*. Levels
outside 7 to 127 are refused with ``LOG_GUEST_ERROR`` before any packet
is sent. The Linux IP35 port allocates levels above 6, a *software
expectation*. Bit 6 of the value selects the Bedrock pending bank and
bit 8 sets or clears, *established* on :ref:`sgi-bedrock-pi-interrupts`.
A destination the Bedrock
refuses also logs ``LOG_GUEST_ERROR``. Every packet logs ``LOG_UNIMP``
with its destination. The packet format and address use are each an *approximation*:
PIC's physical interrupt packet is *unknown*.

An OpenBSD account of Origin 350 bring-up reports that interrupts stopped
when the destination was truncated to 32 bits and resumed when all 64
bits were written (:src:`miod-openbsd-sgi-story part 5`), *observed*. The
model keeps all 64 bits.

.. _sgi-pic-force:

Force registers
---------------

Each input *n* has two write-only force registers, force-always at
``0x180 + 8n`` and force-with-pin at ``0x1c0 + 8n``, named in the Linux
IA64 PIC header (``pic.h``), a *software expectation*. A write ignores
its data and sends input *n*'s set packet to its destination without a
new edge: force-always whatever the input's level, force-with-pin only
while the input is high. Neither changes the status register. Both views
accept the write: a 64-bit write at the register and, in the runtime
profiles, a 32-bit processor write at ``+4``. Reads return zero, log
``LOG_UNIMP`` and send nothing.

The Linux SN2 PIC driver writes force-with-pin at the end of each
interrupt dispatch (``pcibr_intr.c``), a *software expectation*, so an
input still high after its handler runs is serviced again. The register
behaviour is *inferred* from the XBridge, whose force registers sit at
the same offsets (:ref:`sgi-xbridge-interrupts`); no PIC specification
is held. Whether a force reaches a disabled input is *unknown*. The
model sends nothing and logs ``LOG_UNIMP``, an *approximation*, as the
XBridge model does, except for force-always under the
``pic-rev3-shub-compat`` profile (see the Bridge page). A delivered force
updates the input's Bedrock level source the same way a rising edge does (:ref:`sgi-pic-reassert`).

.. _sgi-pic-reassert:

Held inputs
-----------

A PCI device keeps its line high until serviced, but a PIC sends one set
packet per rising edge. If the processor clears the Bedrock pending bit
while the line is still high, no new edge arrives. The model therefore
registers each delivered, enabled and still-high input as a level source
with the Bedrock processor interface chosen by destination bit 21. When
the processor clears that pending bit, the Bedrock sets it again 1 ms of
virtual time later, while the source stays active. Lowering, disabling
or re-targeting the input removes the source. This is an *approximation*:
the 1 ms delay is a model choice placed after the IRIX 6.5.30 kernel's
rapid clear sequence, not a measured latency, and what revision-3 PIC
does when a cleared input stays high is *unknown*. A destination
rewrite while an input stays high loses the source until the next edge
or force; the public drivers program destinations before enabling inputs.

The drivers' own way to service a held input is the force-with-pin write
at the end of each dispatch (:ref:`sgi-pic-force`). The model keeps both
mechanisms; the 1 ms re-set has no hardware source.

.. _sgi-pic-error-interrupt:

Link-error interrupt
--------------------

The Linux IA64 PIC header marks the link-side error address at ``0x78``
read-only. The stock IP35 PROM enables status bit 24, which OpenBSD
names the invalid-address error, then writes the 32-bit word at
``+0x7c``, a *software expectation* seen in a model run.

In the runtime profiles and the enclosure profile a 32-bit processor
write at ``+0x7c`` stores nothing and sets status bit 24. If bit 24 is
enabled, every such write sends one set packet, even while the status bit
stays set. Enabling bit
24 later does not replay an earlier error; writing bit 24 to ``0x110``
clears it. The packet carries ``0x100 | n``, where *n* is the host-error
field at ``0x128``; values above 127 are refused and logged. The
destination comes from the widget destination registers at ``0x30`` and
``0x38``. Software disagrees on their layout. The stock IP35 PROM and
SGI's Linux 2.4 treat them as a pair of 32-bit registers: upper at
``0x30`` (stores land at ``+0x34``) with address bits 47:32 in bits 15:0,
and lower at ``0x38`` (stores land at ``+0x3c``) with address bits 31:0.
IRIX 6.5.30 treats ``0x38`` as one 64-bit register with the target widget
in bits 51:48 and the address in bits 47:0. Which one the chip implements
is *unknown*. The model follows IRIX for the target field, a *software
expectation*, and still accepts the pair form because the stock PROM
uses it:

- If the lower word's bits 47:32 are nonzero, the address is its bits
  47:0, when the upper word's bits 15:0 are zero or equal to those bits.
- If the lower word's bits 47:32 are zero, the address is the upper
  word's bits 15:0 above the lower 32 bits.
- Lower-word bits 51:48 hold the target widget. The model stores them and
  routes by the address alone, an *approximation*. Under the SHub profile
  in an enclosure they are also the host widget id
  (:ref:`sgi-pic-ixbrick`).
- Conflicting high fields, lower-word bits 63:52, upper-word bits above 31
  and a zero address are refused with ``LOG_GUEST_ERROR``. The status bit
  stays set.

The pair form and the address selection are an *approximation* chosen for
the stock PROM. Upper-word bits 31:16 are stored and ignored. OpenBSD puts
the target widget in lower-word bits 63:48; the model accepts that form
only for widgets 0 to 15, which fit bits 51:48. Every other access at
``0x78`` and ``+0x7c`` is unsupported.

.. _sgi-pic-pxbow:

Widget 0
========

The IP53 board has no :term:`Crossbow`, but software expects one at widget 0.
Public Linux headers name the IP53 crossbar PXBOW, with manufacturer 0
and part ``0xd100``, a *software expectation*. In the runtime profiles
the PIC owns an ``sgi-xbow`` child that answers as widget 0 with that
identity and revision 5, connects the host widget (11, or 10 on
Tezro) to the PIC's widget, and carries processor I/O to the PIC
(:doc:`xbow`). Reusing the Crossbow model is an *approximation*: PXBOW's
register set, revision and routing
are *unknown*. The ``pxbow-revision``, ``pxbow-host-widget`` and
``pxbow-pic-widget`` properties set it. Every runtime PIC builds this
child, but a machine maps only one as widget 0: when a machine has two
PICs, as the Tezro two/four-processor board does, the PXBOW of the PIC
that carries IO9 is widget 0.

The stock IP35 PROM's crossbar check stores to the two read-only error
address registers and expects each store to complete with the
register-access error set, a *software expectation*. The PXBOW child
completes such a store and records the access error
(``complete-posted-error-address-writes``). The XBridge's built-in
crossbar does the same: it completes every store and latches the access
error for one it does not decode. Only the Crossbow of the Origin 2000
and Octane refuses the store. The evidence for completion on the IP53
crossbar is the model's own note that a real deskside Tezro passes the
PROM check; no public capture of that check is cited, so limiting
completion to these crossbars is an *approximation*, and whether those
addresses are registers is *unknown*.

.. _sgi-pic-ixbrick:

IX-brick under a SHub
=====================

The Altix 3000 IX-brick holds three PICs. The middle one meets the brick's
two XIO connectors on its ports A and B, and the bottom and top PICs each
hang off it by one link (*established*, as drawn: :src:`007-4604-001 p. 4`,
and the Altix 3000 User's Guide 007-4579-001 Figure 6-2, printed p. 113).
The middle PIC is widget 15 and drives buses 3 and 4, the bottom is widget 12
on buses 1 and 2, and the top is widget 13 on buses 5 and 6 (*established*,
as drawn: the Linux porting guide 007-4520-006, printed pp. 38, 52 and 54).
Those readings are in the chips repository's ``platforms/sn2/altix-3000.md``
and ``platforms/bricks/ixbrick.md``, commits ``f400a1b`` and ``d2be695``.

XIO 10 is port A, to node 0, and XIO 11 is port B, to node 1 (*established*,
as drawn for the PX-brick's back panel, 007-4520-006 Figure 5-1, printed
p. 52; *inferred* for the IX-brick, which the figure does not show). The rear
view puts connector XIO 10 between buses 2 and 3 and XIO 11 between buses 4
and 5 (007-4579-001 Figure 6-6, printed p. 120): that is where each cable
enters, not which PIC it reaches, so the model joins both connectors to the
middle PIC. Both connectors can join one compute brick, and the second can join
a different one (:src:`007-4604-001 p. 10`, *established*).

The model builds the brick from three PICs on ``pic-rev3-shub-compat`` with
``enclosure=on``: the SHub profile's behaviour at the PIC, and the
enclosure's transport of :ref:`sgi-sn-family-ixpx` for its packets. The
middle PIC builds the enclosure
crossbar with host port A on crossbar port 10, the bottom PIC on port 12, the
top on 13 and its own heads on 15, and ``sgi_pic_enclosure_add_host_b()`` adds
host port B on port 11. Reading the port letters as hex digits follows the
Origin 3000 enclosure model and is an *approximation*, not a measured board.
Every processor access, DMA and interrupt crosses the crossbar. A PIC's packets
enter at its own port and reach the SHub as packets from that widget, so the
SHub's inbound access register governs each PIC, an *approximation*.

Each host port is one SHub's XIO port. A SHub reaches the PICs through its own
widget windows, which ``sgi_pic_enclosure_host_view()`` fills with views of
the crossbar entered by that SHub's port: the crossbar's status register
names the port an access came in by. Both hosts reach every PIC at once. Whether
hardware lets two hosts share a brick that way is *unknown*.

The stock SAL 5.04 PROM aims all three PICs of an IX-brick at one target:
each head's ``+0x38`` takes the host hub's own widget id in bits 51:48, once
per bus, a *software expectation* (chips ``devices/pic/README.md`` at
``ca8d2099`` and ``4165e5f0``, read from the PROM image). That bits 47:0 hold
the error-interrupt address is *inferred*. The PROM stores the register twice
per call, first with the field clear and then with the final value, so the
field reads 0 between the two writes. The middle and outer PICs do not
differ, and ``int_device`` at ``+0x120`` holds the PCI slot per pin. The two
PROM accessors write no other register that picks a host port, a *software
expectation*; inline stores to ``+0x38`` were not searched for. That the
field also steers pin interrupts and the error interrupt is *inferred*. The
model sends every interrupt packet of a head, pin or error, out of the host
port the field names. The number a real crossbar assigns is *unknown*; 0xa
for a host on XIO 10 and 0xb on XIO 11 is *inferred*. The PROM prefers the
0xa link (at ``0xffaaf970``, a *software expectation*) and skips a widget
scan unless the node's own widget id is 10, which makes 0xa the *inferred*
default. A field of zero, including between the two writes, uses
``pxbow-host-widget``, the property that already names each PIC's host widget
(0xa by default). The SHub that owns the port takes the packet: its own
interrupt path delivers it, or sends it on over the network when the
:term:`NASID` is another node's. A widget id that is no host port logs
``LOG_GUEST_ERROR`` and drops the packet. The catalogue records no such port,
so the test fixture sets ``pxbow-host-widget`` to 0xb on the PIC whose
interrupts leave by host port B; the machine builder leaves it at 0xa. A PIC's 32-bit direct DMA names its
host port in the widget field of the direct-map register
(:ref:`sgi-pic-direct32`), so two PICs can work through different hosts.

The IO9 is on head 0 of the bottom PIC, which the model takes as bus 1: the
IX-brick's head-to-bus mapping is *unknown*, and head 0 drives the
lower-numbered bus, as in the Origin 3000 enclosure model. It carries an IOC4
at device 1, an ISP12160 and a BCM5701. The IOC4 is device 1 because the
porting guide labels it "Bus 1 Slot 1" (Figure 2-3, printed p. 19), and
reading that label as a device number is *inferred*. The IOC4 block is drawn
as one IOC4 FPGA ASIC (007-4579-001 Figure 6-3, printed p. 115); the model
has one IOC4 and the FPGA's role is *unknown*. The BCM5701 is *established*, as
drawn, in the same figure. That the SCSI part is an ISP12160 is *inferred*
from the Origin 350's IO9 and from a public Altix hardware listing. The
BCM5701 is present only when a ``-nic`` names a ``bcm570x``, as on the Altix
350.

The sources disagree about the SCSI and Ethernet device numbers. The porting
guide's figure labels the Ethernet "Bus 1 Slot 3" and the SCSI "Bus 1 Slot 4".
The Origin 350's IO9 capture, read with its one-device offset, and the Altix
hardware listing both put the SCSI at device 3 and the Ethernet at device 4
(chips ``platforms/sn2/altix-3000.md``, commit ``d2be695``). A console capture
of an Altix 3300 with one IX-brick, a Usenet post of 2005, lists the IOC4 at
device 1, the SCSI at 3 and the Ethernet at 4, so the order is *observed* on
that one capture (chips ``platforms/sn2/altix-3000.md@61e2402a``, a reading
not yet independently reviewed), as the :ref:`altix3000` page rates it.
``io9-ethernet-first`` selects it: off puts the SCSI at 3 and the Ethernet at
4, as the capture does, and on reverses them for debugging. A second post,
of an Altix with an IO9 of unstated brick type, agrees on devices 1, 3 and 4.

The model wires the IO9's INTx lines as the Altix 350 riser does: INTA and
INTC of device *d* reach input *d* - 1 of head 0, INTB and INTD reach
input (*d* + 3) & 7, joined by an OR gate per input. The stock Altix 350 PROM
expects that rule of its riser, a *software expectation*, and carrying it to
this brick is *inferred*. The wiring of the other slots is
*unknown*, so the model fits nothing else on any bus.

A bus runs at 133 MHz with one card and 100 MHz with two
(:src:`007-4604-001 pp. 11-14`, *established*), and the IO9's bus 1 is a
66 MHz PCI bus (007-4520-006 p. 38, chips ``platforms/sn2/altix-3000.md``
at ``f400a1b``, *established*). The model has no bus speed or PCI-X mode,
so none is visible.

.. _sgi-pic-reset:

Reset
=====

No public source gives a PIC reset table, and the drivers program
interrupt enables, device maps, the direct map and request RAM
themselves after firmware. On reset each head clears every register, the
request RAM, its input state and its held-input sources, then loads the
identity word and, in the runtime profiles and the enclosure profile, the
control, timeout and Device values in the register table. The
unsupported-access log limit also resets. Each device's ``REQ64#`` width is
sampled at the end of reset. All reset values are each an *approximation*;
warm-reset scope and whether request RAM survives reset are *unknown*.

.. _sgi-pic-migration:

Migration
=========

Each head migrates its registers, request RAM, input levels, packet
counters and its unsupported-access log count, and under the runtime profiles
its translation entries in the ``ate-dma`` subsection. The PIC migrates no
mutable state of its own, but records its transport, interrupt mode,
profile, PXBOW composition, processor-lane policy, 64-bit DMA policy and
``REQ64#`` slots, and refuses a stream
whose values differ from the destination. Identity reads are computed
from the profile, so a stream cannot change them. The device loads
PIC stream versions 1 to 9. An older stream lacks the newer policy
fields, which load as their earlier defaults, and a destination whose
policy differs refuses it. A stream from before the enclosure profile took
the processor-lane rule or 64-bit direct DMA is refused for that profile.
Only migration between identical builds is supported. The ``enclosure``
property, the host ports and the IO9 order are not recorded: the machines
that use them do not migrate.

.. _sgi-pic-limits:

Model limits
============

- No PCI-X bus mode, split transactions or PCI-X error registers.
  Accesses to ``0x600``-``0x638`` log ``LOG_UNIMP``.
- Under the SHub profile in an IX-brick, no bus speed, no hot plug, no
  card beyond the IO9 and no link state or credit on the host ports.
- Translated DMA is modelled in the runtime profiles only. The entries'
  parity view is unsupported, and PCI DMA below ``0x40000000`` (everywhere
  below ``0x80000000`` in the fixture profile) logs ``LOG_UNIMP``.
- No PIC PCI function at device 0 outside the fixture.
- Widget status, the device-to-pin map, the flush register's ordering,
  the request timeout and write-request RAM have no effect.
- The interrupt-acknowledge cycle and the direct PCI I/O window do not
  exist.
- Unsupported register accesses log ``LOG_UNIMP``, up to 32 per head
  until reset; reads return 0. Misaligned control accesses are refused by
  the memory core and log under ``LOG_INVALID_MEM``. Accesses to the
  guard after head 1's last short window log ``LOG_GUEST_ERROR``.
- A failed access through the large PCI memory windows logs
  ``LOG_UNIMP`` under the same 32-per-head limit; a failed read returns
  0. The short windows log ``LOG_GUEST_ERROR`` instead, without a limit.
- PCI transaction failures never set PIC status or send an error
  interrupt.
- On the Altix 350 the stock SAL 5.04 PROM writes the host widget id into
  ``+0x38`` bits 51:48 of both heads (``0x000a000000000000`` after the PROM
  reaches the EFI shell, two runs), in a model run. The 350 has no
  enclosure, so the error destination still refuses bits above 47. Only a
  32-bit write at ``+0x7c`` with status bit 24 enabled reaches that refusal,
  and the PROM's boot to the shell makes none, a *software expectation* from
  reading the model and the chips PIC notes. Whether Linux or the SAL ever
  makes that write is *unknown*.
- Control bit 9 sets the processor view and the 32-bit direct DMA sense of
  the Bedrock runtime profiles, but not the 64-bit window or the SHub
  profile (:ref:`sgi-pic-little-endian`, :ref:`sgi-pic-direct32`).
- The stock IP35 PROM's bridge checks shape several reset values and
  the processor word view; a passing PROM run shows the model satisfies
  that software, not that the values are right.

.. _sgi-pic-tests:

Tests
=====

``tests/qtest/sgi-pic-test.c`` covers both heads and both views: the identity
word on both widths and its migration, configuration windows, type-1 cycles and
slot bounds, register widths and unsupported registers, the processor word
view, the widget timeout and destination slots, the runtime reset values, the
short windows with their attribute refusals and boundaries, processor byte
lanes against conventional devices and under the swap bits. It also covers the IOC4 and the ISP12160,
32-bit and 64-bit direct DMA with the 32-bit swap sense (the case
``/sgi-pic/direct-dma-swap-follows-bit9`` runs it at each control bit 9
setting), the attribute matrix, requester width and refusals, swapped transfers written a data phase at a time, interrupt pins,
edges, clear and enable effects, the force registers on both views, packets to
a Bedrock, held-input reassertion with migration, the link-error interrupt, the
direct-map mask, and migration between matching and mismatched profiles and
older stream versions.

``tests/qtest/sgi-pic-test.c`` also builds an IX-brick under two SHubs on the
``ia64`` target, with a test machine that wires the crossbar, both host ports
and the IO9. It covers each host port's own link into the crossbar, both
hosts reaching the same PICs, the IO9's three functions in both device orders
and without a NIC, the IOC4's interrupt reaching a SHub's processor through
the PIC, an interrupt and 32-bit and 64-bit direct DMA transfers reaching the
SHub of the port they leave by (port 10 aimed at node 1's memory too), the
host widget id in ``+0x38``, stored in two writes, steering a pin interrupt
and an error interrupt to either SHub, a cleared field and the gap between
the two writes falling back to the property, error addresses above bit 51, the
refused property values, and the refusals of a crossbar on the SHub profile
without ``enclosure`` and of ``enclosure`` on another profile. Translated DMA
through the crossbar has no test.

``tests/qtest/sgi-pic-little-endian-test.c`` runs the processor view with control
bit 9 clear, from both processor orders: lanes through a short and a large
window, the register and word views, configuration registers, the IOC4's
mirrored lanes and the ISP12160's halfwords. It also checks that the SHub
profile ignores the bit and that a reset sets it again.

``tests/qtest/sn-builder-test.c`` builds IP53 machines with one and two
PICs and IO9 on either head, and checks reset, independent per-widget
state and composition migration. It also checks the processor byte lanes
and the IOC4 behind the IX-brick and PX-brick enclosure, their 64-bit
direct DMA, and refuses a stream from before they took those rules. The
functional test ``tests/functional/mips64/test_irix_io9_tg_perf.py`` runs
IRIX 6.5.30 network traffic through the BCM5701 behind PIC head 0 on the
``origin350`` machine.
