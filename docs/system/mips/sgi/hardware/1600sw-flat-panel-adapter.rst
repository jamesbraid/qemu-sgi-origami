.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-1600sw-flat-panel-adapter:

=======================================================
1600SW flat-panel adapter: panel detection on GBE's bus
=======================================================

Used in :ref:`sgi-ip32` (O2).
The 1600SW flat-panel adapter is an option board for the O2 that carries a
Silicon Graphics 1600SW flat panel on GBE's flat-panel connector. The guest
learns that it is fitted by reading one byte from a port on GBE's flat-panel
two-wire bus, not from an EDID and not from a monitor-sense pin. QEMU models
that port as ``sgi-o2-1600sw-flat-panel-adapter`` in
``hw/display/sgi/1600sw-flat-panel-adapter.c`` and fits it on the ``i2cfp``
bus that GBE creates (:doc:`gbe`). The adapter is optional: without it the
bus is empty and the guest finds no panel. ``-device
sgi-o2-1600sw-flat-panel-adapter,bus=i2cfp`` fits one, and the catalogue
offers the same as ``--board 1600sw-flat-panel-adapter``. The panel itself is
not modelled.

.. seealso::

   Platform pages: :ref:`sgi-ip32`.

.. seealso::

   GBE (:doc:`gbe`): the I2CFP register that drives this bus and the video
   timing registers the panel's timing is written to.

Facts are rated as described in :ref:`sgi-ratings`. No capture of a real
adapter exists, so every statement about what the adapter answers is what
software needs of it, a *software expectation*, never a measurement of the
board.

.. _sgi-1600sw-flat-panel-adapter-sources:

Sources
=======

- The IRIX 6.5.30 kernel and the stock :term:`PROM` 4.18
  (:src:`ip32-prom-4.18`) as read from the shipped binaries: the probe, the
  panel power switch, the backlight transfers, the choice of panel timing and
  the register values written for the panel. The diagnostic program of the
  same release repeats the probe. The reading is in the project's reverse
  engineering notes for GBE
  (:src:`crime devices/gbe/flat-panel-1600sw.md`, at commit ``13dc0be87bcb``).
- The GBE specification (:src:`sgi-gbe-1.1-spec p. 22, 37`) for the I2CFP
  register.
- The X9221A datasheet (:src:`renesas-x9221a`), for the backlight chip's
  transfer format.
- Public posts and drivers, as named where they are used: SGI support
  engineers' Usenet posts, Linux ``gbefb.c`` and a NetBSD modeline.

Identity
========

The inventory text the IRIX ``hinv`` command prints for the option is
"1600SW Flat Panel adapter board" (and "... adapter board and display" once a
panel is found), *software expectation*. The kernel calls the panel type
``0x84``, *software expectation*
(:re:`crime
devices/gbe/flat-panel-1600sw.md#names @4fe25d86435e;
software expectation; software`). That is a software code, not a hardware
identifier.

The catalogue product and the ``--board`` value are
``1600sw-flat-panel-adapter``, after that text. The QOM type name is
``sgi-o2-1600sw-flat-panel-adapter``. A modelled panel would be
``1600sw-flat-panel-monitor`` in a child slot ``panel``.

The bus
=======

The panel bus is the I2CFP register at GBE offset ``0x10``
(:src:`sgi-gbe-1.1-spec p. 37`), *established*. Software drives it by bit
banging. Bit 0 is the data line and bit 1 the clock line. Both are active
low in the register: a written 1 pulls the line low, a written 0 releases it,
and a read returns the line with 1 meaning low, *software expectation*
(:re:`crime
devices/gbe/flat-panel-1600sw.md#the-bus-i2cfp-gbe-offset-0x10 @4fe25d86435e;
software expectation; software`). That
needs an inverting open-collector driver between GBE and the connector, which
is *inferred*; the register's reset value of 1 for both bits would then hold
both lines low until the first write of 0, and the reset behaviour itself is
*unknown* (:re:`crime
devices/gbe/flat-panel-1600sw.md#the-bus-i2cfp-gbe-offset-0x10 @4fe25d86435e;
inferred; software`).

The sequences the guest uses, all *software expectation*
(:re:`crime
devices/gbe/flat-panel-1600sw.md#the-bus-i2cfp-gbe-offset-0x10 @4fe25d86435e;
software expectation; software`), are:

- START writes 0, 1, 3. STOP writes 2, 3, 1, 0.
- A data 1 bit writes 2 then 0. A data 0 bit writes 3 then 1. Bytes go most
  significant bit first. After the ninth clock the data line is read: low
  (read bit 0 set) acknowledges. A received bit is the inverse of read bit 0.
- After each release of the clock the guest reads until bit 1 clears, up to
  61 times, so a slave may stretch the clock. The acknowledge read repeats
  up to 101 times.
