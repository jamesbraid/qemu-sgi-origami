.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-odyssey:

=====================
VPro: graphics boards
=====================

Used in :ref:`sgi-ip30` (Octane2, and the Octane on request),
:ref:`sgi-ip35` (Fuel) and :ref:`sgi-ip53` (Onyx 350, Tezro). The Onyx
3000 V-brick holds V12 boards (*established*, :src:`007-4264-002 p. 10`);
it is described on :ref:`sgi-bricks`, and the Onyx 3000 builds it
(:ref:`sgi-sn-family-vbrick`). VPro is the graphics family SGI sold as V6, V8, V10 and V12. SGI's upgrade guide
fits it to both the Octane and the Octane2, given :term:`Crossbow` 1.4 and the ER
power supply (:src:`007-4210-003 preface`), *established*. Published
inventories name Octane V6, V8, V10 and V12 boards and a Fuel V10,
*observed* (:ref:`sgi-odyssey-identity`). The model places it in the
Octane2, Fuel, Tezro and Onyx 350 machines, and in the Octane only on
request (:ref:`sgi-odyssey-placement`). Each board is one :term:`XIO` widget whose
graphics engine gfxinfo calls BUZZ and whose display back end it calls
PB&J. QEMU models the board as ``sgi-odyssey`` in
``hw/misc/sgi-odyssey.c``, with the optional Mesa drawing path in
``hw/misc/sgi-odyssey-native-mesa.c``. No register specification of any
VPro board is public. The model is a functional profile built from the
public OpenBSD console driver, published inventories of real boards and
the behaviour of the shipped IRIX 6.5.30 kernel, X server and GL library.
It describes no particular ASIC stepping. The graphics overview keeps a
short summary (:ref:`sgi-graphics-odyssey`).

.. seealso::

   Platform pages: :ref:`sgi-ip30`, :ref:`sgi-ip35`, :ref:`sgi-ip53`.

Facts are rated as described in :ref:`sgi-ratings`. Most register
behaviour here is *approximation* or *software expectation*: it shows
what the stock software asks of the board and what the model answers,
not what the board does.

.. _sgi-odyssey-sources:

Sources
=======

- OpenBSD ``sys/arch/sgi/xbow/odysseyreg.h``, ``odyssey.c`` and
  ``xbowdevs`` at ``2df91d80c104``, as software expectations: the mapped
  aperture, the command and data FIFO ports, two status registers, the
  console's fill, copy and glyph command words, and the widget identity.
- Linux ``arch/mips/include/asm/xtalk/xwidget.h`` at ``2f9060b1db4a``,
  as a software expectation: the widget manufacturer and part names.
- The *Octane/Octane2 VPro Graphics Upgrade Kit Installation Guide*,
  :src:`007-4210-003 preface`: VPro in the Octane and Octane2, and
  the Crossbow and power-supply conditions.
- Published inventories and gfxinfo listings of real boards:
  :src:`usenet-1154846834` (an Octane2 V12),
  :src:`usenet-au03s8` (an Octane V6),
  :src:`usenet-1131341991` (an Octane V6 inventory),
  :src:`usenet-3fef80f1` (an Octane V8 inventory),
  :src:`usenet-hvh0d` (an Octane V10 board name) and
  :src:`tingo-fuel-irix-console gfxinfo` (a Fuel V10).
- The IRIX 6.5.30 IP30 kernel, gfxinfo, hinv, X server and GL library,
  read as shipped binaries, as software expectations. This page credits
  them only for the identity and memory-word decode, the back-end
  version word, the id-plane layout, the shadow-page replay layout, the
  backing-store transfer forms, the ``0x0a5a`` fence word, one DMA
  header bit, and the compositor probe's address bytes and acknowledge-bit
  reading. Every other register role on this
  page is stated as what the model does.
- Reference frames rendered by the board vendor's own software model of the
  board, the diagnostics' expected values, which SGI shipped as pass/fail
  checksums for real boards. A board is expected to meet them, and that step
  makes every fact drawn from them *inferred* for the board and no better.
  This page credits them for the vertex snap, the colour store and the blend
  residue (:ref:`sgi-odyssey-raster-rules`).
- The odsy reverse-engineering notes, :src:`odsy 4125a7efd4ed`: the raster,
  numeric-format and display-timing notes and the V10 measurements. The
  published sources they rest on are the 12-bit VPro white paper
  (:src:`sgi-vpro-12bit-whitepaper-j13937`) and a patent on the raster unit
  (:src:`us-patent-6259460`).
- The iris emulator, :src:`iris 9bc81b050881`, ``src/dev/odyssey``. It is an
  emulator, so it shows what its model does and nothing about the board.
  This page cites it for the arithmetic of its VPro back end and its
  timing, never as evidence for a rating.
- The smoothed-line readings of a real V10 in an Octane2, recorded in odsy
  ``devices/buzz/measured.md`` (:ref:`sgi-odyssey-v10-lines`). The raw
  readbacks are not saved where this page can cite them, so each reading is
  *inferred*.
- The same software run on the model, recorded with QEMU's
  ``sgi_odyssey_mmio`` trace event: what the guest sent the model, not
  what a board does.
- The reference Octane2's inventory and gfxinfo listing
  (:ref:`sgi-measured-octane2-hinv`) and three register reads of its V12
  (:ref:`sgi-odyssey-measurements`).

.. _sgi-odyssey-identity:

Products and identity
=====================

The board answers the XIO widget identity with manufacturer ``0x023``
and part ``0xc013``, a *software expectation* from OpenBSD ``xbowdevs``
and Linux ``xwidget.h`` (:ref:`sgi-graphics-widget-identities`). The
identity names the family. It does not select V6, V8, V10 or V12. The
model builds the word as revision in bits 31:28, part in bits 27:12,
manufacturer in bits 11:1 and bit 0 set, so a V12 reads ``0xac013047``.
The reference Octane2's V12 reads exactly that word
(:ref:`sgi-odyssey-measurements`), so bit 0 set and revision 10 are
*established* for that board. For the other products bit 0 set remains
an *approximation*.

The IRIX 6.5.30 kernel turns widget revisions 1 to 3 into a BUZZ A part and 9
to 15 into a BUZZ B part. The kernel rejects 0 and 4 to 8. gfxinfo prints the
minor number as the revision's offset less one, so revision 2 is A.1 and
revision 10 is B.1. hinv names the board from the generation and the memory
size: A with 32 MB is V6, A with 128 MB V8, B with 32 MB V10 and B with 128 MB
V12. Each of the three is a *software expectation* of the shipped IRIX 6.5.30
binaries; what gfxinfo and hinv print on a real machine is *observed* where the
table below cites a capture.

The ``product`` property selects one board. It sets the revision, memory
size, bank count, back-end version and identity record together:

.. list-table::
   :header-rows: 1

   * - ``product``
     - Revision
     - gfxinfo BUZZ
     - Memory
     - Banks
     - PB&J
     - Identity record
     - Basis
   * - ``v6``
     - 2
     - A.1
     - 32 MB
     - 2
     - 1
     - ``ODY32``
     - BUZZ A.1, PB&J 1 and 32 MB *observed*
       (:src:`usenet-au03s8`); board name *observed*
       (:src:`usenet-1131341991`). Two banks *inferred*.
   * - ``v8``
     - 2
     - A.1
     - 128 MB
     - 4
     - 1
     - ``ODY128``
     - Board name *observed* (:src:`usenet-3fef80f1`). Revision, banks
       and PB&J *inferred* from the generation and size; no V8 gfxinfo
       listing was found.
   * - ``v10``
     - 10
     - B.1
     - 32 MB
     - 2
     - 1
     - ``ODY32VERSIONB``
     - B.1, PB&J 1 and 32 MB *observed* on a Fuel V10
       (:src:`tingo-fuel-irix-console gfxinfo`); Octane board name
       *observed* (:src:`usenet-hvh0d`). Two banks *inferred*.
   * - ``v12``
     - 10
     - B.1
     - 128 MB
     - 4
     - 1
     - ``ODY128VERSIONB``
     - B.1, PB&J 1, 128 MB, four banks and CAS latency 3 *observed*
       (:src:`usenet-1154846834`); revision 10, the memory word and the
       gfxinfo values *established* on the reference Octane2
       (:ref:`sgi-odyssey-measurements`).

