.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-crime:

=============================================
CRIME: memory controller and rendering engine
=============================================

Used in :ref:`sgi-ip32` (O2).
CRIME (CPU, Rendering, Interconnect and Memory Engine) is the O2 system
ASIC. It joins the processor to main memory, collects the interrupts of
MACE, GBE, VICE and its own units, keeps a timer and a watchdog, and
contains the rendering engine that draws into main memory
(:src:`sgi-crime-1.5-spec PDF p. 13`; interrupts on PDF p. 106, timers
on PDF p. 112-119, address map on PDF p. 47-52). QEMU models it as
``sgi-crime`` in ``hw/mips/sgi/crime.c`` (memory controller) and
``hw/mips/sgi/crime-engine.c`` (rendering and transfer engine), with state in
``include/hw/mips/sgi/crime.h`` and ``crime-engine.h``. The ``o2`` machine (:doc:`../ip32`)
fits it with the ``legacy-software`` profile, the eight-bank memory and
the functional memory transfer engine. VICE, whose interrupt CRIME
collects, has its own page (:doc:`vice`).

.. seealso::

   Platform pages: :ref:`sgi-ip32`.

The model follows the CRIME 1.5 specification. A second profile,
``legacy-software``, presents the identity published O2 captures show.
The ``o2`` machine uses the second. The 1.5 profile is the specification's chip, which no capture
shows in a shipped O2; the legacy profile reads the low ID byte that
shipped O2s read but not their upper ID word (:ref:`sgi-crime-identity`).
The rendering engine is a small functional subset. The ECC
logic and VICE are not modelled, and the processor error detector only
flags addresses no chip claims.

Facts are rated as described in :ref:`sgi-ratings`.

.. _sgi-crime-sources:

Sources
=======

- The *CRIME 1.5 Specification*, revision 0.3, 2 June 1997,
  :src:`sgi-crime-1.5-spec`. Citations give the PDF page. The printed
  page is the chapter-page number at the foot of each sheet, for example
  PDF p. 114 is printed 5-26. The specification describes CRIME 1.5, not
  1.1, and is marked proprietary and confidential in its own footer.
- Three published captures: an OpenBSD 5.2 boot report of an O2 with a
  195 MHz R10000 (:src:`dmesgd-2432 line 150`), a NetBSD 9.99.31 boot
  report of an O2 with an R12000 (:src:`dmesgd-5290 line 167`) and a
  published hardware inventory (:src:`bukosek-sgi-o2`).
- The *O2 Technical Report*, :src:`o2-technical-report`, for the memory
  sizes the board supports (32 to 256 MB with 16 Mbit SDRAMs, 128 MB to
  1 GB with 64 Mbit SDRAMs).
- Linux ``arch/mips/include/asm/ip32/crime.h``,
  ``arch/mips/sgi-ip32/crime.c``, ``ip32-memory.c``, ``ip32-irq.c`` and
  ``ip32-reset.c`` at ``db2ddb871435``, as software expectations.
- NetBSD ``sys/arch/sgimips/dev/crime.c``, ``crimereg.h`` and
  ``crmfbreg.h`` at ``07004b2a9dac``, as software expectations.
- OpenBSD ``sys/arch/sgi/localbus/macebus.c`` at ``2df91d80c104``, as a
  software expectation for how the revision is printed.

Where the specification, the drivers and the model disagree, the page
says so under the register it concerns.

.. _sgi-crime-identity:

Identity and placement
======================

The ID and revision register has the ID value in bits 7:4, reset ``0xb``,
and the revision in bits 3:0, reset 1, so CRIME 1.5 reads ``0xb1``
(:src:`sgi-crime-1.5-spec PDF p. 114`), *established*. The same page
notes that the earlier Petty CRIME had ID ``0xa`` revision 0 and
CRIME 1.1 had ID ``0xa`` revision 1.

Published O2s read differently, *observed*:

- The OpenBSD report prints ``crime rev 10.1``. OpenBSD prints the ID
  nibble and the revision in decimal (``macebus.c`` at ``2df91d80c104``),
  so the low byte is ``0xa1``, *inferred*. The capture is from an older
  OpenBSD release than the source cited, so the print format is assumed
  unchanged.
- The NetBSD report prints ``rev 1.4 (CRIME_ID: 17592186044577)``. That
  value is ``0x1000000000a1``. NetBSD's ``crime.c`` reads all 64 bits,
  takes ID ``0xa`` and prints 1.1, 1.3 or 1.4 from the upper word
  (zero, one or any other value). The same file prints "rev 1.5" for ID
  ``0xb``.
- Linux defines the ID nibble as ``0xa`` and revisions 0x00, 0x11, 0x13
  and 0x14, and has no definition for ID ``0xb``.

No public capture shows an O2 reading ``0xb1``. The specification's
1.5 value and NetBSD's decode of it say nothing about shipped units.
The NetBSD capture shows low byte ``0xa1`` and the OpenBSD one implies it,
*observed* (:re:`crime devices/crime/cpu-interface.md#id-timer-and-access-widths
@2ad7301718ac; observed; measurement`). The graphics probe in the
shipped IRIX kernel accepts a low byte only when bits 7:4 are
``0xa`` and the byte is not ``0xa0``, so it refuses ``0xb1``, a
*software expectation*
(:re:`crime devices/crime/registers.md#register-id
@2ad7301718ac; software expectation; software`). The upper word, which
NetBSD reads as 1.1, 1.3 or 1.4, differs between units; which revision
a given O2 carries is *unknown* beyond those captures.

The model's two profiles therefore differ by purpose. The 1.5 profile
reads ``0xb1``, the specification's value, *established* for the chip
the specification describes. The ``legacy-software`` profile reads
``0xa1`` with a zero upper word, the CRIME 1.1 reading, an
*approximation* of the units that read another upper word. The ``o2``
machine models the shipped product, so it takes the second.

The registers occupy 32 MiB at physical ``0x14000000``
(:src:`sgi-crime-1.5-spec PDF p. 48`), *established*; Linux and NetBSD
use the same base. The model's register window is that 32 MiB, with
the rendering engine at ``0x15000000``. CRIME answers these windows of
the CPU address map (:src:`sgi-crime-1.5-spec PDF p. 47-48`),
*established*:

.. list-table::
   :header-rows: 1

   * - Address
     - Size
     - Window
     - In the model
   * - ``0x00000000``
     - 256 MB
     - Low memory
     - RAM, up to its size (see :ref:`sgi-crime-memory`)
   * - ``0x10000000``
     - 32 MB
     - Frame buffer, linear access
     - not modelled
   * - ``0x12000000``
     - 32 MB
     - Depth buffer, linear access
     - not modelled
   * - ``0x14000000``
     - 32 MB
     - CRIME registers
     - modelled
   * - ``0x20000000``
     - 512 MB
     - High memory alias
     - eight-bank profile only
   * - ``0x40000000``
     - 1 GB
     - Full memory
     - RAM, up to its size
   * - ``0x80000000``
     - 1 GB
     - Memory without ECC checking
     - RAM, up to its size
   * - ``0xc0000000``
     - 1 GB
     - Reserved in the specification
     - repeats the no-ECC window, RAM up to its size
       (see :ref:`the no-ECC window <sgi-crime-no-ecc>`)

The specification's table marks the responder of the high memory
alias with a question mark. Its text says the high 512 MB of memory is aliased into the
upper 512 MB of the first gigabyte, and that a memory location must be
reached through only one of the low alias, the high alias or the full
region, or the caches become incoherent
(:src:`sgi-crime-1.5-spec PDF p. 47`). The GBE registers at
``0x16000000`` and the MACE windows belong to other chips
(:doc:`gbe`, :doc:`mace`).

.. _sgi-crime-registers:

Register map
============

The CPU interface and memory controller registers take doubleword
accesses only (:src:`sgi-crime-1.5-spec PDF p. 113, 149`),
*established*. NetBSD's header says the same. Both profiles take an
aligned doubleword. For other accesses the model's handling is an
*approximation*, and it logs so that an unexpected access stays visible:

- A narrower or unaligned write is dropped with ``LOG_UNIMP`` and
  completes: CRIME accepts every processor write (see
  :ref:`sgi-crime-cpu-interface`), and what a narrow one does to a
  register is *unknown*. Dropping it is the *approximation*.
- Both profiles answer a narrower read with its big-endian lane of
  the doubleword, an *approximation*: shipped software reads bank controls
  and the timer as words (:re:`crime devices/crime/cpu-interface.md#memory-controller-ecc-and-replacement-registers @a6208660ec77; software expectation; software`).
- The :term:`PROM` loads the ID low word and the bank controls as words
  (:re:`crime devices/crime/cpu-interface.md#memory-controller-ecc-and-replacement-registers @2bb494b3fd60; software expectation; software`; ``sgi-crime-test.c``, cases
  ``prom-id-word`` and ``bank-control-words``). For any other narrower
  read the 1.5 profile logs ``LOG_UNIMP``: the specification asks for
  doublewords, and what a CRIME 1.5 answers is *unknown*. An unaligned
  read that crosses a doubleword reads zero.

A read the model does not implement returns zero, and a write to a
read-only or unimplemented offset is ignored; both log ``LOG_UNIMP``. Zero
and ignoring are *approximation*: no source says what CRIME does there. The
model's registers are big-endian.

.. list-table::
   :header-rows: 1

   * - Offset
     - Name
     - Spec reset
     - Model
   * - ``0x000``
     - ID and revision
     - ``0xb1``
     - ``0xb1``; ``0xa1`` in the ``legacy-software`` profile. Read only.
   * - ``0x008``
     - CPU interface control
     - ``0x20`` + bit 8 (inferred)
     - Reads ``0x120`` (``0x100`` legacy), with bit 8 clear when
       ``cpu-big-endian`` is off (:ref:`sgi-crime-byte-order`). Stores bits
       13:12, 9 and 7:5; bits 11 and 10 act and read back 0.
   * - ``0x010``
     - Interrupt status
     - 0
     - Hardware OR software. Read only.
   * - ``0x018``
     - Interrupt enable
     - 0
     - 32 bits, read/write.
   * - ``0x020``
     - Software interrupt
     - 0
     - Bits 31:28 and 24:0, read/write.
   * - ``0x028``
     - Hardware interrupt
     - 0
     - Reads the live state. Writing a zero clears a latched cause.
   * - ``0x030``
     - Watchdog
     - 0
     - Bits 20:0, read/write (:ref:`sgi-crime-timer`).
   * - ``0x038``
     - Timer
     - 0
     - 32-bit count, read/write.
   * - ``0x040``
     - CPU error address
     - 0
     - Read only. Address bits 33:2 of the last access to an address no
       chip claims.
   * - ``0x048``
     - CPU error status, CRIME 1.1 position
     - n/a
     - Legacy only. Bits 2:0, read/write.
   * - ``0x4048``
     - CPU error status, CRIME 1.5 position
     - Bits 2:0 0; bits 8:3 undefined
     - 1.5 profile only. Bits 2:0, read/write.
   * - ``0x058``
     - VICE error address
     - n/a
     - Reads 0 and logs ``LOG_UNIMP``. No modelled source.
   * - ``0x200``
     - Memory control and status
     - 0
     - Stores bits 1:0; see :ref:`sgi-crime-ecc`.
   * - ``0x208`` to ``0x240``
     - Bank 0 to 7 control
     - bank index
     - Bank index, or the written bits 8 and 4:0 in the eight-bank profile.
   * - ``0x248``
     - Refresh counter
     - n/a
     - 11 bits, read/write, 0 at reset. Does not count.
   * - ``0x250``
     - Memory error status
     - 0
     - Bits 27:20 and 18:0, read/write.
   * - ``0x258``
     - Memory error address
     - 0
     - Read only.
   * - ``0x260``
     - ECC syndrome
     - 0
     - Reads 0 and logs ``LOG_UNIMP``.
   * - ``0x268``
     - ECC check bits
     - 0
     - Reads 0 and logs ``LOG_UNIMP``.
   * - ``0x270``
     - ECC replacement
     - 0
     - One byte, read/write. Upper bits are dropped.

The offsets, widths and spec resets come from
:src:`sgi-crime-1.5-spec PDF p. 113-120, 150-155`, *established*. The
reset ``0x120`` of the control register is the spec's reset of the coherent
read limit field in bits 7:5 (001) plus the endianness bit 8, which the spec lists
as read-only with no reset value; setting it to big-endian is
*inferred* from the O2 running big-endian.

.. _sgi-crime-byte-order:

Byte order
==========

The specification gives CRIME one read-only report of the processor's byte
order and no control over it. Control register bit 8 reads 0 for a
little-endian processor and 1 for a big-endian one, with no reset value
(:src:`sgi-crime-1.5-spec PDF p. 114-115`), *established*. The
``Big_Endian`` input pin carries the processor protocol's order; CRIME 1.5
takes the information from the R10000 mode stream, so the pin "could be
eliminated" (:src:`sgi-crime-1.5-spec PDF p. 29`), *established*. Whether any
board wires the pin is *unknown*. Mode bit 15 (``MemEnd``) defaults to 1,
big-endian, and CRIME reads the mode word from a serial ROM on the
processor board at power-on and cold reset
(:src:`sgi-crime-1.5-spec PDF p. 216-219`), *established*. The open-issues
chapter lists "Remove Support for Little Endian" among its other issues
(:src:`sgi-crime-1.5-spec PDF p. 234`), *established* as a written item;
its outcome is *unknown*.

Everything behind CRIME is big-endian by wiring: the link to MACE carries
no endian switch and sends a doubleword as two words, high word first
(:src:`sgi-crime-1.5-spec PDF p. 66-67`), *established*. Each client of the
processor interface takes a 64-bit data bus and an 8-bit byte mask, mask
bit 0 covering data bits 7:0 (:src:`sgi-crime-1.5-spec PDF p. 102-105`),
*established*. PCI masters see memory twice, at ``0x40000000`` with bytes
passed through in the memory system's native order and at 0 with
sub-doubleword references reversed (:src:`sgi-crime-1.5-spec PDF p. 51-52`),
*established*; whether the memory system's order follows the processor's is
*unknown*. The specification does not say how CRIME turns a little-endian
processor's narrower accesses into byte masks and data lanes, *unknown*. The
CRIME of the R5000 module has no specification the project holds, and
whether it reports bit 8 is *unknown*.

The ``cpu-big-endian`` property (default on) is the processor's order. The
``o2`` machine reads it from the CPU's own ``big-endian`` property
(:ref:`sgi-ip32-byte-order`). The model reads control bit 8 from the
property in both profiles, so the 1.5 profile reads ``0x20`` and the legacy
profile reads ``0`` before a write of bits 13:12, *inferred* from the
specification's status bit. Bit 8 stays read only.

The processor's part is *established* for a transfer of less than a
doubleword: the byte positions on SysAD[63:0] come from the address and the
``MemEnd`` mode bit. A byte at an address that is 1 modulo 8 uses SysAD[15:8]
little-endian and SysAD[55:48] big-endian
(:src:`r10000-users-manual-2.0 p. 104`, printed page, the SysAD data cycle
encoding). A doubleword then keeps the register's 64 bits on SysAD[63:0] in
either order, *inferred*: the byte at the lowest address sits at SysAD[7:0]
little-endian and SysAD[63:56] big-endian, which is where the architecture
puts it in the register. So a little-endian word at ``+0`` travels in the half
of the bus that a big-endian word at ``+4`` uses. The R5000 module's bus is
taken to match, *inferred*, because its own manual is not held.

What CRIME does with a little-endian processor is *unknown*. The
specification tells CRIME the processor's order (the ``Big_Endian`` pin for
the "CRIME / CPU protocol", the mode stream, control bit 8), so the processor
side is told the order, but no page says what CRIME does with it
(:src:`sgi-crime-1.5-spec PDF p. 29`). The client side of the processor
interface has a data bus and a byte mask and no endian signal
(:src:`sgi-crime-1.5-spec PDF p. 102`), so any conversion would sit before
it. The open-issues list carries "Remove Support for Little Endian" with no
recorded outcome (PDF p. 234). The reverse-endian memory alias swaps the bytes
of PCI masters' sub-doubleword references (PDF p. 51-52) and is not the
processor's path. The link to MACE carries data in big-endian order with no
switching (PDF p. 66): for an access that goes on to MACE, any order handling
happens in CRIME or before it, not on the link. That does not separate the
rules below, and it says nothing about accesses CRIME answers itself. It also
does not explain the model's straight PCI I/O window, which is MACE's own
placement (:ref:`sgi-mace-byte-order`). Two rules remain, and no source
favours either:

- Passed through: CRIME and its clients take the bus as the processor drives
  it. A doubleword reaches the register unchanged, so a little-endian ``ld``
  of the ID at offset 0 returns ``0xb1``, and a narrower access of *n* bytes
  reaches the register at the address with ``8 - n`` XORed in, bytes
  unchanged. This rule is *unknown*: the processor's half is *inferred* above, but the pin
  tells CRIME the protocol's order, and nothing says it is ignored.