- Every register write is followed by a read-back that the guest discards.
- The bus is idle when both low bits read 0.

The model drives a QEMU I2C bus from the register through the generic
bit-bang interface (:doc:`gbe`). It never stretches the clock, so each wait
ends at its first read.

How the guest detects the panel
===============================

When the kernel has found the O2's dual-channel display option it records no
panel and does not touch this bus again, *software expectation*
(:re:`crime
devices/gbe/flat-panel-1600sw.md#the-probe-crime_i2cfpprobe @4fe25d86435e;
software expectation; software`). The
kernel probes that option as an 8-bit port at address ``0x7e`` and stores
the id plus one, so a device answering there would hide the 1600SW
(*software expectation*; :re:`crime
devices/gbe/gbe.md#board-strap-and-the-dual-channel-option @4fe25d86435e;
software expectation; software`). The model has no device at ``0x7e``.

The probe then sends STOP and reads the register, up to 27 times, until the
bus is idle, and records no panel if it never is. It reads one byte from the
device at 8-bit address ``0x70``, which is 7-bit address ``0x38``: START, the
read address ``0x71``, one byte with no acknowledge from the guest, STOP. A
missing acknowledge on the address means no panel, *software expectation*
(:re:`crime
devices/gbe/flat-panel-1600sw.md#the-probe-crime_i2cfpprobe @4fe25d86435e;
software expectation; software`; the stock PROM's copy of the idle check and id read is at image address
``0x810103d4``, :src:`ip32-prom-4.18 0x810103d4`).

The guest keeps bits 7:5 of the byte as the panel id and ignores bits 4:0
(*software expectation*):

.. list-table::
   :header-rows: 1

   * - Id, bits 7:5
     - Byte
     - Panel type
     - Meaning
   * - 5
     - ``0xa0`` to ``0xbf``
     - ``0x84``
     - 1600SW
   * - 4
     - ``0x80`` to ``0x9f``
     - ``0x83``
     - Presenter 1280 adapter
   * - 2 or 3
     - ``0x40`` to ``0x7f``
     - ``0x82``
     - Presenter 1024 adapter
   * - 0, 1, 6, 7
     - the rest
     - none
     - no panel

The model answers one id, 5, so a read at ``0x71`` returns ``0xa0`` with the
latched bits 4:0 in the low five bits. It does not model the two Presenter
adapters. That a real 1600SW adapter returns exactly id 5 is a *software
expectation*, as is every other row.

A panel found at boot is the whole supported case: the kernel selects its
built-in 1600 by 1024 timing and switches the panel on. A panel attached after
boot is recorded by a periodic probe but not switched on, *inferred* from the
conditions the periodic probe tests (:re:`crime
devices/gbe/flat-panel-1600sw.md#what-happens-to-the-result @4fe25d86435e;
inferred; software`). The model fits the adapter at power-on
only, and hot attach is not exercised.

The power switch
================

The kernel and the PROM switch the panel by a read-modify-write of bit 2 of
the same port: set to turn the panel on, cleared for power save. Bits 7:5 are
written back as read and the guest re-reads the port after switching on until
bit 2 reads back as written, so the power-on routine cannot finish unless the
port latches bit 2, *software expectation*
(:re:`crime
devices/gbe/flat-panel-1600sw.md#what-happens-to-the-result @4fe25d86435e;
software expectation; software`). The model latches bit 2 and reads
it back as written.
The kernel also clears bit 3 in one helper and sets it in another for this
panel, for a purpose that is not decoded, and never reads the other bits,
*software expectation*. Their meaning is *unknown*.

The model latches bits 4:0 as written and reads them back, a model choice and
an *approximation* for every bit but bit 2. It clears all five at reset, which
is also an *approximation*: the port's reset state is *unknown*. Bits 7:5 read
as 101 whatever is written. Software writes ones there except in the power
switch.

The backlight potentiometer
===========================

After it sets bit 2, the kernel writes the panel's backlight control over the
same bus: three transfers to 8-bit address ``0x50``, each START, the address
byte, one instruction byte and STOP, with instruction bytes ``0x81``, ``0x10``,
then, after a 200 millisecond delay, ``0x11``. No data bytes follow. A
transfer that is not acknowledged makes the kernel's power-on routine fail
silently, *software expectation*
(:re:`crime
devices/gbe/flat-panel-1600sw.md#what-happens-to-the-result @4fe25d86435e;
software expectation; software`). At start-up the kernel also sends the single
instruction ``0x10`` and, if nothing answers, prints a warning about the
backlight defaults and carries on, *software expectation*. The 200 ms wait is
the guest firmware's, not a datasheet figure. The part is probably an Xicor
X9221, now the Renesas X9221A, a dual digitally controlled potentiometer with
a 2-wire interface (:src:`renesas-x9221a p. 3-4, 6`), *inferred*
(:re:`chips
devices/flat-panel-1600sw/README.md#the-backlight-part-inferred @54384fb55f09;
inferred; software`). Its slave
byte is ``0101`` followed by its four address pins, so ``0x50`` is the part
with the pins low. Instruction byte ``0x81`` reads as the global transfer of
the wiper registers to the data registers (a nonvolatile write, ten
milliseconds at most), and ``0x10`` and ``0x11`` as the global transfer of the
data registers (set 0 and 1) to the wiper registers; global transfers take no
data byte. No photograph or schematic identifies the adapter's chip, so the
match rests on the address and the traffic.

