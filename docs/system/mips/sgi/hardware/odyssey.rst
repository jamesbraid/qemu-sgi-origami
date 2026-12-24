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
PB&J. QEMU models the board as ``sgi-odyssey``: a shell in
``hw/misc/sgi-odyssey.c`` over the VPro engine in ``subprojects/sgi-engines/crates/sgi-odyssey``, the
engine the iris emulator also uses (:ref:`sgi-odyssey-engine`). The engine
is Rust, so a build without the Rust library (``HAVE_SGI_GPU``) has no
``sgi-odyssey``. No register
specification of any VPro board is public. The model is a functional profile
built from the public OpenBSD console driver, published inventories of real
boards and the behaviour of the shipped IRIX 6.5.30 kernel, X server and GL
library. It describes no particular ASIC stepping. The graphics overview keeps
a short summary (:ref:`sgi-graphics-odyssey`).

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
  version word, the id-plane layout, the display mode word's layout and
  colormap group field, the surface base and pitch units, the shadow-page
  replay layout, the backing-store transfer forms, the ``0x0a5a`` fence word,
  one DMA header bit, and the compositor probe's address bytes and
  acknowledge-bit reading. Every other register role on this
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
  ``subprojects/sgi-engines/crates/sgi-odyssey`` is its VPro back end, built from the pinned
  iris export, so the arithmetic files this page cites are the same files. The display
  code (``frame.rs``, ``resolve.rs``) is newer than that commit, so this
  page describes it from the port. This page cites iris for the arithmetic
  and timing of the back end, never as evidence for a rating.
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
machines' graphics catalogue offers ``product=v12`` where a V12 is
shown, and ``product=v10`` on the Fuel (:ref:`sgi-odyssey-placement`). The
V6 and V8, and a V10 on any other machine, need
``x-uncatalogued-graphics=on`` on the machine
(:ref:`sgi-sn-graphics-pipes`).

``dm5=on`` fits the DM5 option on a V12 and realize refuses it on any other
``product``. It is a device property only: no machine offers it
(:doc:`vbob-hd-options`).

``-global sgi-odyssey.x-gpu=on`` turns on host GPU drawing
(:ref:`sgi-odyssey-gpu`). The catalogue names it as the family's
``gpu-property`` but lists no setting for it, since it is rated *model
capability, not hardware*.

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
       (:src:`tingo-fuel-irix-console`). The Fuel guide lists a V10 and a
       V12 as its VPro options and no V6 or V8
       (:src:`007-4480-001 p. 42`, *established*), so the catalogue
       offers both. The published board is a V10; the V12 default is a
       model choice.
   * - ``onyx350`` and ``tezro``, on either node board and, on
       ``tezro``, either interface board
     - :term:`PIC` widget 12
     - none
     - Optional, ``slot=widget-12``. The IP53 page takes widget 12
       from published Tezro and Onyx 350 inventories (:ref:`sgi-ip53`);
       none is in the source registry, so here it is a model choice
       (*approximation*). The catalogue refuses a V10 on the Tezro: its
       specification lists the V12, and the one Tezro V10 capture is a
       Fuel board its owner fitted as a stopgap.

On the Octane2 the processor reaches the board through the short
window at physical ``0x1b000000`` and the long window at
``0xb000000000`` (:ref:`sgi-ip30-graphics`). On the :term:`SN1` machines a
processor store that the processor interface marks as counted returns
one graphics credit through the ``pi`` link as the board takes it: at once
for a register store, and for a command FIFO store when the FIFO takes the
word, before it runs. The odsy notes grade that return time as *inferred*:
the FIFO, about 32,768 words, is far deeper than the host's credit window
of 100 to 256 doublewords, so a board that keeps up never holds a credit
for its work (:src:`odsy 4125a7efd4ed devices/board/interrupts-fifo-reset.md`).
The model's FIFO is the engine's queue, which takes a word unless it is
full; a full queue holds the store, and its credit, until it has room. The
queue's depth and that hold are an *approximation*: the queue holds 64 K
stores of any width, at least twice the board's inferred 32,768 words, and
what a real FIFO does when full is *unknown* (:ref:`sgi-odyssey-commands`).
In ``tests/qtest/sn1-pi-gfx-test.c``,
``ip53-counted-burst-stays-above-bias`` checks the return time and
``ip53-credit-source-across-a-wait`` the hold. IRIX 6.5.30 on the
``tezro`` gives each processor 256 credits over a bias of 68, so 189 words
in flight cross the bias, and it then reports ``gfx credits below bias``
and a graphics error, a *software expectation* seen in model runs.

.. _sgi-odyssey-engine:

Shell and engine
================

The model is two parts with a fixed boundary, neither of which has a
counterpart in the hardware (*approximation*). The shell is the device in
``hw/misc/sgi-odyssey.c`` and the host interface in
``hw/display/sgi/engine-host.c``. The engine is the crate
``subprojects/sgi-engines/crates/sgi-odyssey``, iris's VPro back end, which the iris emulator
also builds. Every register, command, drawing rule and display rule on this
page is the engine's unless it says the shell does it.

The shell owns:

- The XIO attachment: the ``0x410000``-byte aperture, and inside it the two
  4 KiB pages of the user and kernel command FIFOs, whose stores are posted by
  default (``x-posted-fifo``). It passes each access to the engine at its own
  width and byte order.
- The crosstalk packets. The engine queues interrupt packets, and the shell
  composes each one's fabric address from its widget and address and sends it
  from the main loop. The queue keeps the newest packet for each line, a line
  being a widget, address and vector, so a set and a clear of one line
  inside one pump leave only the last (*approximation*).
- Board memory: the product's 32 or 128 MB, held in a RAM block of the device
  and lent to the engine. It is not mapped into any guest address space, and
  QEMU's dirty tracking and migration carry it (:ref:`sgi-odyssey-memory`).
- Guest memory for the engine's DMA, reached only where it is RAM. An address
  that is not RAM fails the transfer with a logged guest error, never a bus
  error (*approximation*). Both ends of the board's DMA use the machine's
  physical address space directly, not an XIO path.
- The clock. The shell gives the engine the machine's virtual clock at each
  pump and arms a timer for the engine's next deadline, which is the retrace.
  A read pumps first, so it sees a due retrace. The command status
  (``0x1064``) and the level word (``0x106c``) are answered without a pump
  when no event is waiting in the engine, and the timer delivers the retrace
  (*approximation*). When a real board raises the retrace relative to a status
  read is *unknown*.
- The processor interface's credits for counted stores, returned when the
  engine's queue takes the store.