- Address-invariant: CRIME reverses the bytes so that a byte address names
  the same register byte for both processors, *unknown*.

The model implements the second rule, as an *approximation*: the regions are
declared big-endian, so QEMU reverses the bytes of every access by size and
changes no address. That is the emulator's convention for a big-endian
device, not evidence. The CPU's ``big-endian`` property stands for the mode
stream's ``MemEnd``; CRIME's ``cpu-big-endian`` copy of it only sets bit 8
and the configuration word, and the model has no property for the pin and
no conversion switch in the data path. In the model a little-endian ``ld``
of the ID register at offset 0 reads ``0xb100000000000000``, and the legacy
profile's 4-byte read at offset 4 gives ``0xa1000000``. A word
access to CRIME behaves as for a big-endian processor, and no model
region applies the ``8 - n`` address change; the PCI I/O window of MACE is
the one place with its own rule (:ref:`sgi-mace-byte-order`). A store of a
byte-reversed value sets the register to the unreversed value, so a
little-endian CPU's store of the reversed doubleword reaches the
register as the doubleword ``0x800`` that Linux and NetBSD store on a
big-endian CPU (:ref:`the cold reset <sgi-crime-cold-reset>`), and the reset runs
(``o2-little-endian-test.c``, case ``cold-reset``). Under the passed-through
rule the same store would set bit 51 and leave bit 11 clear.

One run on a little-endian processor would separate the two *unknown* rules: ``ld`` of the ID
at offset 0 reads ``0xb1`` if the bus passes through and
``0xb100000000000000`` if CRIME reverses; ``lw`` of GBE's ``DEVICE_ID`` at
``+0x14`` reads ``0x666`` if words arrive unchanged and ``0x66060000`` if
they arrive reversed. The model's values are pinned in
``o2-little-endian-test.c`` (cases ``cpu-driven`` and ``gbe-device-id``) as
model behaviour only.

.. _sgi-crime-profiles:

Profiles and options
====================

Two properties and several options change what the device does. The
``o2`` machine (:doc:`../ip32`) fixes ``crime-profile=legacy-software``,
the eight banks, ``reset-low-ram-approx``, ``functional-memory-transfer``
and ``prom-id-word``. Its register test profile exposes ``crime-profile``,
``reset-low-ram-approx``, ``functional-memory-transfer``,
``empty-renderer-status`` and ``prom-id-word`` as machine options of the
same names, sets ``eight-128m-banks`` from its
``bank-profile=8x128m-synthetic`` option, and fixes
``interface-revision`` at 1.

``crime-profile``
  ``1.5`` (default) or ``legacy-software``. Fixed after the device
  exists. The legacy profile reports ID ``0xa1`` with a zero upper
  word and ORs every interrupt cause into CPU line IP2. These
  are *approximation* choices. No public source supports the single
  interrupt line, and the capture of an R12000 O2 shows a non-zero upper
  ID word, so the legacy ID does not match every captured unit.

``eight-128m-banks``
  Presents eight bank controls, writable, and the high alias at
  ``0x20000000``. The RAM region sets which banks are fitted: as many
  128 MiB banks as fit, then 32 MiB banks for the rest, at most eight in
  all (case ``populated-banks-mixed``). That order is the one the
  :term:`PROM` gives the controls, a *software expectation*
  (:re:`crime software/kernel/memory-banks.md#how-the-prom-programs-the-banks @a6208660ec77; software expectation; software`). The fit is a synthetic
  layout and an *approximation*. Without it the RAM region must be 64 or
  128 MiB.

``reset-low-ram-approx``
  Needs the eight-bank option. Until the first bank-control write, the
  first 32 MiB of RAM answer at address 0, as if bank 0 were already
  set up. An *approximation*. At reset every bank control selects the
  16 Mbit geometry, which the spec decodes as a 32 MB window at N x
  32 MB for bank N (:src:`sgi-crime-1.5-spec PDF p. 137, 152`). The
  model does not implement 16 Mbit geometry on a 128 MiB bank, so
  without this option a load at address 0 reads zero.

``functional-memory-transfer``
  Turns on the rendering engine subset described under
  :ref:`sgi-crime-renderer`. Needs RAM. Conflicts with
  ``empty-renderer-status``.

``empty-renderer-status``
  Makes the model return ``0x1e000000`` for one 32-bit read of the
  renderer status register, the four idle bits set and nothing queued.

``x-engine``
  ``legacy`` (default) or ``iris``. ``iris`` draws with the renderer crate
  that iris shares (``sgi-crime-re``) over board RAM, on threads of its
  own, instead of the model's engine described under
  :ref:`sgi-crime-renderer`. The crate draws a primitive with a kernel,
  built in or compiled in the background by its jit, and with its
  interpreter until the kernel is ready. Fixed at realize. It needs
  ``functional-memory-transfer``, a build with the Rust GPU library
  (``HAVE_SGI_GPU``) and a little-endian host: the kernels read guest words
  in host order. The device refuses to realize otherwise. The
  option is not a hardware fact. ``legacy`` stays the default until a guest
  shows the iris engine matches it. The O2 machine setting
  ``iris-renderer=on`` selects ``iris``; it is a model option too.

``x-engine-threads``
  With ``x-engine=iris``: how many threads draw in all (0 keeps the
  engine's default).

``x-engine-drawn``, ``x-engine-interp-draws``
  Read-only: primitives the iris engine has drawn, and how many of those
  the interpreter drew, either because no kernel covers their pixel
  pipeline or because the kernel was still compiling. The two counts show
  whether a guest's draws use kernels.

  ``IRIS_GFX_JIT=0`` in the environment stops the jit compiling, leaving the
  built-in kernels.

  ``IRIS_CRIME_JIT=off`` draws with the interpreter alone, and ``=sync``
  compiles a kernel on first use and waits for it, where the default
  compiles in the background.

``x-engine-transfer-lag-us``
  A test aid for ``x-engine=iris``: the engine waits this many
  microseconds before each memory transfer, which keeps later writes
  queued while a migration saves them.

``prom-id-word``
  Selected a 4-byte read of the low ID word, which is now always
  answered. It stays part of the machine's configuration, so a stream
  with another value is refused.

``cpu-big-endian``
  The processor's byte order, on by default. Off clears control bit 8 and
  nothing else in the device (:ref:`sgi-crime-byte-order`). It is part of
  the machine's configuration, so a stream from a build with a different
  value is refused.

``interface-revision``
  Accepts only 1.

.. _sgi-crime-address-spaces:

Address windows and aliases
===========================

CRIME makes the first-level decode of a processor access and forwards it
to a subsystem. CRIME, GBE, MACE and VICE then each decode further inside
their own window (:src:`sgi-crime-1.5-spec PDF p. 47`), *established*.
The windows are in the address table under :ref:`sgi-crime-identity`.

The processor has a 40-bit physical address space. The base I/O
resources are reached through KSEG1, and the first 32 MB of PCI memory
and of PCI I/O space are aliased into KSEG1, so a typical configuration
reaches all its PCI resources there. The full 32-bit PCI spaces need
translation buffer entries
(:src:`sgi-crime-1.5-spec PDF p. 47`), *established*. The specification
describes the memory windows this way, each *established*
(:src:`sgi-crime-1.5-spec PDF p. 47`):

- The full 1 GB is directly reachable at ``0x40000000``, and the first
  256 MB is aliased to KSEG0, so the operating system can map its own
  structures without translation buffer entries. Reaching the full 1 GB
  takes entries.
- The high 512 MB is also aliased into the upper 512 MB of the first
  1 GB of address space (``0x20000000``), an alternative to the
  1.5 GB to 2 GB range of the full window that gives more compact page
  tables.
- The frame buffer and depth buffer windows give linear access to the
  2K by 2K, 32-bit frame buffer and depth buffer that the rendering
  engine currently maps.

.. _sgi-crime-no-ecc:

The no-ECC window at ``0x80000000`` lets the processor read any location
without ECC checking or correction. The specification gives two uses: reading the
raw contents of memory in an ECC error fixup routine without disabling
the ECC logic for other DMA, and reading data the rendering engine wrote
without raising ECC errors. Only checking and correction are
suppressed. ECC is still generated for a write through the window, and a
write of less than a doubleword still makes a read-modify-write memory
transaction (:src:`sgi-crime-1.5-spec PDF p. 47`), *established*. The
model keeps no check bits, so it treats the no-ECC window as a data alias
of the full-memory window, an *approximation*: a value written through
any of the low, full or no-ECC views reads back through every other view
that decodes the same bank (``sgi-crime-test.c``, cases
``ram-aliases-holes`` and ``populated-banks-views``).

The specification reserves ``0xc0000000`` to 4 GiB
(:src:`sgi-crime-1.5-spec PDF p. 48`, Table 3-1), *established*, but IRIX uses
it as memory. To reach a graphics tile without ECC checking the kernel sets
address bit 31 on its page number, whatever the page. Pages above the first
256 MB are numbered in the full window, so a tile at ``0x50050000`` is cleared
through ``0xd0050000`` when it is freed (:re:`crime
devices/re/memory.md#the-kernel-writes-through-0xc0000000-and-up
@7dd21c20bed7; software expectation; software`). An error there panics the kernel. The
model therefore answers ``0xc0000000`` as it answers ``0x80000000``: the same
RAM at the offset in address bits 29:0, for loads and stores, with the same
errors where no bank decodes (case ``no-ecc-full-window``). That real CRIME
does this is *inferred* (:re:`crime
devices/re/memory.md#what-crime-does-there @7dd21c20bed7; inferred; software`).
The rendering engine's and MACE's address spaces below keep the range reserved.

.. _sgi-crime-dma-spaces:

DMA address spaces
==================

VICE, GBE and MACE reach memory through CRIME, and each is restricted to
system memory (:src:`sgi-crime-1.5-spec PDF p. 49-50`), *established*.
The specification gives each client its own address table
(Tables 3-2 to 3-4 on the same pages), each row *established*. The
VICE table also has a first row, 960 GB reserved from
``0x10_0000_0000``, which the table below leaves out:

.. list-table::
   :header-rows: 1

   * - Client
     - Start address
     - Size
     - Function
   * - VICE
     - ``0x00000000``
     - 1 GB
     - reserved
   * - VICE
     - ``0x40000000``
     - 1 GB
     - memory, CRIME
   * - VICE
     - ``0x80000000``
     - 1 GB
     - memory without ECC checking, CRIME
   * - VICE
     - ``0xc0000000``
     - 61 GB
     - reserved
   * - GBE
     - ``0x00000000``
     - 1 GB
     - reserved
   * - GBE
     - ``0x40000000``
     - 1 GB
     - memory, CRIME
   * - GBE
     - ``0x80000000``
     - 2 GB
     - reserved
   * - MACE
     - ``0x00000000``
     - 1 GB
     - reserved
   * - MACE
     - ``0x40000000``
     - 1 GB
     - memory, CRIME
   * - MACE
     - ``0x80000000``
     - 1 GB
     - memory without ECC checking, CRIME
   * - MACE
     - ``0xc0000000``
     - 1 GB
     - reserved

VICE generates only the low 32 bits of a DMA address and zeroes the top
eight of its 40. It still decodes the full 40-bit address of a processor
access to its own 16 MB window (:src:`sgi-crime-1.5-spec PDF p. 49`),
*established*. GBE's table has no no-ECC window, so only VICE and MACE
reach it (:src:`sgi-crime-1.5-spec PDF p. 49-50`), *established*. The model's GBE
and MACE views of memory are described on :doc:`gbe` and :doc:`mace`, and
VICE's on :doc:`vice`.

PCI masters reach memory through MACE with two aliases. Both PCI tables
place native-endian memory at ``0x40000000`` and reverse-endian memory
at 0, and send them to CRIME. In the reverse-endian alias a transfer of
less than 64 bits has its bytes swapped to the opposite of the memory
system's order (:src:`sgi-crime-1.5-spec PDF p. 51-52`, Tables 3-5 and
3-6), *established*. The memory-space table (Table 3-6) labels its 2 GB
local region "Local PCI I/O", as the I/O table does. Its introductory
text calls the region local PCI memory space, so the label is read as a
copy of the I/O table's, *inferred*. MACE should cache references to memory
made through PCI memory space, and there is no hardware coherence between
that cache and processor accesses, so a driver must flush, invalidate and
keep processor and device access to a cached DMA buffer apart in time. It
should not cache references made through PCI I/O space
(:src:`sgi-crime-1.5-spec PDF p. 51-52`), *established*. Which byte
placement the model gives each alias is described on :doc:`mace`.

.. _sgi-crime-interconnects:

Links to MACE and GBE
=====================

CRIME's input/output unit joins the chip to MACE through one link and to
GBE through another. It turns DMA requests from the two chips into
requests to the memory controller, performs processor reads and writes
on the links, and receives interrupts that the chips send as transactions
(:src:`sgi-crime-1.5-spec PDF p. 55`), *established*. The model takes
MACE's 16 interrupt causes as input lines that each hold a level
(``sgi-crime-test.c``, case ``mace-level-routing``), not as interrupt
packets with write enables, an *approximation*. GBE's memory access and
four interrupt outputs are described on :doc:`gbe`.

MACE link
~~~~~~~~~

The MACE link is a half-duplex, synchronous bus 32 bits wide that
transfers at twice the internal clock rate, and so carries one 64-bit
logical word each clock. It carries command, address and data on the same signals,
sub-block transfers of 1 to 8 bytes under a byte mask, block transfers of
1 to 32 doublewords, split reads and routing tags in transfer headers
(:src:`sgi-crime-1.5-spec PDF p. 55-56, 66`), *established*. A doubleword
crosses the 32-bit bus as two words, bytes 0 to 3 first. All data on the
link is big-endian and the link cannot switch byte order
(:src:`sgi-crime-1.5-spec PDF p. 66-67`), *established*. Two token
signals pass bus ownership, and CRIME owns the bus at reset and power-up
(:src:`sgi-crime-1.5-spec PDF p. 66`), *established*. The specification
discourages sub-block DMA as very inefficient, since the memory system
protects 64 bits at a time with ECC
(:src:`sgi-crime-1.5-spec PDF p. 56`), *established*.

A transfer is a header doubleword with a 4-bit command, a count of
doublewords in bits 52:48 (one less than the number sent or requested), a byte mask
in bits 47:40, a 6-bit source tag in bits 37:32 and a 32-bit byte
address in bits 31:0. Unused fields are zero
(:src:`sgi-crime-1.5-spec PDF p. 70-78`), *established*. A set mask bit
marks a byte as not valid, and the least significant bit, header bit 40,
masks byte 7 in big-endian numbering (:src:`sgi-crime-1.5-spec PDF p. 74`),
*established*. The transfer types are:

.. list-table::
   :header-rows: 1

   * - Type
     - Command
     - Doublewords
     - Use
   * - null
     - ``0000``
     - 1
     - idle fill
   * - interrupt update
     - ``0001``
     - 1
     - 16 write-enable bits in 31:16 and 16 interrupt bits in 15:0
   * - write block
     - ``0010``
     - 2 to 33
     - header and 1 to 32 data doublewords
   * - write sub-block
     - ``0011``
     - 2
     - header and one masked data doubleword
   * - read block request
     - ``0100``
     - 1
     - asks for 1 to 32 doublewords
   * - read sub-block request
     - ``0101``
     - 1
     - asks for one masked doubleword
   * - read data response
     - ``0110``
     - 2 to 33
     - returns the data to the tag's source; an error bit set means the
       request was invalid, for example a bad address

The rows come from :src:`sgi-crime-1.5-spec PDF p. 70-78`, each
*established*.

The flow rules, each *established* (:src:`sgi-crime-1.5-spec PDF p. 67-69`):

- Transactions from CRIME to MACE enter each MACE subsystem's queue in
  the order issued, and those from one subsystem reach CRIME in order.
  Transactions from different subsystems are ordered by arbitration, and
  nothing orders a CRIME-initiated transaction against a MACE-initiated
  one.
- The initiator keeps the count of its outstanding transactions. A DMA
  read is acknowledged when its response has arrived in the subsystem.
- CRIME issues no more than two outstanding PIO writes and one
  outstanding PIO read, and issues nothing while a read is outstanding.
  A subsystem stores two PIO writes, or a write and a read. PIO writes to
  different subsystems may complete out of order, and two to the same
  subsystem complete in order. The specification states these limits for
  CRIME as a whole and sizes each subsystem's store to match; it does not
  say whether CRIME counts them per subsystem.
- MACE has one interrupt packet outstanding at a time. An interrupt
  packet bypasses memory writes still pending in CRIME, so software
  that takes an interrupt as the end of a DMA must first flush those
  writes. The specification says a single PIO read does this.

GBE link
~~~~~~~~