The model fits a stub at ``0x28`` (7-bit) that acknowledges every address and
byte and keeps nothing, so the guest's transfers succeed and no warning
appears. The datasheet describes no read/write bit, so the 7-bit split of the
8-bit address is the QEMU bus's convention, a model choice. Its read value is an *approximation* (``0xff``). The stub is a
property of the adapter, ``backlight``, on by default so that the guest takes
its success path, and ``backlight=off`` removes it so the warning path runs.
Whether a real adapter carries it is *unknown* beyond the guest's use of it.

The panel's EDID
================

The kernel can read 128 bytes from a standard DDC EEPROM on this bus, at
8-bit address ``0xa0``, in three attempts, and checks that the bytes sum to 0
modulo 256. Nothing in the kernel compares the content. The block is only
passed to user programs. A missing or bad EEPROM makes the kernel record a
failed read and continue, *software expectation* for the reads and *inferred*
for the continuation, which was not exercised
(:re:`crime
devices/gbe/flat-panel-1600sw.md#edid-on-the-panel-bus-separate-optional @4fe25d86435e;
software expectation; software`). Whether a real adapter has the
EEPROM, and what it holds, is *unknown*: no dump of one is published. The
model has no EEPROM. A test or a user may fit a generic one with
``-device at24c-eeprom,bus=i2cfp,address=80,rom-size=128``, which is then not
a fact about the adapter.

Panel timing the guest programs
===============================

With panel type ``0x84`` the kernel and the PROM select a built-in timing
record, the PROM's only mode, *software expectation*
(:re:`crime
devices/gbe/flat-panel-1600sw.md#timing-and-register-settings-for-the-panel @4fe25d86435e;
software expectation; software`): 1600 by 1024 lines at
50.000 Hz, a 101,270 kHz pixel clock, totals of 1900 by 1066, horizontal back
porch, sync and front porch of 170, 100 and 30 pixels and vertical back
porch, sync and front porch of 36, 3 and 3 lines. Two more formats ship for
this option, *software expectation*: 1600 by 1024 at 60 Hz with a 108,732,000
Hz clock, totals of 1700 by 1066 and horizontal 45, 35 and 20, and 48 Hz with
a 97,219,200 Hz clock and the 50 Hz totals. Linux's driver and NetBSD's mode
table list another timing for the panel, *software expectation*, which
computes to 60 Hz: Linux's default LCD mode
has a 9353 ps pixel clock (106.9 MHz), horizontal margins of 20 and 30 and a
sync of 20 pixels, and vertical margins of 37 and 3 and a sync of 3 lines
(:src:`linux drivers/video/fbdev/gbefb.c`, at ``db2ddb871435``), and NetBSD's modeline
for the 1600SW has 106.910 MHz and totals of 1670 by 1067
(:src:`netbsd sys/dev/videomode/modelines`, at ``07004b2a9dac``). Neither equals the
108.7 MHz IRIX format, and a 2000 post by Alexis Cousein of SGI quotes a
third, from a post by Scott Henry, 103.125 MHz with totals of 1664 by 1030
(:src:`usenet-3a2ecb15`), so the panel takes more than one timing; how many is
*unknown*. The NetBSD modeline gives negative horizontal and vertical syncs,
and the same post says it is "pretty sure" both are negative for the panel's
native mode on another graphics card. That is a hint about the panel, not about
what the O2 adapter sends, so the adapter's sync polarity and the accepted
pixel-clock range stay *unknown*.