gfxinfo prints a fixed ``Banks: 2, CAS latency: 3`` line for any 32 MB
board and does not read those fields, so the 32 MB boards' two banks
are *inferred*. Every product is CAS latency 3. Whether every board
of one product shares a revision is *unknown*; each product's revision
is a model choice within its generation (*approximation*), and for the
V12 it matches the one measured board.
The identity records name the Octane boards. Fuel and Tezro boards are
other assemblies, and the model answers the Octane name on them too
(*approximation*).

Without ``product`` the device takes its own defaults, the V12 values,
and the ``revision``, ``memory-size``, ``memory-banks``, ``cas-latency``
and ``backend-version`` properties set each field alone. Realize refuses
a revision wider than four bits, a size other than 32, 64 or 128 MB, a
bank count other than 2 or 4 and a latency other than 2 or 3. The
machines' graphics catalogue offers only ``product=v12``; the other
products need ``x-uncatalogued-graphics=on`` on the machine
(:ref:`sgi-sn-graphics-pipes`).

The catalogue's ``gpu`` setting turns on ``x-gpu`` (host GPU drawing,
off by default) on every fitted board; it is rated *model capability, not
hardware*.

.. _sgi-odyssey-placement:

Placement
=========

A VPro board is a widget on a crossbar port. The machine owns the
routing, interrupt delivery and DMA reach; the board owns its widget
registers, memory and display.

.. list-table::
   :header-rows: 1

   * - Machine
     - Port
     - Default
     - Basis
   * - ``octane2``
     - Crossbow widget 11
     - V12
     - *established* on the reference Octane2, whose inventory shows a
       V12 at widget 11 (:ref:`sgi-measured-octane2-hinv`).
   * - ``octane``
     - Crossbow widget 11
     - none: the catalogue refuses VPro, and
       ``x-uncatalogued-graphics=on`` places any product
     - The upgrade guide asks for Crossbow 1.4 and the ER supply
       (:src:`007-4210-003 preface`, *established*), which this
       machine's Crossbow revision and supply do not present
       (:ref:`sgi-ip30-graphics`).
   * - ``fuel``
     - :term:`XBridge` widget 13
     - V12
     - Widget 13 *observed* in a Fuel inventory
       (:src:`tingo-fuel-irix-console`). The published board is a V10;
       the V12 default is a model choice.
   * - ``onyx350`` and ``tezro``, on either node board and, on
       ``tezro``, either interface board
     - :term:`PIC` widget 12
     - none
     - Optional, ``slot=widget-12``. The IP53 page takes widget 12
       from published Tezro and Onyx 350 inventories (:ref:`sgi-ip53`);
       none is in the source registry, so here it is a model choice
       (*approximation*).

On the Octane2 the processor reaches the board through the short
window at physical ``0x1b000000`` and the long window at
``0xb000000000`` (:ref:`sgi-ip30-graphics`). On the :term:`SN1` machines a
processor store that the processor interface marks as counted returns
one graphics credit through the ``pi`` link after the board takes it.

.. _sgi-odyssey-registers:

Register map
============

The board decodes a ``0x410000``-byte aperture at widget offset zero,
big-endian. OpenBSD maps ``0x410000`` bytes there
(``odysseyreg.h``, a *software expectation*). IRIX 6.5.30 maps
``0x401000``; the difference is *unknown*, and the model covers the
larger one. A mapped aperture is not evidence of a linear framebuffer.

Every reset value below is the model's choice (*approximation*) unless
the notes say otherwise. Widths are bits. The configuration block below
``0x60`` takes an aligned 64-bit access or an aligned 32-bit access to
either half. The FIFO and port rows take the widths their row gives;
every other register takes aligned 32-bit accesses only.

.. sgi-registers: base=0x2000d000000 lane=4/0x60
   skip=0x0:see-notes,0x20:widget-number,0x106c:per-product bios=blank
   expect=0x233a08:0x400000,0x233c08:0x400000
   qemu="-M fuel,x-uncatalogued-graphics=on -cpu R14000 -smp 1 -m 512M -S -device sgi-odyssey,slot=widget-13"

.. list-table::
   :header-rows: 1

   * - Offset
     - Name
     - Width
     - Reset
     - Access
     - Notes
   * - ``0x00``
     - Widget identity
     - 32 or 64
     - see notes
     - read-only
     - :ref:`sgi-odyssey-identity`.
   * - ``0x08``, ``0x10``, ``0x18``
     - Status, error address upper and lower
     - 32 or 64
     - ``0``
     - read-only
     - No crosstalk error is ever posted.
   * - ``0x20``
     - Widget control
     - 32 or 64
     - widget number
     - read/write
     - Bits 3:0 reset to the board's own widget number; stored as 32
       bits with no effect.
   * - ``0x28``
     - Request timeout
     - 32 or 64
     - ``0x000fffff``
     - read/write
     - Stored with no effect.
   * - ``0x30``, ``0x38``
     - Interrupt destination upper and lower
     - 32 or 64
     - ``0``
     - read/write
     - Flag interrupt target (:ref:`sgi-odyssey-interrupts`).
   * - ``0x40``
     - Error command
     - 32 or 64
     - ``0``
     - read/write
     - A write acknowledges and reads back zero.
   * - ``0x1004``
     - Memory controller configuration
     - 32
     - none
     - write-only
     - The model stores the word and logs ``LOG_UNIMP`` on the first
       write. It logs ``LOG_GUEST_ERROR`` when the size, bank or latency
       fields disagree with the memory configuration word at ``0x106c``.
   * - ``0x100c``
     - Reset control
     - 32
     - none
     - write-only
     - A write of ``0x200`` or ``0x16d`` resets the board, as
       :ref:`sgi-odyssey-reset` says. A write of 0 does nothing; any other
       value logs ``LOG_UNIMP``.
   * - ``0x1014``
     - Interrupt flags
     - 32
     - ``0x200``
     - read/write
     - A write replaces the flags.
   * - ``0x101c``
     - Interrupt flag clear
     - 32
     - none
     - write-one-to-clear
     -
   * - ``0x1034``, ``0x103c``
     - Interrupt enable set and clear
     - 32
     - ``0``
     - write-one-to-set, write-one-to-clear
     - ``0x1034`` reads the whole mask.
   * - ``0x1044``, ``0x104c``, ``0x1054``
     - Routed destination upper, lower, vectors
     - 32
     - ``0``
     - write-only
     - Softsync, retrace and DMA-done targets.
   * - ``0x1064``
     - Command FIFO status
     - 32
     - ``0x10030000``
     - read-only
     - Constant: enabled, empty, below low water. A measured idle V12
       reads ``0x00034080`` (:ref:`sgi-odyssey-measurements`).
   * - ``0x106c``
     - Memory configuration
     - 32
     - per product
     - read-only
     - :ref:`sgi-odyssey-memory-config`.
   * - ``0x1070``
     - Flow-control configuration
     - 32
     - ``0x0001c000``
     - read/write
     - Stored with no effect.
   * - ``0x1078``, ``0x1088``, ``0x1098``, ``0x10a8``, ``0x10b8``,
       ``0x10c0``
     - BUZZ scratch registers
     - 32
     - ``0``
     - read/write
     - Plain storage.
   * - ``0x107c``
     - Software sync token
     - 32
     - ``0``
     - read/write
     - Plain storage.
   * - ``0x10b4``, ``0x10bc``, ``0x10c4``, ``0x10cc``, ``0x10d4``
     - Swap control
     - 32
     - ``0``
     - read/write
     - :ref:`sgi-odyssey-swaps`.
   * - ``0x10d8``, ``0x10dc``
     - One-wire control
     - 32
     - ``0``
     - read/write
     - Two aliases (:ref:`sgi-odyssey-onewire`).
   * - ``0x4004``, ``0x400c``
     - Context shadow address upper, lower
     - 32
     - ``0``
     - write-only
     - :ref:`sgi-odyssey-context`.
   * - ``0x4034``, ``0x403c``
     - Host-write base upper, lower
     - 32
     - ``0``
     - write-only
     - :ref:`sgi-odyssey-fence`.
   * - ``0x100000``
     - User command FIFO
     - 32 or 64
     - none
     - write-only
     - :ref:`sgi-odyssey-commands`.
   * - ``0x110000``
     - Kernel command FIFO
     - 32 or 64
     - none
     - write-only
     - :ref:`sgi-odyssey-commands`.
   * - ``0x118000``
     - Context switch port
     - 64
     - none
     - write-only
     - :ref:`sgi-odyssey-context`.
   * - ``0x201594``
     - Command FIFO self-test
     - 32
     - ``0``
     - read-only
     - :ref:`sgi-odyssey-selftest`.
   * - ``0x233a00``, ``0x233a08``, ``0x233c00``, ``0x233c08``
     - I2C command and status, option and main ports
     - 32
     - ``0``
     - read-only
     - :ref:`sgi-odyssey-backend`.
   * - ``0x23380c``
     - Back-end version
     - 32
     - ``1``
     - read-only
     - :ref:`sgi-odyssey-backend`.
   * - ``0x400000``
     - Back-end write port
     - 32 or 64
     - none
     - write-only
     - :ref:`sgi-odyssey-backend`.