The GBE link is a point-to-point, burst link: 64 data lines that toggle
at 133 MHz and are demultiplexed inside each chip to 128 bits at 66 MHz,
for a peak of 1 GB/s (:src:`sgi-crime-1.5-spec PDF p. 79-81`),
*established*. It differs from the MACE link in being 64 bits wide on
the pins and in having no acknowledge pins: flow control is implicit in
the data lines (:src:`sgi-crime-1.5-spec PDF p. 79-81`), *established*. Every
transfer is a 128-bit header, with a command in bits 127:124, a size in
123:119, 32 bits of data in 63:32 and a 32-bit address in 31:0, followed
by 128-bit data cycles. Data is big-endian. The sender drives null
commands whenever it has nothing to send, including during reset. CRIME
is the sender at reset, and GBE becomes the sender, by driving its token
output high and waiting for CRIME's to fall, when programming asks it to.
The current sender sends every pending command before it releases the bus
(:src:`sgi-crime-1.5-spec PDF p. 81, 84-85`), *established*.

.. list-table::
   :header-rows: 1

   * - Sender
     - Command
     - Meaning
   * - CRIME
     - ``0001``
     - PIO write: 32 bits of data to a word-aligned 24-bit GBE offset,
       with address bits 31:24 ignored
   * - CRIME
     - ``0010``
     - PIO read request: one 32-bit read at a word-aligned 24-bit offset
   * - CRIME
     - ``0011``
     - DMA read data: a count of 256-bit words follows the header, in
       the order GBE asked for them
   * - CRIME
     - ``0100``
     - DMA write done: a GBE write has reached memory
   * - GBE
     - ``0101``
     - PIO read data: 32 bits, with the address returned for debugging
   * - GBE
     - ``0110``
     - DMA read request: a 256-bit-aligned address and a count of
       256-bit words
   * - GBE
     - ``0111``
     - DMA write data: a header and twice the count of data cycles
   * - GBE
     - ``1000``
     - interrupt: the low 4 address bits select the sources

Each row is *established* (:src:`sgi-crime-1.5-spec PDF p. 81-84`). The
interrupt command is a one-shot event that CRIME must latch. A mask bit of
1 sets the matching CRIME interrupt, a 0 leaves it alone, and CRIME can
only clear it, by the software write described under
:ref:`sgi-crime-interrupts` (:src:`sgi-crime-1.5-spec PDF p. 84`),
*established*. Only one PIO read is outstanding at a time. PIO writes have no
flow control, so GBE must accept them at the full 66 MHz rate, except
colour map writes, which go through a 64-deep FIFO that software must
throttle (:src:`sgi-crime-1.5-spec PDF p. 81-82, 84`), *established*.
CRIME's memory transaction queue holds up to 16 requests, reads and
writes together, and it returns read data in the order GBE asked for it
(:src:`sgi-crime-1.5-spec PDF p. 83`), *established*. A DMA write goes
to a write buffer in CRIME and its memory request is queued once the
last data has arrived (:src:`sgi-crime-1.5-spec PDF p. 83, 86`),
*established*.

The specification disagrees with itself on the limits. One page says CRIME
has a single DMA write buffer and GBE must wait for the write-done command
before it issues another write; the next page says there are two write
buffers and GBE may have two writes pending. The summary on a third
page allows one outstanding DMA write and eight outstanding reads or
writes in all, against the 16-entry read queue, and calls all DMA
512-byte aligned where the text says 256-bit aligned
(:src:`sgi-crime-1.5-spec PDF p. 82-84`). The right values are *unknown*.
The same summary lists a rule of no 8K DRAM page crossings
(:src:`sgi-crime-1.5-spec PDF p. 84`), *established* as a constraint on DMA
over the link.

.. _sgi-crime-cpu-interface:

Processor interface
===================

CRIME supports one R10000 or R12000 processor, with VICE on the same
system bus. CRIME 1.5 supports no coherent I/O and carries no ECC
protection on the processor data bus
(:src:`sgi-crime-1.5-spec PDF p. 91, 97`), *established*. The only
external request CRIME starts is an interrupt request
(:src:`sgi-crime-1.5-spec PDF p. 93`), *established*.

The specification gives CRIME's response to each processor request, each
*established* (:src:`sgi-crime-1.5-spec PDF p. 93`):

- A noncoherent block read and any doubleword, word or partial-word read
  are acknowledged with data.
- Block writes and doubleword, word or partial-word writes are accepted.
- An upgrade is treated as an ordinary read and acknowledged with data.
- An eliminate request is not supported. CRIME gives no response, and
  whether it drops or queues the request is left to the implementation,
  with no adverse effect. The processor is meant to have eliminate
  requests disabled at initialisation.
- A coherent block read, shared or exclusive, is answered with data
  below an address limit and with an error completion response above it.

The limit is a workaround for speculative loads by the R10000. A coherent
read above the limit gets the error response: CRIME does not read memory
and returns no data. A noncoherent block read is served from any address.
CRIME decodes address bits 39:23 for this, so any bit set in 39:26 puts
the address above every limit
(:src:`sgi-crime-1.5-spec PDF p. 93, 95-96`), *established*. Bits 7:5 of
the control register set the limit in 4 MB steps from 8 MB to 32 MB
(:src:`sgi-crime-1.5-spec PDF p. 115`), *established*:

.. list-table::
   :header-rows: 1

   * - Bits 7:5
     - Coherent reads above this address get the error response
   * - 000
     - none are served: every coherent read gets it
   * - 001
     - 8 MB (the value the specification gives as current)
   * - 010
     - 12 MB
   * - 011
     - 16 MB
   * - 100
     - 20 MB
   * - 101
     - 24 MB
   * - 110
     - 28 MB
   * - 111
     - 32 MB

The control register's other fields, each *established*
(:src:`sgi-crime-1.5-spec PDF p. 114-115`):

.. list-table::
   :header-rows: 1

   * - Bits
     - Field
     - Access
     - Reset
   * - 13
     - R5000 processor-bus check control, not used in CRIME 1.5
     - read/write
     - 0
   * - 12
     - CRIME check control for the same, not used in CRIME 1.5
     - read/write
     - 0
   * - 11
     - cold reset: 1 resets the system with a power-on reset; set by
       software or the watchdog, cleared by hardware
     - read/write
     - 0
   * - 10
     - soft reset of the processor, set by software or the watchdog and
       cleared by hardware; not used in CRIME 1.5
     - read/write
     - 0
   * - 9
     - watchdog timer enable
     - read/write
     - 0
   * - 8
     - endianness, 1 for big
     - read
     - not applicable
   * - 7:5
     - coherent read limit, above
     - read/write
     - 001
   * - 4:0
     - reserved
     - read
     - 0

The model reads this register as ``0x120`` in the 1.5 profile, the reset
of bits 7:5 and the endianness bit set (see :ref:`sgi-crime-registers`),
*inferred*, and as ``0x100`` in the legacy profile, so bits 7:5 read 000,
an *approximation*. In both profiles a write of exactly bit 11 requests a
system reset and returns success (see :ref:`the cold reset
<sgi-crime-cold-reset>`); the bit never reads back, as the hardware
clears it. A write that sets bit 11 together with other bits resets too
and stores none of them.
Linux's restart path for the O2 writes bit 11 alone to this register
(``ip32-reset.c``), a *software expectation*. In the 1.5 profile the
bit's behaviour is *established* by the specification table above. In
the legacy profile it is *inferred*: the specification describes CRIME
1.5 and says CRIME 1.1 reached a hard reset on the second watchdog
expiry (:src:`sgi-crime-1.5-spec PDF p. 118-119`), and Linux uses the
bit on shipped O2s.

Both profiles store bits 13:12 and 7:5 and read them back, an
*approximation*: the specification lists them read/write
(:src:`sgi-crime-1.5-spec PDF p. 114-115`), *established*, and the model
gives none of them an effect. A coherent read is answered at any address.
Bit 9 enables the watchdog (:ref:`sgi-crime-timer`). Bits 4:0 and 8 are not
stored (``sgi-crime-legacy-test.c``, cases ``controls`` and
``control-check-bits``; ``control-and-memory-registers`` in
``sgi-crime-test.c``).

Bit 10 pulses the ``cpu-soft-reset`` line in both profiles, and ``o2``
takes the R10000's soft reset entry on it (``sgi-o2-test.c``, cases
``soft-reset-bit`` and ``soft-reset-bit-1.5``). That CRIME 1.1 does this is
*inferred* from its watchdog, which soft-reset the processor. The 1.5
specification does not use the bit, and what a shipped O2 does on the write
is *unknown*. The default profile resets anyway, an *approximation*: PROM
4.18 stores the bit in a loop that only a reset ends (:re:`crime devices/crime/registers.md#register-control @2bb494b3fd60; software expectation; software`). A read of CONTROL after the store on a real O2
would settle it.
The values are the ones the IRIX 6.5.30
IP32 kernel writes at start-up: the saved value with bit 9 clear and bits
13:12 set for a CPU implementation number of ``0x23`` or higher, such as
the R5000, and with bits 13:12 and 9 clear below that, *software
expectation*. Reset clears the stored bits, and migration carries them
(case ``control-check-migration``).

.. _sgi-crime-interrupts:

Interrupts
==========

The status register is the OR of the hardware and software registers.
Status ANDed with the enable register gives 32 interrupts, which CRIME
groups onto the processor's IP2 to IP6 inputs
(:src:`sgi-crime-1.5-spec PDF p. 106-109`), *established*. The routing
is:

.. list-table::
   :header-rows: 1

   * - Bits
     - Source
     - Processor line
   * - 0 to 2
     - MACE video inputs and output
     - IP3
   * - 3 to 5
     - MACE Ethernet, serial and parallel, keyboard, mouse and timers
     - IP2
   * - 6
     - MACE audio
     - IP5
   * - 7
     - MACE PCI bridge errors
     - IP6
   * - 8 to 15
     - MACE PCI inputs: two SCSI, three slots, three shared
     - IP3
   * - 16 to 19
     - GBE
     - IP3
   * - 20
     - CPU interface error
     - IP6
   * - 21
     - Memory error
     - IP6
   * - 22 to 27
     - Rendering engine, edge (22 to 24) and level (25 to 27)
     - IP2
   * - 28
     - Software interrupt 0
     - IP4
   * - 29
     - Software interrupt 1
     - IP5
   * - 30
     - Processor corrected-error input
     - IP6
   * - 31
     - VICE
     - IP2

The spec's table gives bit 16 the same name as bit 19; bit 16 is GBE
interrupt 0. Its prose in sections 5.7.2.2 and 5.7.2.3 swaps bits 20
and 21, while its table and its revision notes keep 20 for the CPU
interface error and 21 for the memory error
(:src:`sgi-crime-1.5-spec PDF p. 109-110, 233`). Linux and NetBSD
agree with the table. Either way both go to IP6, so routing is
unaffected.

Edge-sensitive causes are latched in the hardware register and stay
until software writes a zero to that bit of the hardware register: GBE
bits 16 to 19, rendering-engine bits 22 to 24 and bit 30
(:src:`sgi-crime-1.5-spec PDF p. 110-111, 117-118`), *established*.
Linux acknowledges them that way. The model latches the same set
(``0x41cf0000``) in both profiles.

Bit 31 is read-only, a registered copy of the VICE interrupt pin
(:src:`sgi-crime-1.5-spec PDF p. 109, 116`), *established*. The model's
``vice`` input holds it as a level in both profiles (``sgi-crime-test.c``,
case ``vice-interrupt``). Linux acknowledges it as it does an edge cause
(``ip32-irq.c``), which a level input tolerates; whether a shipped CRIME
latches it is *unknown*.

The software register can emulate any hardware interrupt, with
read/write bits 31:30, 29:28 and 24:0 (:src:`sgi-crime-1.5-spec PDF
p. 117`), *established*. The model stores those bits, so a software bit
raises its line like the hardware cause; bits 27:25 are not stored (case
``software-emulation`` in ``sgi-crime-test.c``).

The model drives the five processor lines as levels, high while any of
its causes is enabled and set. The specification has CRIME write the
processor's interrupt register over the system bus on each change
(:src:`sgi-crime-1.5-spec PDF p. 106`); the model's level wiring is an
*approximation* with the same effect on a processor that reads the cause
register. MACE drives bits 15:0 through ``sgi_crime_update_mace_inputs``
and GBE drives bits 19:16. Bits 20 and 21 are levels from the error status
registers (:ref:`sgi-crime-memory-errors`, case ``error-interrupts``), and
bits 22 to 27 follow the rendering engine
(see "Renderer interrupts" below). Bits 28 and 29 come only from the
software register: IRIX raises them there, so an external input at those
positions shows nowhere (``sgi-crime-legacy-test.c``, case
``software-causes``). The enable register ignores bits 63:32 of a write and
logs ``LOG_UNIMP`` once for each new upper word, and not at all for a
sign-extended 32-bit mask. The IRIX 6.5.30 kernel routinely writes
``0x0000002800000000``, *software expectation*; what bits 63:32 do is
*unknown*.

Delivery and acknowledgement
~~~~~~~~~~~~~~~~~~~~~~~~~~~~

When one of the grouped interrupts changes, CRIME writes the
processor's interrupt cause register over the system bus. The write
carries the new level of one line in the low data bits and a write-enable
mask in bits 20:16, so it changes that line and leaves the others
(:src:`sgi-crime-1.5-spec PDF p. 106, 109`), *established*:

.. list-table::
   :header-rows: 1

   * - Line
     - Cause register bit
     - Data bit
     - Write-enable bit
   * - IP2
     - 10
     - 0
     - 16
   * - IP3
     - 11
     - 1
     - 17
   * - IP4
     - 12
     - 2
     - 18
   * - IP5
     - 13
     - 3
     - 19
   * - IP6
     - 14
     - 4
     - 20

The rows come from :src:`sgi-crime-1.5-spec PDF p. 109`, each
*established*. CRIME cannot disable a line as a group; the processor's own
masks do that. The specification names the lines IP3 to IP7 in saying so,
which reads as a slip for the five lines of its own table, *inferred*
(:src:`sgi-crime-1.5-spec PDF p. 110`).

MACE sets bits 15:0 by sending CRIME a 16-bit value with a 16-bit mask.
Software cannot write those bits, and clears the cause by the procedure in
MACE's own registers. GBE sets bits 19:16 with four set strobes, each
asserted for one clock in CRIME, and software clears a GBE bit by writing
zero to it in the hardware register. VICE's interrupt is bit 31, a
registered copy of its interrupt pin. Software cannot write it, and clears
the cause inside VICE. The rendering engine sets bits 27:22
(:src:`sgi-crime-1.5-spec PDF p. 109-110`), *established*.

An edge cause stays in the hardware register after its source goes away
until software writes zero to its bit. If no other cause is on that line,
CRIME then writes the processor to drop the line, and if the source is
still asserted CRIME interrupts the processor again at once. A level cause
is not latched: CRIME raises the line when the source asserts and drops
it when the source de-asserts
(:src:`sgi-crime-1.5-spec PDF p. 111-112`), *established*. The model
latches again at once when an input is still high after a clear, and a
write of ones to the hardware register clears nothing. A zero written to
a level cause's bit does not clear it while its input stays high. This
holds for every hardware cause in both profiles (``sgi-crime-legacy-test.c``, cases
``source-routing`` and ``functional-source-routing``). A level cause falls
with its input (``sgi-crime-test.c``, case ``mace-level-routing``).

In the hardware register the specification marks bits 30, 29:28, 24:22
and 19:16 read/write and every other bit read-only. The status register
is read-only, and the enable and software registers are read/write. All
four reset to 0 (:src:`sgi-crime-1.5-spec PDF p. 116-118`),
*established*. The specification's prose says the rendering engine's
bits 27:22 clear when software removes the cause, while its table lists
bits 24:22 as writable. The two are consistent if only the edge bits are
latched, *inferred* (:src:`sgi-crime-1.5-spec PDF p. 109, 117-118`).
The table notes that bit 30 was formerly a third software interrupt that
CRIME 1.1 did not use, and adds "we think"
(:src:`sgi-crime-1.5-spec PDF p. 106`). Whether CRIME 1.1 used it is
*unknown*; the legacy profile's software bit 30 is consistent with the note.

.. _sgi-crime-timer:

Timer and watchdog
==================

The timer is a 32-bit read/write counter, reset 0, clocked at 66.7 MHz
(:src:`sgi-crime-1.5-spec PDF p. 119`), *established*. Linux uses
66,666,500 Hz (``CRIME_MASTER_FREQ``) and NetBSD 66,666,666 Hz. NetBSD
masks the register to 48 bits, which disagrees with the spec. The model
counts at 66,666,666 Hz of virtual time, wraps at 32 bits and starts
from zero at reset. A write sets the count and drops bits 63:32. The
legacy profile answers a 4-byte read at ``0x03c``.

The counter keeps counting while the CPU idles, *inferred* from its free-running
66.7 MHz clock. It follows virtual time, except inside a pulse on the MACE
identity line, where a host stall counts as 10 µs
(:ref:`the identity line's clock <sgi-mace-identity-clock>`). The time left out
is not given back, so each such stall leaves the count further behind CP0 Count
and the MACE timers, by up to 2 s for one edge. This is an *approximation*: on the board all of them come from
clocks that never stall.