For this panel the guest writes ``0x640`` to the flat-panel horizontal drive
register (VT_10, FP_HDRV in the reverse-engineering notes) and ``0x1401`` to
the vertical drive register (VT_11, FP_VDRV), *software expectation*
(:re:`crime
devices/gbe/flat-panel-1600sw.md#registers-written-for-a-0x84-panel @4fe25d86435e;
software expectation; software`). It
writes nothing to the data-enable register (VT_12, FP_DE). The two values name
1600 pixels and 1025 lines, so for this panel the registers are active-area
windows rather than sync pulses, *inferred*
(:re:`crime
devices/gbe/flat-panel-1600sw.md#registers-written-for-a-0x84-panel @4fe25d86435e;
inferred; software`). The kernel sets bit 1 of VT_6
(VT_FLAGS in the notes), which forces vertical sync low
(:src:`sgi-gbe-1.1-spec p. 39`), unless the PROM variable ``crt_option``
starts with ``1``, *software expectation*
(:re:`crime
devices/gbe/flat-panel-1600sw.md#registers-written-for-a-0x84-panel @4fe25d86435e;
software expectation; software`). Holding vertical sync low would
blank a CRT while the panel runs, *inferred*. The stock PROM does the same
read-modify-write of that register without setting the bit
(:src:`ip32-prom-4.18 0x8100d70c`), *software expectation*, so the CRT stays on
under the PROM. A post by an SGI technical-support engineer lists the factory
settings of an R5000 O2 after ``resetenv``, and they include ``crt_option=1``
(:src:`usenet-bzyvgort`), *observed*. That the kernel therefore leaves the CRT
on by default is *inferred*: the post's PROM revision is not stated and may not
be the 4.18 this page otherwise uses. The model never reads the variable, which
belongs to the guest's PROM environment; a harness that wants the CRT on sets
it there.

GBE stores these registers and exports the flat-panel lines but draws no panel
output (:doc:`gbe`), so the adapter changes no picture. What the 1600SW does
with the flat-panel timing signals is *unknown*.

What else depends on the panel
==============================

Once the kernel records type ``0x84`` the X server lists only the 1600SW
video formats, and offers the three 1600-wide formats only then. Its default
format with no timing table is the 50 Hz one. ``gfxinfo`` reports the monitor
as "SGI Flat Panel 1600SW" from the type alone, *software expectation*
(:re:`crime
devices/gbe/flat-panel-1600sw.md#what-else-depends-on-it @4fe25d86435e;
software expectation; software`). The
server's physical screen size for this type is 370 by 237 mm, *software
expectation* (:re:`crime
devices/gbe/flat-panel-1600sw.md#pixel-format-depth-size @4fe25d86435e;
software expectation; software`).

Reset
=====

Reset clears the latched port bits, an *approximation* (the port's reset
state is *unknown*). The bus lines are GBE's.

Migration
=========

The adapter saves its I2C slave state and the latched port bits. The
backlight stub holds no state. A transfer in progress blocks migration
through GBE.

Unknown
=======

The settling evidence is named for each item.

- The adapter's other parts and the meaning of port bits 4:0 beyond bit 2.
  An adapter schematic or a legible photograph of the I2C parts would settle
  it.
- Whether the adapter has an EEPROM, and what the panel's EDID holds. A
  published dump from an O2 with a panel would settle it.
- The adapter's sync polarity and the panel's accepted pixel-clock range. The
  1600SW owner's guide specification table would settle it.
- Whether an R10000 or R12000 O2's factory environment also lists
  ``crt_option=1``; only an R5000 listing is cited here. A published
  ``printenv`` after ``resetenv`` from such a machine would settle it.
- Whether the panel's backlight call from the X server fails visibly when
  nothing answers at ``0x50``. Reading the server's error path would settle
  it.

Model limits
============

- The adapter is always the 1600SW with id 5, at 7-bit address ``0x38``; any
  other address is refused. The intended case is one adapter per bus: a second
  would answer the same address and is not refused. The two Presenter
  adapters, hot attach and the dual-channel option are not modelled; the
  model has nothing at ``0x7e``, so the kernel never skips the probe.
- Port bits 4:0 and their reset state, and the backlight stub's read value,
  are each an *approximation*.
- The adapter draws nothing and shapes no timing: GBE's scan-out is the
  display (:doc:`gbe`).
- The adapter is fitted at start. Hot-plugging is refused, by the bus.

Tests
=====

``tests/qtest/sgi-flatpanel-test.c`` is built with GBE. It bit-bangs the
sequences above through GBE's I2CFP register and covers:

- ``/sgi-flatpanel/probe``: the byte read at ``0x71`` has id 5, whatever the
  guest wrote to bits 7:5 of the port.
- ``/sgi-flatpanel/absent``: with no adapter the address byte is never
  acknowledged.
- ``/sgi-flatpanel/power-latch``: bit 2 latches on and off.
- ``/sgi-flatpanel/dual-channel``: nothing acknowledges ``0x7e`` or ``0x7f``.
- ``/sgi-flatpanel/backlight``: the three transfers to ``0x50`` are
  acknowledged, and not with ``backlight=off``.
- ``/sgi-flatpanel/reset``: system reset clears the latched port.
- ``/sgi-flatpanel/address``: an address other than ``0x38`` is refused at
  start.
- ``/sgi-flatpanel/hotplug``: adding the adapter to a running machine is
  refused (by the bus, so no device change can fail this case).
- ``/sgi-flatpanel/migration``: the latched port survives migration.