- The wait. An access the engine answers busy waits with the big lock let go,
  woken by the engine's events and rechecking every 2 ms, so other processors,
  the timers and the monitor go on. A stop or reset still waits for the
  waiting access to end. An access that sees no event from the engine for 30
  seconds stops the machine with an internal error naming the cause, so a
  guest that keeps the engine busy forever cannot hang it (*approximation*,
  the limit is the model's).
- Quiescence at VM stop, reset and migration, and the engine's fault: a device
  fault, a lost GPU or a panic on an engine thread stops the machine with an
  internal error.
- The display: the frame the engine composes is handed to the shared scan-out,
  which owns the console and the shared-memory display
  (:ref:`sgi-odyssey-display`).

The engine owns everything else: the register file and the identity, the
command FIFO and its parser, drawing, texture and DMA decode, the back end's
register file, the scan-out arithmetic, the retrace timing, the one-wire part
and the product table. Unless the machine is started with ``x-engine-inline``,
which runs every store in the call and exists for tests, the engine runs the
command FIFO and the raster unit on threads of its own. A store then returns
before its drawing runs, and an access that needs the drawing is answered busy
until the stores before it have run, which the shell retries. That ordering is
the model's, an *approximation*: the hardware's is *unknown*. ``x-test-*``
properties are host-only, exist only under qtest, and give qtests the
composed pixel, a pixel store, the last interrupt packet, counted stores and
``x-test-hold-slice-ms``, which keeps the engine's next slice open so an
access waits. ``x-test-busy-timing`` and ``x-test-busy-ns`` count the host
time the shell spends inside register accesses, the pump and the frames it
composes, shared with the other heads, and the time the engine's own threads
spend running work while timing is on. ``x-dma-stats``, which exists outside
qtest too, is a read-only JSON string (``qom-get``) of the DMA descriptors the
guest has run, by destination and source pixel size, with how many went by
whole-row stores (screen) or run stores (draw-sentinel upload) and why the
other screen ones did not. ``seen`` counts descriptors when
they start and the cells when they complete; ``declined`` counts those the
board does not model.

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
     - Stored. No interrupt source reads it
       (:ref:`sgi-odyssey-interrupts`).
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
     - The model stores the word and logs the first write. It logs a write
       whose size, bank or latency fields disagree with the memory
       configuration word at ``0x106c``, except a write that sets only the
       master id bits 22:19.
   * - ``0x100c``
     - Reset control
     - 32
     - none
     - write-only
     - A write of ``0x200`` or ``0x16d`` resets the board, as
       :ref:`sgi-odyssey-reset` says. Any other value, 0 included, is logged
       and does nothing.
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
     - Enabled (bit 28), empty (bit 16) while the command FIFO holds no
       words, below low water (bit 17) while it holds fewer than 16, and bit
       15 once it holds the threshold word ``0x6b2`` stored
       (:ref:`sgi-odyssey-commands`). A measured idle V12 reads
       ``0x00034080`` (:ref:`sgi-odyssey-measurements`).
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
   * - ``0x1074``
     - Flow-control target
     - 32
     - ``0``
     - read/write
     - Stored with no effect; the model logs the first write.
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
   * - ``0x401c``, ``0x4024``, ``0x402c``
     - Statistics region address upper, lower, control
     - 32
     - none
     - write-only
     - Stored with no effect; the board's writes into the region are not
       modelled.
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
``0x400000`` at power-on, where the table's reset is 0: bit 22 reads set
whatever the bus holds, as the I2C command words below describe. The driver
names the bit busy and every poll of it waits for 1, so a constant 1 passes
them, an *approximation* of a bit that is set after a start and clear after a
stop (*inferred* from the driver's use; :re:`odsy
devices/pbj/i2c-controller.md#status-register-read
@ec8574a10bb0; inferred; software`). What the real board reads there is
*unknown*.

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
*software expectation*; that code 3 reads as a 32 MB board to the kernel and
the :term:`PROM` is *inferred*, and the model does not present it, an
*approximation* (which boards present it is *unknown*; :re:`odsy
devices/board/README.md#the-strap-word-at-board-0x106c
@ec8574a10bb0; inferred; software`). The model composes the word from the
properties and also sets bit 24, in the nibble 27:24 that the kernel and the
PROM store raw as a board type (*software expectation*); whether the strap
is a revision, a variant or an option is *unknown*, so the constant is an
*approximation*. Bits 15:7 are polled until they read 0 by the IRIX 6.5.30
kernel's drain waits, a *software expectation*. The model reads the
doublewords waiting in the command FIFO there, rounded up and clamped at
0x1ff (:ref:`sgi-odyssey-commands`), an *approximation*; the board's unit
is *unknown*. The
low bits read zero, which OpenBSD reads as an idle
data engine. The V12 word, with the command FIFO
empty, is ``0xa1000000``. The reference
Octane2's V12 reads that word, bit 24 included, at its :term:`PROM` menu
(:ref:`sgi-odyssey-measurements`), *established* for that board; bit
24's meaning is still *unknown*.

.. _sgi-odyssey-interrupts:

Interrupts
----------

XIO interrupts are packets, not wires. The flag source sends one
interrupt-modify write each time ``flags AND enable`` changes between
zero and nonzero: set on the rising edge, clear on the falling edge.
Every source, the flag source included, goes to the routed target at
``0x1044``/``0x104c``: widget in bits 28:25 of the upper word and a
48-bit address from bits 15:0 of the upper word and all of the lower. One
vector byte per source sits in ``0x1054``: softsync in bits 31:24, retrace
in bits 23:16, DMA-done in bits 15:8 and the flag source in bits 7:0. A
routed source other than the flag source sends a single set packet with no
matching clear. Bits 18:16 of the upper word gate nothing in the model; the
IRIX kernel sets all three together, a *software expectation*, so what one
alone does is *unknown*. The model keeps the flags at ``0x1014``, clears them by writing
ones to ``0x101c``, and sets and clears the enable mask through ``0x1034``
and ``0x103c``. All of these roles and layouts are the model's
(*approximation*). Nothing is sent until all three of the upper word, the
lower word and the vector word are nonzero, so a routing with one of them
zero never takes an interrupt (*approximation*): a source raised before then
sends nothing, and a flag that rose earlier is not sent when the routing is
completed. What the board does with a flag raised before its
routing is *unknown*. The interrupt destination at ``0x30``/``0x38``
is stored and read back and feeds no source; what the board does with it is
*unknown*.

Two flags are raised by the command FIFO. Bit 9 (``0x200``) is the low-water
flag: it is set at reset, and again whenever stores run and take the FIFO's
level from 16 words or more to fewer than 16. Bit 25 (``0x02000000``) is set
when a store takes the level up to or past the word the guest last stored as
``0x6b2``, if it stored a nonzero one. The 16-word mark and the use of
``0x6b2`` as a threshold are the model's choices, each an *approximation*; the FIFO's real depth, its
level crossings and the meaning of ``0x6b2`` are *unknown*. A flag latches
whatever the enable mask says and reaches the guest as a packet only while
enabled.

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
  ``0x233a08`` and ``0x233c08``. Status reads bit 22 (busy) always and
  bit 9 (done) when the last command was nonzero. Bit 8 is no
  acknowledge: the engine sets it when the last command word starts a
  transfer (bit 8) whose address byte (bits 7:0) is ``0xaa`` or ``0xab``,
  and otherwise leaves it clear. The driver's compositor probe addresses a
  compositor with those two bytes and reads bit 8 clear as an acknowledge,
  both a *software expectation*, so with the bit set the probe should fail
  and gfxinfo should print no compositor line, as in most published
  listings: of 99 gfxinfo records from real boards, 95 print none
  (*observed*, for example :src:`usenet-au03s8`). The model has no
  compositor and sets the bit as the no-compositor answer, an
  *approximation* of a board whose address bytes go unanswered, which is
  *inferred* (:re:`odsy
  devices/compositor/compositor-behaviour.md#what-real-boards-report
  @ec8574a10bb0; inferred; software`). The engine
  follows the byte writes to two clock parts, at bus addresses ``0x26`` and
  ``0x58``, and works the pixel clock out from their divider registers
  (:ref:`sgi-odyssey-retrace`); that the part at ``0x26`` is an ICS1523 is
  *inferred* (:src:`odsy 4125a7efd4ed devices/display/README.md`). No other
  device answers, so every other transfer acknowledges and returns zero
  (*approximation*). What a real board with no compositor does on the wire
  is *unknown*. A guest polling for completion sees it at once;
  this says nothing about the board's DDC EEPROM or monitor.
- ``0x2800``-``0x2809``: the scan-out's surfaces. ``0x2800`` is the base of
  the window-id and overlay buffer, ``0x2801`` the frame buffer's, ``0x2802``
  and ``0x2803`` the width and height (:ref:`sgi-odyssey-channel`),
  ``0x2807`` the pitch in tiles and ``0x2809`` the frame buffer's pixel size
  code (:ref:`sgi-odyssey-scanout`).
- ``0x2900``-``0x291f``: display modes for main drawable ids 0 to 31.
- ``0x2920``-``0x2927``: display modes for overlay ids 0 to 7.
- ``0x2500``-``0x25ff``: the hardware cursor (:ref:`sgi-odyssey-cursor`).
- ``0x2000``-``0x247f``: the line and frame tables of the timing
  generator, and ``0x2481``, whose write ends a timing load
  (:ref:`sgi-odyssey-retrace`).

The model keeps every word written to indices ``0x2000`` to ``0x2fff``.
A 32-bit load at offset 4 of an entry's 8-byte slot in the read window at
``0x220000`` returns the last word written there. That the shipped kernel
reads a few entries back is a *software expectation*; that the board returns
the last word written is *inferred*. The board's reset values for the
entries are *unknown* and the model resets them to 0. The first untagged
header word or undecoded index is logged; all later ones, whatever their
index, are silent.

``0x23380c`` returns the ``backend-version`` property in bits 2:0 and
zero elsewhere. gfxinfo prints those bits as the PB&J version, a
*software expectation*, and every capture in the identity table reads 1.
The IRIX 6.5.30 kernel's back-end initialisation also returns early
when bit 10 is set, a *software expectation* from the shipped kernel. The
model answers 0 there; the bit's meaning is *unknown*, and a read of the whole
word on a real board would settle it.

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
by analogy with the back-end port. Other widths are logged
and dropped. The FIFO is sequenced, not addressed: every store is the
next word of the stream, and nothing reads it back.

A store joins a queue that the engine runs behind the processor
(:ref:`sgi-odyssey-engine`). The command status at ``0x1064`` reads that
queue's level in 32-bit words, an 8-byte store counting two, clamped to a
FIFO of 32,768 words; bits 15:7 of ``0x106c`` show the same level in
doublewords (:ref:`sgi-odyssey-memory-config`). The level is 0 once every
store has run. The unit of 32-bit words is the model's own, an
*approximation*; what the board counts is *unknown*. The FIFO's depth, the 16-word low-water mark and the
use of the ``0x6b2`` word as a high-water mark are the model's choices, each
an *approximation*; no software the model has run shows the real ones, so they
are *unknown*. The kernel's set-up stores five set-up doublewords, ``0x6b0``,
``0x6b1``, ``0x6b3``, ``0x6b2`` and ``0x7b5``, and later ``0x7f0``, once each;
the model stores them, and the order is a *software expectation* from the
shipped kernel. Their roles and units are *unknown*. The engine holds 64 K
stores; a store that finds it full is answered busy until there is room, and
the shell retries. A real FIFO's behaviour when full is *unknown*.

Every command word carries its operand count in bits 13:10, 15 meaning
16. The model reads that field instead of keeping a per-command table,
*inferred* from traced X server and kernel streams on the model, where
it accounts for every word. A word with a nonzero top byte and bit 23
clear takes no operands whatever its count field says, *inferred* from
the same traces. A word the model does not decode is logged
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
lower), then writes 1 to the 32-bit word at page offset ``0x8fc``, once
the drawing before the switch is done. The
port, the word layout, the address pair and the completion word are the
model's (*approximation*). The page's ring and descriptor layout is
the one the IRIX 6.5.30 kernel reads back when it rebuilds an open
primitive, a *software expectation* from the shipped kernel; that the
board writes the page is *inferred*. A store with another opcode or bit
0 clear is logged and does nothing. A switch with no shadow address
programmed is logged and writes nothing.

.. _sgi-odyssey-fence:

Completion fence
----------------

The IRIX 6.5.30 GL library sends command ``0x0a5a`` as a host-write
fence, a *software expectation* from the shipped library. The model
reads its two operands as a fence slot in bits 14:0 with bit 15
requesting an interrupt, and a 16-bit token. It writes the token
big-endian to guest memory at the host-write base
(``0x4034``/``0x403c``) plus twice the slot, then sends the softsync
interrupt if asked. The raster unit does both, behind the drawing the
command stream queued before the fence, so the token lands after that drawing.
The operand layout, the base pair and the
interrupt are the model's (*approximation*). The write uses the
machine's physical address space directly, not an XIO DMA path
(*approximation*).

.. _sgi-odyssey-raster-rules:

Raster rules
============

Each row gives a stage's rule, which the engine follows, and the rating of
the rule against the board. The rule column is the arithmetic of the engine's
``subprojects/sgi-engines/crates/sgi-odyssey/src/dev/odyssey/pipe``, which is that of iris's VPro back
end, :src:`iris 9bc81b050881` ``src/dev/odyssey/pipe``. The evidence is the
vendor simulator's frames, which are not a capture from a board, a few
readbacks from a V10, and published widths. A stage the table omits keeps the
engine's own arithmetic.

.. list-table::
   :header-rows: 1
   :widths: 14 30 16 40

   * - Stage
     - Rule
     - Rating
     - Evidence, and what settles it
   * - Vertex snap
     - Window x and y truncate toward minus infinity to 1/256 pixel.
     - Direction *inferred*; grid *approximation*.
     - Rounding to nearest 1/256 instead moves 5 pixels of the vendor's
       perspective-textured frame (:src:`odsy 4125a7efd4ed devices/buzz/raster.md`).
       A V10's driver reports 3 subpixel bits
       (:src:`odsy 4125a7efd4ed devices/buzz/measured.md`), which conflicts
       with the grid, so the board's grid is *unknown*. V12 test 2.
   * - Coverage
     - A pixel is lit when its centre is inside. Edges are 64-bit integers.
     - *inferred*
     - It reproduces the simulator's triangle and alpha frames. The raster
       unit's patent (:src:`us-patent-6259460`) describes floating-point
       edges with one exponent shared per edge, so exact integers are the
       model's arithmetic. No readback test is listed.
   * - Tie rule
     - Left and top edges own a pixel centre on an edge.
     - *approximation*
     - No stored frame has a centre on an edge. The patent says only that
       one primitive owns a shared subpixel, so unique ownership is
       *inferred*. V12 test 2.
   * - Colour interpolation
     - Perspective-correct with f32 barycentrics, two weights rounded to 15
       bits and clamped, the third the remainder, and colour held as 12.12.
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
     - *inferred*
     - It holds for every tested value of the simulator's flat-colour frames,
       where round(255 c) moves 7020 and 60 pixels and floor(255 c) 4644 and
       36 (:src:`odsy 4125a7efd4ed devices/buzz/raster.md`). Those frames
       are the simulator's, so this establishes the simulator only.
   * - Deep colour store
     - A store to a 12-bit lane field or a 10:10:10:2 field keeps the
       fragment's 12 bits, cut to the field's width by dropping the low bits.
     - *inferred*
     - The 12-bit width of the pipeline is *established* by the white paper
       (:src:`sgi-vpro-12bit-whitepaper-j13937`), and the 10- and 12-bit
       visuals are a *software expectation* from the shipped X server. A
       window that keeps only eight of the twelve bits is the alternative,
       and no frame or readback seen tells the two apart. The cut is the
       8-bit store's rule, floor(256 c), taken at the field's width. A blend
       over such a window reads it at its own width. V12 tests 1 and 12.
   * - Depth
     - An f32 depth ratio is stored truncated into a 24-bit word of a 6-bit
       exponent and an 18-bit mantissa.
     - Word *inferred*; rounding *approximation*.
     - The host's depth conversion produces that word, and that the board
       stores it is a step from there
       (:src:`odsy 4125a7efd4ed devices/buzz/numeric-formats.md`). No stored
       frame depth-tests, so the board's rounding and the clear's mapping
       are *unknown*. V12 test 3.
   * - Stencil, alpha test, logic operation
     - The register layouts the host programs, a 12-bit alpha comparison,
       and bitwise logic over the whole 32-bit word, alpha included.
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
     - Width *established*; rounding *approximation*.
     - The width is published
       (:src:`sgi-vpro-12bit-whitepaper-j13937`). The simulator's antialiased
       frames fit source alpha over destination, and rounding is *unknown*.
       V12 test 5.
   * - Aliased lines and points, stipple
     - One pixel per major-axis column, the one whose span holds the line at
       the column centre, replicated along the minor axis for a wide line;
       square points.
     - *inferred*
     - iris records that a V10 draws the same pixels for widths 1 to 10,
       stipples and polygon modes, and the rule text of that reading is not
       held (:ref:`sgi-odyssey-v10-lines`). The simulator's rule samples the
       centre along the major axis. Whether the two are one rule is
       *unknown*: an end on a pixel centre separates them. V12 test 2.
   * - Smooth lines and points, fog, user clip planes
     - Smoothed coverage from iris's table (:ref:`sgi-odyssey-aa-lines`).
       Fog evaluates a curve from five coefficients.
     - *approximation*
     - The host sends the fog block five 12-bit signed coefficients with eight
       fraction bits and a depth-format scale, and the board is *inferred* to
       evaluate the fog factor from eye depth with them
       (:src:`odsy 4125a7efd4ed devices/buzz/tokens.md`). The evaluation
       precision is *unknown*. V12 tests 6, 9 and 10.
   * - Texture filtering, LOD, dither
     - Not rated.
     - *unknown*
     - Every stored texture frame is nearest and no frame sets the dither
       enable bit, so the weights, the sub-texel position and dither are
       unknown, and nearest sampling is *inferred*. iris's widths are its
       own. V12 tests 7 and 8.

Alpha, dithered colour and texture filtering keep the model's own
rounding, each an *approximation*. The OpenGL stream's primitives, rectangle
fills and points included, take these rules.

.. _sgi-odyssey-aa-lines:

Smoothed lines
--------------

The engine covers a smoothed line from two 65 by 65
tables, for widths 1 and 2, indexed by slope and by the distance in sixteenths
of a pixel from the pixel centre to the line at the column centre
(:src:`iris 9bc81b050881` ``src/dev/odyssey/pipe/line_aa.rs``, the same file
as the engine's). For an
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
unfit (:src:`odsy 4125a7efd4ed devices/buzz/raster.md`). The engine does not
use it.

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
   * - 12
     - Whether a 10:10:10:2 or 12-bit window stores more than eight bits of a
       drawn or DMA'd colour, how a 16-bit component is cut to twelve, and
       how twelve bits reach the gamma table.
     - A 12-bit and a 10-bit gradient written by DMA and by triangle, read
       back as unsigned short and as 10_10_10_2, and the colour at the DAC
       or by CRC.

.. _sgi-odyssey-dma:

DMA
===

The model has a page-table engine for large image and texture
transfers. Command word ``0xe01`` and three operand words start it; the
model unpacks a translation-table physical address from operands 0 and
1, taking bits 16:0 and 29:23 of each as one 24-bit half. The table is a
32-byte header of eight big-endian words followed by 8-byte entries,
each a byte address in bits 63:16 and a length in bits 15:0, at 16 KiB
page granularity, ended by a zero-length entry. The model reads at most 12
entries for one transfer. The engine reads the table and the data through the
shell's guest-memory path, so an address that is not RAM fails the transfer
(:ref:`sgi-odyssey-engine`).

The model reads the header as the board buffer (word 0, in 16-byte units,
``0x2000`` for the screen), the destination's pitch in tiles (word 2), the
rectangle origin and size (words 1 and 3), the format
(word 4), the source row skip and row length (words 5 and 6), a pixel size
code (word 7 bits 18:16). It also reads the DMA-done interrupt request (word 7
bit 31) and the direction (word 7 bit 24 set for board to host). The
descriptor packing, the table and header layouts and the direction bit are the
model's (*approximation*). Word 7 bit 30 set puts the bottom row first; the
IRIX 6.5.30 GL library sets it when source and destination descriptions
differ, a *software expectation* from the shipped library. A completed
transfer that asked for it sends the DMA-done interrupt, if the routing is
programmed (:ref:`sgi-odyssey-interrupts`). Command word ``0xe03`` is logged
and does nothing.

A transfer whose pixels have components wider than a byte, 16-bit or 32-bit
components, or 10:10:10:2, into a window or screen field that keeps more than a
byte (the 12-bit lanes, the 10:10:10:2 field) is stored at the field's width,
by the draw drawable and by the screen's address alike: a 10-bit component
repeats its top bits to twelve, a 16- or 32-bit one is rounded to twelve (the
scale an 8-bit source takes, at twelve bits), and the field keeps the top ten
or twelve. A source with no alpha, such as three shorts, stores full alpha
(*inferred* from GL's rule for a missing alpha). A GL read of
such a window returns the stored bits: a 10:10:10:2 read of a 30-plane window
gives the field's word, a 16-bit read of a 12-bit window spreads each twelve
bits to sixteen by repeating the top four (*approximation*), and a byte read
gives the top eight. The write and read headers are a *software expectation*
from the shipped library; that the board keeps the bits is *inferred*, and the
rounding, the repeat and the read's spreading are each an *approximation* (V12
test 12). Not modelled at the field's width, so kept at eight bits: a transfer
with a pixel-transfer scale or bias, a copy between fields of different
formats or through a filter, a fill or a clear (the clear colour is 8 bits),
the GPU raster unit, and any window-id or index field.

A transfer to a board buffer lands in board memory at the address word 0
names (:ref:`sgi-odyssey-memory`). The IRIX 6.5.30 kernel pages objects
between board memory and host memory when a small board's memory fills, with
headers that give 2, 4 or 8 bytes a texel, a *software expectation* from the
shipped kernel. The model copies the 2-, 4- and 8-byte forms as words,
unconverted. A transfer from the board reads the screen, a drawable or a
buffer in the layout word 4 names. A read of the screen by its base address
or of a drawable reads each pixel through the display mode of the window id
stored under that pixel, as the scan-out does
(:ref:`sgi-odyssey-scanout`), when that mode names a field of the size word 4
gives, and otherwise as the header's own packing says. The X server's
read of a window by the screen's address is a *software expectation*
(:src:`odsy 4125a7efd4ed software/xsgi/odyssey-so-reads.md`); that the
board decodes each pixel by its own window's mode is *inferred* from the
scan-out. An index read of a pixel whose mode is RGB, or whose value does not fit
the width of the read, writes nothing and is logged once, and an index read of a buffer that is
not the screen or a drawable does the same, because that memory records no
display mode (*approximation*).

.. _sgi-odyssey-memory:

Board memory
============

Every VPro board keeps commands, framebuffers and textures in one
SDRAM pool with no separate texture memory. The IRIX 6.5.30 kernel
manages that pool and pages objects out to host memory when it fills, a
*software expectation* from the shipped kernel. The model holds the pool as
the product's 32 or 128 MB of 64-bit words, in the RAM block the shell lends
(:ref:`sgi-odyssey-engine`), and nothing in the aperture reaches it: the guest
moves data in and out only through DMA, copies and drawing. Memory reads zero
after a reset and holds whatever was last stored otherwise (*approximation*).

A surface is a base address in 16-byte units, a pitch in tiles and a pixel
size of 2, 4, 8 or 16 bytes. The guest programs all three: the IRIX 6.5.30
kernel and X server set a 1280 by 1024 frame buffer at base ``0x2000`` with a
pitch of 80 tiles of 16 by 16 pixels and 8 or 16 bytes a pixel, each a
*software expectation* from traces of the shipped software
(:src:`odsy 4125a7efd4ed devices/buzz/measured.md`, section 4). The model
stores the tiles in row-major order of tiles and the pixels in row-major order
inside a tile. That layout is the model's choice (*approximation*): the
board's address map, tiling and the pixel order inside a tile are *unknown*,
and nothing the host can read shows them. V12 test 11.

A frame-buffer pixel holds the fields of one or two windows at byte offsets
the pixel mode and each window's display mode name: a colour field for each
of buffers A and B, and for a window with depth its depth and stencil
(:ref:`sgi-odyssey-scanout`). The window-id buffer, a separate surface with
2-byte pixels, holds the main drawable id in bits 7:3 of the first byte and
the overlay id in bits 2:0, and the overlay pixel in the second. A field
narrower than its 8-byte word reads and stores as the bits of that word its
bytes occupy, the lowest address highest. A field that runs across two 8-byte
words is a guest error: it reads 0, a store to it is dropped, and the first
one is logged as a warning, once for the process. The hardware's behaviour
for such a layout is *unknown*, and the traced software places no field
there, so no evidence of such a layout exists. The depth word takes the
top three bytes of a 4-byte depth and stencil field and the stencil byte the
last, the model's choice (*approximation*); how the board divides that field
is *unknown* (:src:`odsy 4125a7efd4ed devices/buzz/measured.md`, section 5).
A texture level sits in the pool at the descriptor address the guest gave.

A surface base arrives as a pixel-mode base word of 29 bits in 16-byte units,
so bit 28 puts the surface at or past 4 GiB and the word reaches 8 GiB.
QEMU recordings of a V12 session show both IRIX 6.5.30 software and the stock
Octane2 PROM sending ``0xdeadbeef`` in a pixel-mode select, for a surface at
``0x1eadbeef0``. odsy lists ``0xdeadbeef`` as a marker value
(:src:`odsy 4125a7efd4ed devices/buzz/words.md`), the fill pattern of a slot a
record does not use. The PROM draws its background gradient under such a
select, which is a *software expectation* from the shipped firmware. What the
board does with an origin past its memory is *unknown*.

The model treats a select whose origin, as a byte address
``(origin & 0x1fffffff) * 16``, is at or past the memory the board reports
as naming no surface. The previous origin stays, the rest of the select
applies, and the first such select since a reset is logged as a guest error.
That is an *approximation*. Its limitation is that a guest that meant a
surface there draws on the old one, where the board might wrap, fault or
ignore the drawing. The earlier C model took the same rule, and the PROM's
recorded stores check it
(``tests/data/sgi-replay/odyssey-prom-gradient.replay``: the fill must land at
the origin ``0x2000`` that the PROM selected before). Every other base is
added to a pixel's offset with wrapping arithmetic and masked into board
memory, so a surface that starts inside the memory but runs past its end
aliases into it. Whether a board wraps, ignores or faults there is *unknown*,
and wrapping is an *approximation*. V12 test 10.

In the model, register ``0x0424`` in the command stream selects which
colour buffers a write reaches: bits 1:0 buffer 0 and bits 3:2 buffer 1
(*approximation*). Stereo is not modelled: a right-eye bit draws to the
same buffer as its left-eye bit. Out of reset the mask draws buffer 0
(*approximation*), so firmware and console drawing is visible.

.. _sgi-odyssey-display:

Display
=======

The engine composes the frame from board memory and the shell gives it to the
shared scan-out, which owns the console and the shared-memory display
(:ref:`display-shm`). The shell asks for a frame only after the guest has
stored to the board. A frame composed while the board was drawing is composed
again only once the board has written its memory or finished: a board that
stays busy and changes nothing keeps its picture.
The CPU frame is composed on a pool thread, on a reader of the engine's own that
takes neither the big lock nor the device lock for the compose, so guest
accesses, the retrace and the interrupts the engine raises go on meanwhile. The
job takes the device lock only briefly, to ask whether the board is idle.

The engine also says which picture lines a store reached
(``sgi_odyssey_take_damage``), and the shell composes only those
(``sgi_odyssey_composer_scanout_rows``). A store to the frame buffer or the window-id
buffer marks the 16-line bands under it; a change to a register, the video
mode, the displayed-buffer bits or the colour maps the scan-out reads marks
every line, and so does a GPU raster unit or GPU scan-out, whose stores the
CPU does not see. This is the model's bookkeeping and no hardware behaviour,
so it carries no rating: the picture is what a whole compose makes, which the
``marked_rows_equal_the_whole_frame`` test checks for each kind of change.

.. _sgi-odyssey-scanout:

Colour resolution
-----------------

The scan-out reads board memory as back-end entries ``0x2800`` to ``0x2809``
describe it and resolves each pixel by itself (:ref:`sgi-odyssey-backend`).
While the width, the height or the pitch is 0, or the width is more than
the pitch's tiles hold, the picture is black. Otherwise it reads each pixel's
window-id byte, takes the main drawable id from bits 7:3 and picks the
colour field of buffer 0 or 1 by that id's bit in the displayed-buffer register
``0x10d4``. Which buffer a clear bit shows is *unknown*; the model shows
buffer 0. The main id selects one of 32 display modes at back-end index
``0x2900`` plus the id, so windows of different visuals share one screen. That
the window id picks the mode word and the displayed bit picks the buffer is
*inferred* from the live mode words IRIX 6.5.30 writes
(:src:`odsy 4125a7efd4ed devices/buzz/measured.md`, section 9).

A display mode word places and decodes the colour. Bits 24:13 are four
3-bit groups: the window's pixel size, the colour field's size in 2-byte
units, and the byte offsets in 2-byte units of buffer 0's field and buffer
1's. Bits 12:9 are the display format: ``0xc`` RGB at 4 bits a channel,
``0xb`` 5, ``0xa`` 8, ``0x9`` 10 and ``0x6`` 12, and any other value a colour
index. The word layout is a *software expectation* from the words the shipped
X server and kernel write, and the format codes are *inferred* from the
visuals bound to each id (both :src:`odsy 4125a7efd4ed devices/buzz/measured.md`,
section 9). A field the mode places past the end of the pixel reads black.

Bits 8:4 name a colormap group, a *software expectation* from the shipped X
server (same section). Groups 26 and up are RGB: each 8-bit channel,
folded to the mode's width by repeating its top bits, is widened to 12 bits,
mapped into the 1,536-entry gamma table at ``0x1a00`` and shown as the top
eight bits of that entry. Below 26 the field is an index into
``256 * group + (value & 0xff)``, or the 4,096 entries from 0 for group 0,
and group 25 resolves like the others. A pixel whose overlay id's mode has
bit 0 set and whose overlay byte is nonzero shows overlay colormap entry
``256 * (mode bits 7:3) + byte`` instead. The overlay mode's enable bit and
group field are *inferred* from the live words in the same section. The group
numbering, the 12-bit widening, the gamma ranges and the fold are the model's
(*approximation*).

A tap that asks for wide pixels (:ref:`sgi-video-io`) gets each gamma entry's
ten bits rather than its top eight, the entry layout being the colour-map
words' (*software expectation*, the same section); its top eight bits are the
frame's. Whether the board's output carries all ten bits to the DAC is
*unknown*.

A window whose display format is 10 or 12 and whose colour map group is RGB
shows each channel at the width its field holds: the 10:10:10:2 field's ten
bits or the lanes' twelve, widened to twelve bits by repeating their top bits
and mapped into the gamma table as above, so a wide tap gets ten distinct
bits a channel and the frame's top eight are the same colour. An 8-bit picture
in such a window shows what it shows in an 8-bit one, because widening an
8-bit channel and keeping it twelve bits wide is the same widening. That the
visuals are 30-plane TrueColor and RGBA 12/12/12/12 is a *software
expectation* from the shipped X server; that the scan-out takes the field's
whole width into the table is *inferred* from the table's 12-bit input; the
repeat-the-top-bits widening is an *approximation*, and how the board reduces
a 12-bit channel is *unknown* (V12 test 12). The fold is bits 11:9 of the
display-mode word and the format code bits 12:9, and the 10- and 12-bit
formats (9 and 6) are never a 4- or 5-bit fold's code, so such a window is
never folded (the model's decoding of the format codes, *inferred*).

The id byte's layout, main id in bits 7:3 and overlay id in bits 2:0,
is how the IRIX 6.5.30 X server writes it, a *software expectation*
from the shipped server; it also allocates main id 0 like any other.

.. _sgi-odyssey-channel:

Display channel size
--------------------

The guest writes the active width and height to back-end indices
``0x2802`` and ``0x2803``: 1280 by 1024 from the PROM and kernel, and
1280 by 720 after the X server loads a 72 Hz 1280x720 format (a *software
expectation*, seen in a model run with the ``v6`` product). That these indices
set the displayed size is *inferred* from those writes and the format
gfxinfo then reports. The model shows the top-left of the surface at the latest
nonzero size. A zero width or height leaves the displayed size alone and blanks
the picture until a nonzero one is written, and a size beyond 1280 by 1024 is
cut to it and logged. Reset returns the size to 1280 by 1024. IRIX on a V12
defaults to 1920x1200, which the model shows cut to 1280 by 1024
(*approximation*).

Grades: that the guest writes the selected format's active size to these
indices is a *software expectation* for the 1280x1024, 1280x720 and 1920x1200
formats, seen in a model run. That they set the displayed size rather than a
pan origin is *inferred*. The board's maximum size is *unknown*; the 1280 by
1024 limit is the model's, not a hardware figure.

.. _sgi-odyssey-retrace:

Retrace
-------

The retrace follows the mode the guest programmed. The engine sums the line
table at back-end index ``0x2000`` and the frame table at ``0x2400`` into
pixel clocks a line, lines a frame, picture lines and fields, and divides by
the pixel clock that the clock part, programmed through the back end's I2C
ports, makes
(:src:`iris 9bc81b050881` ``src/dev/odyssey/display_fifo.rs``, the same file as
the engine's). A write to the timing generator's control entry ``0x2481``
ends a mode load and makes the engine adopt the tables and the clock; a new
display channel size does too. For a table or a clock the guest has not
programmed the engine uses the 1280 by 1024 60 Hz timing, 1688 by 1066 total
pixels at 107,964,476 Hz. One retrace interrupt comes each frame period,
whatever the fields a frame has (:ref:`sgi-odyssey-fields`). A mode whose
period is under 1 ms, or whose frame is too long to count, has no retrace.
The shell's scan-out follows the engine: its retrace paces the
shared-memory display's viewers, any tap and the ``sgi-vsync`` output, and
takes the mode the engine adopted (its frame clocks, pixel clock, fields and
lines) with the phase the engine restarted at, so the two retraces fall
together at the start of each frame. A mode of more than one field retraces
the scan-out at each field, as :ref:`sgi-odyssey-fields` says, and the
interrupt once a frame. Until the engine has a mode the scan-out runs the
default above (*approximation*).
The table addresses and the pixel-clock relation match the video format
files read in the odsy display notes
(:src:`odsy 4125a7efd4ed devices/display/README.md`), which classify
line-table entries by a fit to 34 of 38 tables, so the layout is *inferred*.
The retrace period derived from it is an *approximation*, and what the board's
timing generator does with the tables is *unknown*. V12 test 11.

.. _sgi-odyssey-fields:

Fields and frames
~~~~~~~~~~~~~~~~~

The shipped format files describe 1920x1200_30f as progressive, with two
fields a frame and 1200 lines in each, so each field repaints the whole
frame, and 1920x1080_30i as interlaced, with two fields of 540 lines
(*software expectation*). The frame rate of the first is 29.9 a second and its
field rate 59.8 (*software expectation*), and the field rate is the monitor's
refresh (*inferred*).
The shipped display software gives a progressive format a refresh of its
fields a frame times its vertical retrace rate, and the shipped kernel's
retrace handler advances the video-sync counter once for each retrace
interrupt, with no field or parity test; these are *software expectation*
(:src:`odsy 3140b5115648 software/kernel/ip30/readings/retrace-field-or-frame.md`).

The timing generator's vertical interrupt output pulses once a frame, on the
first line only, in all 71 shipped format files, interlaced ones included, and
its end-of-field output once a field (*software expectation*,
:src:`odsy cbc235a00faf software/kernel/ip30/readings/retrace-field-or-frame.md`
and :src:`odsy cbc235a00faf devices/display/README.md`). The shipped driver
routes no generator output to the retrace source, and the source has no flag
bit (*software expectation*,
:src:`odsy cbc235a00faf devices/board/interrupts-fifo-reset.md`).
The VPro porting guide says the counter ticks "upon the completion of the
display of each full frame" (*software expectation*,
:src:`007-4271-001 p. 32`). The OpenGL guide, which is not specific to this
board, says it ticks at each vertical retrace, at the field rate on an
interlaced monitor (*software expectation*, :src:`007-2392-003 p. 288`). That
the vertical interrupt output is what raises the retrace interrupt rests on
its name and on the porting guide, and no source reads the board's retrace
interrupt rate in any format, so the rate is *unknown*: about 29.9 a second
for 1920x1200_30f if the vertical interrupt raises it, about 59.8 if the
end-of-field output does. A capture of the interrupt on a board in that
format settles it.

The model raises the retrace interrupt once a frame, at the start of the
frame's first field, in every mode of more than one field, field-sequential
stereo included, and a swap latches at that retrace, so it shows at the next
frame boundary (*approximation*). The model keeps no video-sync counter: the
guest counts the retrace interrupts, once a frame. A mode of one field is
unaffected. The model's scan-out still refreshes once a field, and its
retrace for the ``sgi-vsync`` output and the viewers keeps that rate
(*approximation*).

When the engine adopts a mode whose line, frame, field, blanking or
pixel-clock timing differs from the current one, and when a new display
channel size is set or the board is reset, the retrace phase restarts: the
next retrace comes one period after the engine's next pump, whatever the phase
was. A mode load that changes none of them restarts nothing, and a pixel clock
that the guest reprograms takes effect at the next write to ``0x2481``. What phase the board's timing generator
keeps when its pixel clock is reprogrammed is *unknown*, and restarting is an
*approximation*.

.. _sgi-odyssey-swaps:

Buffer swaps
------------

``0x10d4`` holds one bit per window: which colour buffer it shows.
Writing ``0x10b4`` arms flips; writes accumulate. Writes to ``0x10c4`` set
displayed bits and writes to ``0x10cc`` clear them, the kernel's path for an
immediate swap, and both take effect at the next retrace, which in a mode of
more than one field is the next frame's (:ref:`sgi-odyssey-fields`); for one
window a later write to either replaces the earlier. At each retrace the model
first latches those sets and clears, then XORs the armed mask into ``0x10d4``,
clears it and repaints, so a frame is never shown half from each buffer.
``0x10bc`` is stored with no effect. A direct write to ``0x10d4`` is stored.
That ``0x10c4`` sets and ``0x10cc`` clears one displayed-buffer bit a window,
latched at vertical retrace, and that ``0x10d4`` reads the latched state, is
*inferred* from the shipped IRIX 6.5.30 kernel's use of them
(:src:`odsy 4125a7efd4ed devices/display/README.md`). The roles of
``0x10b4`` and ``0x10bc``, the displayed-buffer encoding and the latch point
are the model's (*approximation*).

Once the routed target is programmed, every retrace the model raises sends
the retrace interrupt, armed or not; whether the board can mask the retrace
source is *unknown*.

.. _sgi-odyssey-cursor:

Hardware cursor
---------------

OpenBSD's console uses 1280 by 1024 at 32 bits per pixel and draws its
cursor in software, a *software expectation*. The model has no DDC or EDID
and no second channel. The display back end's 32 by 32 hardware cursor,
entries ``0x2500`` to ``0x25ff``, is drawn into the picture the engine
composes, over the main and overlay planes after colour resolution; its glyph,
plane, colour and position layouts are the engine's, each an *approximation*,
and the position is read as x in bits 31:16 and y in bits 15:0, as signed
values. The shell reports the glyph's top-left pixel to the shared-memory
display (:ref:`display-shm`) as the cursor's position while it is enabled
(control bit 0), and tells it there is none otherwise, so a viewer can steer an
absolute pointer by it; the board has no hot spot, so the pointer
lands the hot spot's offset in the glyph away (*approximation*).

.. _sgi-odyssey-gpu:

Host GPU drawing
================

``x-gpu=on`` gives the shared engine a GPU unit: it draws on a host Vulkan,
D3D12 or Metal adapter and composes the scan-out there, and every word it
stores in board memory equals what its CPU back end stores. The option changes
host drawing only; registers and interrupts are the same either way, and a
stream saved with the option on loads with it off and the reverse. It is
off by default and the ``x-`` prefix marks it experimental. A software
adapter (lavapipe, WARP) is refused, because the host CPU would do the drawing:
``SGI_GPU=software`` in the environment opens only that adapter instead.
``SGI_GPU=off`` makes ``x-gpu=on`` fail at realize. If no adapter opens, or the
only one is refused, realize fails with the reason rather than drawing on the
CPU.

By the engine's contract a status read never waits for the GPU, only for the
engine's CPU work, while a pixel read, a copy source or a scan-out waits for
the GPU batches that touch it. A lost GPU device stops the machine, since
GPU-only blocks cannot be recovered. At VM stop the shell quiesces the engine
and brings every GPU-drawn block back into the lent board memory before
migration's last pass; the stream is then the one the CPU back end writes.

The engine is built on the same host device that exports the shared-memory
display's GPU images, so a viewer that imports them (:ref:`display-shm`)
is lent the picture by the engine's scan-out pass drawing straight into the
image (made at the engine's size), with no readback, no CPU scan-out and no
second pass. The CPU frame is made only for a viewer
on shared memory, a screendump or a console, by a readback that waits for the
GPU on another thread. The compose is still submitted under the big lock and
the device lock, which is not bounded (it waits for the engine's current batch
and, on a software adapter with a cold shader cache, for the driver). A tap's
per-retrace update waits for a read in flight, under the big lock, and then
reads back under it as well. If the adapter cannot export its images the
viewer gets shared memory, as for every board.
With viewers of both kinds each sample makes both frames. The engine shares
the display's device, so a loss of that device from display work also faults the
engine and stops the machine, as a loss of the engine's own device did.

.. _sgi-odyssey-reset:

Reset
=====

No VPro reset value is published or measured. Reset is one domain: the
model returns every register in the map to its listed value, sets
interrupt flag ``0x200``, clears the enable mask, the lookup RAM, the back-end
entries, every display mode and the cursor, empties board memory, abandons the
command stores still queued, restarts the command and back-end parsers, puts
the draw mask back to buffer 0 and the display channel back to 1280 by 1024,
and restarts the retrace phase. The widget control register's low nibble
reloads the board's widget number. Properties, the identity, the memory word
and the one-wire image are configuration and survive reset. The shell
stops the engine's threads for a reset, and restarts them if the machine is
running; a fault the engine had stopped on is cleared by it.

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
routine that writes it. The engine runs the pulse after the command
stores that precede it, inside the store itself.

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
(*approximation*); the model logs a size, bank or latency field that
disagrees with the memory configuration word, a model
choice whose board behaviour is *unknown*. The board's warm reset is
*unknown*.

.. _sgi-odyssey-migration:

Migration
=========

The shell migrates the slot, the board memory and the engine's state. Board
memory, which holds the frame buffers, the window ids, depth, stencil and
textures, is a RAM block of the device and travels as guest RAM. The engine
saves everything else as one versioned blob after the shell has stopped its
threads and waited for its work to finish: the registers,
the lookup RAM, display modes and cursor, the command parser, context and
current-attribute state, the scan-out's mode, and the GL state the engine
keeps in its registers. The stream carries the engine's own state version, and
a destination whose engine has another one refuses it. The presented frame is
not migrated; the destination composes it again, and its retrace phase starts
over (:ref:`sgi-odyssey-retrace`). The engine refuses a state saved
by a board of another product or memory size, so those properties must match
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

- A displayed size of at most 1280 by 1024, cut from the top-left of the
  surface. No DDC, EDID or second channel. The retrace follows the timing
  tables and clock the guest loads and is 60 Hz until it loads them.
- No uploaded program runs. Program uploads are stored; the model
  recognises the known geometry programs and does their work itself.
- Board memory is the model's layout of the pool: tiles of 16 by 16 pixels in
  row-major order, the pixel order inside a tile and the division of a
  depth and stencil field are model choices, not the board's. Nothing in the
  aperture reaches memory.
- No crosstalk error, timeout or bus error is ever reported. The status
  and error registers read zero.
- The command FIFO's depth (32,768 words), its 16-word low-water mark, its
  use of ``0x6b2`` as a high-water mark and the 64 K stores the engine queues
  are model choices. Execution time is not modelled, only the order of
  stores, drawing and reads. A measured idle V12 returns ``0x00034080`` at
  ``0x1064``, which the model's idle value differs from.
- The self-test register answers only one exact store sequence.
- Smoothed lines take iris's table, taken from a V10 and applied to every
  product, and aliased lines the engine's centre rule; neither is measured on
  a V12 (:ref:`sgi-odyssey-aa-lines`).
- Routed interrupt sources send set packets only, one packet a line is kept
  for each pump, and a source raised before its routing is complete is lost.
- The identity record names the Octane board on every machine.
- The DM5 option (``dm5=on``, V12 only) is the breakout box's slave at
  address ``0x77`` on the option port, framing only; the VPro side's own
  words and the DM5's video outputs are not modelled (:doc:`vbob-hd-options`).
- Stereo and the right-eye bits are folded onto the left eye.
- Back-end indices outside the ones the back end lists are not decoded.
- Accesses to an offset or width the map does not list are logged, read zero
  and drop writes without a bus error. Each offset and direction is logged
  once, up to 64 distinct reports; undecoded command words have their own
  budget of 64. Reads of the write-only registers and writes to read-only
  ones are logged each time. The engine's lines reach the QEMU log under
  ``guest_errors`` and ``unimp`` alike. Every access is traced with
  ``sgi_odyssey_mmio``, including the ones whose report is suppressed.

.. _sgi-odyssey-tests:

Tests
=====

The shell's contract is tested with qtests, and the engine's behaviour with
cargo tests in the iris tree (``src/dev/odyssey/tests``), which the exported
crate does not carry.

``tests/qtest/sn1-odyssey-test.c`` holds the register contract, run on a
Fuel with the device's own defaults and split into groups by
``tests/qtest/sn1-odyssey-test-groups.txt``. The ``board`` group covers
identity, the configuration block's two spellings, widget control,
the interrupt registers, packet composition and the routed flag vector,
reaching the Bedrock, the I2C ports, command status, reset and the processor
credit return. The ``profile`` group covers the four products' identity,
memory word, board name and the one-wire part. The ``fifo`` group covers the
low-water interrupt, the set-up registers, the self-test sequence and the
host-write fence. ``tests/qtest/sn1-odyssey-query-test.c`` covers the
current-attribute query records.

``tests/qtest/octane-vpro-test.c`` checks each product's identity and
memory size, and the default board's interrupt path to HEART, at
Crossbow widget 11 on the ``octane`` and ``octane2`` machines, that posted
command FIFO stores draw the same pixels, and the board's reset by a
``0x100c`` pulse and by a link reset in the Octane2's graphics port.
``tests/qtest/sn1-fuel-vpro-test.c``
does the same at XBridge widget 13 on the Fuel, and that a headless Fuel
has no board. ``tests/qtest/sgi-graphics-pipes-test.c`` checks the
catalogue's VPro offers and refusals and the widget 12 board on the
IP53 profiles. ``tests/qtest/sgi-migration-roundtrip-test.c`` migrates
the stored registers on a Fuel. ``tests/qtest/sn1-pi-gfx-test.c``
covers the counted-store credit return. ``tests/qtest/sgi-replay-test.c``
replays recorded register streams, an Octane2 V12 session among them, through
the board and compares what the guest reads.

``tests/qtest/display-shm-machine-test.c`` also counts the retrace interrupts
HEART receives in a second of guest time for a 30 Hz mode of two fields whose
fields each hold the picture and one whose fields hold half of it: 30 in both.

The engine's cargo tests (``cargo test`` in the iris tree) cover the
drawing, DMA, texture, display and register behaviour on this page: the
raster rules, the per-pixel display-mode decode of the scan-out and of
reads of the screen, the retrace timing, the swap latch, the
interrupt flags, and the straddling of fields across words. Their recorded
cases replay what the earlier qtests did against the board, from
``src/dev/odyssey/testdata/qtest`` in the iris tree.

The model runs no uploaded program and the shoji boot checks start the
board with no microcode or timing tables, so no guest run reaches these
paths, except the Bedrock level clear: the HAL runs it at every start on
IP35, and no test observes it there. Only host tests in the shoji
repository (commit ``d88cb5673547``) cover them. Each rating is for the
fact and the source beside it: the tests check the code against its
authors' reading and are no measurement of hardware.

.. list-table::
   :header-rows: 1
   :widths: 40 35 25

   * - What the guest software relies on
     - Host tests
     - Rating and source
   * - A mode set programs the clock part over the two-wire controller,
       loads the frame and line tables, then writes the display registers.
     - ``a_plain_mode_is_set_in_the_published_order`` in
       ``crates/odsy/src/modeset.rs``;
       ``one_register_write_pushes_the_published_control_words`` in
       ``i2c.rs``
     - :re:`odsy devices/display/README.md#the-order-of-one-mode-set
       @992dd48bc345; software expectation; software`;
       :re:`odsy
       devices/pbj/i2c-controller.md#one-register-write-clock-part
       @992dd48bc345; software expectation; software`
   * - Stereo formats set their flags, and external sync retunes the clock
       when lock is gained or lost.
     - ``the_format_flags_pick_their_bits_and_the_unsupported_ones_are_refused``
       in ``tools/odsy-modes/src/tests.rs``;
       ``gaining_lock_loads_the_locked_values_on_the_second_part_and_sets_bit_1_of_the_generator_word``,
       ``losing_lock_restores_the_free_running_values_and_clears_bit_1`` in
       ``crates/odsy/src/genlock.rs``
     - :re:`odsy
       devices/display/README.md#the-320-byte-structure-builder-in-the-x-module
       @992dd48bc345; software expectation; software`;
       :re:`odsy
       devices/display/video-sync-hooks.md#15-genlock-and-framelock-in-software
       @992dd48bc345; software expectation; software`
   * - A pending Bedrock interrupt level is cleared by writing its bare
       number.
     - ``every_vpro_level_is_cleared_with_its_bare_level_number_in_bank_0``,
       ``quiescing_clears_a_stale_vpro_level`` in ``ip35/hal/src/irq.rs``
     - :re:`chips
       platforms/ip35/graphics-widget-attach.md#how-the-bedrock-level-for-each-object-is-chosen
       @610d2b2709a3; software expectation; software`
   * - The microcode load sends the first 2,048 records, and taking the board
       back loads it again.
     - ``a_read_array_is_sent_as_the_program_then_the_closing_word`` in
       ``crates/odsy/src/ucode.rs``;
       ``driver_ran_loads_the_microcode_the_miniport_handed_over`` in
       ``crates/odsy/src/tests.rs``
     - :re:`odsy software/kernel/bringup-without-prom.md#the-list
       @992dd48bc345; software expectation; software`;
       :re:`odsy
       devices/board/interrupts-fifo-reset.md#taking-the-board-back-after-a-crash-or-a-lost-manager
       @992dd48bc345; software expectation; software`
   * - A depth-tested triangle and a depth clear take a vertex z in the
       clear operand's units.
     - ``a_depth_tested_triangle_turns_the_test_on_and_off_and_scales_z_to_the_far_plane``,
       ``a_depth_clear_is_a_quad_that_writes_depth_and_no_colour`` in
       ``crates/odsy/src/tests.rs``
     - :re:`odsy devices/buzz/raster.md#the-depth-clear
       @992dd48bc345; software expectation; software` for
       the clear; extending it to a triangle's vertex z is *inferred*