The watchdog register has a 20-bit value and a timeout flag in bit 20,
counts once per 64 timer ticks, and in CRIME 1.5 resets the machine at
1.0 s with a flag set at 0.5 s (:src:`sgi-crime-1.5-spec PDF p. 118-119`),
*established* (:re:`crime devices/crime/registers.md#register-watchdog @a6208660ec77; established; spec page`). The widths differ in the
drivers: Linux uses a 15-bit value and NetBSD says 33 bits are valid. The
model keeps 20 count bits and the flag.

It counts in virtual time while control bit 9 is set. When the count reaches
bit 19 the flag is set and the count restarts, and in the ``legacy-software``
profile the processor is soft-reset. Reaching bit 19 again with the flag
still set takes QEMU's watchdog action, a reset unless ``-action watchdog=``
says otherwise (:src:`sgi-crime-1.5-spec PDF p. 118-119`), *established* for
the sequence. A write sets the count and flag;
writing zero services it (``sgi-crime-test.c``, case ``watchdog``;
``sgi-o2-test.c``, case ``soft-reset-watchdog``). Two choices are
*approximation*, because no source says: a disabled watchdog holds its
count, and the machine reset clears the flag.

Control bit 11 requests a power-on reset, is set by software or by the
watchdog, and is cleared by hardware
(:src:`sgi-crime-1.5-spec PDF p. 114-115`), *established*. The model
resets the machine on a guest write of that bit (see
:ref:`sgi-crime-cpu-interface`); a watchdog expiry resets through QEMU's
watchdog action instead. In
CRIME 1.1 the first expiry, at 0.5 s, started a soft reset and the second,
0.5 s later, a hard reset. CRIME 1.5 sets only the flag at the
first expiry and always cold-resets at the second, as it has no warm
reset (:src:`sgi-crime-1.5-spec PDF p. 118-119`), *established*.

.. _sgi-crime-cold-reset:

A write with bit 11 set resets the machine in both profiles, as if
``system_reset`` had been requested. The specification lists the bit
read/write with no "not used in CRIME 1.5" note, unlike bits 13, 12 and 10.
It says a cold reset sequence can be started by software programming this
register (:src:`sgi-crime-1.5-spec PDF p. 216`), that CRIME 1.5 always
cold-resets at the watchdog's second expiry (PDF p. 118-119), and that cold
reset stays supported (PDF p. 235), *established*. The legacy profile reads
ID ``0xa1``, a CRIME 1.1, whose watchdog also ends in a hard reset
(PDF p. 119); the same bit is the evidence there, *inferred* for that
revision. Linux (``arch/mips/sgi-ip32/ip32-reset.c``) and NetBSD
(``sys/arch/sgimips/dev/crime.c``) restart an O2 by storing ``0x800`` to
the register as a doubleword and spinning, *software expectation*.

The specification says the sequence resets "the system" and shows the
processor reset and mode-word reload (PDF p. 216); it does not say which
devices that covers. The model resets every device through the machine's
reset path and keeps what that path keeps, *inferred*: RAM contents, the
NVRAM and clock record and the boot flash. The clock and NVRAM are
battery-backed and the flash is non-volatile, so a reset that does not
remove power leaves them. Whether DRAM keeps its contents is *unknown*.
The reset is requested, not immediate, so the guest can run a few
instructions after the store, and under ``-no-reboot`` QEMU shuts down
instead (``SHUTDOWN`` with reason ``guest-reset``). The bit reads back as 0
because hardware clears it. A store that reads the register, sets bit 11
and writes the value back resets too (case ``cold-reset-narrow``).

The CPU interface registers take doubleword accesses only
(:src:`sgi-crime-1.5-spec PDF p. 113`), *established*, so a 32-bit store of
``0x800`` to the register or its upper word is dropped like any narrow
store and resets nothing. A little-endian CPU that stores the
doubleword ``0x800`` byte-reversed reaches the register as a big-endian
doubleword with bit 11 set. The model swaps a little-endian CPU's doublewords at this region, as
at the rest of the board; the specification gives only the CPU's byte order
in bit 8 (PDF p. 114) and no rule for the swap, so that is *inferred*. Cases: ``cold-reset``, ``cold-reset-no-reboot``,
``cold-reset-narrow``, ``legacy/cold-reset``, ``o2/banked-approx-cold-reset``
for the machine's reset window and ``o2/little-endian/cold-reset`` for the
little-endian store.

.. _sgi-crime-cpu-error:

CPU error registers
===================

The CPU error address register holds address bits 33:2 of a failed
processor access. The status register holds three error bits and
address bits 39:34 (:src:`sgi-crime-1.5-spec PDF p. 120`),
*established*. The spec moves the status register to ``0x4048`` in CRIME
1.5 so that it sits on its own 16 KB page (PDF p. 230, which records the
move from an earlier draft position of ``0x14001048``), and says it was
at ``0x048`` in CRIME 1.1 (:src:`sgi-crime-1.5-spec PDF p. 113`). Linux and
NetBSD read it at ``0x048``, the 1.1 position, *software expectation*.
A Linux kernel at the pinned commit therefore does not find the status
register of the 1.5 profile. Linux's handler prints the error address and
status and then writes zero to the status register (``crime.c`` at
``db2ddb871435``), *software expectation*.

In the status register bit 2 is the CPU illegal address flag. Bits 1 and
0 were the VICE and CPU write parity flags, which the specification says
are no longer supported now that the processor bus carries no check
bits. Bits 8:3 hold address bits 39:34, new in CRIME 1.5 "if it can be
implemented", with no reset value given. Hardware sets the flags and
software clears them, and each reads and writes with reset 0. The address
register records the address of a processor data parity error or an
invalid address (:src:`sgi-crime-1.5-spec PDF p. 120`), *established*.

A processor access to an address no chip claims sets status bit 2 and
records address bits 33:2 (``sgi-crime-test.c``, case
``unclaimed-address``). The model takes the specification's reserved range
from ``0x300000000`` up as that set, and, in the default profile, the part of
``0xc0000000`` to 4 GiB past the fitted RAM. Which addresses
a part refuses is *inferred* (:re:`crime devices/crime/errors.md#which-processor-access-sets-which-error @2bb494b3fd60; inferred; spec page`). Whether a write to such an address sets bit 2
on a part is *unknown*; the model sets it for loads and stores. Unused addresses inside a chip's own range flag
nothing, status bits 8:3 (address bits 39:34) stay zero, and no parity
error is detected. A monitor or debugger read records no CPU or memory
error (case ``monitor-read-no-error``). NetBSD also names ``0x050`` as a CPU error enable. The spec
does not map it. The legacy profile accepts a zero write there as a
no-op and logs ``LOG_UNIMP``.

.. _sgi-crime-memory:

Memory controller
=================

Memory is eight slots of SDRAM DIMMs. Two DIMMs make an external bank,
32 MB with 1M by 16 parts or 128 MB with 4M by 16 parts, from 32 MB to
1 GB in all (:src:`sgi-crime-1.5-spec PDF p. 135-136`), *established*.
Software probes the banks and programs eight bank control registers.

Each bank control register has the SDRAM size in bit 8 (0 is 16 Mbit,
1 is 64 Mbit), reserved read-only bits 7:5, and a match field in bits
4:0 that is compared with the request address: for 16 Mbit, bits 4:0
against address bits 29:25, for 64 Mbit bits 4:2 against 29:27
(:src:`sgi-crime-1.5-spec PDF p. 137, 152`), *established*. Reset
values are the bank number. If several banks match, the lowest number
wins. An address that matches no bank sets an invalid-address bit in the
memory error status register (bit 25 for a read, 26 for a write, 27 for
a read-modify-write) and the faulting address in the memory error address register
(``0x258``, bits 29:0, PDF p. 154), and the memory
operation does not happen (:src:`sgi-crime-1.5-spec PDF p. 137,
152-154`), *established*. The spec asks software to place 64 Mbit
banks first. Its prose on PDF p. 137 says a 64 Mbit bank compares
request bits 24:22 and the table says 29:27. They are the same bits:
a client's request address is 25 bits (*inferred* from the figure), the
processor address shifted
down by five, and the figure on PDF p. 138 puts the external bank select at
processor bits 29:27 and internal request bits 24:22 for a 64 Mbit bank,
and at 29:25 and 24:20 for a 16 Mbit bank
(:src:`sgi-crime-1.5-spec PDF p. 125, 138`), *established*. The same figure
puts the internal bank select, the SDRAM chip's own bank bit, at processor
bit 26 for 64 Mbit and bit 24 for 16 Mbit.
In 64 Mbit mode selector bits 1:0 read and write but take no part in the
match (:src:`sgi-crime-1.5-spec PDF p. 152`), *established*. The model
stores them and places a bank by bits 4:2 alone (``sgi-crime-test.c``, case
``populated-priority-remap``).

Drivers differ from the spec:

- Linux ``ip32-memory.c`` shifts all five match bits left by 25 whatever
  the size, and skips any bank other than 0 whose base is 0
  (``db2ddb871435``).
- NetBSD ``crimereg.h`` names bank 1 at ``0x218``, bank 2 at ``0x210``,
  and so on in swapped pairs, and gives bank 7 the offset ``0x248`` that
  the spec assigns to the refresh counter (``07004b2a9dac``).

The model follows the spec.

The model's behaviour depends on the profile:

- Default: RAM of 64 or 128 MiB answers at ``0``, ``0x40000000``,
  ``0x80000000`` and ``0xc0000000`` for its own size only. Bank controls read as the bank
  number and writes are ignored.
- Eight-bank: the RAM region is split into equal banks with fixed
  backing; bank N is the Nth bank of the RAM region. A 128 MiB bank
  appears at ``((control >> 2) & 7) * 128 MiB``. Writes keep bits 8 and 4:0 and
  drop the rest. 16 Mbit geometry on a
  128 MiB bank is not implemented: the bank matches, so the access
  completes and nothing is flagged, reads return zero and writes are
  dropped, with ``LOG_UNIMP``, an *approximation* (``sgi-crime-test.c``,
  case ``populated-priority-remap``). Storing patterns through a 16 Mbit
  selection on a 128 MiB bank of a real O2 and reading them back through
  the 64 Mbit mapping would settle it. An address
  that no bank decodes
  records the invalid-address bit and the address in the error registers
  and fails with a bus error. A control that selects an address for a
  bank with no backing, one of the eight beyond the fitted count, does
  not: reads return zero and writes are dropped, with ``LOG_UNIMP``. A
  stock :term:`PROM` hangs on a bus error while it sizes memory, *software
  expectation*, and the response of a real empty bank is *unknown*, so
  the zero is an *approximation*.
  A 32 MiB bank sets bit 8 clear for its real geometry, 32 MiB at
  ``(control & 0x1f) * 32 MiB``. With bit 8 set it repeats every 32 MiB
  across the 128 MiB window, which is how the PROM recognises it; the
  wrap is *inferred*, nothing observed it on hardware. It does not raise
  interrupt bit 21. See :ref:`sgi-crime-memory-errors` for the error
  registers. Bit 27 is never set.
  The decoded view also appears at ``0x20000000`` (high 512 MiB), at
  ``0x40000000``, at ``0x80000000`` and at ``0xc0000000``.

.. _sgi-crime-memory-layout:

Memory arrangement and timing
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

A front-only DIMM carries eight 16-bit data chips, 128 bits, and one
16-bit ECC chip. Two make an external bank of 256 data bits and 32 ECC
bits. Each SDRAM chip has two internal banks, so a system has at most
8 external and 16 internal banks, and the controller keeps four pages
open at a time (:src:`sgi-crime-1.5-spec PDF p. 136`), *established*.
The specification recommends that external bank 0 is always filled and that
the banks go in decreasing density
(:src:`sgi-crime-1.5-spec PDF p. 137-138`), *established*.

A request whose address matches no bank still passes through the pipeline,
but the controller drops every bank select so the memory operation does
not happen, and it captures the error and interrupts if enabled. The
rendering engine can also mark a request as made through an invalid
translation buffer entry, which drops the selects the same way
(:src:`sgi-crime-1.5-spec PDF p. 137`), *established*. The model's handling
of an invalid entry is under :ref:`sgi-crime-renderer`.

The memory clients are GBE, MACE, VICE, the rendering engine, the
processor and refresh. The arbiter hands out the slots of a 64-slot round
in these shares, and the specification works out each client's worst-case
slot interval from them (:src:`sgi-crime-1.5-spec PDF p. 133-135`),
*established*:

.. list-table::
   :header-rows: 1

   * - Client
     - Share of slots
     - Longest request in a slot
     - Worst-case slot interval
   * - GBE
     - 1/2
     - 16 words, no page crossing
     - 0.50 us
   * - MACE
     - 1/4
     - 8 words, no page crossing
     - 1.00 us
   * - VICE
     - 1/8
     - 8 words, one page crossing
     - 2.00 us
   * - rendering engine
     - 1/16
     - 8 words, no page crossing
     - 4.00 us
   * - processor
     - 1/32
     - 8 words, no page crossing
     - 8.00 us
   * - refresh
     - 1/64
     - 2 rows
     - 16.00 us

Each row is *established* (:src:`sgi-crime-1.5-spec PDF p. 133-135`). A
slot may also hold one read-modify-write from MACE, the rendering engine,
the processor or VICE. A memory word is 256 bits, *inferred* from the 256-bit external bank and
the slot bandwidths (:src:`sgi-crime-1.5-spec PDF p. 134-136`).

After reset the controller runs the SDRAM initialisation, a precharge of all
banks and a mode set of CAS latency 2, burst length 1 and sequential
order, and software must leave memory alone for at least 120 us so
that 8 refresh cycles happen. The SDRAM needs 4096 refresh cycles every 64 ms.
A timer asks for a refresh every 27 us, and each refresh precharges all
banks and refreshes two rows
(:src:`sgi-crime-1.5-spec PDF p. 141-142`), *established*. The refresh
counter register at ``0x248`` holds an 11-bit read/write count with no
reset value given (:src:`sgi-crime-1.5-spec PDF p. 152`), *established*;
the count's units and its relation to the 27 us timer are *unknown*.

.. _sgi-crime-memory-errors:

Memory error registers
~~~~~~~~~~~~~~~~~~~~~~

The memory error status register has these bits, all set by hardware and
cleared by software, read/write and reset 0
(:src:`sgi-crime-1.5-spec PDF p. 152-153`), *established*:

.. list-table::
   :header-rows: 1

   * - Bits
     - Meaning
   * - 27
     - invalid address during a read-modify-write
   * - 26
     - invalid address during a write
   * - 25
     - invalid address during a read
   * - 24
     - ECC read error during a read-modify-write
   * - 23
     - ECC read error
   * - 22
     - multiple hard errors
   * - 21
     - hard error
   * - 20
     - soft error
   * - 19
     - reserved
   * - 18, 17, 16, 15
     - access by the processor, VICE, GBE, the rendering engine
   * - 14:8
     - rendering engine source ID
   * - 7
     - MACE access
   * - 6:0
     - MACE source ID

Each row is *established* (:src:`sgi-crime-1.5-spec PDF p. 153`). The
specification does not define a hard or a soft error. Reading a soft
error as a corrected single-bit error and a hard error as an uncorrected one
fits the ECC text, *inferred* (:src:`sgi-crime-1.5-spec PDF p. 130, 144`).
Linux's header defines the same fields (``crime.h`` at ``db2ddb871435``).
Its handler treats a hard or multiple error as fatal and a soft error as
non-fatal, and writes zero to the status register after printing it
(``arch/mips/sgi-ip32/crime.c`` at ``db2ddb871435``), each a *software
expectation*. A
memory error sets the memory error bit in the hardware interrupt register.
The address register holds address bits 29:0 of the error, read-only,
reset 0 (:src:`sgi-crime-1.5-spec PDF p. 152, 154`), *established*.

The registers update as follows, each *established*
(:src:`sgi-crime-1.5-spec PDF p. 145-146`). The first hard error updates the
status and address registers. A second hard error only sets the multiple
hard errors bit. A first soft error with no hard error updates both, and
so does an invalid address with no ECC error. An ECC error also captures
its syndrome. The status identifies the client that made the request and,
for the rendering engine and MACE, the message it sent.

The model sets bit 25 for an unmatched read and bit 26 for a write, with
processor bit 18, and records the address (case
``memory-error-status-write`` in ``sgi-crime-test.c``, in the 1.5 and
legacy profiles). Shipped software handles an error only with exactly one
requester bit (:re:`crime devices/crime/errors.md#memory-error-status-and-ecc-handling @f8d0f2778a4f; software expectation; software`); the model charges every access
to the processor unless a MACE block reports it. A later miss replaces the
record, and the model sets no multiple-error or ECC bit, each an
*approximation*.

Bit 21 is raised while any of status bits 27:20 is set, and bit 20 while the
CPU error status is nonzero, *inferred* from the level handling in Linux.
An access that no bank decodes is recorded and fails. A load, and an
R5000 store, take a bus error. An R10000 takes no error response for a write
(:re:`crime devices/crime/cpu-interface.md#processor-requests-and-completion @a6208660ec77; established; spec page`), and its failed store raises
nothing but the interrupt and status; DMA sees the failure.

.. _sgi-crime-mace-source-id:

A MACE block's miss records MACE bit 7 and a source ID in bits 6:0, not the
processor bit, with the type bit and address as above. The specification
says the field names the block's message
(:src:`sgi-crime-1.5-spec PDF p. 125-126, 148`), but no document gives the
values. The values below take MACE's own message codes, which is only weakly
*inferred*: the two fields differ in width and nothing joins them
(:re:`crime devices/crime/errors.md#mace-source-id
@2bb494b3fd60; inferred;
spec page`). The model's use of them is an *approximation*. No shipped
software decodes the ID; IRIX reads only the requester bit.

.. list-table::
   :header-rows: 1

   * - ID
     - What the model reports it for
   * - ``0x01``, ``0x03``
     - Video input 1 and 2: descriptor tables and image data
   * - ``0x05``
     - Video output: descriptor tables and image data
   * - ``0x09``
     - Ethernet transmit data
   * - ``0x0a``
     - Ethernet transmit and receive status
   * - ``0x0d``
     - Ethernet receive data
   * - ``0x0e``, ``0x0f``
     - Ethernet transmit ring, even and odd slot
   * - ``0x12``, ``0x13``
     - Audio output 1 and 2
   * - ``0x14``, ``0x15``
     - Serial output, port 1 and 2
   * - ``0x16``
     - Parallel port
   * - ``0x17``
     - Audio input
   * - ``0x18``, ``0x19``
     - Serial input, port 1 and 2
   * - ``0x20``
     - PCI bus masters

The video table names the input codes memory reads, although input writes
memory; the model uses them for both. The bridge has sixteen PCI buffers,
``0x20`` to ``0x2f``, and no model of which one a transfer uses, so the
model always reports the first. Each choice is an *approximation*. The
address is that of the last failing part of the transfer. The rendering
engine, GBE and VICE report no requester of their own.

Nothing in the model sets the CPU error status: the specification does not
define the invalid address that does, *unknown*. Software can write it.

Software writes the status register in both profiles; the model stores
bits 27:20 and 18:0 of the value written, so zero clears it and keeps the
address. Whether the chip's zero write also clears the address is
*unknown*; keeping it is an *approximation*. Writes to the address register
are ignored (case
``memory-error-status-write`` in ``sgi-crime-test.c``,
``sgi-crime-error-test.c`` case ``clear-isolation`` and
``sgi-crime-mte-test.c`` case ``healthy-memory``).

.. _sgi-crime-ecc:

ECC
~~~

The status and control register has an ECC enable bit and a bit that
substitutes the replacement register for the generated check bits; the
replacement register is one byte replicated four times
(:src:`sgi-crime-1.5-spec PDF p. 150, 155`), *established*. The model
keeps no check bits and treats memory as healthy, an *approximation*: it
reports no ECC error, and replacement check bits make none, because storing
them would put a hook on every RAM access.
Register ``0x200`` stores bits 1:0; setting the enable bit logs a
``LOG_UNIMP`` "healthy-memory" notice once, and setting the replacement
bit logs ``LOG_UNIMP``. Register ``0x270`` stores its low byte. Nothing
uses either. The syndrome and check-bit registers read 0.

The code is single-error-correcting and double-error-detecting. Eight
check bits cover each 64 data bits, so a 256-bit memory word has four
identical generate, correct and detect units. The controller generates ECC on
every write and, on a read, forms a syndrome from the data and the stored check
bits. A single-bit error is corrected. A multiple-bit error interrupts the
processor if the memory interrupt is enabled, and the client receives the
incorrect data with an error indication. An ECC error needs ECC enabled
(:src:`sgi-crime-1.5-spec PDF p. 130, 144-145`), *established*. A client can
turn detection and correction off for one read, which forces the syndrome to
zero. Generation on writes is unaffected
(:src:`sgi-crime-1.5-spec PDF p. 144`), *established*.

The syndrome register (``0x260``) and the check-bit register (``0x268``)
each hold four byte lanes, bits 7:0 for memory word bits 63:0 up to bits
31:24 for bits 255:192, read-only with reset 0
(:src:`sgi-crime-1.5-spec PDF p. 154`), *established*. The specification's
text says the check-bit register holds the bits read from memory after any
read, and its tables call the register the generated check bits
(:src:`sgi-crime-1.5-spec PDF p. 144, 150, 154`). Which it holds is *unknown*.

A client that writes less than 64 bits makes the controller read the
word, merge the new bytes under the client's mask, generate ECC for the
result and write both back. The mask goes to memory unaltered, so the
merged data does not rewrite the bytes the client did not write. A
read-modify-write cannot scrub memory
(:src:`sgi-crime-1.5-spec PDF p. 145`), *established*.

.. _sgi-crime-renderer:

Rendering engine
================

The rendering engine draws into main memory and is controlled by
registers at ``0x15000000``. The spec groups them into five 4 KB sets:
interface buffer at ``+0x0``, TLB at ``+0x1000``, pixel pipeline at
``+0x2000``, memory transfer engine (MTE) at ``+0x3000`` and status at
``+0x4000`` (:src:`sgi-crime-1.5-spec PDF p. 162-163`), *established*.

.. list-table::
   :header-rows: 1

   * - Offset
     - Registers
     - Source
   * - ``+0x000``
     - Interface buffer data, 128 doublewords
     - PDF p. 163
   * - ``+0x200``
     - Interface buffer address, 128 doublewords
     - PDF p. 164
   * - ``+0x400``
     - Interface buffer control, 32 bits, write only in the specification
       and read in software; see below
     - PDF p. 164
   * - ``+0x1000``, ``+0x1200``, ``+0x1400``
     - Frame buffer TLBs A, B, C, 64 entries each
     - PDF p. 164
   * - ``+0x1600``
     - Texture TLB, 28 entries
     - PDF p. 164
   * - ``+0x16e0``
     - Clip ID TLB, 4 entries
     - PDF p. 164
   * - ``+0x1700``, ``+0x1780``
     - Linear TLBs A and B, 16 entries each
     - PDF p. 164
   * - ``+0x2000`` to ``+0x21f8``
     - Pixel pipeline registers (mode, clip, draw, vertices, shading,
       texture, blend, depth, null and flush)
     - PDF p. 165-170
   * - ``+0x3000`` to ``+0x3078``
     - MTE mode, byte mask, stipple mask, clear value, two source and
       two destination addresses, two strides, null and flush
     - PDF p. 183-184
   * - ``+0x4000``
     - Status
     - PDF p. 163

IRIX stores a 32-bit zero to ``+0x4008`` after it loads tables, and nothing it
does depends on an effect (:re:`crime
devices/re/interface-buffer.md#the-register-at-0x4008
@38e7274968d6; inferred; software`). The model takes that store silently and
changes nothing. It logs any other write in the status bank once for each new
value (``LOG_UNIMP``).

The spec says the host starts a primitive by offsetting its last
register write by a START_OFFSET it does not print. NetBSD ``crmfbreg.h``
defines it as ``0x0800``, *software expectation*, and the model commits
on a write at ``+0x800`` from the register. Linear TLB entries are
32-bit page numbers with bit 31 set, and the frame buffer TLBs hold
16-bit tile entries with bit 15 set, four to a doubleword
(NetBSD ``crmfbreg.h`` and ``crmfb.c``, *software expectation*). The
model's clip ID clear takes bits 14:0 of a clip ID entry as the tile, and
ignores bit 15 and treats a zero tile as an unloaded entry, each an
*approximation*. The one kernel loader sets no flag bit in an entry
(:re:`crime devices/re/clip-id.md#the-translation-table
@2ad7301718ac; software expectation; software`), and whether the engine
ignores or requires bit 15 there is *unknown*
(:re:`crime devices/re/clip-id.md#unknown
@2ad7301718ac; unknown; software`). The page gives the tile as 14 bits and
the model keeps 15, since memory from ``0x40000000`` needs tile bit 14 and
the model's other tile tables mask ``0x7fff``, an *approximation*. The MTE
mode word has the copy flag in bit 11, the stipple enable in bit 10, the pixel depth in bits 9:8, source
type in 7:5, destination type in 4:2 and the ECC flags in bits 1:0 (:src:`sgi-crime-1.5-spec PDF p. 184-185`).

A clear stores the clear value by byte lane: the byte at byte column X gets
byte ``X & 3`` of the register, most significant first, wherever the clear
starts. The specification does not say how the value is expanded. For a
tiled destination and the clip ID plane the lane rule is *inferred*
(:re:`crime devices/mte/mte.md#the-clear-value-which-byte-lands-where
@8a8bf2bf3cad; inferred; software`). For a
linear destination it is *unknown*
(:re:`crime devices/mte/mte.md#the-clear-value-which-byte-lands-where
@8a8bf2bf3cad; unknown; software`), and
the model uses the same lanes, an *approximation*: every shipped caller
found clears a linear buffer with 0.

What the model implements depends on the options:

- Default: none of the renderer. A read or write inside
  ``0x15000000`` fails with a bus error and logs ``LOG_UNIMP`` for a
  doubleword access or ``LOG_GUEST_ERROR`` for any other width. The
  ``legacy-software`` profile ignores a narrow or unaligned access instead,
  and stops the virtual machine on any other that fails.
  ``empty-renderer-status`` adds one 32-bit status read.
- ``functional-memory-transfer``: the linear TLBs, the MTE parameter
  registers, a status register that reads idle and empty, and
  synchronous linear fills and copies between linearly mapped RAM
  pages. The transfer is refused unless the byte mask is all ones, the
  destination is a linear TLB, and the source and destination do not
  overlap. In a fill, a destination page whose TLB entry is invalid is
  skipped and logged (``LOG_UNIMP``), once for each new set of counts. A
  copy that touches one is skipped whole. The O2 PROM's memory clear gives
  the even entry of every pair as ``0xffffffff``
  (:re:`chips software/firmware/ip32/prom-firmware-memory.md#memory-clear-with-the-transfer-engine-0x81007010-established-for-the-register-sequence
  @f849116e89fa; inferred; software`); what CRIME does with that entry is
  *unknown*, and the model skips those pages.
- ``functional-memory-transfer`` with the ``legacy-software`` profile:
  also the interface buffer RAM, the frame buffer and clip ID TLBs,
  a stored copy of the pixel pipeline registers, tiled and clip ID
  clears, and synchronous two-dimensional fills, copies, stipples,
  alpha-tested draws, indexed uploads and downloads, colour and GL pixel
  transfers, and GL points, lines, rectangles and triangles
  (:ref:`sgi-crime-draw-states`), with the drawing state restricted to the
  combinations the code accepts. The status register echoes the interface buffer
  write position with the level always zero.

Renderer interrupts
~~~~~~~~~~~~~~~~~~~

Inputs 22, 23 and 24 are the latched forms of buffer empty, buffer full
and engine idle, and 25, 26 and 27 their levels. Both engines' inputs are
derived in the register code from the buffer level and whether the engine
has work (:re:`crime devices/re/memory.md#renderer-interrupts-when-inputs-22-to-27-assert-and-what-clears-them @8545a2e6090a; established; spec page`):

- A level follows its condition. A latch is set while the condition holds
  and clears only when 0 is written to its bit in ``+0x28``, so it sets
  again at once if the condition still holds. No read clears it, and
  INTMASK gates only the processor line, *established*.
- Empty is a level at or below the control word's empty field (bits
  20:14), *inferred*. Full is a level above its full field (bits 27:21),
  *inferred*. The fields' positions are *established*.
- Idle is no queued or running work, the transfer engine's included,
  *inferred* (:re:`crime devices/re/interface-buffer.md#the-status-idle-word-and-the-level-field @828e80fc682a; inferred; software`).
- All six read 0 at reset. The model keeps them 0 until software first
  writes the control word, because the thresholds have no documented reset
  value, an *approximation*.

The level the status word and these inputs use is capped at 64. That is
what shipped software expects, not a documented depth: the kernel waits on
``64 - level`` and reports overflow at 65 or more, while the
specification's Table 7-1 gives 128 entries (:re:`crime devices/re/interface-buffer.md#the-status-idle-word-and-the-level-field @8545a2e6090a; software expectation; software`).

A running read of the status word, a read while the machine is stopped and
the level inputs all use that capped count of queued writes. No capture or
document shows what a part reports with more than 64 queued, so the cap is
an *approximation*; a status read on a real O2 with more than 64 writes
queued would settle it (``sgi-crime-ram-test.c``, cases
``iris-full-queue-level`` and ``iris-running-queue-level``).

A write waits up to 5 s for room in the iris engine's buffer, and a read
up to 10 s for the engine. Past that the write is dropped and the read
answers from the engine's registers, busy in the status word, with
``LOG_UNIMP``; the machine keeps running (case ``iris-stuck-read``). This
is an *approximation*: CRIME makes the processor retry.

The control word takes no slot in the buffer. A 4-byte write of 0 to
``+0x408`` returns it to unprogrammed, *inferred* from shipped software,
which programs it again at once (:re:`crime devices/re/interface-buffer.md#the-reset-at-0x408 @2bb494b3fd60; inferred; software`). Whether a part also empties its queue is *unknown*, and the
model leaves it (case ``iris-control-not-queued``).

With an engine, or in the legacy profile, a 1-byte, 2-byte or unaligned
access to the renderer window is ignored, reads zero and logs ``LOG_UNIMP``
(``sgi-crime-test.c``, case ``renderer-narrow``).

The default engine finishes each command at the write, so its level is
always 0. The iris engine signals only busy and idle: a level that crosses
a threshold while it works is seen at the next interrupt register access or
idle, and at a renderer write while the interrupt mask enables one of inputs
22 to 27, an *approximation* (case ``iris-full-latch-at-write``).

The specification lists the interface buffer control word as write only,
but shipped software reads it. Every captured O2 (56 of 56 ``gfxinfo``
runs) reports CRM revision C, *observed* (:re:`crime
devices/re/interface-buffer.md#the-ring-and-the-status-word @2ad7301718ac;
observed; measurement`). The kernel takes the letter from bit 0 of this
word read at probe time, so bit 0 reads 1, a *software expectation*
(:re:`crime devices/re/interface-buffer.md#the-ring-and-the-status-word
@2ad7301718ac; software expectation; software`). The legacy profile answers
a 4-byte read with 1 and logs ``LOG_UNIMP``. What a read returns after a
write is *unknown*.

The legacy profile draws a 2D fill or copy in a tiled bank with these
buffer modes (bits 12:10 select the bank and are ORed in): ``0x000``,
``0x100`` and ``0x200`` (8-bit colour index in an 8, 16 or 32-bit word),
``0x104`` (16-bit colour index), ``0x124`` (16-bit RGBA) and ``0x228``
(32-bit RGBA). ``0x102`` and ``0x103`` (double pixel, select 0 or 1) also
draw an 8-bit index in a 16-bit word. The mode fields, the 8, 16 and 32-bit
pixel depths of a colour index and the double-pixel bits are *established*
(:src:`sgi-crime-1.5-spec PDF p. 171-172`). A flat fill assigns the
foreground colour register to every pixel, least significant bit aligned,
as a 12-bit index when the pixel is 16 or 32 bits wide (PDF p. 200),
*established*. Where the spec is silent the model chooses:

- A 16-bit index stores the register's low 16 bits big-endian, as 16-bit
  RGBA does, an *approximation*: the spec does not say where a 12-bit index
  sits in the pixel or what the upper four bits hold.
- A 16-bit index in a 32-bit word (``0x204`` to ``0x207``) sits in bits
  15:0, or in bits 31:16 when the double-pixel and select bits are both set;
  the other half is unchanged
  (:re:`crime devices/re/refused-states.md#which-half @85144c6d232c; inferred; software`).
- It is read back into a linear 16-bit buffer (``BufMode`` ``0x104``,
  destination stride 2), all 16 bits, as the IRIX 6.5.30 X server does for
  ``scrsave`` of a window on a 12-bit visual. An upload of 16-bit indexes is
  skipped: nothing shows its linear stride.
- A colour or indexed download whose source pixel lies on a tile with no
  valid entry writes zero for that pixel, under the byte masks, and
  finishes. The X server pads the rows it reads past the right edge of the
  screen and discards those pixels
  (:re:`crime devices/re/refused-states.md#pixels-read-past-the-screen @85144c6d232c; software expectation; software`). What the chip returns there is *unknown*, so zero
  is an *approximation*. An unmapped linear destination still skips the
  transfer.
- An 8-bit index in a wider word goes in the word's last byte, as in a
  32-bit word, and the byte mask must enable that byte, an *inferred*
  layout. The spec does not say how the four byte-mask bits number the
  bytes of a 16-bit word's pixels; the model numbers them by byte address,
  bit 6 for byte 0 down to bit 3 for byte 3, so a lone bit 5 with mode
  ``0x100`` draws every second pixel. The masks the IRIX 6.5.30 IP32 kernel
  programs (disk registry entry ``ip32-6.5.30-registry-e4d27c86``) fit this
  numbering: lines in ``0x100`` with bits 5 and 3, the last byte of every
  pixel, and uploads in ``0x103`` with bits 6 and 4, the first byte of
  every pixel (*software expectation*).