The two I2C status registers, ``0x233a08`` and ``0x233c08``, read
``0x400000`` at power-on, where the table's reset is 0: bit 22, ready, is
a status bit that reads set whatever the bus holds, as the I2C command
words below describe. What the real board reads there is *unknown*.

Only four of these are public. OpenBSD reads command FIFO status at
``0x1064`` and treats bits ``0x00008000`` and ``0x00020000`` as
threshold states, reads ``0x106c`` as a data-engine status whose low
seven bits it waits to see zero, and writes command words to
``0x110000`` and data to ``0x400000`` (``odysseyreg.h`` lines 23-31), a
*software expectation*. Every other offset, name and role in the table
is the model's (*approximation*), except where a section below ties it
to shipped software. The six BUZZ scratch registers are plain storage;
their real function is *unknown*. The request-timeout and flow-control
reset values are each an *approximation*.

.. _sgi-odyssey-memory-config:

Memory configuration
--------------------

The IRIX 6.5.30 kernel reads ``0x106c`` bits 31:30 as the memory size
(0 for 32 MB, 1 for 64 MB, 2 for 128 MB), bit 29 set as four banks and
clear as two, and bit 28 set as CAS latency 2 and clear as 3, a
*software expectation*. The model composes the word from the
properties and also sets bit 24, a constant whose meaning is *unknown*
(*approximation*). The low bits read zero, which OpenBSD reads as an
idle data engine. The V12 word is ``0xa1000000``. The reference
Octane2's V12 reads that word, bit 24 included, at its :term:`PROM` menu
(:ref:`sgi-odyssey-measurements`), *established* for that board; bit
24's meaning is still *unknown*.

.. _sgi-odyssey-interrupts:

Interrupts
----------

XIO interrupts are packets, not wires. The flag source sends one
interrupt-modify write each time ``flags AND enable`` changes between
zero and nonzero: set on the rising edge, clear on the falling edge.
Its target is ``0x30``/``0x38``: widget in bits 19:16 and vector in bits
31:24 of the upper word, and a 48-bit address from bits 15:0 of the
upper word and all of the lower. This decode is borrowed from the IMPACT
board's destination register, an *approximation*.

The model keeps the flags at ``0x1014``, clears them by writing ones
to ``0x101c``, and sets and clears the enable mask through ``0x1034``
and ``0x103c``. The routed sources share a second target at
``0x1044``/``0x104c``, widget in bits 28:25 of the upper word, with one
vector byte per source in ``0x1054``: softsync in bits 31:24, retrace in
bits 23:16, DMA-done in bits 15:8 and the flag source in bits 7:0,
which nothing raises. A routed source sends a single set packet with no
matching clear. All of these roles and layouts are the model's
(*approximation*). A source raised with no target programmed logs
``LOG_GUEST_ERROR`` and sends nothing.

The only flag the model raises is bit 9 (``0x200``), which it treats as
command FIFO low water. It is set at reset and after every command FIFO
store, because the model's FIFO drains at once. Raising it per store is
an *approximation*; the real FIFO's level crossings are *unknown*.

.. _sgi-odyssey-onewire:

Board identity part
-------------------

``0x10d8`` and ``0x10dc`` both drive one MicroLAN slot per write, with
the layout HEART, :term:`Bridge` and :term:`Hub` use: pulse width in bits 19:10, sample
offset in bits 9:2, completion in bit 1 and the sampled level in bit 0.
The slot completes inside the write. On the wire sits an emulated
DS2505 with family code ``0x0b`` and the ``nic-serial`` property as its
48-bit serial, a synthetic value by default. Its 160-byte image starts
with byte ``0x01``, four spaces and ``;``, then the field text and a
closing ``;``. Spaces pad it to one 32-byte page and the rest of the
image is ``0xff``. ``nic-record`` supplies the field text; without it
the product's ``Name:<board>`` is used, and without a product
``Name:ODY128VERSIONB``. The record layout and the two aliases are
each an *approximation*; the serial is synthetic.

.. _sgi-odyssey-backend:

Back end
--------

The display back end is an indexed register file reached through a
32-bit word stream at ``0x400000``. An 8-byte store is two words, upper
half first; a 4-byte store is one. A header word has tag ``0b11`` in
bits 29:28, a starting index in bits 27:14 and a count in bits 13:0.
The next ``count`` words go to consecutive indices; a zero count is a
pad. A word without the tag where a header is due is dropped. This
framing is the model's (*approximation*); OpenBSD writes this port with
64-bit stores in its setup stream, a *software expectation*.

The model decodes these indices:

- ``0x0000``-``0x1fff``: the colour lookup RAM, one 30-bit entry each,
  red in bits 29:20, green in 19:10, blue in 9:0
  (:ref:`sgi-odyssey-scanout`).
- ``0x2740`` and ``0x2780``: the option and main I2C command words.
  Their read-back is at ``0x233a00`` and ``0x233c00``, and status at
  ``0x233a08`` and ``0x233c08``. Status reads bit 22 (ready) always and
  bit 9 (done) when the last command was nonzero. Bit 8 is no
  acknowledge: the model sets it when the last command word starts a
  transfer (bit 8) whose address byte (bits 7:0) is ``0xaa`` or
  ``0xab``, and otherwise leaves it clear. The driver's compositor probe
  addresses a compositor with those two bytes and reads bit 8 clear as an
  acknowledge, both a *software expectation*, so with the bit set the
  probe should fail and gfxinfo should print no compositor line, as in
  most published listings: of 99 gfxinfo records from real boards, 95
  print none (*observed*, for example :src:`usenet-au03s8`). No device
  sits on either bus, so every other transfer acknowledges and returns
  zero (*approximation*). What a real board with no compositor does on
  the wire is *unknown*. A guest polling for completion sees it at once;
  this says nothing about the board's PLL, DDC EEPROM or monitor.
- ``0x2802`` and ``0x2803``: the display channel's width and height
  (:ref:`sgi-odyssey-channel`).
- ``0x2900``-``0x291f``: display modes for main drawable ids 0 to 31.
- ``0x2920``-``0x2927``: display modes for overlay ids 0 to 7.

The first undecoded index or untagged header word logs ``LOG_UNIMP``;
all later ones, whatever their index, are silent.