- Double pixel with select 0 draws the last byte, select 1 the first,
  an *approximation*: the spec does not say which half is front or back.
  The renderer's GL path makes the same choice.
- A copy needs matching index or colour formats on both sides. A 32-bit
  colour index, a double pixel on any other layout and a select bit
  without double pixel on any other layout are refused, *unknown*.
- Bits 31:13 of a buffer mode are reserved (PDF p. 171-172, *established*)
  and ignored, with one logged note per role, so ``0x40000104`` and
  ``0x80000103`` draw as ``0x104`` and ``0x103`` (*approximation*).

The IRIX 6.5.30 IP32 kernel issues a fill in ``0x104``, line draws in
``0x100`` and uploads in ``0x103`` on a 32 MiB machine (registry entry
above, *software expectation*).

A colour transfer converts between pixel formats, and its source may
also be 32-bit ABGR, pixType 3 (:src:`sgi-crime-1.5-spec PDF p. 171`),
*established*. The spec draws no ABGR pixel. The model takes alpha from
bits 31:24, then blue, green and red from bits 7:0, a *software
expectation*: the X.org O2 driver selects ABGR for ``PICT_a8b8g8r8``,
though it never draws with that mode (:src:`netbsd-xsrc
external/mit/xf86-video-crime/dist/src/crime_accel.c`, at
``2d3ec638ae1c``). A read-back of an ABGR upload on a real O2 would settle
it. Flint 5.5 uploads ``0x1638``, linear bank B, into ``0x228`` on IRIX
6.5.30 (*software expectation*). ABGR as a destination is legal (PDF
p. 172, *established*) and the model refuses it.

A transfer source may be 32-bit RGB, pixType 1, in a linear buffer,
``0x1218`` or ``0x1618``. Its bytes are unused, red, green and blue, a
*software expectation*: the IRIX 6.5.30 X server uploads the login
window from ``0x1618`` in that order, and the X.org O2 driver uploads
images from ``0x1218`` on a visual with red in bits 23:16
(:src:`netbsd-xsrc external/mit/xf86-video-crime/dist/src/crime_accel.c`
and ``crime_driver.c``, at ``2d3ec638ae1c``;
:re:`crime devices/re/refused-states.md#r7-output-formats
@4566e759fa4b; software expectation; software`). The spec draws no 32-bit
RGB layout. No software above writes such a destination; the model stores
one as it reads a source, *inferred*. In a tiled buffer, ``0x218``, the
model keeps the unused byte last, an *approximation*.

A command outside the accepted combinations is skipped: it draws
nothing, the registers keep what was written, the engine goes on as
after a draw, and ``LOG_UNIMP`` names the reason once for each state,
with the parameter words (*approximation*). Guest addresses that do not
map are guest state and are skipped too. Only a failure of the model's
own memory access, allocation or render workers stops the virtual
machine. The transfer engine's refusals are handled the same way, and
keep the register that started the command. An access of the wrong
width, or to a renderer or transfer register the model does not have, is
ignored in either profile with no bus error, a read giving zero, and
logged once for each register, direction and width (*approximation*).
The log holds 64 distinct states; the next new one logs that no more are
shown.
The renderer is not a model of the hardware pipeline. With ``x-engine=legacy``
drawing is instantaneous and the interface buffer never fills. The choice of which combinations to accept is an
*approximation*; :ref:`sgi-crime-draw-states` lists the states it draws and
refuses. How a real engine treats the rest is *unknown* in this page; the
spec leaves parts of it blank or marked TBD.

.. _sgi-crime-draw-states:

Draw states
~~~~~~~~~~~

Where this section says a state is refused, the command is skipped as above,
and ``tests/qtest/sgi-crime-render-test.c`` checks refusals. The
ratings below say how well the chip's behaviour is known. Where the chip is
unknown and the model draws anyway, the model's rule is an *approximation*.
The reverse-engineering notes behind them are
:src:`crime devices/re/refused-states.md`, at commit ``bf1b67d6fb73``.

A 2D triangle (primitive opcode 2 without the GL enable) takes its three
vertices from the X vertex registers and is filled flat under the screen
masks, scissor, window origin, logic operation and byte and bit masks of a 2D
rectangle. The IRIX 6.5.30 X server draws a diamond radio button with one.
The rules below are from
:src:`crime devices/re/de-2d-drawing.md`, at commit ``cc55a035``:

- A sample is the pixel's integer coordinate. One strictly inside is drawn;
  one exactly on an edge is drawn when the interior is to its right, or below
  it for a horizontal edge (*inferred*: the X protocol and the server's other
  fill paths expect it, and nothing read observes the chip).
- The order a stippled triangle steps its pattern in is *unknown*. The model
  fills it unstippled and logs ``LOG_UNIMP``, an *approximation*. The server
  writes no stipple register for a triangle.
- Bits 17:16 only order the walk; which way they take an exact tie is
  *unknown*.

The X vertices of 2D points, lines, rectangles and triangles are read as
signed 16-bit, as the server expects when a window hangs off the left or top
edge (:src:`crime devices/re/de-2d-drawing.md`, at commit ``cc55a035``).
Whether the chip reads ``0xfffb`` as -5 or 65531 is *unknown*, so this is an
*approximation*. A shape that leaves the framebuffer, on either side, is cut
there like by a screen mask; the stipple position and a transfer's linear
address count the cut samples. A colour transfer with a corner outside the
framebuffer is still refused.

A GL triangle's sample exactly on an edge belongs to the triangle on its
top or left side, so triangles sharing an edge draw it once (*approximation*;
the chip's rule is *unknown*: :src:`crime devices/re/de-2d-drawing.md`,
"Which edge pixels a GL triangle draws", at commit ``117cfbe``).

An anti-aliased GL line draws at most two pixels at each step along the major
axis, those whose minor coordinate less the ideal line's lies above -1 pixel
and at or below 1, rounded up to sixteenths. Coverage comes from a table
indexed by the top three bits of the slope and that signed distance; the two
end samples are scaled by the coverage word, and coverage multiplies alpha
alone, so the line shows as such only with blending
(:src:`crime devices/re/pixel-arithmetic.md`, at commit ``95ff995``). That
reading had blending on. Without it, every fragment with nonzero coverage is
written and coverage scales alpha alone (*inferred*,
:src:`crime devices/re/pixel-arithmetic.md`, at commit ``1e6f484055ef``).
Whether a fragment whose coverage scales to zero is written is *unknown*; the
model draws no pixel where the two end coverages truncate to zero.
Wider anti-aliased lines are not implemented: the ``Primitive`` width field is
not read, and a value above the library's fixed 64 is logged once and drawn as
above. What the chip does with one is *unknown*. The table and distance are *established* from a real O2.
The table column when the distance is a whole number of sixteenths and the
order the end scaling truncates in follow iris and are an *approximation*; a
line through pixel centres read back on an O2 would settle the first.
A pixel between -1 and -15/16 of a pixel off the line takes the last column,
as in iris; the measurement note gives it no coverage, and the captures are not
saved, so the two disagree and no test pins it (*unknown*).

A write to any register's START alias commits on the chip
(:re:`crime devices/re/de-2d-drawing.md#rules-that-apply-to-every-sequence @69a4029e97a7; established; spec page`). The model starts a command only from the registers it
knows as a command's last. For another register it stores the value as a
plain write does and starts nothing, which is the model's choice and not
chip behaviour.

A line or rectangle's stipple starting index is a phase: after the maximum
index the pattern goes on at index 0 (:src:`crime
devices/re/de-2d-drawing.md`, *inferred* from how the X server tiles with it).
A GL line goes back to its starting index instead. No source gives its
rule, so that is an *approximation*; the two agree at starting index 0.

The model draws GL points, lines, rectangles and triangles, flat or
smooth-shaded, and textured triangles, with stipple, blending, the alpha test, depth
and stencil, the logic operation, the colour and bit masks and
anti-aliased lines, and it draws 2D points, lines, triangles, rectangles,
copies and transfers. It draws a 5:5:5 pixel with dither. It refuses these:

A GL pixel upload may also read ABGR pixels from a linear buffer (``BufMode``
pixel type 3 at 32 bits): each word holds alpha, blue, green and red from the
top byte
(:re:`crime devices/re/refused-states.md#r7-output-formats @ad25e03ee5e6; inferred; software`). The IRIX 6.5.30 ``videoin`` preview uploads its frames this way.
When every enabled screen mask of a command, a transfer included, is
inside-select, a pixel inside any of them is drawn
(:re:`crime devices/re/refused-states.md#r8-screen-masks-and-clipmode-bit-11 @ad25e03ee5e6; inferred; software`); ``videoin`` uses two masks when another window covers
part of its own. ABGR in a tiled buffer or as a destination, and other mixes
of several masks, are skipped.

GL drawing also takes colour-index buffers. The index sits in the low bits
of its word: bits 7:0 for an 8-bit index in an 8, 16 or 32-bit word
(``BufMode`` ``0x000``, ``0x100``, ``0x200``) and bits 11:0 for a 12-bit
index in a 16 or 32-bit word (``0x104``, ``0x204`` to ``0x208``). A doubled
16-bit word holds two 8-bit pixels, bits 7:0 (``0x102``) and 15:8
(``0x103``). That is what the OpenGL library reads back (*software
expectation*), and for tiled buffers *inferred*
(:re:`crime devices/re/de-2d-drawing.md#solid-fill @69a4029e97a7; inferred; software`). The model
leaves the other bytes of the word as they were and shifts the colour mask
to the selected pixel; both are its choice, and what the chip does is
*unknown*. The index is the foreground's low bits, or for a smooth primitive
the alpha stepper's value, 8.12 or 12.8, with the fraction dropped and no
clamp. The logic operation, masks, dither bit (no effect) and depth apply.
Blending, the alpha test, fog, texture and anti-aliasing are refused.

A double-buffered 12-bit window is mode ``0x207`` or ``0x206``: two 16-bit
pixels in a 32-bit word, select 1 the upper half
(:re:`crime devices/re/refused-states.md#which-half @85144c6d232c; inferred; software`).
IRIS GL ``jello`` draws this way. A 16-bit index pixel takes the low 16 bits
of the foreground, so bits 15:12 are stored under the colour mask with the
index and returned by a read; scan-out shows bits 11:0
(:re:`crime devices/re/refused-states.md#index-bits @85144c6d232c; inferred; software`).
What a smooth primitive puts in bits 15:12 is *unknown*; the model stores
zero.

A GL point with depth takes its depth from the start value, shifted and
clamped as for other depth, and ignores the two slopes. That the OpenGL
library never writes the slopes for a point is *established*; that the chip
ignores them is *inferred*
(:re:`crime devices/re/pixel-arithmetic.md#depth-registers @ad25e03ee5e6; inferred; software`).

A rectangle with depth applies both slopes as a triangle does, from its
first vertex: pixel ``x`` of a span takes ``Zs + (x - x0) * dz/dx``. The
OpenGL library draws depth-tested one-row spans this way and sets dz/dx on
purpose (*established* for what it writes); that the chip applies it is
*inferred*. The library stores zero dz/dy on every rectangle, so how the
chip steps dz/dy on a rectangle is *unknown*; the model applies it as for
dz/dx (:re:`crime devices/re/pixel-arithmetic.md#depth @2aa4ed2d4fd6; inferred; software`).

The depth start and slopes are 64-bit registers. The model keeps the whole
written word and steps its low 38 bits as a signed value, clamping only the
24-bit result, so no value is refused. At least 38 bits is *inferred* from
the library's drawn clear to depth 1.0, which writes a start of 2^36
(:re:`crime devices/re/pixel-arithmetic.md#window-z-and-the-zs-dzdx-dzdy-words @69a4029e97a7; inferred; software`). What the
chip does with a wider word, and whether it keeps more bits, is *unknown*.
A slope word of exactly 2^37 therefore reads as negative.


- fog on a point, line or rectangle except a factor of one, fog on a
  triangle with coverage or the anti-aliased bit, any fog on an
  anti-aliased line, a 2D command or a pixel transfer, and fog on a
  colour-index draw;
- texture on a point, line or rectangle, and depth, stencil, stipple or
  texture on an anti-aliased line;
- stencil operation codes 6 to 15 and a stencil comparison with bit 15 set;
- depth or stencil on a 2D command;
- ``ClipMode`` bit 10 on a 2D command or pixel transfer with bit 11 clear;
- dither on a 2D colour pixel;
- a blend operation above 4, a destination factor 12 to 15 and a source
  factor above 12;
- an alpha-test comparison above 7 and a logic operation above 15;
- texture kinds 0, 3 and 9 to 15;
- output formats other than 16-bit 1:5:5:5 RGBA, 32-bit RGB and RGBA, the
  colour indexes listed above and GL's 8-bit one, and the linear banks of a
  transfer, such as 3:3:2 RGB.

The IRIX 6.5.30 libraries issue several of these, so the refusals are the
model's and not hardware findings: what the chip does with them is *unknown*
(:re:`crime devices/re/refused-states.md#who-issues-the-refused-combinations
@f2207373dff3; unknown; software`). The GL library issues:

- texture on points, on lines that are not smoothed, stippled or not, and on
  rectangles;
- a real fog factor on points, lines, rectangles, pixel transfers, and
  textured triangles that carry the anti-aliased bit;
- depth, stencil and texture on anti-aliased lines;
- colour ``glDrawPixels`` and ``glCopyPixels`` transfers that carry the
  program's draw word, so fog, texture, the alpha test, blending, dither, the
  logic operation, the masks, scissor, depth and stencil can all be on
  (:re:`crime devices/re/refused-states.md#fog-texture-depth-and-stencil-on-pixel-transfers @3b6334b74a9a; software expectation; software`). That each transferred pixel then runs
  through every enabled stage, with the source pixel as the fragment colour, is
  *inferred* there; whether a shade or anti-aliased bit left in the word changes
  it is *unknown*.

The list above is what ``x-engine=legacy`` refuses; no new draw state is added
to that engine. ``x-engine=iris`` raises no bus error and takes every write without stopping
the machine; a write that finds its interface buffer still full after the
wait is dropped. In ``tests/qtest/sgi-crime-ram-test.c`` it draws the texel on a
textured unsmoothed line and the fogged texel on a textured triangle with the
anti-aliased bit, and draws the plain colour, without the texture or
fog, for texture on points and rectangles and fog on points, lines and
rectangles. A pixel transfer carrying fog, texture, a depth test or a stencil
test is copied without that stage. The other states in the list are not tested
on it. The refusal of
stipple on an anti-aliased line is also the model's; the library never issues
it.

Alpha test on a triangle
^^^^^^^^^^^^^^^^^^^^^^^^

The texture, alpha test, blend and depth test are separate ``DrawMode``
enables. The alpha test and blend apply to RGB(A) pixels, which pixType RGBA
is (:src:`sgi-crime-1.5-spec PDF p. 172, 174, 207`). The depth test reads
its own buffer (PDF p. 212), and the buffer mode only says where the colour
is stored. The A1_RGB5 pixel of a 16-bit buffer is an RGB(A) pixel (PDF
p. 188) and pixel buffers are separate allocations (PDF p. 159). The
spec orders only dither before the logic operation (section 7.3.7.14),
*established*; that blend comes before dither is *inferred* from the
section order.

The engine admits three buffer modes here. ``0x228`` is a 32-bit RGBA word.
``0x226`` and ``0x227`` decode as 16-bit RGBA pixels in a 32-bit word with the
double-pixel bit set and the select bit 0 or 1, so two buffers share each
word. The reverse-engineering notes name only ``0x227``, the double-buffered
A1_RGB5 buffer, and ``0x228``, RGBA8, and have no ``0x226``: that mode is
the same format with select 0, *inferred* from the engine's own decode of
the select bit. The three take the same stages, *inferred*: independent
enable bits do not establish that every combination is legal, and the spec
makes no claim for a double-pixel buffer. The model draws an alpha-tested
triangle into any of them, with or without a texture, depth or stencil,
and with any other draw bit a triangle may carry, including blend.

The test compares the fragment's alpha with a reference. ``AlphaTest``
holds the reference in bits 7:0 and the function in bits 11:8: NEVER 0,
LESS 1, EQUAL 2, LEQUAL 3, GREATER 4, NOTEQUAL 5, GEQUAL 6 and ALWAYS 7
(PDF p. 180, 207, table 7-19, *established*). Bits 31:12 are reserved
(*established*) and the model ignores them: the IRIX 6.5.30 driver writes
stale stack contents there (*software expectation*). Functions 8 to 15 have
no entry in the table, so what they do is *unknown*, and the model refuses
them. A failed comparison discards the fragment (PDF p. 207, *established*)
and an alpha-failed fragment writes no colour (the Graphics Hardware 1997
O2 paper, section 4.3, *established*). The model also writes no depth word
and runs no stencil operation for it. The paper is silent on the depth and
stencil buffers for an alpha failure, so that is a *software expectation*:
OpenGL requires it and the driver never works around its absence.

The alpha tested is the one after texture application, fog and coverage
(PDF p. 205-208, *established*): fog leaves alpha alone, so only a texture
changes it. For a flat triangle it is the low byte of the colour word. For a
smooth one it is the alpha stepper, in 9.12 form with the fraction dropped and
the integer clamped to 0 to 255 (PDF p. 200-201, *established*). A textured
triangle combines the texel's alpha with the vertex alpha, and the
specification gives no equation per texture function and none for alpha, so
those are *unknown*; the model reuses its texture rules. The IRIX 6.5.30
library sets bit 11 for GL_ALPHA_TEST with no depth, stencil, texture or
blend condition (*software expectation*). That the test comes before blend
is *inferred*: the specification names both after coverage and does not
order them, and a failed test discards the fragment. The specification names
no primitive that withholds the test; applying it to triangles is
*inferred* from the shared stages. The reverse-engineering record of these
statements is :src:`crime devices/re/pixel-arithmetic.md`, at commit
``102ffd2b9ea2``.

Two register states recovered from a model run of PrBoom 2.2.2 are a
textured, alpha-tested, blended triangle into ``0x227``, with and without
depth test and write (DrawMode ``0x00508d7e`` and ``0x00408d78``). They are
what that guest wrote, not a statement about the OpenGL library, and carry no
rating beyond that.

The spec does not say whether the chip restricts a combination of stages in
a double-pixel buffer, so any such limit is *unknown*. The result in the
16-bit word uses the model's blend and dither arithmetic, *approximation*:
the engine's dither matrix, rounding and alpha dither, and the width and
rounding of the blend product, are *unknown*, and the 4x4 table and rounding
the model uses are *established* for IRIX's software path only. The order of
the alpha test against the depth and stencil tests is *unknown*. The spec gives no
per-function texture alpha equations (*established* absence, PDF p. 205);
replace takes the texel alpha and decal keeps the fragment alpha (*software
expectation*), and decal on texel kinds 5 to 8 is *unknown*. Coverage
(``DrawMode`` bit 13) is never set by shipped code, so coverage with an
alpha test is unexercised and *unknown*; the model refuses it.

Discriminating test: a real O2 capture of a blended, dithered, alpha-tested
triangle into ``0x227`` with DrawMode ``0x00508d7e`` and the other words of
the render qtest ``triangles/alpha-states`` scene, read back against the
model's pixels. An alpha-tested triangle into the single-pixel 16-bit RGBA
buffer (``0x124``) or any other format is refused though the spec's rule would
cover it: nothing was seen to draw them. So is the alpha test with coverage
(``DrawMode`` bit 13).

Dither
^^^^^^

``DrawMode`` bit 8 is the dither enable and bit 9 the logic-operation
enable (NetBSD ``crmfbreg.h`` at ``07004b2a9dac``, *software expectation*).
The specification's table lists them the other way round
(:src:`sgi-crime-1.5-spec PDF p. 174`). The IRIX 6.5.30 X server sets bit 9
for every raster operation and never sets bit 8 (*software expectation*),
which a dither bit at position 9 would not allow, so the chip follows the
software, *inferred*.
The specification's dithering section is blank (``TBD``, PDF p. 210). The
matrix was measured on a real O2 with flat colours
(:re:`crime devices/re/pixel-arithmetic.md#dither @24b36a3c1462; observed; measurement`). The
feature list names dithering for 8-bit and 16-bit RGB pixels (PDF p. 159),
*established*; the model reads that as the RG3_B2 and A1_RGB5 formats of the
pixel-format figure (PDF p. 188), *inferred*.
The logic operation takes the dithered colour (PDF p. 210),
*established*, and blending comes before dithering, *inferred* from the
section order.

- A colour-index draw ignores the bit, *inferred*. The IRIX 6.5.30 OpenGL
  library turns it on with GL_DITHER, which is the default, on every visual
  including colour-index ones, *software expectation*, and an engine that
  dithered an index would corrupt each default colour-index draw. The
  specification says "RGB dithering" (PDF p. 174). The model admits the bit
  on a 2D draw into a tiled index buffer, and draws the same pixels with or
  without it.
- A 2D colour draw or an index transfer with the bit set is refused. The X
  server never sets it, *software expectation*.
- A GL draw into 16-bit RGBA dithers, and a 32-bit RGBA or RGB draw ignores
  the bit (nothing is dropped there, *inferred*). The model draws no 8-bit
  RGB format.
- A five-bit channel is ``floor(31 * (c + 1/2) / 255 + M / 16)`` for an
  eight-bit colour ``c``, so a colour already on a five-bit step dithers too.
  ``M`` has the rows ``1 9 5 13``, ``11 3 15 7``, ``4 12 0 8`` and
  ``14 6 10 2``. The matrix, the ``31/255`` scale and the half step for flat
  colour are *established* from a real O2. The model indexes the matrix by the
  pixel's ``y & 3`` and ``x & 3`` in the frame buffer; whether the chip uses
  screen or window position is *unknown*, and a flat fill in a window moved by
  one pixel would settle it. Applying the half step to shaded and textured
  colour is an *approximation*: a ramp read back from a real O2 would settle
  it.

Fog
^^^

``DrawMode`` bit 14 enables fog. The fog colour is the register at ``+0x170``
(:src:`sgi-crime-1.5-spec PDF p. 168`) and the start and two slopes of the
factor are at ``+0x178``, ``+0x180`` and ``+0x188`` (PDF p. 169),
*established*. The stage mixes red, green and blue with the fog colour as
``f * (C - fog) + fog`` and leaves alpha alone, after texturing and before
coverage, the alpha test and blending (PDF p. 205-208, *established*). The
register map words the start and slopes as 9.12 fixed point and the section's
table as 1.20; the IRIX driver writes 9.12 (*software expectation*). The IRIX
6.5.30 OpenGL library sets bit 14 for GL_FOG on every RGB visual and writes a
start of ``0xff000`` with both slopes zero for a fogged line it pre-colours
itself (*software expectation*); that start is a factor of 255, which the
rule below makes one, so the line is unchanged.

The model draws fog on a GL triangle in each buffer it draws (32-bit RGB and
RGBA, and the 16-bit forms), with the stage in the position above:

- The factor is ``Fs + m * dfdx + n * dfdy`` in window steps from the
  triangle's anchor, screen-linear and not divided by w, so the engine does
  no perspective correction of fog (PDF p. 198-200, 205-206, *established*).
  The start belongs to the same sample as the colour start. The
  specification does not say which sample that is, so the model's choice,
  the colour's anchor, is *inferred* from "iterated like colour".
- Per fragment the 12 fraction bits are dropped, the integer is clamped to
  0 to 255 and a result above 128 is incremented, giving a 1.8 factor from 0
  to 256 (PDF p. 206, *established*). A negative value gives 0 whether the
  fraction is floored or truncated. A factor of 256 returns the fragment and
  0 the fog colour exactly (PDF p. 205, equation 11, *established*).
- The fog colour is red in 31:24, green 23:16 and blue 15:8, and bits 7:0
  play no part. The specification gives no field layout (the ``Fog.color``
  row, PDF p. 168); the IRIX 6.5.30 driver writes this one (*software
  expectation*).
- The sum of start and slopes wraps at 21 bits as the colour steppers do,
  *approximation*: how the chip's stepper behaves out of range is *unknown*,
  and the driver's values, 0 to 255 at the vertices, never reach it.
- The channel is ``Fc + f * (Cr - Fc) / 256`` rounded to nearest. A white
  ramp fogged to black on a real O2 reads back the stepper's integer part at
  every column (:re:`crime devices/re/pixel-arithmetic.md#fog @149ead38a80d; observed; measurement`), which excludes a floored product. A truncated ``/255`` without
  the increment also fits, so the rounding is an *approximation*. A capture of
  flat colour ``0xffffff80`` with ``DrawMode`` ``0x00404078``, ``BufMode``
  ``0x228``, ``Fog.color`` 0, ``Fs`` ``0x00081000`` and both slopes 0 would
  separate them.
- Alpha is not changed by fog, so the alpha test and blend see the
  fragment's own alpha (PDF p. 205-208, *established*).
- The stage runs after the texture and before blend, the alpha test and
  depth. Coverage is not a triangle state here.

Fog on a point, line or rectangle is limited to a factor of one:
the model draws the command as if the bit were clear when the start is
``0xff000`` and both slopes are zero, an *approximation*, which a triangle
gets as the factor of 256 above, exactly. Any other value on those
primitives, on a span or bitmap, on a pixel transfer, a 2D command, on a
colour-index fragment, and on a triangle with coverage (bit 13) or the
anti-aliased bit, is skipped. What the chip does there is *unknown*:
the specification names no primitive that withholds fog, but nothing shows
the stage's inputs for them, and the IRIX library pre-blends untextured
triangles and lines itself and clears the bit. The reverse-engineering
record is :src:`crime devices/re/pixel-arithmetic.md`, at commit
``102ffd2b9ea2``.

Stencil, blend and the other states
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