``0x23380c`` returns the ``backend-version`` property in bits 2:0 and
zero elsewhere. gfxinfo prints those bits as the PB&J version, a
*software expectation*, and every capture in the identity table reads 1.
The IRIX 6.5.30 kernel's back-end initialisation also returns early
when bit 10 is set, a *software expectation* from the shipped kernel. The model answers 0 there; the bit's meaning is *unknown*, and a
read of the whole word on a real board would settle it.

.. _sgi-odyssey-selftest:

Command FIFO self-test
----------------------

``0x201594`` reads zero until the kernel command FIFO has taken one
fixed nine-store sequence (four 4-byte and five 8-byte stores, 14 words)
in order; it then reads ``0x003d0046``. A break in the sequence restarts
the match. This is a recognised-sequence answer, not a computed one
(*approximation*): what the board computes there, and what it would
return for any other stream, is *unknown*.

.. _sgi-odyssey-commands:

Command path
============

Two ports take command words: the kernel FIFO at ``0x110000`` and the
user FIFO at ``0x100000``. The model gives both the same grammar; only
the kernel FIFO feeds the self-test match. A 4-byte store is one
word and an 8-byte store is two, upper half first, an *approximation*
by analogy with the back-end port. Other widths log ``LOG_UNIMP`` and
are dropped. The FIFO is sequenced, not addressed: every store is the
next word of the stream, and nothing reads it back. The model executes
each word synchronously inside the store, so command status at
``0x1064`` always reads empty.

Every command word carries its operand count in bits 13:10, 15 meaning
16. The model reads that field instead of keeping a per-command table,
*inferred* from traced X server and kernel streams on the model, where
it accounts for every word. A word with a nonzero top byte and bit 23
clear takes no operands whatever its count field says, *inferred* from
the same traces. A word the model does not decode logs ``LOG_UNIMP``
once, and its operands are skipped by that count, so the parser stays
on command positions. A recognised register word whose effect the model
does not track is consumed silently.

The model decodes the console subset that OpenBSD's ``odyssey.c``
sends (solid fill, screen-to-screen copy and monochrome glyph
expansion), the X server's two-dimensional primitives, pattern quads
and image transfers, the drawable-id and overlay plane writes, and the
OpenGL immediate-mode stream the IRIX library sends. The command
encodings are each a *software expectation* read from those drivers and
traces; no published table defines them. How the board executes them
is outside this page.

.. _sgi-odyssey-context:

Context switch
--------------

The model takes an 8-byte store to ``0x118000`` with opcode 7 in bits
47:40 and bit 0 set as a context switch; it ignores the context id in
bits 31:16. It saves its open-primitive and current-attribute state
into the shadow page whose guest physical address is in
``0x4004``/``0x400c`` (bits 15:0 of the upper word and all of the
lower), then writes 1 to the 32-bit word at page offset ``0x8fc``. The
port, the word layout, the address pair and the completion word are the
model's (*approximation*). The page's ring and descriptor layout is
the one the IRIX 6.5.30 kernel reads back when it rebuilds an open
primitive, a *software expectation* from the shipped kernel; that the
board writes the page is *inferred*. A store with another opcode or bit
0 clear logs ``LOG_UNIMP``. A switch with no shadow address programmed
logs ``LOG_GUEST_ERROR`` and writes nothing.

.. _sgi-odyssey-fence:

Completion fence
----------------

The IRIX 6.5.30 GL library sends command ``0x0a5a`` as a host-write
fence, a *software expectation* from the shipped library. The model
reads its two operands as a fence slot in bits 14:0 with bit 15
requesting an interrupt, and a 16-bit token. It writes the token
big-endian to guest memory at the host-write base
(``0x4034``/``0x403c``) plus twice the slot, then sends the softsync
interrupt if asked. The operand layout, the base pair and the
interrupt are the model's (*approximation*). The write uses the
machine's physical address space directly, not an XIO DMA path
(*approximation*).

.. _sgi-odyssey-raster-rules:

Raster rules
============

Each row gives a stage's rule, the rule the model's scalar rasterizer
follows, and the rating of the rule against the board. The rule column is the
arithmetic of iris's VPro back end, :src:`iris 9bc81b050881`
``src/dev/odyssey/pipe``. Where the scalar rasterizer differs, its value is
an *approximation* of that rule. The evidence is the vendor simulator's
frames, which are not a capture from a board, a few readbacks from a V10, and
published widths. A stage the table omits keeps the model's own arithmetic.

.. list-table::
   :header-rows: 1
   :widths: 12 24 18 14 32

   * - Stage
     - Rule
     - Scalar rasterizer
     - Rating
     - Evidence, and what settles it
   * - Vertex snap
     - Window x and y truncate toward minus infinity to 1/256 pixel.
     - The same.
     - Direction *inferred*; grid *approximation*.
     - Rounding to nearest 1/256 instead moves 5 pixels of the vendor's
       perspective-textured frame (:src:`odsy 4125a7efd4ed devices/buzz/raster.md`).
       A V10's driver reports 3 subpixel bits
       (:src:`odsy 4125a7efd4ed devices/buzz/measured.md`), which conflicts
       with the grid, so the board's grid is *unknown*. V12 test 2.
   * - Coverage
     - A pixel is lit when its centre is inside. Edges are 64-bit integers.
     - The same.
     - *inferred*
     - It reproduces the simulator's triangle and alpha frames. The raster
       unit's patent (:src:`us-patent-6259460`) describes floating-point
       edges with one exponent shared per edge, so exact integers are the
       model's arithmetic. No readback test is listed.
   * - Tie rule
     - Left and top edges own a pixel centre on an edge.
     - A top-left rule with a bottom origin.
     - *approximation*
     - No stored frame has a centre on an edge. The patent says only that
       one primitive owns a shared subpixel, so unique ownership is
       *inferred*. V12 test 2.
   * - Colour interpolation
     - Perspective-correct with f32 barycentrics, two weights rounded to 15
       bits and clamped, the third the remainder, and colour held as 12.12.
     - Double precision.
     - *approximation*
     - The modules' 12-bit width is *established* by the VPro white paper
       (:src:`sgi-vpro-12bit-whitepaper-j13937`) and the patent. The
       arithmetic is *unknown*: exact perspective-correct colour leaves 1070
       of 13,934 pixels of the blend frame one step off and no fit tried
       removes them (:src:`odsy 4125a7efd4ed devices/buzz/blend-residue-fit.md`).
       iris's own back end draws that frame on its CPU and GPU paths with the
       same 1073 pixels differing on panel 0 (722, 714, 747 and 253 by
       channel), three more than exact arithmetic. That is a result about the
       iris model, not the board
       (:src:`odsy 3133c7b24719 devices/buzz/raster-reference.md`; the run used
       a fork of iris whose arithmetic files match iris 9bc81b050881).
       V12 test 1.
   * - Colour store
     - An 8-bit store is min(255, floor(256 c)).
     - The same.
     - *inferred*
     - It holds for every tested value of the simulator's flat-colour frames,
       where round(255 c) moves 7020 and 60 pixels and floor(255 c) 4644 and
       36 (:src:`odsy 4125a7efd4ed devices/buzz/raster.md`). Those frames
       are the simulator's, so this establishes the simulator only.
   * - Depth
     - An f32 depth ratio is stored truncated into a 24-bit word of a 6-bit
       exponent and an 18-bit mantissa.
     - The same word, in double precision.
     - Word *inferred*; rounding *approximation*.
     - The host's depth conversion produces that word, and that the board
       stores it is a step from there
       (:src:`odsy 4125a7efd4ed devices/buzz/numeric-formats.md`). No stored
       frame depth-tests, so the board's rounding and the clear's mapping
       are *unknown*. V12 test 3.
   * - Stencil, alpha test, logic operation
     - The register layouts the host programs, a 12-bit alpha comparison,
       and bitwise logic over the whole 32-bit word, alpha included.
     - A 12-bit alpha comparison; the others are not compared.
     - *inferred*
     - The register layouts are read from the host's side only, so the board's
       use of them is a step from there. The alpha comparisons act as GL in
       the simulator frames. Four of the
       logic operations reproduce them exactly and XOR and OR differ by 70
       and 58 pixels, which the colour residue explains
       (:src:`odsy 4125a7efd4ed devices/buzz/raster.md`). Whether INCR and
       DECR saturate is *unknown*. V12 tests 4 and 5.
   * - Blend
     - Components and constants are 12 bits. iris rounds each product to 12
       bits.
     - Not compared.
     - Width *established*; rounding *approximation*.
     - The width is published
       (:src:`sgi-vpro-12bit-whitepaper-j13937`). The simulator's antialiased
       frames fit source alpha over destination, and rounding is *unknown*.
       V12 test 5.
   * - Aliased lines and points, stipple
     - One pixel per major-axis column, the one whose span holds the line at
       the column centre, replicated along the minor axis for a wide line;
       square points.
     - The simulator's centre-sampling rule.
     - *inferred*
     - iris records that a V10 draws the same pixels for widths 1 to 10,
       stipples and polygon modes, and the rule text of that reading is not
       held (:ref:`sgi-odyssey-v10-lines`). The simulator's rule samples the
       centre along the major axis. Whether the two are one rule is
       *unknown*: an end on a pixel centre separates them. V12 test 2.
   * - Smooth lines and points, fog, user clip planes
     - Smoothed coverage from iris's table (:ref:`sgi-odyssey-aa-lines`).
       Fog evaluates a curve from five coefficients.
     - Exact-area coverage; fog and clip planes are not compared.
     - *approximation*
     - The host sends the fog block five 12-bit signed coefficients with eight
       fraction bits and a depth-format scale, and the board is *inferred* to
       evaluate the fog factor from eye depth with them
       (:src:`odsy 4125a7efd4ed devices/buzz/tokens.md`). The evaluation
       precision is *unknown*. V12 tests 6, 9 and 10.
   * - Texture filtering, LOD, dither
     - Not rated.
     - Not compared.
     - *unknown*
     - Every stored texture frame is nearest and no frame sets the dither
       enable bit, so the weights, the sub-texel position and dither are
       unknown, and nearest sampling is *inferred*. iris's widths are its
       own. V12 tests 7 and 8.