- Stencil operations are numbered keep 0, zero 1, replace 2, increment 3,
  decrement 4 and invert 5 in the three operation fields of the stencil
  word, with the comparison in bits 14:12. The specification lists the
  names in another order and gives no values (:src:`sgi-crime-1.5-spec PDF
  p. 214`), *established*, so the numbers are what the IRIX 6.5.30 driver
  writes, *software expectation*. The driver never sends codes 6 to 15 or
  a comparison with bit 15 set, so the model refuses them. Increment and
  decrement saturate at 255 and 0, the OpenGL rule and an *approximation*:
  the chip's rule, and which operation runs when the depth test fails with
  stencil off (the specification's section is ``TBD``), are *unknown*.
- Blend operations 0 to 4 (add, minimum, maximum, subtract, reverse
  subtract) and destination factors 0 to 11 are *established*
  (:src:`sgi-crime-1.5-spec PDF p. 181`). The specification gives source
  factor 12, source alpha saturate, a name and no formula, and the
  destination table has no such code, so the model refuses destination 12
  to 15. The specification's formula cell for source 12 is empty,
  *established*. The driver sends source 12 for source alpha saturate only
  for a visual with alpha bits, and a constant zero otherwise, so a
  destination without alpha never reaches the chip with factor 12
  (*software expectation*). Its software path computes the factor as
  ``min(As, 1 - Ad)`` on red, green and blue and leaves the alpha result at
  the source alpha, a factor of one (*software expectation*). The model
  draws it the same way, an *approximation*: the library handing the chip
  the function it computes itself suggests the same colour factor, which is
  too weak to rate *inferred*, and the chip's formula and the rounding of
  each product are *unknown*. A capture of a blend of known colours with
  factor 12 over a destination with alpha, read back from a real O2, would
  settle the formula. The model's destination-without-alpha case, where the
  destination alpha reads one and the factor is zero, agrees with the
  library's constant.
- Bits 31:13 of a buffer mode are ignored for the source as well as the
  destination, so the ``0x40000104`` and ``0x40000504`` the IRIX 6.5.30
  X server writes to the two roles draw as ``0x104`` and ``0x504``
  (*software expectation* for the writes, *approximation* for ignoring the
  bits).
- A texture takes the (type, depth) pairs the IRIX 6.5.30 driver sends:
  alpha, luminance, luminance-alpha and intensity at 16 bits, 4:4:4:4 RGBA
  at 16 bits, and RGB and RGBA at 16 or 32 bits (*software expectation*).
  The specification gives no formula for any texture function (PDF p. 178-179,
  205), so the result of decal on a one or two channel texel is *unknown*.
  The driver drops a texture under the decal environment unless its base
  format is RGB or RGBA, but forces decal for an antialiased line drawn
  with a texture under the replace environment, whatever the texel kind
  (*software expectation*). It appears to do the same for an antialiased
  point and an antialiased polygon (*inferred*). A stock program that draws
  antialiased lines with an alpha, intensity, luminance or luminance-alpha
  texture reaches the chip with decal on those kinds. For an alpha texture
  the model keeps the fragment colour and alpha
  (:re:`crime devices/re/refused-states.md#r10-texture-state @69a4029e97a7; software expectation; software`). For the other three it applies OpenGL's RGBA decal
  rule to the texel expanded as OpenGL does (intensity: I in all four;
  luminance: L and alpha one; luminance-alpha: L and A), so colour is
  ``Cf * (1 - At) + Ct * At`` and alpha stays ``Af``. Both are the model's
  choice, an *approximation*: the chip's formula, and which channels a one or
  two channel texel supplies, are unknown. A capture of an antialiased line
  through each of those textures under replace, read back from a real O2,
  would settle it; none exists.
- The specification defines the level of detail as the log2 of rho, the
  largest of ``|du/dx|``, ``|dv/dx|``, ``|du/dy|`` and ``|dv/dy|`` (PDF p. 204),
  *established*. The model finds the four derivatives as finite differences
  over a one-pixel step to the right and below, and skips the draw if Q is
  zero at a neighbour: the finite difference is an *approximation*. Unknown:
  the precision of the level of detail, the mip selection, the MIPMAP_LINEAR
  weighting, the switch point between magnification and minification
  (the filtering section is ``TBD``, p. 205), the engine's weight rounding and
  the chip's treatment of a zero Q (not graded). The 4-bit bilinear weights
  are *inferred*, and the driver adds no half-texel offset, *established* for
  the driver. When the minification
  and magnification filters are the same non-mipmap filter the model skips
  the level of detail, so a zero Q at a neighbour cannot skip the draw. That
  selection rule is the model's: *inferred* from OpenGL semantics, not from
  spec text. A model run of PrBoom wrote a textured sliver with Q of 1.0 at
  its samples and zero one pixel to the right: S start ``0x00000c0000000800``,
  T start ``0x000015f9cc400800``, Q start ``0x20000800``, Q x derivative
  ``0xe0000000``, mode ``0x0124dcd4`` (linear filters), three vertices 6/64 of
  a pixel wide and 325 rows tall. The model draws it. Those are the words the
  guest wrote, not a rated source. Discriminating test: draw that sliver on a
  real O2 and read the framebuffer back, which settles the zero-Q rule.
- Q is stepped exactly, past its 32-bit register: the model keeps the plane
  value in 64 bits and refuses only a value outside plus or minus 2^58 (a
  crate test draws at the bound and refuses just past it), which keeps the
  denominator below 2^60 so the combined numerator fits 64 bits (a 32-bit
  register and an anchor within the 2048-pixel framebuffer cannot reach it),
  and a Q of zero at the pixel or at a footprint neighbour
  where the level of detail decides. This is an *approximation*. The
  register table labels Q, the 1/w stepper, signed 18.12 (PDF p. 168, table
  7-3), and the crime notes cite the same 18.12 for 1/w to the filter's
  coordinate pages (PDF p. 203-204); the s/w and t/w steppers are 36.12. The
  IRIX driver scales 1/w by 2^29, truncated, and adds 2048 to the starts only,
  *established* for the driver; that 1.0 after the divide is 2^14 is
  *inferred*. The words below step Q by 2^29 raw units a pixel and pass 2^31
  within two pixels, beyond that label's range, so the label does not bound
  the stepper. Overflow and clamp are not graded: the width and the overflow
  rule of the chip's Q stepper are *unknown*. The model assumes no saturation
  and no wraparound, so a pixel the chip would saturate or wrap is drawn
  differently. A model run of Quake GL
  (the SGI build) wrote a textured, depth-tested triangle into ``0x227``
  with Q start ``0x0cf06e30``, Q x derivative ``0x20000000``, Q y derivative
  ``0xfdae65f8`` (S start ``0x00003117a2800800``, T start ``0x0000047243480800``,
  S derivatives ``0xffffa68a20800000`` and ``0x0000032f43d80000``, T derivatives
  ``0x0000310ae0000000`` and ``0xfffffe687a900000``, format
  ``0x0000446603ff03ff``, mode ``0x011519d7``) whose Q passes 2^31 at pixels it
  draws. Those are the words the guest wrote, not a rated source. Discriminating
  test: a real O2 capture of a draw with exactly those words, read back, which
  writes a stepper with high bits set.
- The remaining refusals are values the stock software was not seen to
  write. Each audit found the stores to the register by its offset in the
  OpenGL library builds, the X server module and the kernel's CRIME code, so
  a write through a computed base is not counted. Each is *software
  expectation*, not a fact about the chip, whose behaviour for those values
  is *unknown*:

  - An alpha-test comparison above 7, which the specification's table has
    no entry for: the library's only writer sends the OpenGL function minus
    the first, 0 to 7, and the X server and kernel never write the register.
  - A stencil operation above 5 or a comparison with bit 15 set: the
    library's only builders send 0 to 5 and bits 14:12 from the low three
    bits of the function, and clears use comparison 5 or 7 with replace.
  - Bits 31:28 of the depth control word other than all clear or all set:
    the library's builder sets the function in bits 27:25, clears bit 24 and
    puts the clear value in bits 23:0. Depth.func is at offset ``0x21c0`` of
    the renderer; IRIX's header calls bits 31:28 reserved and no shipped
    builder sets them, *established* for the driver. A model run of Quake GL
    wrote the word ``0xf6ffffff`` where earlier draws wrote ``0x06ffffff``.
    The engine ignores the top nibble only for the one pattern seen, all set,
    and still refuses every other value: that all set means clear has no
    support beyond the guest's word, an *approximation*, with the limitation
    that whether the chip ignores those bits is *unknown* (the text layer of PDF
    p. 182 shows empty Depth and Stencil tables, so the page is not a rated
    source for the field).
    Discriminating test: a real O2 capture of a depth-tested triangle drawn
    with Depth.func ``0xf6ffffff``, read back against the same draw with
    ``0x06ffffff``. The word is what the guest wrote, not a rated source.
  - A logic operation above 15: the library sends 0 to 15 through a table
    bounded at 16. The X server module has 47 stores to it, 28 traced to
    the constant 3 or the graphics context's function byte, which the core
    protocol limits to 0 to 15 (*inferred*), and 19 not traced. The kernel
    stores 3.
  - Blend, stencil or depth on a 2D command: the X server module writes
    none of the registers, and the library is the only writer of the blend
    function.

  Not audited, so nothing is claimed: the draw-mode bits each primitive
  mask admits (a bit the library or X server sets that a mask leaves out
  would stop a stock session), the fog start and slope values for points and
  textured triangles, and the structural limits of the pixel transfers.

Clip plane
^^^^^^^^^^

``ClipMode`` bit 11 enables a one-bit-per-pixel clip plane and bit 10
selects which of two maps of it is read. The specification words both as
"enable clip ID testing" (:src:`sgi-crime-1.5-spec PDF p. 173`),
*established*. No register holds an ID to compare, so the plane bit of the
pixel is the pass flag, *inferred*. The plane is the transfer engine's
buffer type 6 (PDF p. 184-185), *established*, and shipped software
selects map 1 with bit 10, *software expectation*. The specification lists
clip IDs with the screen masks as window clipping for all four primitives,
so the test is per fragment for each of them, *inferred*. What bit 10 does
with bit 11 clear is *unknown*: no shipped software sets that combination.

The IRIX 6.5.30 OpenGL library never writes ``ClipMode``. The kernel loads
``0x0``, ``0x21``, ``0x63``, ``0xe7``, ``0x1ef`` or ``0x3ff`` for a window
with one to five clip rectangles. For a window with none it loads ``0x21``
when the first word of its clip description is clear, as for a missing
region or one equal to the window (*software expectation*). When that word
is set it loads ``0x21`` plus bit 11, and bit 10 as well when a second word
equals 1, with screen mask 0 set to the description's box. A negative origin
is clamped to zero and the size reduced by it (*software expectation*).

The X server builds that description. It sets the first word for a window
whose region has no rectangles, with a size of zero by zero, so the kernel
loads ``0x821`` or ``0xc21`` and the mask is empty (*software expectation*).
Screen masks include their minimum and exclude their maximum
(:src:`sgi-crime-1.5-spec PDF p. 176`), *established*, so a mask of zero
size passes no pixel, and with inside-select on neither does the draw,
whatever the plane holds, *inferred*. The OpenGL library asks for no clip
check, so a program that draws while its window is covered or unmapped
issues the draw under those words, and nothing guards it (*software
expectation*). Whether a given guest does so depends on the program.

A negative origin on both axes with an empty region wraps the clamped size
and loads a mask of the whole 16-bit range, which defeats the empty mask
(*inferred*, read from the code, not traced to a window that has it). An
inverted mask, whose minimum exceeds its maximum, under the plane bits is
refused as an invalid screen mask, with the string each owner gives for it,
as it is without them.

The same description also gets bit 11 for a region of six or more
rectangles on a CRIME whose ID revision field, plus bit 0 of the interface
buffer control word, is not 1. The mask is then the whole window and the
plane test applies (*software expectation*). A real O2 reads that sum as 2
and clips a GL window under a grid of small windows
(:re:`crime devices/re/clip-id.md#a-real-o2-with-a-complex-window @ad25e03ee5e6; observed; measurement`), as the
model's ID and control word also make it.

With bit 11 set the model draws a pixel only if its plane bit is set, for 2D
and GL draws, GL pixel transfers and colour transfers, after the screen masks
and scissor (:re:`crime devices/re/clip-id.md#reading-the-plane @ad25e03ee5e6; software expectation; software`):

- The four clip-ID translation words at ``+0x16e0`` hold 16 tile numbers, the
  first in bits 63:48; bit 15 is ignored.
- Row ``y`` is in entry ``y / 128``, and the byte is at
  ``(y % 128) * 512 + x / 8`` in that 64 KiB tile, 256 columns further on
  with bit 10. The leftmost pixel is bit 7.
- ``x`` and ``y`` are frame buffer positions, after the window offset.

Entries carry bit 15, for example ``0x8106``, which is not part of the tile
number (*software expectation*, :re:`crime devices/re/clip-id.md#the-translation-table @ad25e03ee5e6; software expectation; software`). An entry naming tile 0 is unused, not physical tile 0
(*software expectation*, the same page).
The table and the bit order are *established* from the software that writes
them; that the engine reads them the same way, that a set bit passes and that
the position is after the window offset are *inferred*. Whether a
pixel of a row with such an entry passes is *unknown*; the model's choice is
to clip it and log once, an *approximation*. The iris engine draws such
a pixel; neither is known to be right. An entry naming a tile that is not
RAM is clipped and logged the same way, and nothing is read there
(``clip-plane/not-ram-rect``). Testing the pixel transfers is *inferred* from
their screen mask clipping.

Under ``0x821`` or ``0xc21`` with an empty mask 0 nothing is drawn, whatever
the plane holds. A GL draw takes bit 10 with bit 11 clear and ignores it, an
*approximation*. A 2D command and the pixel transfers refuse bit 10 with bit
11 clear, with "unsupported clip mode", "unsupported GL pixel transfer" and
"unsupported color transfer". The transfer engine clears the plane.

.. _sgi-crime-drain-points:

Drain points
============

The model has one engine entry point, ``crime_engine_drain``, that finishes
every drawing command still queued, and each point below calls it. The
model's renderer completes each command inside the write that starts it,
so nothing is ever queued and every drain is a no-op that the
``sgi_crime_drain`` trace event records with the reason and the queue
state. What the points rest on:

- The specification says a single processor read flushes the DMA writes
  still pending in CRIME (:src:`sgi-crime-1.5-spec PDF p. 67-69`),
  *established*.
- The specification types every TLB register global, and says global
  registers are not updated until all pixels are flushed from the pipeline
  to memory (:src:`sgi-crime-1.5-spec PDF p. 164`), *established*.
- Every path found in the shipped IRIX 6.5.30 software where the CPU reads
  memory the renderer wrote reads a status word first. The anchors are the
  idle wait's status read at ``.text`` offset 0x2de8 inside the CRIME
  driver member of the graphics kernel archive (SHA-256
  ``bbea587ce476a475461f8d0147d651ffc4aec7d39e6da61d33435dc9650e182a``),
  and the flush-and-confirm status reads at 0xd944d94 and 0xd944da4 in the
  N32 OpenGL core library (SHA-256
  ``b33ef449a0ffa93afd9242bc331eeb81111e22e81e3d8b7f1b6045c666cc9492``).
  The search covered loops of 10 instructions or fewer, and whether the
  X server's host-pixmap routines read tile memory directly is unknown,
  *software expectation*.
- Of the translation and memory-bank registers, that software writes only
  the TLB banks between a render and the read-back of its result, and no
  memory-bank or memory-control register. The anchor is the o32 OpenGL
  core library's read-back at 0xd958870 to 0xd958948 (SHA-256
  ``f3a2f0f865030e7271df3ccebe6099dc4b832cbdf7ce87fcab38cdaee2667837``;
  the N32 build's addresses differ), *software expectation*.
- The kernel's idle and FIFO waits give up after a bound that runs from
  4,096 at initialisation, where the result is ignored, to 1,000,000 for a
  context switch (idle wait at ``.text`` offset 0x2dbc of the same
  member). Only the context-switch, pixel-DMA and queue-drain waits then
  reset the engine and drop queued work. The other waits ignore the result
  or print a warning, *software expectation*.
- The unit of those counts is microseconds: each round adds a call to a
  one-microsecond delay whose loop body was not read, *inferred*.

The drain points:

- Any read of a CRIME register, the renderer registers at ``0x15000000``
  included. The model applies the flush rule to render output, *inferred*
  from the first and third facts above.
- A write to a translation bank. The hardware applies it only after the
  pipeline has flushed its pixels to memory, so a queued command never
  meets the new translation, *established* by the second fact.
- A write to a bank control register or to the memory control register.
  The shipped software never writes them between a render and its
  read-back, and no source gives the hardware's ordering for them, so the
  model drains as a precaution, an *approximation*. Its limitation is that
  the hardware may order them differently.
- Reset, and the save before a migration, which fails if drawing is still
  queued after the drain. The chip's treatment of accepted drawing at
  reset is not known and migration has no hardware counterpart, so the
  model finishes the drawing first, an *approximation*. Its limitation is
  that hardware may drop that drawing.
- A deadline on the virtual clock, armed when drawing is first queued, so
  a guest that polls a memory word without reading a register still sees
  the drawing land. The bound is 2 ms, half the shortest limit in the
  fifth fact, an *approximation*. Its limitation is that hardware has no
  such bound and its real drawing time is unknown. The timer never arms
  while nothing is queued, so no test shows it draining.
- The GBE's vertical blank, before the GBE fetches its tile lists and
  reads the frame buffer, an *approximation*. The GBE scans out without
  waiting for the renderer on some paths of that software (a decoupled
  swap, a single-buffered window), so hardware can show a partly drawn
  frame that the model shows whole.

With ``x-engine=iris`` the engine draws on its own threads and nothing is
completed inside a write. The points above then only publish what the
engine has written, except a bank-control write and a CPU takeover, which
wait for it (logging if it is still busy after 10 s). Reset halts the
engine, and the machine stopping halts it too, so the points that finish
drawing for reset and migration do not apply to it; the migration section
says what travels in their place. While the engine is halted a register
read answers at once from the registers as the engine last left them, with
the writes still queued not applied, so a debugger, ``xp`` or a test can
read a stopped machine. A bank-control write does not wait for a halted
engine either, so the writes still queued run through the new bank mapping
when the machine resumes. A register write into a full interface buffer
still waits, and fails after 5 s.

Every stop of the machine but the last one of a migration first waits up to
10 s for the engine, so ``xp``, ``pmemsave``, gdbstub reads and
``dump-guest-memory`` of the stopped machine see the accepted drawing. Those
reads reach RAM without reaching the device. The stop that ends a migration
does not wait: the queued writes travel in the stream. Halting the engine
then waits, with no time limit, for the write in hand and the primitives its
threads already hold, which is work of the engine's own and nothing a guest
can hold back.

One drain reason has no caller: a CPU engine taking the renderer over from
another engine, which this tree has no second engine to do. These are not
drained:

- QMP ``pmemsave`` and the monitor's ``xp`` while the machine runs. They can
  see a partly drawn frame with ``x-engine=iris``; a hook for them would be
  in shared monitor code.
- The GBE's per-row resolution for a viewer, which reads RAM as it stands.
  The vertical blank's drain does not wait for the iris engine either, as
  the hardware's scan-out does not wait for its renderer.
- MACE DMA and the video-out reads. Whether either reads memory the
  renderer writes is *unknown*.
- VICE, which reads pixels after the shipped software has flushed the
  engine. What VICE does with them was not traced, *unknown*.

The ``tests/qtest/sgi-crime-drain-test.c`` cases read the trace events to
check that each point is reached, not the order of a drain against the
access it guards. The queue change must add a test that each drain runs
before the access it protects, because a drain moved after the access
passes every test today.

.. _sgi-crime-reset:

Reset
=====

Reset clears the interrupt state, enables, software interrupts, timer,
error registers, watchdog and the ECC replacement byte, empties the renderer
state, and sets each bank control to its bank number. The interrupt
input lines keep their level.

.. _sgi-crime-migration:

Migration
=========

The device migrates as ``sgi-crime`` version 2, with subsections for
transfer, profile, renderer, ECC, system (control, refresh, watchdog and
interface buffer control; saving never expires the watchdog) and, with ``eight-128m-banks``, the eight
bank controls and the reset low-RAM window flag, from which the load
rebuilds the RAM map. Version 1 streams are rejected.
Migration works only between identical builds. The configuration byte that
every profile input joins also carries ``cpu-big-endian`` (set when the
processor is little-endian), so a destination whose byte order differs
refuses the stream.

With ``x-engine=iris`` the stream carries one more subsection,
``sgi-crime/iris``: the engine's state as it words it, the renderer
registers followed by every register write still queued in its interface
buffer. The engine is halted when the machine stops, which publishes what
the threads wrote to RAM, so that RAM reaches the stream complete, and it
runs again when the machine resumes. The load imports the state into the
halted engine, and the writes still queued run after the bank mapping
and the other state are back. A stream with an empty or oversized state is
refused.

Either engine loads the other's stream. The legacy engine's renderer,
transfer and translation words become the iris engine's registers. From an
iris stream the legacy engine takes the registers it holds under its
profile, then carries out the queued writes; one it refuses is logged and
dropped. State that only the other engine models does not cross: the legacy
engine's interface buffer position restarts at zero, and iris registers the
legacy engine does not keep are lost.

.. _sgi-crime-measurements:

Measurements
============

No register of this part has been read on a physical machine for this
project. The published captures are listed under
:ref:`sgi-crime-identity`.

.. _sgi-crime-limits:

Model limits
============

- The default ID is ``0xb1``, the specification's CRIME 1.5 value
  (:src:`sgi-crime-1.5-spec PDF p. 114`), an *approximation* for a shipped
  O2: both published captures give ``0xa1`` in the low byte. The legacy profile
  presents ``0xa1`` with a zero upper word, while the R12000 capture's
  upper word is ``0x1000``.
- Processor parity errors, the DMA requester bits of the memory error
  status other than MACE's, ECC and the refresh count
  are not modelled. Memory error bit 27 is never set.
- Control bits 13:12 and the coherent read limit have no effect.
- Writes of other widths than eight bytes are dropped. Narrower reads are
  answered from their lane, and an unaligned read that crosses a doubleword
  reads zero.
  The renderer's 32-bit registers take 4-byte accesses.
- What a renderer or transfer engine cannot carry out is skipped
  (:ref:`sgi-crime-renderer`), with no bus error. Only a failure of the
  model's own memory access, allocation or render workers stops the virtual
  machine. With ``functional-memory-transfer`` off there is no engine: an
  aligned word or doubleword renderer access returns a bus error, and the
  legacy profile then also stops the virtual machine.
- The linear frame buffer and depth buffer windows are not modelled.
- The renderer is limited as described under
  :ref:`sgi-crime-renderer`. The spec registers the model does not
  store, including interface buffer control and the diagnostic fields,
  fail or log as shown there.
- A little-endian processor is an approximation: bit 8 follows the
  property and the registers keep their addresses (:ref:`sgi-crime-byte-order`).
- Migration is limited as described above.
- ``x-engine=iris`` needs a little-endian host. The iris engine's
  plain-layout kernels read and write guest words in host byte order, so
  a big-endian host refuses the option at realize.

.. _sgi-crime-tests:

Tests
=====

- ``tests/qtest/sgi-crime-test.c``: ID and control reset values and
  access rules, control bit 8 with ``cpu-big-endian`` off, the ``prom-id-word`` option, timer count, invalid
  access and migration, interrupt routing from MACE, software
  interrupts, reset and migration of pending interrupts, the memory error
  status write rule, the RAM aliases and their holes, populated-bank reset values, views, priority, remap,
  unmatched writes, the reset low-RAM approximation, fewer fitted banks
  with their empty-bank responses and the 32 MiB geometry.
- ``tests/qtest/sgi-crime-error-test.c``: seeded error latch clearing,
  validation and migration. It needs the test fixture device.
- ``tests/qtest/sgi-crime-mte-test.c``: linear and tiled memory
  transfers through the MTE and TLB registers.
- ``tests/qtest/sgi-crime-render-test.c``: pixel pipeline state, 2D
  drawing, stipples, alpha, triangles, indexed transfers, the
  interface buffer and refusal of unsupported state.
- ``tests/qtest/sgi-crime-legacy-test.c``: the legacy profile, the
  cold reset write in both profiles,
  interface buffer and status accesses, hard stops, migration and the
  refusal of a stream with a different processor byte order.
- ``tests/qtest/sgi-crime-invalid-clear-test.c``: clears that touch
  pages with invalid TLB entries.
- ``tests/qtest/sgi-crime-drain-test.c``: that each drain point is
  reached, and that the deadline never fires while nothing is queued.
- ``tests/qtest/sgi-crime-ram-test.c``: that a tiled clear stores each row as
  one run with the same bytes as a byte at a time, and marks exactly the VGA
  dirty pages it wrote, for a run ending on a page end, crossing a page and
  ending on the last byte of RAM; and that swapping two banks between two
  clears moves the second one, and pixels of two pages at one offset are not
  taken for aliases. It needs ``sgi-ram-fixture``.