Alpha, dithered colour and texture filtering keep the model's own
rounding, each an *approximation*. The OpenGL stream's primitives, rectangle
fills and points included, take these rules; the Mesa renderer refuses
them (:ref:`sgi-odyssey-mesa`).

.. _sgi-odyssey-aa-lines:

Smoothed lines
--------------

The scalar rasterizer covers a smoothed line by the exact area of the pixel
inside a strip as wide as the line (OpenGL's box filter), the rule for a
head with no measurement, an *approximation*. iris covers it from two 65 by 65
tables, for widths 1 and 2, indexed by slope and by the distance in sixteenths
of a pixel from the pixel centre to the line at the column centre
(:src:`iris 9bc81b050881` ``src/dev/odyssey/pipe/line_aa.rs``). For an
axis-aligned width-1 line the table gives 255 at the centre, 180 a quarter
pixel off, 139 half a pixel off, 94 (92 on the other side) three quarters off
and at most 3 a full pixel off. iris says the table comes from a V10 run. A V10
reading in odsy puts a width-1 line centred at y = 9.6 at 219 and 42 of 255 in
rows 9 and 10 where exact area gives 230 and 26, and the table agrees with it
to within a few units of 255 (:ref:`sgi-odyssey-v10-lines`). The table's
values are *inferred* for a V10, because the readbacks behind them are not
saved. No V12 line capture exists, and a V10 and a V12 are both BUZZ type B, so
transfer is expected but not shown: the table on a V12 is an *approximation*.
V12 test 9 settles it.

The vendor simulator's frames fit a different curve of exact area, which
disagrees with the V10 reading in the low-coverage tail, and its cap shape is
unfit (:src:`odsy 4125a7efd4ed devices/buzz/raster.md`). Neither the scalar
rasterizer nor iris uses it.

.. _sgi-odyssey-v12-tests:

V12 tests
---------

Each *approximation* above names the V12 test that would settle it. They
are GL programs with a pixel, depth or stencil readback, or a diagnostic
checksum. None has been run. A V10 result does not carry over by default: the
V10 runs were on a 32 MB board under IRIX 6.5.22, a V12 has 128 MB and four
banks, V12 boards in the published records are BUZZ revisions B.0, B.1 and
B.2 whose arithmetic may differ, and only a V12 offers the 12-bit colour
visuals that tests of colour width need
(:src:`odsy 4125a7efd4ed devices/buzz/measured.md`).

.. list-table::
   :header-rows: 1
   :widths: 6 44 50

   * - Test
     - Unknown it settles
     - Read back
   * - 1
     - Colour interpolation arithmetic and width, with one triangle in a
       12:12:12:12 and an 8:8:8:8 window.
     - RGBA as unsigned short and as unsigned byte.
   * - 2
     - Snap quantum and rounding, and edge and shared-edge ties.
     - Lit or unlit per pixel; XOR fill for holes and doubles.
   * - 3
     - Depth rounding, the clear's mapping and the interpolation width.
     - Depth as float and as unsigned int.
   * - 4
     - Stencil INCR and DECR saturation, INVERT under a mask, and the
       order of the stencil and depth tests.
     - Stencil index.
   * - 5
     - Blend rounding, constant colour and alpha-test rounding.
     - 8-bit and 12-bit readback; pass or fail per quad.
   * - 6
     - Fog evaluation for exp, exp2 and linear, and its precision.
     - 12-bit readback against the exact formula.
   * - 7
     - Texture filter weights, sub-texel width, LOD fraction and the index
       at exactly 1.0.
     - 12-bit readback.
   * - 8
     - Dither.
     - Per-pixel difference pattern.
   * - 9
     - Smoothed line tail and ends, over a recorded background.
     - 8-bit readback.
   * - 10
     - Smoothed point coverage, user clip planes, and a surface base at or
       past 4 GiB. GL cannot set that base, so the last is a diagnostic
       stream that sends a raw pixel-mode select with bit 28 of the base
       word set.
     - 8-bit readback; for the base, a draw to the surface and a readback of
       it.
   * - 11
     - Retrace period under a loaded timing table, and the pixel order inside
       a tile.
     - A timed vertical-retrace interrupt; for the tiling, a raw
       board-memory read that bypasses the pixel conversion, since no
       converted readback shows it.

.. _sgi-odyssey-dma:

DMA
===

The model has a page-table engine for large image and texture
transfers. Command word ``0xe01`` and three operand words start it; the
model unpacks a translation-table physical address from operands 0 and
1, taking bits 16:0 and 29:23 of each as one 24-bit half. The table is a
32-byte header of eight big-endian words followed by 8-byte entries,
each a byte address in bits 63:16 and a length in bits 15:0, at 16 KiB
page granularity, ended by a zero-length entry. A table with no
terminator within 256 entries logs ``LOG_GUEST_ERROR`` and fails the
transfer.

The model reads the header as the board buffer (word 0, in 16-byte units,
``0x2000`` for the screen), the rectangle origin and size (words 1 and 3), the
source row skip and row length (words 5 and 6), a pixel size code (word 7 bits
18:16). It also reads the DMA-done interrupt request (word 7 bit 31) and the
direction (word 7 bit 24 set for board to host). The descriptor packing, the
table and header layouts and the direction bit are the model's
(*approximation*). Word 7 bit 30 set puts the bottom row first; the IRIX 6.5.30
GL library sets it when source and destination descriptions differ, a
*software expectation* from the shipped library. A completed transfer that
asked for it sends the DMA-done interrupt. Command word ``0xe03`` logs
``LOG_UNIMP`` and does nothing.

Transfers that name a buffer other than the screen land in the model's
board-memory object store (:ref:`sgi-odyssey-memory`). The IRIX 6.5.30
kernel pages objects between board memory and host memory when a small
board's memory fills, with headers that give 2, 4 or 8 bytes a texel, a
*software expectation* from the shipped kernel. The model performs the
2- and 4-byte forms in a texel layout of its own choosing and logs the
8-byte form as ``LOG_UNIMP`` (*approximation*). Both directions use the machine's physical address
space directly, not an XIO DMA path (*approximation*).

.. _sgi-odyssey-memory:

Framebuffer and planes
======================

Every VPro board keeps commands, framebuffers and textures in one
SDRAM pool with no separate texture memory. The IRIX 6.5.30 kernel
manages that pool and pages objects out to host memory when it fills, a
*software expectation* from the shipped kernel. The board's address map, framebuffer base, stride, tiling and
pixel packing are *unknown*. The model therefore keeps its own planes,
each 1920 by 1200, none reachable through the aperture:

- two RGBA8 colour buffers, 0 and 1, red in the high byte;
- an 8-bit drawable-id plane, bits 7:3 the main id and bits 2:0 the
  overlay id;
- an 8-bit overlay pixel plane;
- a 24-bit depth plane in 32-bit words, reset to all ones;
- an 8-bit stencil plane;
- an object store for off-screen buffers and texture levels.

The object store holds at most 16384 objects in 128 MiB of 32-bit
texels, whatever the product. An object counts as used when an upload or
a grow selects it, not when a draw samples it. When an object needs more
room than is free, the model forgets the least recently selected other
objects until it fits, then packs the store in offset order. A new
object beyond the 16384 slots also forgets the least recently selected
one. The first object forgotten each way is logged under ``LOG_UNIMP``.
An ordinary 2D texture level whose object holds some but not all of its
rows counts as present: the object grows to the level's height and the
unwritten rows read zero, which GL leaves undefined (*approximation*). A
level with no object, or whose object has no rows, stays missing. A board keeps a level until something overwrites
it, so a forgotten texture that a client still samples draws
untextured here (*approximation*). A destination base beyond the
product's memory size logs ``LOG_GUEST_ERROR`` once per reset.

In the model, register ``0x0424`` in the command stream selects which
colour buffers a write reaches: bits 1:0 buffer 0 and bits 3:2 buffer 1
(*approximation*). Stereo is not modelled: a right-eye bit draws to the
same buffer as its left-eye bit. Out of reset the mask draws buffer 0
(*approximation*), so firmware and console drawing is visible.

.. _sgi-odyssey-display:

Display
=======

.. _sgi-odyssey-scanout:

Colour resolution
-----------------

Scanout reads each pixel's main drawable id, picks colour buffer 0 or 1
by that id's bit in the displayed-buffer register ``0x10d4``, and
resolves the stored word through the id's display mode. Mode bits 8:4
name a colormap group. Groups 26 and up are RGB: each 8-bit channel is
widened to 12 bits, mapped into the 1,536-entry gamma table at
``0x1a00`` and shown as the top eight bits of that entry. Below 26 the
word is an index into ``256 * group + (word & 0xff)``, or the 4,096
entries from 0 for group 0. A pixel whose overlay id's mode has bit 0
set and whose overlay byte is nonzero shows overlay colormap entry
``256 * (mode bits 7:3) + byte`` instead.

The id byte's layout, main id in bits 7:3 and overlay id in bits 2:0,
is how the IRIX 6.5.30 X server writes it, a *software expectation*
from the shipped server; it also allocates main id 0 like any other.
The overlay mode fields come from one value a guest wrote on the model
and are *inferred*. The rest of this resolution rule, including that it
happens per pixel at scanout, the group numbering, the 12-bit widening
and the gamma ranges, is the model's (*approximation*). Group 25
resolves as an index table and logs ``LOG_UNIMP`` once as unverified.

.. _sgi-odyssey-channel:

Display channel size
--------------------

The guest writes the active width and height to back-end indices
``0x2802`` and ``0x2803``: 1280 by 1024 from the PROM and kernel, and
1280 by 720 after the X server loads a 72 Hz 1280x720 format, *observed*
on the model with the ``v6`` product. That these indices set the
displayed size is *inferred* from those writes and the format gfxinfo
then reports. The model shows the top-left of its planes at the latest
nonzero size; a zero leaves the picture alone, and a size beyond the
1920 by 1200 planes is cut to them with a ``LOG_UNIMP`` report. Reset
returns the size to 1280 by 1024. IRIX on a V12 defaults to 1920x1200,
which the planes now hold in full. The timing table the
guest loads at indices ``0x2000``-``0x247f`` is not decoded, so the
frame rate stays 60 Hz at every size (*approximation*): 1688 by 1066
total pixels at 107,964,476 Hz.

Grades: that the guest writes the selected format's active size to these
indices is *established* for the 1280x1024 and 1280x720 formats and
*observed* for 1920x1200 on the model. That they set the displayed size
rather than a pan origin is *inferred*. What the timing table adds, and
the board's maximum size, are *unknown*; the 1920 by 1200 limit is the
model's plane size, not a hardware figure.

.. _sgi-odyssey-swaps:

Retrace and buffer swaps
------------------------

``0x10d4`` holds one bit per window: which colour buffer it shows.
Writing ``0x10b4`` arms flips; writes accumulate. At each retrace the
model XORs the armed mask into ``0x10d4``, clears it and repaints, so a
frame is never shown half from each buffer. Writes to ``0x10c4`` set
displayed bits at once and writes to ``0x10cc`` clear them, the
kernel's immediate path. ``0x10bc`` is stored with no effect. A direct
write to ``0x10d4`` is stored.

Once the routed target is programmed, every retrace sends the retrace
interrupt, armed or not. These register roles, the displayed-buffer
encoding and the latch point are the model's (*approximation*); whether
the board can mask the retrace source is *unknown*.

OpenBSD's console uses 1280 by 1024 at 32 bits per pixel and draws its
cursor in software, a *software expectation*. The model has no DDC or EDID
and no second channel. The display back end's 32 by 32 hardware cursor is
drawn into the scanned-out picture, and a write to its position entry
(``0x2580``, x in 31:16 and y in 15:0 as signed values) is reported to the
shared-memory display as the cursor's position, so an absolute pointer can
find it (:ref:`display-shm`). The entry holds the glyph's top-left pixel
and the board has no hot spot, so that is the position reported, an
*approximation*.

.. _sgi-odyssey-mesa:

Mesa renderer
=============

``x-mesa-renderer=on`` creates a host Mesa renderer, but the adapter
rounds the vertex snap and the colour store to nearest, so it refuses every
Odyssey draw under the board's raster rules
(:ref:`sgi-odyssey-raster-rules`), counted under the reason ``rules``, or
``host-driver`` when the host renderer is not the reference llvmpipe build,
which refuses first. The model's own software rasterizer draws it before the
command returns.
``x-mesa-draws`` stays 0. Colour-index drawing is refused too. If the host
has no usable renderer, realize warns once; any other renderer creation
failure fails realize. The option changes host drawing only: guest-visible
registers, planes and interrupts are the same either way. It is off by
default, the ``x-`` prefix marks it experimental, and both ends of a
migration must set it the same way.

The read-only properties ``x-mesa-unavailable``, ``x-mesa-draws`` and
``x-mesa-fallbacks-<reason>`` report whether the host renderer was
missing, how many draws Mesa took and how many fell back, by reason.
They are host diagnostics and are not migrated.

.. _sgi-odyssey-gpu:

Host GPU drawing and scan-out
=============================

``x-gpu=on`` lets the model draw the filled triangles and colour clears it
can on the host GPU, and compose the scan-out there, when the host has a
Vulkan, D3D12 or Metal adapter and QEMU was built with the GPU back end
(``rust/sgi-gpu``, which needs rustc 1.94 or newer). The option changes host
drawing only: every stored word equals what the model's own rasterizer
would store, which the ``command-fifo-gl-gpu-parity`` qtest checks on
random scenes, and the migration stream is the same either way. It is off
by default, excludes ``x-mesa-renderer``, and the ``x-`` prefix marks it
experimental.

A draw goes to the GPU only in the simple fragment state: no depth test,
polygon offset, texture, fog, blend or partial write mask, a flat colour,
and no fragment depth outside 0 to 1; a draw that fails that for any
triangle stays on the scalar path whole. Draws smaller than
``x-gpu-min-pixels`` (default 4096) stay on the CPU, where a round trip
costs more than the fill. Each colour buffer keeps a GPU plane beside the
CPU's with an owner per row, and a CPU access to a row the GPU drew
downloads it first. A lost GPU device stops the machine, since GPU-only rows
cannot be recovered. Without an adapter the model warns once and draws on
the CPU. ``SGI_GPU=off`` in the environment disables the back end and
``SGI_GPU=software`` prefers a software adapter.

When a display-shm viewer accepts GPU images, the scan-out is composed on
the GPU into a buffer lent to the viewer (a dma-buf on Linux, a D3D12 shared
buffer on Windows, an IOSurface on macOS) and no pixel crosses host memory;
setting ``SGI_GPU_SCANOUT_VERIFY`` in the environment compares every composed frame with the CPU
resolve and reports the differing words when the board is freed. Other
viewers and the console surface keep the CPU resolve.

The read-only properties ``x-gpu-state`` (``opening``, ``ready`` or
``unavailable``), ``x-gpu-draws``, ``x-gpu-clears``, ``x-gpu-offered``,
``x-gpu-taken``, ``x-gpu-switches``, ``x-gpu-readback-bytes`` and
``x-gpu-upload-bytes`` are host diagnostics and are not migrated.

.. _sgi-odyssey-engine:

Shared engine
=============

``sgi-odyssey`` draws with the scalar rasterizer and the model planes
described above. A shared drawing engine for the SGI boards exists as iris's
VPro back end cut into a crate on a fork of iris; it is not in this tree.
This section gives what moving the board onto it changes, as statements about
iris's model at :src:`iris 9bc81b050881`, each rated as the evidence allows.
Nothing here describes the board in this tree until the engine is in.

Board memory
------------

iris keeps the board's memory, 128 MB on a V12, as 64-bit words in 16 by 16
pixel tiles with a field codec for each visual
(:src:`iris 9bc81b050881` ``src/dev/odyssey/vram.rs``,
``src/dev/odyssey/view.rs``). The order inside a tile is iris's choice, an
*approximation*; the board's address map, tiling and pixel packing are
*unknown*. On the engine the colour, id, overlay, depth and stencil planes and
the object store are replaced by that memory, and a texture sits there at the
descriptor address the guest gave, where the model now keeps it in its object
store (:ref:`sgi-odyssey-memory`). V12 test 11.

A surface base arrives as a pixel-mode base word of 29 bits in 16-byte units,
so bit 28 puts the surface at or past 4 GiB and the word reaches 8 GiB.
A QEMU recording of a V12 session shows IRIX 6.5.30 software sending such a
word, ``0xdeadbeef`` in a pixel-mode select for a surface at ``0x1eadbeef0``.
odsy lists ``0xdeadbeef`` as a marker value
(:src:`odsy 4125a7efd4ed devices/buzz/words.md`), and the software does not
rely on what the board does with it. iris adds the base with
wrapping arithmetic and folds the sum into board memory, so only the low 32
bits matter (:src:`iris 9bc81b050881` ``src/dev/odyssey/view.rs``). Whether a
board wraps, ignores or faults on such a base is *unknown*, and wrapping is an
*approximation*. V12 test 10.

Retrace
-------

iris's retrace follows the mode the guest programmed. It sums the line table
at back-end index ``0x2000`` and the frame table at ``0x2400`` into pixel
clocks a line, lines a frame, picture lines and fields, and divides by the
pixel clock that the clock part, programmed through the back end's I2C ports,
makes (:src:`iris 9bc81b050881` ``src/dev/odyssey/display_fifo.rs``). For a
table or a clock the guest has not programmed it uses the 1280 by 1024 60 Hz
timing, 1688 by 1066 total pixels at 107,964,476 Hz. A mode whose period is
under 1 ms, or whose frame is too long to count, has no retrace. The table
addresses and the pixel-clock relation match the video format files read in
the odsy display notes (:src:`odsy 4125a7efd4ed devices/display/README.md`),
which classify line-table entries by a fit to 34 of 38 tables, so the layout is
*inferred*. The retrace period derived from it is an *approximation*, and what
the board's timing generator does with the tables is *unknown*. The model now
fixes the frame rate at 60 Hz at every size (:ref:`sgi-odyssey-channel`).
V12 test 11.

.. _sgi-odyssey-reset:

Reset
=====

No VPro reset value is published or measured. Reset is one domain: the
model returns every register in the map to its listed value, sets
interrupt flag ``0x200``, clears the enable mask, the lookup RAM, every
display mode, both colour buffers, the id, overlay, stencil and object
planes, fills the depth plane with all ones, restarts the command and
back-end parsers, puts the draw mask back to buffer 0 and the display
channel back to 1280 by 1024. The widget control register's low nibble
reloads the board's widget number. Properties, the identity, the memory
word and the one-wire image are configuration and survive reset. With
the Mesa renderer on, reset recreates it; a failure stops the machine.

Resets reach the board without a machine reset, which matters after an
in-guest reboot (``init 6``): that restarts the PROM, and the driver's own
pulse at the next start is then the only reset the board gets on an
Octane2. The IP30 kernel and PROM write ``0x200`` to the reset control
register at ``0x100c``, wait, and write 0, when the Crossbow's revision
code is 5 or more (the Octane2's is 5). On an older Crossbow they write
``0x16d`` instead and then link-reset the board's port. The IP35 kernel writes ``0x200`` only, from the
driver's start-up path, and never link-resets the board. The IP35
kernel's pulse routine retries the store up to four times unless the
port's link status bit 31 and auxiliary bit 5 read set afterwards
(*inferred* from analysis of the shipped IP35 kernel; the IP30 routines
were not checked for it). The Octane2 Crossbow model keeps both bits set.
The IP30 and IP35 pulses and the code-4 link reset are *inferred* from
analysis of the shipped kernels and PROMs.

The model takes a write of ``0x200`` or ``0x16d`` as a reset of the whole
board, and a link reset on the board's port the same way
(*approximation*). What a real board keeps through any of them, and what
bit 9 of ``0x200`` or the bits of ``0x16d`` mean, is *unknown*. That
``0x16d`` is a reset at all is *inferred* only from the role of the
routine that writes it. Before this, a pulse was accepted and ignored,
and the board kept the previous boot's state; an Octane2 V12 running IRIX
6.5.23 still ran ``gr_osview`` after three reboots in that state, so no
stale register that breaks a guest is known.

On the Fuel and Tezro an in-guest reboot ends with the processor's
network-port reset on the :term:`Bedrock`, which software does not follow with a
link reset. QEMU does not send the board a reset of its own then: the
Bedrock's reset, which on a machine with one powered compute node reaches
every node, restarts the whole machine (:ref:`sgi-bedrock`), and the
board is reset with everything else. That is the machine's approximation
and not a model of the board. Whether the network-port reset reaches the
board on hardware is *unknown*; the driver's own ``0x200`` pulse at the
next start is the reset software can rely on.

A write to the memory controller
configuration at ``0x1004`` is stored without a controller behind it
(*approximation*); the model reports a size, bank or latency field that
disagrees with the memory configuration word as a guest error, a model
choice whose board behaviour is *unknown*. The board's warm reset is
*unknown*.

.. _sgi-odyssey-migration:

Migration
=========

The device migrates its registers, lookup RAM, display modes, overlay
display modes, parser and context state, both colour buffers, the
depth, stencil, id and overlay pixel planes, the used part of the object store, buffer selection, the
scanout's mode and retrace phase, and the GL state it keeps in its own
registers. The presented frame is not migrated; the destination repaints
from the planes. Derived state, including the object index and the
shared GL context's viewport, scissor and clip planes, is rebuilt after
load from the migrated words. The Mesa renderer is not migrated and is
recreated on load. Product, memory and one-wire properties must match
on both sides. Migration works only between identical builds.

.. _sgi-odyssey-measurements:

Measurements
============

The reference Octane2 (:ref:`sgi-measured-octane2`) reports a V12 board,
``ODY128VERSIONB``, part ``030-1611-001`` revision C, at widget 11 in its
hardware inventory (:ref:`sgi-measured-octane2-hinv`). Three of its
registers were read in the PROM :term:`Command Monitor` after the firmware had
initialised the machine and the board, through the short window at
physical ``0x1b000000``:

.. code-block:: text

   >> dump -w -x 0xffffffffbb000004#1
   0xffffffffbb000004:   ac013047
   >> dump -w -x 0xffffffffbb00106c#1
   0xffffffffbb00106c:   a1000000
   >> dump -w -x 0xffffffffbb001064#1
   0xffffffffbb001064:      34080

.. list-table::
   :header-rows: 1

   * - Address
     - Width
     - Value
     - Register
     - Board revision
     - When
   * - ``0x1b000004``
     - 32
     - ``0xac013047``
     - Widget identification
     - widget revision 10, BUZZ B.1
     - PROM monitor, after initialisation
   * - ``0x1b00106c``
     - 32
     - ``0xa1000000``
     - Memory configuration
     - widget revision 10, BUZZ B.1
     - PROM monitor, after initialisation
   * - ``0x1b001064``
     - 32
     - ``0x00034080``
     - Command FIFO status
     - widget revision 10, BUZZ B.1
     - PROM monitor, after initialisation

The identification word decodes as revision 10, part ``0xc013``,
manufacturer ``0x023`` and bit 0 set, the word the model builds for
``v12``. The memory word decodes, under the IRIX 6.5.30 kernel's reading
above, as 128 MB (bits 31:30 = 2), four banks (bit 29) and CAS latency 3
(bit 28 clear), with bit 24 set and the low bits zero; it is the word the
model builds for ``v12``. Running IRIX, ``gfxinfo -vv`` printed BUZZ
version B.1, PB&J version 1, 128 MB, four banks and CAS latency 3 for
the same board. All of these are *established* for this board.

The command FIFO status reads ``0x00034080``: bits 17, 16, 14 and 7.
OpenBSD's threshold bits are ``0x20000`` set and ``0x8000`` clear. The
model's ``0x10030000`` shares bits 17 and 16 but sets bit 28, which the
model treats as the FIFO enable, and lacks bits 14 and 7. The read was
taken at the PROM menu, before any IRIX driver ran, so whether the board
sets bit 28 once a kernel has started it is not shown. What bits 14 and
7 mean is *unknown*.

None of these is a reset value.

.. _sgi-odyssey-v10-lines:

V10 line coverage
-----------------

odsy records readings from a real V10, a 32 MB board in an Octane2 under IRIX
6.5.22, taken by GL programs that draw lines and read the pixels back
(:src:`odsy 4125a7efd4ed devices/buzz/measured.md`):

- a width-1 smoothed line centred at y = 9.6 stores 219 and 42 of 255 in rows
  9 and 10, where the area of the pixel inside the line gives 230 and 26;
- a smoothed line ends at its endpoint pixel at full coverage, with no fade
  past the end;
- aliased lines of widths 1 to 10, stipples and polygon modes draw the same
  pixels as iris's model.

The readbacks are not saved in a store this page can cite, and the rule text
of the iris model is not held, so each reading is *inferred* and is not a V12
result.

.. _sgi-odyssey-limits:

Model limits
============

- One fixed 1920 by 1200 plane set and a 60 Hz retrace at every display
  size. No DDC, EDID, second channel or video timing.
- No uploaded program runs. Program uploads are stored; the model
  recognises the known geometry programs and does their work itself.
- The framebuffer, depth, stencil and object planes are model storage,
  not board memory at board addresses. Nothing in the aperture maps them.
- The object store is the same 128 MiB for every product and forgets
  objects when full, where a board would keep them.
- No crosstalk error, timeout or bus error is ever reported. The status
  and error registers read zero.
- Command status is constant and the low-water flag is raised after
  every store; FIFO occupancy, back-pressure and execution time are not
  modelled. The constant differs from the ``0x00034080`` a measured idle
  V12 returns.
- The self-test register answers only one exact store sequence.
- Smoothed lines take exact-area coverage and aliased lines the simulator's
  centre rule, not the V10's measured values (:ref:`sgi-odyssey-aa-lines`).
- Interrupt delivery reuses the IMPACT destination decode, and routed
  sources send set packets only.
- The identity record names the Octane board on every machine.
- Stereo and the right-eye bits are folded onto the left eye.
- Back-end indices outside the lookup RAM, display modes, channel size
  and I2C commands are not decoded, and the back-end read window at
  ``0x220000`` answers only the I2C words and ``0x23380c``.
- Accesses to an offset or width the map does not list log
  ``LOG_UNIMP``, read zero and drop writes without a bus error. Each
  offset and direction reports once, up to 64 distinct reports;
  undecoded command words have their own budget of 64. Reads of the
  write-only address registers, ``0x1004`` and ``0x100c``, and writes to
  the identity, status, error address, memory configuration, I2C
  read-back and back-end version registers, log ``LOG_GUEST_ERROR``.
  Reads of ``0x101c`` and ``0x103c`` and writes to ``0x1064`` and
  ``0x201594`` log ``LOG_UNIMP``. Every access is traced with ``sgi_odyssey_mmio``,
  including the ones whose report is suppressed.

.. _sgi-odyssey-tests:

Tests
=====

``tests/qtest/sn1-odyssey-test.c`` holds the register contract, run on a
Fuel with the device's own defaults and split into groups by
``tests/qtest/sn1-odyssey-test-groups.txt``. The ``board`` group covers
identity, the configuration block's two spellings, widget control,
reset values, the interrupt registers and packet composition, the I2C
ports, command status, unmodelled offsets, scanout, colour resolution,
the channel size, swaps and retrace, buffer migration, texture DMA and
object-store migration. The ``profile`` group covers the four products'
identity, memory word, board name, back-end version and the one-wire
part. The ``fifo`` group covers command framing and unknown words, the
self-test sequence, the low-water interrupt, the console primitives,
image transfers, the fence and page-table DMA. The ``context`` group
covers the context switch and shadow page. The ``gl`` group and the
``texture``, ``texture-1d-clamp``, ``texture-1d-stored``,
``texture-1d-wide``, ``texture-2d-clamp``, ``texture-2d-stored`` and
``texture-3d`` groups cover the OpenGL command stream. ``tests/qtest/sn1-odyssey-query-test.c``
covers the current-attribute query records. The ``gl`` group's
``command-fifo-gl-raster-rules`` draws a triangle whose left edge and flat
colour give other words under rounding than under the two raster rules.
``tests/qtest/octane-vpro-test.c`` covers the board's reset by a
``0x100c`` pulse and by a link reset in the Octane2's graphics port.

``tests/qtest/octane-vpro-test.c`` checks each product's identity and
memory size, and the default board's interrupt path to HEART, at
Crossbow widget 11 on the ``octane`` and ``octane2`` machines. ``tests/qtest/sn1-fuel-vpro-test.c``
does the same at XBridge widget 13 on the Fuel, and that a headless Fuel
has no board. ``tests/qtest/sgi-graphics-pipes-test.c`` checks the
catalogue's VPro offers and refusals and the widget 12 board on the
IP53 profiles. ``tests/qtest/sgi-migration-roundtrip-test.c`` migrates
the stored registers on a Fuel. ``tests/qtest/sn1-pi-gfx-test.c``
covers the counted-store credit return.

``tests/unit/test-sgi-odyssey-native-mesa.c`` covers the Mesa adapter's
binding, refusals and fallback, and
``tests/unit/test-sgi-odyssey-planes.c`` the plane views it draws
through.
